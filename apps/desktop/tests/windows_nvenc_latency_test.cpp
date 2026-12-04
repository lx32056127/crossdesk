// Explicit hardware check only: encodes synthetic NV12 textures, never captures
// the desktop, opens user files or connects to a remote session.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include "nvenc_rate_control.h"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef CROSSDESK_TEST_NVDEC
#include "NvDecoder.h"
#include <memory>
#endif

using Microsoft::WRL::ComPtr;
namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void Nv(NVENCSTATUS result, const char* message) {
  if (result != NV_ENC_SUCCESS) throw std::runtime_error(std::string(message) + " status=" + std::to_string(result));
}
struct Module {
  HMODULE value = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  ~Module() { if (value) FreeLibrary(value); }
};
struct Session {
  NV_ENCODE_API_FUNCTION_LIST& api;
  void* encoder = nullptr;
  NV_ENC_REGISTERED_PTR registered = nullptr;
  NV_ENC_INPUT_PTR mapped = nullptr;
  NV_ENC_OUTPUT_PTR bitstream = nullptr;
  bool locked = false;
  ~Session() {
    if (!encoder) return;
    if (locked) api.nvEncUnlockBitstream(encoder, bitstream);
    if (mapped) api.nvEncUnmapInputResource(encoder, mapped);
    if (registered) api.nvEncUnregisterResource(encoder, registered);
    if (bitstream) api.nvEncDestroyBitstreamBuffer(encoder, bitstream);
    api.nvEncDestroyEncoder(encoder);
  }
};
#ifdef CROSSDESK_TEST_NVDEC
struct Decoder {
  CUcontext context = nullptr;
  std::unique_ptr<minirtc::NvDecoder> decoder;
  Decoder() {
    Check(minirtc::LoadCudaDriver() == 0 && minirtc::LoadNvDecodeApi() == 0, "load NVDEC");
    Check(minirtc::cuInit_ld(0) == CUDA_SUCCESS, "initialize CUDA");
    CUdevice device;
    Check(minirtc::cuDeviceGet_ld(&device, 0) == CUDA_SUCCESS, "CUDA decoder device");
    Check(minirtc::cuCtxCreate_ld(&context, 0, device) == CUDA_SUCCESS, "CUDA decoder context");
    try {
      // Match the production parser: low latency, native NV12, complete access
      // units, and display callbacks (never bypass legitimate frame reordering).
      decoder = std::make_unique<minirtc::NvDecoder>(context, true, cudaVideoCodec_HEVC,
          true, false, nullptr, nullptr, 4096, 4096, 1000, false);
    } catch (...) { minirtc::cuCtxDestroy_ld(context); context = nullptr; throw; }
  }
  ~Decoder() { decoder.reset(); if (context) minirtc::cuCtxDestroy_ld(context); }
  double Decode(const uint8_t* bytes, unsigned size, unsigned sequence, unsigned width, unsigned height, bool chroma444) {
    const minirtc::NvDecoder::FrameTiming input{1000 + sequence, 2000 + sequence};
    const auto begin = std::chrono::steady_clock::now();
    Check(decoder->Decode(bytes, static_cast<int>(size), CUVID_PKT_ENDOFPICTURE, sequence, &input) == 1,
          "NVDEC buffered a complete low-delay HEVC access unit");
    minirtc::NvDecoder::FrameTiming output{};
    auto* frame = decoder->GetLockedFrame(nullptr, &output);
    Check(frame != nullptr, "NVDEC omitted native output");
    const bool valid = decoder->GetWidth() == width && decoder->GetHeight() == height &&
        decoder->GetOutputFormat() == (chroma444 ? cudaVideoSurfaceFormat_YUV444 : cudaVideoSurfaceFormat_NV12) &&
        output.captured_us == input.captured_us && output.received_us == input.received_us;
    if (valid && chroma444) {
      // Adjacent one-pixel red/blue columns must keep distinct chroma samples.
      // A hidden RGB -> NV12 conversion before encoding would destroy them.
      uint8_t chroma[16]{};
      Check(minirtc::cuCtxPushCurrent_ld(context) == CUDA_SUCCESS, "push decoder context");
      CUDA_MEMCPY2D copy{};
      copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
      copy.srcDevice = reinterpret_cast<CUdeviceptr>(frame) +
          size_t(decoder->GetDeviceFramePitch()) * (height + height / 2);
      copy.srcPitch = decoder->GetDeviceFramePitch();
      copy.dstMemoryType = CU_MEMORYTYPE_HOST; copy.dstHost = chroma;
      copy.dstPitch = copy.WidthInBytes = sizeof(chroma); copy.Height = 1;
      const auto copied = minirtc::cuMemcpy2D_ld(&copy);
      CUcontext popped = nullptr;
      const auto pop = minirtc::cuCtxPopCurrent_ld(&popped);
      decoder->UnlockFrame(&frame);
      Check(copied == CUDA_SUCCESS && pop == CUDA_SUCCESS, "read 4:4:4 chroma");
      for (size_t x = 4; x < 12; x += 2)
        Check(int(chroma[x + 1]) - int(chroma[x]) > 80, "one-pixel chroma was subsampled");
    } else decoder->UnlockFrame(&frame);
    Check(valid, "NVDEC changed dimensions/format or mismatched frame timing");
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
  }
};
#endif
void Encode(NV_ENCODE_API_FUNCTION_LIST& api, ID3D11Device* device,
            ID3D11DeviceContext* context, unsigned fps, bool game, bool chroma444) {
  const unsigned width = chroma444 ? 320 : 1920, height = chroma444 ? 180 : 1080;
  ComPtr<ID3D11Texture2D> texture;
  Session session{api};
  NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER};
  open.apiVersion = NVENCAPI_VERSION; open.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX; open.device = device;
  Nv(api.nvEncOpenEncodeSessionEx(&open, &session.encoder), "open NVENC");
  NV_ENC_PRESET_CONFIG preset{NV_ENC_PRESET_CONFIG_VER};
  preset.presetCfg.version = NV_ENC_CONFIG_VER;
  Nv(api.nvEncGetEncodePresetConfigEx(session.encoder, NV_ENC_CODEC_HEVC_GUID, NV_ENC_PRESET_P1_GUID,
                                     NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &preset), "HEVC P1 preset");
  auto config = preset.presetCfg;
  config.profileGUID = chroma444 ? NV_ENC_HEVC_PROFILE_FREXT_GUID : NV_ENC_HEVC_PROFILE_MAIN_GUID;
  config.gopLength = 120; config.frameIntervalP = 1;
  config.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
  config.rcParams.averageBitRate = config.rcParams.maxBitRate = 15000000;
  config.rcParams.enableLookahead = 0; config.rcParams.enableAQ = 0;
  config.rcParams.enableTemporalAQ = 0; config.rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;
  config.rcParams.enableMinQP = config.rcParams.enableMaxQP = 1;
  config.rcParams.minQP = {20, 22, 18}; config.rcParams.maxQP = {37, 40, 35};
  const auto preference = game ? MiniRtcVideoDegradationPreference::MaintainFrameRate
                               : MiniRtcVideoDegradationPreference::MaintainResolution;
  minirtc::ApplyNvencLatencyBudget(config.rcParams, MiniRtcVideoContentType::ScreenContent, preference, 15000000, fps);
  config.encodeCodecConfig.hevcConfig.chromaFormatIDC = chroma444 ? 3 : 1;
  config.encodeCodecConfig.hevcConfig.pixelBitDepthMinus8 = 0;
  config.encodeCodecConfig.hevcConfig.idrPeriod = config.gopLength;
  config.encodeCodecConfig.hevcConfig.repeatSPSPPS = 1;
  config.encodeCodecConfig.hevcConfig.outputAUD = 1;
  NV_ENC_INITIALIZE_PARAMS init{NV_ENC_INITIALIZE_PARAMS_VER};
  init.encodeGUID = NV_ENC_CODEC_HEVC_GUID; init.presetGUID = NV_ENC_PRESET_P1_GUID;
  init.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
  init.encodeWidth = init.darWidth = init.maxEncodeWidth = width;
  init.encodeHeight = init.darHeight = init.maxEncodeHeight = height;
  init.frameRateNum = fps; init.frameRateDen = 1; init.enablePTD = 1;
  init.encodeConfig = &config;
  Nv(api.nvEncInitializeEncoder(session.encoder, &init), "initialize HEVC");
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width; desc.Height = height; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = chroma444 ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_NV12; desc.SampleDesc.Count = 1; desc.Usage = D3D11_USAGE_DEFAULT;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)), "create synthetic NV12 texture");
  NV_ENC_REGISTER_RESOURCE resource{NV_ENC_REGISTER_RESOURCE_VER};
  resource.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
  resource.resourceToRegister = texture.Get(); resource.width = width; resource.height = height;
  resource.bufferFormat = chroma444 ? NV_ENC_BUFFER_FORMAT_ARGB : NV_ENC_BUFFER_FORMAT_NV12; resource.bufferUsage = NV_ENC_INPUT_IMAGE;
  Nv(api.nvEncRegisterResource(session.encoder, &resource), "register texture");
  session.registered = resource.registeredResource;
  NV_ENC_CREATE_BITSTREAM_BUFFER buffer{NV_ENC_CREATE_BITSTREAM_BUFFER_VER};
  Nv(api.nvEncCreateBitstreamBuffer(session.encoder, &buffer), "create bitstream buffer");
  session.bitstream = buffer.bitstreamBuffer;
  std::vector<uint8_t> pixels(chroma444 ? width * height * 4 : width * height * 3 / 2, 128);
  std::vector<double> encode_ms;
