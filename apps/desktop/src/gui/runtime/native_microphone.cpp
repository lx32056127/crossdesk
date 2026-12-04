#include "runtime/desktop_microphone.h"
#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_init.h>
#include <algorithm>
#include <climits>

namespace crossdesk {
namespace {
class Devices final : public MicrophoneDevices {
 public:
  ~Devices() override {
    StopCapture(); StopPlayback();
    if (initialized_) SDL_QuitSubSystem(SDL_INIT_AUDIO);
  }
  std::vector<Device> Inputs() override { return List(false); }
  std::vector<Device> CableOutputs() override { return List(true); }
  bool Capture(uint32_t id) override {
    StopCapture();
    const auto inputs = Inputs();
    if (!Contains(inputs, id)) return false;
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, 48000};
    capture_ = SDL_OpenAudioDeviceStream(id, &spec, nullptr, nullptr);
    if (capture_ && SDL_ResumeAudioStreamDevice(capture_)) return true;
    StopCapture(); return false;
  }
  void StopCapture() override {
    if (capture_) SDL_DestroyAudioStream(capture_);
    capture_ = nullptr;
  }
  size_t Read(char* data, size_t size) override {
    if (!capture_ || size != 960) return 0;
    const auto queued = SDL_GetAudioStreamAvailable(capture_);
    // Discard an old capture backlog after a stalled UI, rather than sending
    // seconds of stale speech when the application becomes responsive again.
    if (queued > 9600) { SDL_ClearAudioStream(capture_); return 0; }
    if (queued < 960) return 0;
    const int count = SDL_GetAudioStreamData(capture_, data, 960);
    return count == 960 ? 960 : 0;
  }
  bool Play(uint32_t id) override {
    StopPlayback();
    const auto outputs = CableOutputs();
    if (!Contains(outputs, id)) return false;
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, 48000};
    playback_ = SDL_OpenAudioDeviceStream(id, &spec, nullptr, nullptr);
    if (playback_ && SDL_ResumeAudioStreamDevice(playback_)) return true;
    StopPlayback(); return false;
  }
  bool Push(const char* data, size_t size) override {
    if (!playback_ || !size || size > 9600 || (size & 1)) return false;
    if (SDL_GetAudioStreamQueued(playback_) > 7680) SDL_ClearAudioStream(playback_);
    return SDL_PutAudioStreamData(playback_, data, static_cast<int>(size));
  }
  void StopPlayback() override {
    if (playback_) SDL_DestroyAudioStream(playback_);
    playback_ = nullptr;
  }
 private:
  static bool Contains(const std::vector<Device>& devices, uint32_t id) {
    return std::any_of(devices.begin(), devices.end(), [&](const auto& item) { return item.id == id; });
  }
  std::vector<Device> List(bool output) {
    if (!initialized_) initialized_ = SDL_InitSubSystem(SDL_INIT_AUDIO);
    if (!initialized_) return {};
    std::vector<Device> devices;
    int count = 0;
    auto* ids = output ? SDL_GetAudioPlaybackDevices(&count) : SDL_GetAudioRecordingDevices(&count);
    for (int i = 0; ids && i < count; ++i) {
      const char* name = SDL_GetAudioDeviceName(ids[i]);
      if (!name) continue;
      const std::string label(name);
      // VB-CABLE's render endpoint is CABLE Input. Never silently use the
      // default speakers when the virtual microphone driver is absent.
      if (output && (label.find("CABLE Input") == std::string::npos ||
                     label.find("VB-Audio") == std::string::npos)) continue;
      devices.push_back({ids[i], label});
    }
    SDL_free(ids);
    return devices;
  }
  bool initialized_ = false;
  SDL_AudioStream* capture_ = nullptr;
  SDL_AudioStream* playback_ = nullptr;
};
}
std::unique_ptr<MicrophoneDevices> CreateMicrophoneDevices() { return std::make_unique<Devices>(); }
}  // namespace crossdesk
