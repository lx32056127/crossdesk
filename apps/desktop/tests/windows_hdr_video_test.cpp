// Synthetic P010 frames only; no desktop capture or display changes.
#include "cpu_p010_frame.h"
#include "nvidia_video_encoder.h"
#include "nvidia_video_decoder.h"
#include <array>
#include <iostream>
#include <stdexcept>

namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
constexpr std::array<uint16_t, 8> values{64, 257, 389, 501, 617, 749, 881, 940};
void CheckPixels(const MiniRtcNativeVideoFrame& frame) {
  Check(frame.type == MiniRtcNativeVideoFrameCpuP010, "Main10 output lost HDR or bit depth");
  const auto* y = frame.payload.cpu_p010.pixels + size_t(frame.height / 2) * frame.payload.cpu_p010.stride / 2;
  unsigned fine = 0;
  for (size_t index = 0; index < values.size(); ++index) {
    const unsigned x = unsigned((index * 2 + 1) * frame.width / 16);
    const int sample = y[x] >> 6;
    Check(std::abs(sample - int(values[index])) <= 6, "HDR code values changed range or transfer");
    if (sample % 4) ++fine;
  }
  Check(fine >= 3, "HDR roundtrip was quantized through eight-bit storage");
}
}
int main() {
  try {
    using namespace minirtc;
    InitLogger("logs");
    auto clock = std::make_shared<SystemClock>();
    MediaCodecConfig config;
    config.init_width = 640; config.init_height = 360;
    config.hdr_video = true; config.average_bitrate = config.init_bitrate = 15000000;
    NvidiaVideoEncoder encoder(clock, VideoCodecType::H265);
    Check(encoder.Init(config) == 0, "Main10 encoder initialization");
    NvidiaVideoEncoder invalid(clock, VideoCodecType::H264);
    Check(invalid.Init(config) != 0, "H.264 accepted HDR HEVC input");
    auto combined = config; combined.full_chroma = true;
    Check(invalid.Init(combined) != 0, "unsupported combined color modes accepted");
    NativeVideoFrameRef retained, retained_sdr;
    unsigned count = 0;
    {
      NvidiaVideoDecoder decoder(clock, true, VideoCodecType::H265);
      Check(decoder.Init() == 0, "Main10 decoder initialization");
      MediaCodecConfig sdr_config = config; sdr_config.hdr_video = false;
      NvidiaVideoEncoder sdr(clock, VideoCodecType::H265);
      Check(sdr.Init(sdr_config) == 0, "SDR encoder initialization");
      const auto standard = [&] {
        RawFrame input(size_t(640) * 360 * 3 / 2, 640, 360);
        std::fill_n(input.MutableBuffer(), input.Size(), uint8_t(128));
        sdr.ForceIdr(); bool received = false;
        Check(sdr.Encode(input, [&](const EncodedFrame& packet) {
          auto data = std::make_unique<ReceivedFrame>(packet.Buffer(), packet.Size());
          Check(decoder.Decode(std::move(data), [&](const DecodedFrame* frame) {
            Check(frame->NativeFrame() && frame->NativeFrame()->type == MiniRtcNativeVideoFrameCudaNv12,
                  "SDR format not restored after HDR");
            if (!retained_sdr) retained_sdr = NativeVideoFrameRef(frame->NativeFrame());
            received = true;
          }) == 0, "SDR decode at HDR boundary");
          return 0;
        }) == 0 && received, "SDR boundary frame missing");
      };
      standard();
      for (unsigned sequence = 0; sequence < 32; ++sequence) {
        auto* pixels = CpuP010Frame::Create(640, 360);
        Check(pixels, "P010 source allocation");
        for (unsigned y = 0; y < 360; ++y) for (unsigned x = 0; x < 640; ++x)
          pixels->Pixels()[y * 640 + x] = values[x / 80] << 6;
        std::fill_n(pixels->Pixels() + 640 * 360, 640 * 180, uint16_t(512 << 6));
        RawFrame input(*pixels->Descriptor()); pixels->Release();
        input.SetCapturedTimestamp(10000 + sequence);
        if (sequence >= 16) Check(input.TryScaleNativeFrame(320, 180), "ten-bit resize");
        if (sequence == 8) Check(encoder.SetTargetBitrate(10000000) == 0, "Main10 live bitrate");
        const auto before = count;
        Check(encoder.Encode(input, [&](const EncodedFrame& packet) {
          auto data = std::make_unique<ReceivedFrame>(packet.Buffer(), packet.Size());
          data->SetCapturedTimestamp(packet.CapturedTimestamp()); data->SetReceivedTimestamp(20000 + sequence);
          Check(decoder.Decode(std::move(data), [&](const DecodedFrame* frame) {
            Check(frame->NativeFrame() && frame->Width() == input.Width() && frame->Height() == input.Height(),
                  "HDR output geometry");
            CheckPixels(*frame->NativeFrame());
            Check(frame->CapturedTimestamp() == 10000 + sequence && frame->ReceivedTimestamp() == 20000 + sequence,
                  "HDR timing changed");
            if (!retained) retained = NativeVideoFrameRef(frame->NativeFrame());
            ++count;
          }) == 0, "production Main10 decode");
          return 0;
        }) == 0 && count == before + 1, "HDR frame buffered or missing");
      }
      standard();
    }
    CheckPixels(*retained.Get());
    std::vector<uint8_t> sdr(640 * 360 * 3 / 2);
    Check(retained_sdr.Get()->copy_to_nv12(retained_sdr.Get()->owner, sdr.data(), sdr.size()) == 0 &&
          sdr[640 * 180] == 128, "HDR switch invalidated retained SDR CUDA frame");
    std::cout << "Production Main10 PQ, ten-bit pixels, bitrate, resize, SDR/HDR switching and lifetime: 32 frames passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