#ifdef CROSSDESK_TEST_NVDEC
  Decoder decoder;
  std::vector<double> decode_ms;
#endif
  uint64_t total_bytes = 0;
  for (unsigned frame = 0; frame < 64; ++frame) {
    if (frame == 32) {
      config.rcParams.averageBitRate = config.rcParams.maxBitRate = 10000000;
      minirtc::ApplyNvencLatencyBudget(config.rcParams, MiniRtcVideoContentType::ScreenContent, preference, 10000000, fps);
      NV_ENC_RECONFIGURE_PARAMS change{NV_ENC_RECONFIGURE_PARAMS_VER};
      change.reInitEncodeParams = init;
      Nv(api.nvEncReconfigureEncoder(session.encoder, &change), "live bitrate/VBV update");
    }
    for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) {
      if (chroma444) {
        const auto offset = (size_t(y) * width + x) * 4;
        pixels[offset] = x % 2 ? 255 : 0;
        pixels[offset + 1] = 0;
        pixels[offset + 2] = x % 2 ? 0 : 255;
        pixels[offset + 3] = 255;
      } else pixels[y * width + x] = uint8_t(16 + ((x / 8 + y / 8 + frame * 7) % 220));
    }
    context->UpdateSubresource(texture.Get(), 0, nullptr, pixels.data(), width * (chroma444 ? 4 : 1), 0);
    NV_ENC_MAP_INPUT_RESOURCE map{NV_ENC_MAP_INPUT_RESOURCE_VER};
    map.registeredResource = session.registered;
    Nv(api.nvEncMapInputResource(session.encoder, &map), "map texture"); session.mapped = map.mappedResource;
    NV_ENC_PIC_PARAMS picture{NV_ENC_PIC_PARAMS_VER};
    picture.inputBuffer = session.mapped; picture.bufferFmt = map.mappedBufferFmt;
    picture.inputWidth = width; picture.inputHeight = height; picture.outputBitstream = session.bitstream;
    picture.pictureStruct = NV_ENC_PIC_STRUCT_FRAME; picture.inputTimeStamp = frame;
    if (!frame) picture.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
    const auto begin = std::chrono::steady_clock::now();
    Nv(api.nvEncEncodePicture(session.encoder, &picture), "submit synthetic frame");
    NV_ENC_LOCK_BITSTREAM output{NV_ENC_LOCK_BITSTREAM_VER};
    output.outputBitstream = session.bitstream;
    Nv(api.nvEncLockBitstream(session.encoder, &output), "wait encoded frame"); session.locked = true;
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    Check(output.bitstreamSizeInBytes > 0 && output.outputTimeStamp == frame, "missing/reordered HEVC frame");
    const auto* bytes = static_cast<const uint8_t*>(output.bitstreamBufferPtr);
    Check(output.bitstreamSizeInBytes >= 4 && bytes[0] == 0 && bytes[1] == 0 && (bytes[2] == 1 || (bytes[2] == 0 && bytes[3] == 1)),
          "HEVC output lacks Annex B prefix");
    total_bytes += output.bitstreamSizeInBytes;
    if (frame >= 8) encode_ms.push_back(elapsed);
