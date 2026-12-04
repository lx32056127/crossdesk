// Synthetic GPU surfaces only. Does not capture a display or open a connection.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include "dxgi_nv12_frames.h"
#include "nvidia_video_encoder.h"
#include "nvidia_video_decoder.h"
#include "cpu_bgra_frame.h"
#include <iostream>
#include <stdexcept>

using Microsoft::WRL::ComPtr;
namespace {
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void Pattern(uint8_t* pixels, int width, int height, bool fine) {
  for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
    const bool blue = fine ? x % 2 : x >= width / 2;
    auto* p = pixels + (size_t(y) * width + x) * 4;
    p[0] = blue ? 255 : 0; p[1] = 0; p[2] = blue ? 0 : 255; p[3] = 255;
  }
}
void CheckPixels(const MiniRtcNativeVideoFrame& frame, bool fine) {
  Check(frame.type == MiniRtcNativeVideoFrameCpuBgra, "production decoder discarded full chroma");
  for (unsigned x : {40U, 41U, 42U, 43U, frame.width - 20, frame.width - 19}) {
    const auto* p = frame.payload.cpu_bgra.pixels + size_t(frame.height / 2) * frame.payload.cpu_bgra.stride + x * 4;
    const bool blue = fine ? x % 2 : x >= frame.width / 2;
    Check(p[blue ? 0 : 2] > 200 && p[blue ? 2 : 0] < 55 && p[1] < 55,
          "production round trip blurred chroma, swapped channels or changed range");
  }
}
}
int main() {
  try {
    using namespace minirtc;
    InitLogger("logs");
    Check(MiniRtcSupportsFullChroma(true) && MiniRtcSupportsFullChroma(false), "4:4:4 GPU capability unavailable");
    {
      CUdevice gpu{}; CUcontext probe{}; CUVIDDECODECAPS caps{};
      Check(cuDeviceGet_ld(&gpu, 0) == CUDA_SUCCESS && cuCtxCreate_ld(&probe, 0, gpu) == CUDA_SUCCESS,
            "capability context");
      caps.eCodecType = cudaVideoCodec_HEVC; caps.eChromaFormat = cudaVideoChromaFormat_444;
      Check(cuvidGetDecoderCaps_ld(&caps) == CUDA_SUCCESS, "full-chroma decode caps");
      std::cout << "HEVC 4:4:4 decoder dimensions " << caps.nMinWidth << 'x' << caps.nMinHeight
                << " to " << caps.nMaxWidth << 'x' << caps.nMaxHeight << std::endl;
      cuCtxDestroy_ld(probe);
    }
    ComPtr<IDXGIFactory1> factory;
    Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "DXGI factory");
    ComPtr<IDXGIAdapter1> selected;
    for (UINT index = 0;; ++index) {
      ComPtr<IDXGIAdapter1> candidate;
      if (factory->EnumAdapters1(index, &candidate) == DXGI_ERROR_NOT_FOUND) break;
      DXGI_ADAPTER_DESC1 desc{};
      if (SUCCEEDED(candidate->GetDesc1(&desc)) && desc.VendorId == 0x10de) { selected = candidate; break; }
    }
    Check(selected.Get(), "NVIDIA adapter");
    ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
    Check(SUCCEEDED(D3D11CreateDevice(selected.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)), "D3D11 device");
    // NVDEC HEVC 4:4:4 requires at least 144x144 coded pixels on this
    // generation. Keep both the source and its half-size output in range.
    constexpr int w = 640, h = 360;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w; desc.Height = h; desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> texture;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)), "synthetic source");
    crossdesk::DxgiNv12Frames capture(device.Get(), true);
    auto clock = std::make_shared<SystemClock>();
    MediaCodecConfig config; config.init_width = w; config.init_height = h;
    config.full_chroma = true; config.average_bitrate = config.init_bitrate = 15000000;
    NvidiaVideoEncoder encoder(clock, VideoCodecType::H265);
    Check(encoder.Init(config) == 0, "production full-chroma encoder initialization");
    NvidiaVideoEncoder incompatible(clock, VideoCodecType::H264);
    Check(incompatible.Init(config) != 0, "H.264 silently accepted HEVC full-chroma mode");
    NativeVideoFrameRef retained, retained_nv12;
    unsigned decoded = 0;
    {
      NvidiaVideoDecoder decoder(clock, true, VideoCodecType::H265);
      Check(decoder.Init() == 0, "production decoder initialization");
      MediaCodecConfig standard_config = config; standard_config.full_chroma = false;
      NvidiaVideoEncoder standard(clock, VideoCodecType::H265);
      Check(standard.Init(standard_config) == 0, "standard encoder initialization");
      const auto feed_standard = [&] {
        RawFrame nv12(size_t(w) * h * 3 / 2, w, h);
        std::fill(nv12.MutableBuffer(), nv12.MutableBuffer() + nv12.Size(), 128);
        standard.ForceIdr();
        bool received = false;
        Check(standard.Encode(nv12, [&](const EncodedFrame& encoded) {
          auto input = std::make_unique<ReceivedFrame>(encoded.Buffer(), encoded.Size());
          Check(decoder.Decode(std::move(input), [&](const DecodedFrame* result) {
            Check(result->NativeFrame() && result->NativeFrame()->type == MiniRtcNativeVideoFrameCudaNv12,
                  "standard chroma failed to restore NV12 output");
            if (!retained_nv12) retained_nv12 = NativeVideoFrameRef(result->NativeFrame());
            received = true;
          }) == 0, "standard -> full -> standard sequence change rejected");
          return 0;
        }) == 0 && received, "standard frame failed");
      };
      feed_standard();
      for (int sequence = 0; sequence < 48; ++sequence) {
        std::vector<uint8_t> pixels(w * h * 4);
        Pattern(pixels.data(), w, h, sequence < 32);
        context->UpdateSubresource(texture.Get(), 0, nullptr, pixels.data(), w * 4, 0);
        auto output = capture.Convert(texture.Get());
        Check(output.Get() && output->Descriptor()->type == MiniRtcNativeVideoFrameD3D11Bgra,
              "capture conversion lost original color");
        RawFrame frame(*output->Descriptor());
        if (sequence >= 16 && sequence < 32) {
          auto* cpu = CpuBgraFrame::Copy(*frame.NativeFrame());
          Check(cpu, "capture RGB CPU readback");
          frame = RawFrame(*cpu->Descriptor()); cpu->Release();
        }
        if (sequence >= 32) Check(frame.TryScaleNativeFrame(w / 2, h / 2), "GPU full-color scaling");
        frame.SetCapturedTimestamp(100000 + sequence);
        if (sequence == 16) Check(encoder.SetTargetBitrate(10000000) == 0, "live full-chroma bitrate");
        const auto before = decoded;
        Check(encoder.Encode(frame, [&](const EncodedFrame& encoded) {
          auto input = std::make_unique<ReceivedFrame>(encoded.Buffer(), encoded.Size());
          input->SetCapturedTimestamp(encoded.CapturedTimestamp()); input->SetReceivedTimestamp(200000 + sequence);
          Check(decoder.Decode(std::move(input), [&](const DecodedFrame* result) {
            Check(result->CapturedTimestamp() == 100000 + sequence && result->ReceivedTimestamp() == 200000 + sequence,
                  "production frame timing changed");
            Check(result->Width() == frame.Width() && result->Height() == frame.Height(), "resize dimensions changed");
            Check(result->NativeFrame(), "missing full-color output");
            CheckPixels(*result->NativeFrame(), sequence < 32);
            if (sequence == 0) retained = NativeVideoFrameRef(result->NativeFrame());
            ++decoded;
          }) == 0, "production full-color decode");
          return 0;
        }) == 0 && decoded == before + 1, "production encoder or decoder buffered a picture");
      }
      feed_standard();
    }
    std::vector<uint8_t> snapshot(w * h * 3 / 2);
    Check(retained_nv12 && retained_nv12.Get()->copy_to_nv12(retained_nv12.Get()->owner,
        snapshot.data(), snapshot.size()) == 0 && snapshot[w * h / 2] == 128,
        "chroma switch invalidated a retained NV12 frame");
    Check(retained.Get(), "retained output missing");
    CheckPixels(*retained.Get(), true);
    std::cout << "Production BGRA capture, NVENC/NVDEC 4:4:4, CPU fallback, GPU scale, bitrate and lifetime: 48 frames passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
