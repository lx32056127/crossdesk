#include "runtime/desktop_microphone.h"
#include <nlohmann/json.hpp>
#include <cstring>
#include <iostream>
#include <stdexcept>

using crossdesk::DesktopMicrophone;
using crossdesk::MicrophoneDevices;
using namespace std::chrono_literals;
namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
class Devices final : public MicrophoneDevices {
 public:
  bool cable = true, capture_ok = true, output_ok = true, capture = false, playback = false;
  int capture_starts = 0, output_starts = 0, frames = 0, received = 0;
  std::vector<Device> Inputs() override { return {{1, "Test microphone"}}; }
  std::vector<Device> CableOutputs() override { return cable ? std::vector<Device>{{2, "Test CABLE Input"}} : std::vector<Device>{}; }
  bool Capture(uint32_t id) override { ++capture_starts; return capture = capture_ok && id == 1; }
  void StopCapture() override { capture = false; }
  size_t Read(char* pcm, size_t size) override {
    if (!capture || !frames) return 0;
    --frames; std::memset(pcm, 'M', size); return size;
  }
  bool Play(uint32_t id) override { ++output_starts; return playback = output_ok && cable && id == 2; }
  bool Push(const char* pcm, size_t size) override {
    if (!playback || !output_ok) return false;
    Check(size == 960 && std::string_view(pcm, size) == std::string(960, 'M'), "PCM corrupted");
    ++received; return true;
  }
  void StopPlayback() override { playback = false; }
};
struct Pair {
  Devices *source = new Devices, *destination = new Devices;
  DesktopMicrophone client{std::unique_ptr<MicrophoneDevices>(source)};
  DesktopMicrophone host{std::unique_ptr<MicrophoneDevices>(destination)};
  DesktopMicrophone::Link controller{"host", "view-session", false}, sharing{"client", "host-session", true};
  DesktopMicrophone::Clock::time_point now = DesktopMicrophone::Clock::now();
  int audio_frames = 0;
  std::string last_start;
  DesktopMicrophone::Send control = [this](const auto& link, std::string_view bytes) {
    Check(link == controller, "microphone control sent to a different target");
    if (bytes.find("\"start\"") != std::string::npos) last_start = bytes;
    host.Receive(sharing, bytes.data(), bytes.size(), now); return true;
  };
  DesktopMicrophone::Send reply = [this](const auto&, std::string_view bytes) {
    client.Receive(controller, bytes.data(), bytes.size(), now); return true;
  };
  DesktopMicrophone::Send audio = [this](const auto& link, std::string_view pcm) {
    Check(link == controller, "microphone audio was broadcast to another target");
    ++audio_frames; host.ReceivePcm(sharing, pcm.data(), pcm.size(), now); return true;
  };
  DesktopMicrophone::Send no_audio = [](const auto&, auto) { throw std::runtime_error("host tried to record microphone"); return false; };
  void Pump() {
    for (int i = 0; i < 3; ++i) {
      host.Tick({sharing}, reply, no_audio, now); client.Tick({controller}, control, audio, now);
    }
  }
  void Grant() {
    Check(host.Grant(sharing, true, 2), "grant failed"); now += 2s; Pump();
    Check(client.Snapshot(controller).allowed, "grant not visible");
  }
};
std::string Packet(uint64_t id, const char* op) {
  return "CDMC1" + nlohmann::json{{"id", id}, {"op", op}}.dump();
}
}
int main() {
  try {
    Pair pair; pair.Pump();
    Check(pair.client.Snapshot(pair.controller).known && !pair.client.Snapshot(pair.controller).allowed,
          "microphone defaulted to authorized");
    Check(!pair.client.Start(pair.controller, 1, pair.control, pair.now) && !pair.source->capture,
          "unapproved session recorded microphone");
    auto command = Packet(50, "start");
    pair.host.Receive(pair.sharing, command.data(), command.size(), pair.now); pair.Pump();
    Check(!pair.destination->playback, "host accepted forged unapproved start");

    Pair streaming; streaming.Pump(); streaming.Grant(); streaming.source->frames = 4;
    Check(streaming.client.Start(streaming.controller, 1, streaming.control, streaming.now), "start failed");
    streaming.client.Tick({streaming.controller}, streaming.control, streaming.audio, streaming.now);
    Check(streaming.audio_frames == 0, "PCM sent before host readiness acknowledgement");
    streaming.Pump();
    Check(streaming.audio_frames == 4 && streaming.destination->received == 4 && streaming.client.Snapshot(streaming.controller).sending,
          "authorized PCM did not reach selected endpoint");
    streaming.host.Receive(streaming.sharing, streaming.last_start.data(), streaming.last_start.size(), streaming.now); streaming.Pump();
    Check(streaming.destination->output_starts == 1, "duplicate start reopened audio device");
    Check(streaming.host.Grant(streaming.sharing, false, 0) && !streaming.destination->playback,
          "revocation left virtual microphone open");
    streaming.now += 2s; streaming.Pump();
    Check(!streaming.source->capture && !streaming.client.Snapshot(streaming.controller).sending,
          "source kept capturing after revoked status");
    streaming.Grant();
    Check(streaming.client.Start(streaming.controller, 1, streaming.control, streaming.now), "restart failed"); streaming.Pump();
    streaming.client.Stop(streaming.controller, streaming.control, streaming.now); streaming.Pump();
    Check(!streaming.source->capture && !streaming.destination->playback, "stop did not close both endpoints");
    Check(streaming.client.Start(streaming.controller, 1, streaming.control, streaming.now), "start before disconnect"); streaming.Pump();
    streaming.client.Tick({}, streaming.control, streaming.audio, streaming.now);
    streaming.host.Tick({}, streaming.reply, streaming.no_audio, streaming.now);
    Check(!streaming.source->capture && !streaming.destination->playback, "disconnect retained devices");
    streaming.Pump();
    Check(!streaming.client.Snapshot(streaming.controller).allowed && !streaming.host.Snapshot(streaming.sharing).allowed,
          "reconnection retained microphone permission");

    Pair missing; missing.destination->cable = false; missing.Pump();
    Check(!missing.client.Snapshot(missing.controller).available && !missing.host.Grant(missing.sharing, true, 2),
          "missing cable silently accepted a playback endpoint");
    Pair failure; failure.Pump(); failure.Grant(); failure.destination->output_ok = false;
    Check(failure.client.Start(failure.controller, 1, failure.control, failure.now), "output failure setup"); failure.Pump();
    Check(!failure.source->capture && !failure.client.Snapshot(failure.controller).sending &&
          failure.client.Snapshot(failure.controller).error == "output_failed", "failed playback left microphone active");
    failure.source->capture_ok = false;
    Check(!failure.client.Start(failure.controller, 1, failure.control, failure.now), "failed recording accepted");

    Pair isolated; isolated.Pump(); isolated.Grant();
    Check(isolated.client.Start(isolated.controller, 1, isolated.control, isolated.now), "isolation setup");
    isolated.Pump();
    const DesktopMicrophone::Link other{"other-controller", "another-session", true};
    isolated.host.Tick({isolated.sharing, other}, isolated.reply, isolated.no_audio, isolated.now);
    Check(isolated.host.Grant(other, true, 2), "second controller grant failed");
    const std::string pcm(960, 'M');
    isolated.host.ReceivePcm(isolated.sharing, pcm.data(), pcm.size(), isolated.now);
    for (int i = 0; i < 100; ++i) isolated.host.ReceivePcm(other, pcm.data(), pcm.size(), isolated.now);
    isolated.host.Tick({isolated.sharing, other}, isolated.reply, isolated.no_audio, isolated.now);
    Check(isolated.destination->received == 1, "another authorized peer displaced the active microphone's PCM");
    isolated.host.ReceivePcm(isolated.sharing, pcm.data(), pcm.size(), isolated.now);
    isolated.now += 101ms; isolated.Pump();
    Check(isolated.destination->received == 1, "stale PCM reached the virtual microphone");
    isolated.destination->output_ok = false;
    isolated.host.ReceivePcm(isolated.sharing, pcm.data(), pcm.size(), isolated.now); isolated.Pump();
    Check(!isolated.destination->playback && isolated.host.Snapshot(isolated.sharing).error == "output_failed",
          "playback failure did not stop output");
    isolated.now += 2s; isolated.Pump();
    Check(!isolated.source->capture, "playback failure left the source recording");

    Pair stalled; stalled.Pump(); stalled.Grant();
    Check(stalled.client.Start(stalled.controller, 1, stalled.control, stalled.now), "capture stall setup");
    stalled.Pump(); stalled.now += 5s;
    stalled.client.Tick({stalled.controller}, stalled.control, stalled.audio, stalled.now); stalled.Pump();
    Check(!stalled.source->capture && !stalled.destination->playback &&
          stalled.client.Snapshot(stalled.controller).error == "capture_timeout",
          "capture stall did not close both endpoints or lost its error after stop acknowledgement");
    Check(stalled.client.Start(stalled.controller, 1, stalled.control, stalled.now), "retry after capture stall");
    stalled.Pump();
    Check(stalled.client.Snapshot(stalled.controller).sending && stalled.client.Snapshot(stalled.controller).error.empty(),
          "explicit retry retained stale capture error");
    stalled.now += 5s;
    stalled.host.Tick({stalled.sharing}, stalled.reply, stalled.no_audio, stalled.now);
    Check(!stalled.destination->playback && stalled.host.Snapshot(stalled.sharing).error == "audio_timeout",
          "missing audio did not expire the receiving endpoint");

    Pair send_failed; send_failed.Pump(); send_failed.Grant();
    Check(send_failed.client.Start(send_failed.controller, 1, send_failed.control, send_failed.now), "send failure setup");
    send_failed.Pump(); send_failed.source->frames = 1;
    send_failed.client.Tick({send_failed.controller}, send_failed.control,
        [](const auto&, auto) { return false; }, send_failed.now); send_failed.Pump();
    Check(!send_failed.source->capture && !send_failed.destination->playback &&
          send_failed.client.Snapshot(send_failed.controller).error == "audio_send_failed",
          "send failure did not stop audio or error disappeared after acknowledgement");

    Pair stale; stale.Pump(); stale.Grant();
    command = Packet(50, "start"); stale.host.Receive(stale.sharing, command.data(), command.size(), stale.now);
    stale.now += 6s; stale.Pump(); Check(!stale.destination->playback, "stale start executed");
    command = Packet(51, "start"); stale.host.Receive({"client", "old-session", true}, command.data(), command.size(), stale.now);
    stale.Pump(); Check(!stale.destination->playback, "old session started microphone");

    Pair timeout; timeout.Pump(); timeout.Grant();
    Check(timeout.client.Start(timeout.controller, 1, [](const auto&, auto) { return true; }, timeout.now), "timeout setup");
    timeout.client.Tick({timeout.controller}, timeout.control, timeout.audio, timeout.now + 11s);
    Check(!timeout.source->capture && !timeout.client.Snapshot(timeout.controller).known, "timeout left capture active");
    timeout.client.Shutdown(); timeout.client.Tick({timeout.controller}, timeout.control, timeout.audio);
    Check(!timeout.client.Snapshot(timeout.controller).known, "shutdown recreated a session");
    std::cout << "Microphone target isolation, readiness, grants, revoke/stop/disconnect, stale PCM, device/send failures and timeouts passed (fake audio devices)\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