#ifdef CROSSDESK_TEST_NVDEC
    const double decode_elapsed = decoder.Decode(bytes, output.bitstreamSizeInBytes, frame, width, height, chroma444);
    if (frame >= 8) decode_ms.push_back(decode_elapsed);
#endif
    Nv(api.nvEncUnlockBitstream(session.encoder, session.bitstream), "unlock bitstream"); session.locked = false;
    Nv(api.nvEncUnmapInputResource(session.encoder, session.mapped), "unmap texture"); session.mapped = nullptr;
  }
  std::sort(encode_ms.begin(), encode_ms.end());
  std::cout << "HEVC synthetic " << width << "x" << height << " chroma=" << (chroma444 ? "444" : "420") << " fps=" << fps << " mode=" << (game ? "game" : "office")
            << " frames=64 bitrate_update=passed total_bytes=" << total_bytes
            << " encode_lock_p50_ms=" << encode_ms[encode_ms.size()/2]
            << " encode_lock_p95_ms=" << encode_ms[encode_ms.size()*95/100]
            << " final_vbv_bits=" << config.rcParams.vbvBufferSize << '\n';
#ifdef CROSSDESK_TEST_NVDEC
  std::sort(decode_ms.begin(), decode_ms.end());
  std::cout << "NVDEC native same-submit frames=64 fps=" << fps << " mode=" << (game ? "game" : "office")
            << " decode_p50_ms=" << decode_ms[decode_ms.size()/2]
            << " decode_p95_ms=" << decode_ms[decode_ms.size()*95/100] << '\n';
