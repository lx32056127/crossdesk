#include "cpu_bgra_frame.h"
#include "raw_frame.h"
#include "video_profiles.h"
#include <iostream>
#include <stdexcept>

namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
// Freeze the public descriptor layout used by existing native-frame clients.
// New union alternatives must not shift lifetime callbacks or increase size.
union LegacyPayload {
  MiniRtcCpuNv12Frame cpu_nv12;
  MiniRtcAndroidMediaCodecFrame android_media_codec;
  MiniRtcCudaNv12Frame cuda_nv12;
  struct {
    void* texture;
    void* shared_handle;
    const MiniRtcNativeVideoFrame* (*scale)(void*, uint32_t, uint32_t);
  } d3d11_nv12;
  struct { void* texture; uint32_t crop_x, crop_y, full_range, bt709; } d3d11_decoded_nv12;
  void* cv_pixel_buffer;
};
struct LegacyDescriptor {
  uint32_t struct_size;
  MiniRtcNativeVideoFrameType type;
  uint32_t width, height;
  LegacyPayload payload;
  void* owner;
  void (*retain)(void*);
  void (*release)(void*);
  int (*copy_to_nv12)(void*, uint8_t*, size_t);
};
static_assert(sizeof(LegacyDescriptor) == sizeof(MiniRtcNativeVideoFrame));
static_assert(offsetof(LegacyDescriptor, payload) == offsetof(MiniRtcNativeVideoFrame, payload));
static_assert(offsetof(LegacyDescriptor, owner) == offsetof(MiniRtcNativeVideoFrame, owner));
static_assert(offsetof(LegacyDescriptor, copy_to_nv12) == offsetof(MiniRtcNativeVideoFrame, copy_to_nv12));
}
int main() {
  try {
    using namespace minirtc;
    using namespace crossdesk;
    Check(!CpuBgraFrame::Create(0, 2) && !CpuBgraFrame::Create(3, 2) &&
          !CpuBgraFrame::Create(UINT32_MAX, UINT32_MAX), "invalid/overflow dimensions accepted");
    auto* owner = CpuBgraFrame::Create(16, 8);
    Check(owner, "allocate full color frame");
    for (int y = 0; y < 8; ++y) for (int x = 0; x < 16; ++x) {
      auto* pixel = owner->Pixels() + (y * 16 + x) * 4;
      pixel[0] = x < 8 ? 0 : 255; pixel[1] = 0;
      pixel[2] = x < 8 ? 255 : 0; pixel[3] = 255;
    }
    RawFrame frame(*owner->Descriptor());
    owner->Release(); // RawFrame must retain immutable pixels.
    frame.SetCapturedTimestamp(4321);
    RawFrame retained(frame);
    Check(frame.TryScaleNativeFrame(8, 4), "full color resize failed");
    Check(frame.NativeFrame()->type == MiniRtcNativeVideoFrameCpuBgra &&
          frame.CapturedTimestamp() == 4321, "resize lost native format/timestamp");
    const auto& resized = frame.NativeFrame()->payload.cpu_bgra;
    Check(resized.pixels[2] == 255 && resized.pixels[6 * 4] == 255,
          "resize changed red/blue order or subsampled colors");
    Check(retained.Width() == 16 && retained.NativeFrame()->payload.cpu_bgra.pixels[2] == 255,
          "resize mutated a retained frame");
    auto invalid = *retained.NativeFrame(); invalid.payload.cpu_bgra.stride = 1;
    Check(!GetNativeVideoFrame(&invalid), "invalid BGRA pitch accepted");
    Check(!retained.TryScaleNativeFrame(32, 16), "native scaler enlarged input");
    Check(frame.MaterializeNativeFrame() && frame.Size() == 48 && !frame.NativeFrame(),
          "compatibility NV12 conversion failed");
    RemoteAction request{}; request.type = ControlType::video_settings;
    request.vs = {2, 60, 1, 7, false, true, true};
    RemoteAction parsed{};
    Check(parsed.from_json(request.to_json()) && parsed.vs.full_chroma && parsed.vs.color_settings,
          "full color request missing after wire round trip");
    auto wire = nlohmann::json::parse(request.to_json());
    wire["video_settings"]["full_chroma"] = 1;
    Check(!parsed.from_json(wire.dump()), "non-boolean full color request accepted");
    wire["video_settings"].erase("full_chroma");
    Check(parsed.from_json(wire.dump()) && !parsed.vs.color_settings && !parsed.vs.full_chroma,
          "legacy request enabled full chroma");
    VideoProfiles profiles;
    Check(profiles.Remember(request.vs), "profile rejected full chroma");
    profiles = VideoProfiles::Read(profiles.Json());
    Check(profiles.settings[1].full_chroma && !profiles.settings[0].full_chroma &&
          !profiles.settings[2].full_chroma && !profiles.settings[1].color_settings,
          "profile lost mode isolation or persisted capability authorization");
    request.vs = {2, 120, 0, 8, false, false, true, true, true};
    Check(parsed.from_json(request.to_json()) && parsed.vs.hdr_settings && parsed.vs.hdr_video &&
          !parsed.vs.full_chroma, "HDR request missing after round trip");
    wire = nlohmann::json::parse(request.to_json());
    for (const auto& invalid_value : {nlohmann::json(1), nlohmann::json("true"), nlohmann::json(nullptr)}) {
      wire["video_settings"]["hdr_video"] = invalid_value;
      Check(!parsed.from_json(wire.dump()), "non-boolean HDR request accepted");
    }
    wire["video_settings"]["hdr_video"] = true;
    wire["video_settings"]["full_chroma"] = true;
    Check(!parsed.from_json(wire.dump()), "unsupported HDR 444 combination accepted");
    wire["video_settings"].erase("hdr_video");
    Check(parsed.from_json(wire.dump()) && !parsed.vs.hdr_settings && !parsed.vs.hdr_video,
          "legacy color settings unexpectedly enabled HDR");
    Check(profiles.Remember(request.vs), "HDR game profile refused");
    profiles = VideoProfiles::Read(profiles.Json());
    Check(profiles.settings[0].hdr_video && !profiles.settings[1].hdr_video && profiles.settings[1].full_chroma &&
          !profiles.settings[0].hdr_settings && profiles.settings[0].request_id == 0,
          "HDR mode isolation or capability reset failed");
    auto corrupt = profiles.Json(); corrupt["modes"][0]["full_chroma"] = true;
    auto restored = VideoProfiles::Read(corrupt);
    Check(!restored.settings[0].hdr_video && !restored.settings[0].full_chroma,
          "corrupt HDR 444 preference survived load");
    std::cout << "Full-chroma ownership, scaling, fallback, wire and profile tests passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