#endif
  NV_ENC_PIC_PARAMS eos{NV_ENC_PIC_PARAMS_VER}; eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
  Nv(api.nvEncEncodePicture(session.encoder, &eos), "flush encoder");
}
}
int main(int argc, char** argv) {
  try {
    const bool chroma444 = argc == 2 && std::string(argv[1]) == "--chroma444";
    Check(argc == 1 || chroma444, "Usage: windows_nvenc_latency_test [--chroma444]");
#ifndef CROSSDESK_TEST_NVDEC
    Check(!chroma444, "4:4:4 verification requires the NVDEC build");
#endif
    Module module;
    Check(module.value, "NVIDIA NVENC driver missing");
    const auto create = reinterpret_cast<NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*)>(GetProcAddress(module.value, "NvEncodeAPICreateInstance"));
    Check(create, "NVENC entry point missing");
    NV_ENCODE_API_FUNCTION_LIST api{NV_ENCODE_API_FUNCTION_LIST_VER}; Nv(create(&api), "load NVENC API");
    ComPtr<IDXGIFactory1> factory; Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "DXGI factory");
    ComPtr<IDXGIAdapter1> selected;
    for (unsigned index = 0;; ++index) {
      ComPtr<IDXGIAdapter1> adapter;
      if (factory->EnumAdapters1(index, &adapter) == DXGI_ERROR_NOT_FOUND) break;
      DXGI_ADAPTER_DESC1 desc{};
      if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.VendorId == 0x10de && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
        selected = adapter; break;
      }
    }
    Check(selected.Get(), "NVIDIA display adapter missing");
    ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
    Check(SUCCEEDED(D3D11CreateDevice(selected.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, &device, nullptr, &context)), "D3D11 device");
    for (unsigned fps : {60, 144}) for (bool game : {false, true}) Encode(api, device.Get(), context.Get(), fps, game, chroma444);
    std::cout << "Synthetic HEVC encoding and live VBV changes passed; not an end-to-end latency measurement\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
