#include "signed_device_login.h"
#include "screen_host.h"
#include <jni.h>
#include <filesystem>
#include <android/native_window_jni.h>
#include <libyuv.h>
#include <minirtc.h>
#include <remote_action.h>
#include <clipboard_policy.h>
#include <app_version.h>
#include <stream_names.h>
#include <display_stream_id.h>
#include <nlohmann/json.hpp>
#include <sys/system_properties.h>
#include "runtime/enrollment_qr.h"
#include "runtime/desktop_microphone.h"
#include "runtime/desktop_power_control.h"
#include "runtime/desktop_tcp_forward.h"
#include "runtime/desktop_gamepad.h"
#include "terminal_controller.h"
#include <array>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <stdexcept>
#include <vector>
#include "controller_protocol.h"
#include <mobile_game_input.h>
#include "mobile_direct_connection.h"
#include "../../../libs/controller/include/mobile_device_trust.h"
#include "file_transfer_session.h"
#include <mobile_file_browser.h>
#include "latest_frame_worker.h"
#include "video_picture.h"
#include "video_timing.h"

namespace {
using namespace crossdesk;
using nlohmann::json;
JavaVM* vm = nullptr;
struct Environment {
  JNIEnv* env = nullptr;
  bool attached = false;
  Environment() {
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
      attached = vm->AttachCurrentThread(&env, nullptr) == JNI_OK;
    }
  }
  ~Environment() { if (attached) vm->DetachCurrentThread(); }
};
std::string String(JNIEnv* env, jstring value) {
  if (!value) return {};
  const char* bytes = env->GetStringUTFChars(value, nullptr);
  std::string result = bytes ? bytes : "";
  if (bytes) env->ReleaseStringUTFChars(value, bytes);
  return result;
}
// JNI's modified UTF-8 encodes supplementary characters as surrogate pairs.
// Filesystem paths need standard UTF-8, including emoji picked by the user.
std::string PathString(JNIEnv* env, jstring value) {
  if (!value) return {};
  const auto length = env->GetStringLength(value);
  const auto* chars = env->GetStringChars(value, nullptr);
  if (!chars) return {};
  std::string result;
  for (jsize i = 0; i < length; ++i) {
    uint32_t code = chars[i];
    if (code >= 0xd800 && code <= 0xdbff && i + 1 < length && chars[i + 1] >= 0xdc00 && chars[i + 1] <= 0xdfff)
      code = 0x10000 + ((code - 0xd800) << 10) + (chars[++i] - 0xdc00);
    else if (!code || (code >= 0xd800 && code <= 0xdfff)) { result.clear(); break; }
    if (code < 0x80) result.push_back(char(code));
    else if (code < 0x800) { result.push_back(char(0xc0 | (code >> 6))); result.push_back(char(0x80 | (code & 63))); }
    else if (code < 0x10000) { result.push_back(char(0xe0 | (code >> 12))); result.push_back(char(0x80 | ((code >> 6) & 63))); result.push_back(char(0x80 | (code & 63))); }
    else { result.push_back(char(0xf0 | (code >> 18))); result.push_back(char(0x80 | ((code >> 12) & 63))); result.push_back(char(0x80 | ((code >> 6) & 63))); result.push_back(char(0x80 | (code & 63))); }
  }
  env->ReleaseStringChars(value, chars); return result;
}
// Methods are invoked on the serialized Java RTC executor. The session owns
// the global Java reference and destroys this provider before releasing it.
class JavaMicrophone final : public MicrophoneDevices {
 public:
  JavaMicrophone(JNIEnv* env, jobject owner) : owner_(owner) {
    auto cls = env->GetObjectClass(owner);
    start_ = env->GetMethodID(cls, "onMicrophoneStart", "()Z");
    stop_ = env->GetMethodID(cls, "onMicrophoneStop", "()V");
    read_ = env->GetMethodID(cls, "onMicrophoneRead", "()[B");
    env->DeleteLocalRef(cls);
  }
  std::vector<Device> Inputs() override { return {{1, "Android microphone"}}; }
  std::vector<Device> CableOutputs() override { return {}; }
  bool Capture(uint32_t device) override {
    Environment scope;
    if (device != 1 || !scope.env) return false;
    const bool result = scope.env->CallBooleanMethod(owner_, start_);
    if (scope.env->ExceptionCheck()) { scope.env->ExceptionClear(); return false; }
    return result;
  }
  void StopCapture() override {
    Environment scope;
    if (!scope.env) return;
    scope.env->CallVoidMethod(owner_, stop_);
    if (scope.env->ExceptionCheck()) scope.env->ExceptionClear();
  }
  size_t Read(char* pcm, size_t size) override {
    Environment scope;
    if (!scope.env || size != 960) return 0;
    auto bytes = static_cast<jbyteArray>(scope.env->CallObjectMethod(owner_, read_));
    size_t copied = 0;
    if (!scope.env->ExceptionCheck() && bytes && scope.env->GetArrayLength(bytes) == 960) {
      scope.env->GetByteArrayRegion(bytes, 0, 960, reinterpret_cast<jbyte*>(pcm));
      copied = 960;
    }
    if (scope.env->ExceptionCheck()) { scope.env->ExceptionClear(); copied = 0; }
    if (bytes) scope.env->DeleteLocalRef(bytes);
    return copied;
  }
  bool Play(uint32_t) override { return false; }
  bool Push(const char*, size_t) override { return false; }
  void StopPlayback() override {}
 private:
  jobject owner_;
  jmethodID start_, stop_, read_;
};
class JavaGamepad final : public GamepadDevices {
 public:
  JavaGamepad(JNIEnv* env, jobject owner) : owner_(owner) {
    auto cls = env->GetObjectClass(owner);
    open_ = env->GetMethodID(cls, "onGamepadOpen", "(I)Z");
    close_ = env->GetMethodID(cls, "onGamepadClose", "()V");
    poll_ = env->GetMethodID(cls, "onGamepadPoll", "()[I");
    rumble_ = env->GetMethodID(cls, "onGamepadRumble", "(II)V");
    env->DeleteLocalRef(cls);
  }
  std::vector<Device> Inputs() override { return {}; } // Selection lives in the Android UI.
  bool OpenInput(uint32_t id) override {
    Environment scope;
    if (!scope.env || id > INT32_MAX) return false;
    const bool opened = scope.env->CallBooleanMethod(owner_, open_, static_cast<jint>(id));
    if (scope.env->ExceptionCheck()) { scope.env->ExceptionClear(); return false; }
    return opened;
  }
  std::optional<GamepadReport> Poll() override {
    Environment scope;
    if (!scope.env) return {};
    auto values = static_cast<jintArray>(scope.env->CallObjectMethod(owner_, poll_));
    jint data[7]{};
    bool valid = !scope.env->ExceptionCheck() && values && scope.env->GetArrayLength(values) == 7;
    if (valid) scope.env->GetIntArrayRegion(values, 0, 7, data);
    if (scope.env->ExceptionCheck()) { scope.env->ExceptionClear(); valid = false; }
    if (values) scope.env->DeleteLocalRef(values);
    if (!valid || data[0] < 0 || data[0] > 65535 || data[1] < 0 || data[1] > 255 || data[2] < 0 || data[2] > 255) return {};
    for (int i = 3; i < 7; ++i) if (data[i] < INT16_MIN || data[i] > INT16_MAX) return {};
    return GamepadReport{static_cast<uint16_t>(data[0]), static_cast<uint8_t>(data[1]), static_cast<uint8_t>(data[2]),
        static_cast<int16_t>(data[3]), static_cast<int16_t>(data[4]), static_cast<int16_t>(data[5]), static_cast<int16_t>(data[6])};
  }
  void Rumble(GamepadRumble value) override {
    Environment scope;
    if (!scope.env) return;
    scope.env->CallVoidMethod(owner_, rumble_, jint(value.large_motor), jint(value.small_motor));
    if (scope.env->ExceptionCheck()) scope.env->ExceptionClear();
  }
  void CloseInput() override {
    Environment scope;
    if (!scope.env) return;
    scope.env->CallVoidMethod(owner_, close_);
    if (scope.env->ExceptionCheck()) scope.env->ExceptionClear();
  }
  bool Available() override { return false; }
  bool CreateTarget() override { return false; }
  bool UpdateTarget(const GamepadReport&) override { return false; }
  GamepadRumble Feedback() override { return {}; }
  void DestroyTarget() override {}
 private:
  jobject owner_;
  jmethodID open_, close_, poll_, rumble_;
};
struct Session;
using android_controller::VideoPicture;
void RenderVideo(Session* s, VideoPicture picture);
struct CallbackContext { Session* owner; bool controller; DeviceLogin login; };
struct Session {
  ClipboardPolicyState clipboard_policy;
  android_host::ScreenHost screen_host;
  jobject owner = nullptr;
  jmethodID event_method, audio_method, frame_method;
  mobile_controller::DirectConnection direct;
  MiniRtcPeerPtr* identity = nullptr;
  MiniRtcPeerPtr* controller = nullptr;
  CallbackContext identity_context{this, false}, controller_context{this, true};
  std::string host, log_path, identity_login, controller_login, remote;
  std::unique_ptr<mobile_controller::DeviceTrustIdentity> trust;
  int port;
  std::atomic<bool> stopping{false}, secure_control{false};
  std::atomic<bool> controller_connected{false};
  std::atomic<bool> controller_ready{false};
  std::unique_ptr<DesktopMicrophone> microphone;
  // Android is only a power controller. It never executes host power actions.
  DesktopPowerControl power{false, {}};
  std::atomic<uint64_t> control_epoch{1};
  DesktopTcpForward tcp_forward;
  std::unique_ptr<DesktopGamepad> gamepad;
  DesktopTerminal terminal{std::make_unique<android_controller::NoTerminalProcesses>()};
  DesktopTerminal::Link TerminalLink() const {
    return {remote, "android-terminal-" + std::to_string(control_epoch.load()), false};
  }
  DesktopTerminal::Send TerminalSend() {
    return [this](const auto& link, std::string_view bytes) {
      return link == TerminalLink() && ToolsReady() &&
          MiniRtcSendReliableDataFrame(controller, bytes.data(), bytes.size(), kTerminalStream) == 0;
    };
  }
  void TickTerminal() {
    std::vector<DesktopTerminal::Link> links;
    if (ToolsReady()) links.push_back(TerminalLink());
    terminal.Tick(links, TerminalSend());
  }
  DesktopGamepad::Link GamepadLink() const {
    return {remote, "android-gamepad-" + std::to_string(control_epoch.load()), false};
  }
  DesktopGamepad::Send GamepadControl() {
    return [this](const auto& link, std::string_view bytes) {
      return link == GamepadLink() && ToolsReady() &&
          MiniRtcSendReliableDataFrame(controller, bytes.data(), bytes.size(), kControlStream) == 0;
    };
  }
  void TickGamepad() {
    if (!gamepad) return;
    std::vector<DesktopGamepad::Link> links;
    if (ToolsReady()) links.push_back(GamepadLink());
    gamepad->Tick(links, GamepadControl(), [this](const auto& link, std::string_view bytes) {
      return link == GamepadLink() && ToolsReady() &&
          MiniRtcSendDataFrame(controller, bytes.data(), bytes.size(), kGamepadStream) == 0;
    });
  }
  DesktopTcpForward::Link TcpLink() const {
    return {remote, "android-tcp-" + std::to_string(control_epoch.load()), false};
  }
  bool ToolsReady() const {
    return controller && controller_ready && controller_connected && secure_control && !stopping;
  }
  DesktopTcpForward::Send TcpSend() {
    return [this](const auto& link, std::string_view bytes) {
      return link == TcpLink() && ToolsReady() &&
          MiniRtcSendReliableDataFrame(controller, bytes.data(), bytes.size(), kControlStream) == 0;
    };
  }
  void TickTcp() {
    std::vector<DesktopTcpForward::Link> links;
    if (ToolsReady()) links.push_back(TcpLink());
    tcp_forward.Tick(links, TcpSend());
  }
  DesktopPowerControl::Link PowerLink() const {
    return {remote, "android-power-" + std::to_string(control_epoch.load()), false};
  }
  DesktopPowerControl::Send PowerControl() {
    return [this](const auto& link, std::string_view bytes) {
      return link == PowerLink() && controller && !stopping &&
          controller_connected && secure_control &&
          MiniRtcSendReliableDataFrame(controller, bytes.data(), bytes.size(), kControlStream) == 0;
    };
  }
  void TickPower() {
    std::vector<DesktopPowerControl::Link> links;
    if (controller_ready && controller_connected && secure_control && !stopping)
      links.push_back(PowerLink());
    power.Tick(links, PowerControl());
  }
  DesktopMicrophone::Link MicrophoneLink() const { return {remote, "android-controller", false}; }
  DesktopMicrophone::Send MicrophoneControl() {
    return [this](const auto& link, std::string_view bytes) {
      return link == MicrophoneLink() && controller && !stopping && controller_connected &&
          MiniRtcSendReliableDataFrame(controller, bytes.data(), bytes.size(), kControlStream) == 0;
    };
  }
  void TickMicrophone() {
    if (!microphone) return;
    std::vector<DesktopMicrophone::Link> links;
    if (controller_ready && controller_connected) links.push_back(MicrophoneLink());
    microphone->Tick(links, MicrophoneControl(), [this](const auto& link, std::string_view pcm) {
      if (link != MicrophoneLink() || !controller || stopping || !controller_connected || pcm.size() != 960) return false;
      MiniRtcAudioFrame frame{};
      frame.data = pcm.data(); frame.size = pcm.size();
      frame.captured_timestamp = MiniRtcGetSystemTimeMicros(controller);
      return MiniRtcSendAudioFrame(controller, &frame, kMicrophoneAudioStream) == 0;
    });
  }
  std::mutex otp_mutex;
  std::string otp_nonce;
  std::atomic<uint64_t> signal_generation{0};
  std::atomic<int> signal_status{-1};
  std::atomic<int> display{0};
  std::atomic<bool> surface_ready{false};
  std::atomic<uint64_t> video_generation{0};
  std::mutex render_mutex;
  ANativeWindow* window = nullptr;
  uint32_t width = 0, height = 0;
  uint64_t frame_id = 0;
  std::optional<VideoPicture> surface_picture;
  void DetachDecoderSurface() {
    if (surface_picture) surface_picture->RenderSurface(nullptr);
    surface_picture.reset();
  }
  mobile_controller::GameInput game;
  void GameEvent(int control, float x, float y, int binding) {
    game.Update(static_cast<mobile_controller::GameControl>(control), x, y, binding, game_pointer,
                [this](RemoteAction& action) {
      if (action.type == mouse) {
        const int flag = action.m.flag;
        if (flag >= MouseFlag::left_down && flag <= MouseFlag::middle_up &&
            buttons[(flag - 1) / 2] != ButtonState::up) return;
        if (!action.m.relative) action.cursor_feedback = true;
      }
      Send(action.type == mouse ? kMouseStream : kKeyboardStream, action.to_json());
    });
  }
  std::set<int> pressed_keys;
  enum class ButtonState { up, absolute_down, relative_down };
  std::array<ButtonState, 3> buttons{};
  bool TrackMouseButton(int flag, ButtonState down_state) {
    if (flag < MouseFlag::left_down || flag > MouseFlag::middle_up) return true;
    const int index = (flag - 1) / 2;
    buttons[index] = (flag & 1) ? down_state : ButtonState::up;
    // A mapped touch key and a captured physical button may own the same hold.
    const auto& bindings = game.HeldBindings();
    return std::find(bindings.begin(), bindings.end(), -1 - index) == bindings.end();
  }
  void ReleaseMouseButtons(bool relative_only) {
    for (size_t button = 0; button < buttons.size(); ++button) {
      if (buttons[button] == ButtonState::up) continue;
      const auto flag = static_cast<MouseFlag>(MouseFlag::left_up + button * 2);
      if (buttons[button] == ButtonState::relative_down) {
        Send(kMouseStream, android_controller::RelativeMouseMessage(flag, 0, 0, 0));
      } else {
        if (relative_only) continue;
        RemoteAction action{};
        action.type = mouse;
        action.m = {game_pointer.x, game_pointer.y, 0, flag};
        action.cursor_feedback = true;
        Send(kMouseStream, action.to_json());
      }
      buttons[button] = ButtonState::up;
    }
  }
  mobile_controller::GamePointer game_pointer;
  android_controller::LatestFrameWorker<VideoPicture> renderer{
      [this](VideoPicture picture) { RenderVideo(this, std::move(picture)); }};
  std::mutex file_state_mutex;
  std::map<std::pair<bool, uint32_t>, json> file_states;
  std::string sending_name;
  uint64_t file_revision = 0;
  void FileState(bool sending, uint32_t id, json state) {
    std::lock_guard lock(file_state_mutex);
    const auto key = std::make_pair(sending, id);
    state["id"] = id; state["sending"] = sending;
    if (file_states.contains(key) && file_states.at(key) == state) return;
    while (file_states.size() >= 128 && !file_states.contains(key)) {
      auto old = std::find_if(file_states.begin(), file_states.end(), [](const auto& item) {
        return item.second.value("status", "") != "active";
      });
      if (old == file_states.end()) return;
      file_states.erase(old);
    }
    file_states[key] = std::move(state); ++file_revision;
  }
  android_controller::FileTransferSession files{
      [this](const char* stream, const char* data, size_t size) {
        return controller && controller_connected && secure_control && !stopping
            ? MiniRtcSendReliableDataFrame(controller, data, size, stream) : -1;
      },
      [this](const std::string& name, double progress, bool sending, const std::string& path) {
        Event(10, {{"name", name}, {"progress", progress}, {"sending", sending}, {"path", path}});
      },
      [this](const file_transfer::ReceiveState& state) {
        const char* status = state.status == file_transfer::ReceiveStatus::Receiving ? "active" :
            state.status == file_transfer::ReceiveStatus::Completed ? "completed" :
            state.status == file_transfer::ReceiveStatus::Cancelled ? "cancelled" : "failed";
        FileState(false, state.id, {{"name", state.name}, {"total", state.total}, {"done", state.received},
            {"status", status}, {"paused", state.paused}, {"rate", state.bytes_per_second}, {"path", state.path}});
      }, true};
  std::unique_ptr<mobile_controller::MobileFileBrowser> file_browser;
  void ReportSendingFile() {
    const auto state = files.Snapshot();
    if (!state.id) return;
    const char* status = state.status == file_transfer::Status::Sending ? "active" :
        state.status == file_transfer::Status::Completed ? "completed" :
        state.status == file_transfer::Status::Cancelled ? "cancelled" : "failed";
    FileState(true, state.id, {{"name", sending_name}, {"total", state.total}, {"done", state.acknowledged},
        {"status", status}, {"paused", state.paused}, {"rate", state.bytes_per_second}});
  }
  bool PumpFiles() {
    const auto epoch = control_epoch.load();
    if (file_browser) file_browser->Connection(epoch, ToolsReady());
    if (!ToolsReady()) return false;
    ReportSendingFile();
    if (file_browser) {
      for (const auto& packet : file_browser->TakePackets(epoch)) {
        if (control_epoch != epoch || !ToolsReady()) break;
        const auto bytes = packet.dump();
        MiniRtcSendReliableDataFrame(controller, bytes.data(), bytes.size(), kControlStream);
      }
      if (!files.Sending()) if (auto upload = file_browser->TakeUpload(epoch)) {
        const auto name = std::filesystem::path(upload->path).filename().u8string();
        sending_name.assign(name.begin(), name.end());
        if (!files.Start(upload->path, sending_name, file_transfer::Session::Clock::now(), upload->id)) {
          std::error_code ec; std::filesystem::remove(upload->path, ec);
          Event(10, {{"name", sending_name}, {"progress", -1}, {"sending", true}, {"path", ""}});
          FileState(true, upload->id, {{"name", sending_name}, {"status", "failed"}, {"total", 0}, {"done", 0}});
        }
      }
    }
    files.Pump();
    ReportSendingFile();
    return files.Sending();
  }

  void Event(int type, const char* data, size_t size) {
    if (stopping || size > 1024 * 1024) return;
    Environment scope;
    if (!scope.env) return;
    jbyteArray bytes = scope.env->NewByteArray(static_cast<jsize>(size));
    if (!bytes) return;
    scope.env->SetByteArrayRegion(bytes, 0, size, reinterpret_cast<const jbyte*>(data));
    scope.env->CallVoidMethod(owner, event_method, type, bytes);
    scope.env->DeleteLocalRef(bytes);
    if (scope.env->ExceptionCheck()) scope.env->ExceptionClear();
  }
  void Event(int type, const json& value) {
    const std::string data = value.dump(-1, ' ', false, json::error_handler_t::replace); Event(type, data.data(), data.size());
  }
  void Send(const char* stream, const std::string& data) {
    if (controller && !stopping && !data.empty())
      MiniRtcSendReliableDataFrame(controller, data.data(), data.size(), stream);
  }
  void Surface(JNIEnv* env, jobject surface) {
    std::lock_guard<std::mutex> lock(render_mutex);
    ++video_generation;
    renderer.Clear();
    DetachDecoderSurface();
    if (window) ANativeWindow_release(window);
    window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    surface_ready = window != nullptr;
    width = height = 0;
  }
  ~Session() {
    // API calls and destruction share the Java RTC executor. Release any
    // delivered input even when queued Java key-up events were cancelled.
    if (file_browser) file_browser->Stop();
    files.Cancel();
    for (const auto& tab : terminal.Tabs()) terminal.Close(tab.id, TerminalSend());
    terminal.Shutdown();
    if (gamepad) {
      const auto status = gamepad->Snapshot(GamepadLink());
      if (status.sending || status.starting) gamepad->Stop(GamepadLink(), GamepadControl());
      gamepad->Shutdown();
    }
    if (microphone) {
      if (microphone->Snapshot(MicrophoneLink()).sending || microphone->Snapshot(MicrophoneLink()).starting)
        microphone->Stop(MicrophoneLink(), MicrophoneControl());
      microphone->Shutdown();
    }
    if (controller) {
      GameEvent(static_cast<int>(mobile_controller::GameControl::reset), 0, 0, 0);
      for (int key : pressed_keys) {
        RemoteAction action{}; action.type = keyboard;
        action.k = {static_cast<size_t>(key), 0, false, key_up};
        Send(kKeyboardStream, action.to_json());
      }
      ReleaseMouseButtons(false);
    }
    stopping = true;
    renderer.Stop();
    if (controller) {
      if (remote.find(':') != std::string::npos) direct.Stop();
      else MiniRtcLeaveConnection(controller, remote.c_str());
      MiniRtcDestroyPeer(&controller);
    }
    if (identity) MiniRtcDestroyPeer(&identity);
    microphone.reset();
    Environment scope;
    Surface(scope.env, nullptr);
    if (scope.env) scope.env->DeleteGlobalRef(owner);
  }
};

void Signal(MiniRtcSignalStatus status, const char*, size_t, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!ctx->controller && status == MiniRtcSignalStatus::MiniRtcSignalConnected &&
      !ctx->owner->stopping && ctx->owner->identity) {
    // Report after every identity login, including reconnects. The server
    // ignores client_info sent through the temporary C- controller peer.
    char model[PROP_VALUE_MAX]{};
    __system_property_get("ro.product.model", model);
    const auto info = nlohmann::json{{"type", "client_info"}, {"version", "android-native"},
                                     {"platform", "android"}, {"device_name", model}}.dump();
    MiniRtcSendSignalMessage(ctx->owner->identity, info.data(), info.size());
  }
  if (!ctx->controller && ctx->owner->signal_status.exchange(status) != status)
    ++ctx->owner->signal_generation;
  const auto generation = ctx->owner->signal_generation.load();
  ctx->owner->Event(1, {{"controller", ctx->controller}, {"status", status}, {"generation", generation}});
}
void SignalMessage(const char* data, size_t size, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!data || !size || size > 1024 * 1024) return;
  const auto generation = ctx->owner->signal_generation.load();
  auto message = json::parse(data, data + size, nullptr, false);
  if (!message.is_object() || !message.contains("type") || !message["type"].is_string()) return;
  const auto type = message["type"].get<std::string>();
  if (ctx->controller) {
    if (type == "join_delivery" || message.value("error_code", "") == "REMOTE_UNRESPONSIVE")
      ctx->owner->Event(11, message);
    return;
  }
  if (type == "account_result") ctx->owner->Event(12, data, size);
  else if (type == "announcements" || type == "announcements_changed") ctx->owner->Event(8, data, size);
  else if (type == "presence" || type == "presence_update") {
    message["generation"] = generation;
    ctx->owner->Event(9, message);
  }
}
void Connection(MiniRtcConnectionStatus status, const char* wire, size_t length, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (ctx->controller) {
    const bool connected = status == MiniRtcConnectionConnected;
    if (ctx->owner->controller_connected.exchange(connected) != connected)
      ++ctx->owner->control_epoch;
  }
  if (!ctx->controller && wire && length <= 128) {
    try { ctx->owner->screen_host.Connection(std::string(wire, length), status); } catch (...) { }
    return;
  }
  if (ctx->controller && status != MiniRtcConnectionConnected) {
    ctx->owner->secure_control = false;
    std::lock_guard lock(ctx->owner->otp_mutex);
    ctx->owner->otp_nonce.clear();
  }
  if (ctx->controller && !ctx->owner->direct.Status(status)) ctx->owner->Event(2, {{"status", status}});
}
void Network(const char* id, size_t size, MiniRtcTraversalMode mode,
             const MiniRtcNetTrafficStats* stats, const char* wire, size_t length, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!ctx->controller && stats && wire && length && length <= 128) {
    ctx->owner->screen_host.Network(std::string(wire, length), stats->reliable_data_encrypted);
  }
  if (!ctx->controller && mode == MiniRtcTraversalUnknown && id && size) {
    ctx->owner->Event(3, id, size);
  } else if (ctx->controller && stats) {
    ctx->owner->secure_control = stats->reliable_data_encrypted;
    ctx->owner->Event(7, android_controller::NetworkReport(*stats, mode));
  }
}
void Data(const char* data, size_t size, const char* wire, size_t length,
          const char* stream, size_t stream_size, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!data || !stream || size > kMaxClipboardBytes) return;
  const std::string name(stream, stream_size);
  if (!ctx->controller) {
    if (!wire || !length || length > 128 || size > 4096) return;
    const std::string id(wire, length);
    try {
      if (name == kControlStream) {
        auto message = json::parse(data, data + size, nullptr, false);
        if (message.is_object() && message.contains("nonce")) ctx->owner->screen_host.Message(id, message);
      } else if (name == kMouseStream) {
        std::string lease;
        if (!ctx->owner->screen_host.MayInput(id, &lease)) return;
        auto m = json::parse(data, data + size).at("mouse");
        const int flag = m.at("flag").get<int>();
        const float x = m.at("x").get<float>(), y = m.at("y").get<float>();
        if ((flag == left_down || flag == left_up) && !m.value("relative", false) &&
            x >= 0 && x <= 1 && y >= 0 && y <= 1)
          ctx->owner->Event(14, {{"peer",id},{"epoch",lease},{"flag",flag},{"x",x},{"y",y}});
      }
    } catch (const std::exception&) { }
    return;
  }
  if (name == kMouseStream) {
    // The host publishes cursor metadata on the mouse stream, independently
    // of control replies. Do not dispatch arbitrary mouse-stream actions.
    if (!ctx->owner->controller_connected || !ctx->owner->secure_control || size>65536) return;
    RemoteAction action{};
    if(action.from_json(std::string(data,size)) && action.type==ControlType::cursor_state) {
      const auto message=action.to_json();
      ctx->owner->Event(4,message.data(),message.size());
    }
    FreeRemoteAction(action);
    return;
  }
  if (name == kFileStream) { if (ctx->owner->ToolsReady()) ctx->owner->files.Receive(data, size); return; }
  if (name == kFileFeedbackStream) { if (ctx->owner->ToolsReady()) ctx->owner->files.Ack(data, size); return; }
  if (name == kTerminalStream) {
    if (ctx->owner->controller_connected && ctx->owner->secure_control)
      ctx->owner->terminal.Receive(ctx->owner->TerminalLink(), data, size);
    return;
  }
  if (name == kControlStream) {
    if (size && size <= 65536 && data[0] == '{') {
      auto message = json::parse(data, data + size, nullptr, false);
      if (message.is_object() && message.value("type", json{}) == "file_browser") {
        if (ctx->owner->file_browser && ctx->owner->ToolsReady())
          ctx->owner->file_browser->Receive(ctx->owner->control_epoch.load(), std::move(message));
        return;
      }
    }
    if (DesktopGamepad::IsFrame(data, size)) {
      if (ctx->owner->gamepad && ctx->owner->controller_connected && ctx->owner->secure_control)
        ctx->owner->gamepad->Receive(ctx->owner->GamepadLink(), data, size);
      return;
    }
    if (DesktopTcpForward::IsFrame(data, size)) {
      if (ctx->owner->controller_connected && ctx->owner->secure_control)
        ctx->owner->tcp_forward.Receive(ctx->owner->TcpLink(), data, size);
      return;
    }
    if (DesktopPowerControl::IsFrame(data, size)) {
      if (ctx->owner->controller_connected && ctx->owner->secure_control)
        ctx->owner->power.Receive(ctx->owner->PowerLink(), data, size);
      return;
    }
    if (DesktopMicrophone::IsFrame(data, size)) {
      if (ctx->owner->microphone)
        ctx->owner->microphone->Receive(ctx->owner->MicrophoneLink(), data, size);
      return;
    }
    if (auto proof = ctx->owner->trust->ChallengeResponse(std::string_view(data, size),
            ctx->owner->controller_login.substr(2), "CrossDesk Android")) {
      ctx->owner->Send(kControlStream, *proof);
      return;
    }
    if (size <= 512 && ctx->owner->secure_control) {
      const auto request = json::parse(data, data + size, nullptr, false);
      if (request.is_object() && request.contains("type") && request["type"] == "device_trust_totp_challenge" &&
          request.contains("nonce") && request["nonce"].is_string()) {
        const auto nonce = request["nonce"].get<std::string>();
        if (nonce.size() == 64 && nonce.find_first_not_of("0123456789abcdef") == std::string::npos) {
          std::lock_guard lock(ctx->owner->otp_mutex);
          if (ctx->owner->otp_nonce != nonce) {
            ctx->owner->otp_nonce = nonce;
            ctx->owner->Event(13, request);
          }
        }
        return;
      }
    }
    if (size <= 1024) {
      const auto message = json::parse(data, data + size, nullptr, false);
      if (mobile_controller::IsVideoSubscriptionStatus(message)) {
        ctx->owner->Event(4, message);
        return;
      }
    }
    RemoteAction action{};
    if (action.from_json(std::string(data, size))) {
      if (action.type == host_infomation) {
        ctx->owner->clipboard_policy.SetSupported(action.i.supports_clipboard_policy);
        if (action.i.supports_clipboard_policy)
          ctx->owner->Send(kClipboardPolicyStream, ctx->owner->clipboard_policy.Message());
      }
      const auto message = action.to_json();
      ctx->owner->Event(4, message.data(), message.size());
      FreeRemoteAction(action);
    }
  }
  if (name == kClipboardPolicyStream) { ctx->owner->clipboard_policy.Receive(data, size); return; }
  if (name == kClipboardStream && ctx->owner->clipboard_policy.Effective().receive)
    ctx->owner->Event(6, data, size);
}
void Audio(const char* data, size_t size, const char*, size_t,
           const char* stream, size_t stream_size, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  auto* s = ctx->owner;
  if (!ctx->controller || s->stopping || !data || !size || size > 23040 ||
      !mobile_controller::IsPlaybackStream(stream, stream_size)) return;
  Environment scope;
  if (!scope.env) return;
  auto bytes = scope.env->NewByteArray(size);
  if (!bytes) return;
  scope.env->SetByteArrayRegion(bytes, 0, size, reinterpret_cast<const jbyte*>(data));
  scope.env->CallVoidMethod(s->owner, s->audio_method, bytes);
  scope.env->DeleteLocalRef(bytes);
  if (scope.env->ExceptionCheck()) scope.env->ExceptionClear();
}
void Video(const MiniRtcVideoFrame* frame, const char*, size_t,
           const char* stream, size_t stream_size, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  auto* s = ctx->owner;
  const auto generation = s->video_generation.load();
  if (!ctx->controller || s->stopping || !s->surface_ready || !frame || !stream ||
      std::string(stream, stream_size) != MakeDisplayStreamId(s->display.load())) return;
  auto picture = VideoPicture::RetainOrCopy(*frame, generation);
  if (picture) s->renderer.Submit(std::move(*picture));
}
void RenderVideo(Session* s, VideoPicture picture) {
  const auto w = picture.width, h = picture.height;
  std::lock_guard<std::mutex> lock(s->render_mutex);
  if (s->stopping || !s->window || picture.generation != s->video_generation) return;
  const bool size_changed = s->width != w || s->height != h;
  if (picture.IsSurface()) {
    if (picture.RenderSurface(s->window) != 0) return;
    // Keep a consumed token to detach the codec before Surface destruction,
    // monitor switching, or CPU rendering after a software fallback.
    s->surface_picture = picture;
  } else {
    const bool was_surface = s->surface_picture.has_value();
    s->DetachDecoderSurface();
    if ((size_changed || was_surface) &&
        ANativeWindow_setBuffersGeometry(s->window, w, h, WINDOW_FORMAT_RGBA_8888) != 0) return;
    ANativeWindow_Buffer buffer{};
    if (ANativeWindow_lock(s->window, &buffer, nullptr) != 0) return;
    const bool rendered = buffer.width == static_cast<int>(w) && buffer.height == static_cast<int>(h) &&
      libyuv::NV12ToABGR(picture.Y(), picture.YStride(), picture.UV(), picture.UVStride(),
                       static_cast<uint8_t*>(buffer.bits), buffer.stride * 4, w, h) == 0;
    if (ANativeWindow_unlockAndPost(s->window) != 0 || !rendered) return;
  }
  if (size_changed) {
    s->width = w; s->height = h;
    s->Event(5, {{"width", w}, {"height", h}});
  }
  // Measure through display submission, using MiniRTC's calibrated capture clock.
  const auto now = MiniRtcGetSystemTimeMicros(s->controller);
  const double latency = android_controller::VideoLatencyMilliseconds(
      picture.captured_us, picture.received_us, now);
  Environment scope;
  if (scope.env) {
    scope.env->CallVoidMethod(s->owner, s->frame_method, static_cast<jlong>(++s->frame_id), latency, static_cast<jint>(w), static_cast<jint>(h));
    if (scope.env->ExceptionCheck()) scope.env->ExceptionClear();
  }
}
int SignedLogin(MiniRtcSignalExchangeStage stage, const char* bytes, size_t size,
                char* response, size_t capacity, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (stage == MiniRtcSignalExchangeStage::IncomingMessage && !ctx->login.Pending()) return 0;
  try {
    return ctx->login.Exchange(stage, json::parse(bytes, bytes + size),
                               ctx->owner->trust.get(), response, capacity);
  } catch (...) { return -1; }
}
MiniRtcParams Parameters(Session* s, bool controller) {
  MiniRtcParams p{};
  std::snprintf(p.signal_server_ip, sizeof(p.signal_server_ip), "%s", s->host.c_str());
  std::snprintf(p.log_path, sizeof(p.log_path), "%s", s->log_path.c_str());
  p.signal_server_port = s->port;
  p.hardware_acceleration = true;
  // MediaCodec returns retained Surface buffers; software fallback returns
  // pooled CPU NV12 with the same ownership contract.
  p.native_video_output = controller;
  p.turn_mode = MiniRtcTurnAutoUdpTcp;
  p.enable_srtp = true;
  p.video_content_type = MiniRtcVideoContentType::ScreenContent;
  p.video_quality = MiniRtcVideoQualityMedium;
  p.video_frame_rate = 30;
  p.video_degradation_preference = MiniRtcVideoDegradationPreference::Balanced;
  p.on_signal_status = Signal; p.on_connection_status = Connection;
  p.on_signal_message = SignalMessage;
  p.on_net_status_report = Network; p.on_receive_data_buffer = Data;
  p.on_receive_video_frame = Video; p.on_receive_audio_buffer = Audio;
  p.on_signal_exchange = SignedLogin;
  p.user_id = (controller ? s->controller_login : s->identity_login).c_str();
  p.user_data = controller ? &s->controller_context : &s->identity_context;
  return p;
}
Session* From(jlong handle) { return reinterpret_cast<Session*>(handle); }
} // namespace

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* java_vm, void*) {
  vm = java_vm;
  if (MiniRtcSetAndroidJavaVm(java_vm) != 0) return JNI_ERR;
  return JNI_VERSION_1_6;
}
#define JNI_METHOD(name) Java_cn_crossdesk_mobile_NativeSession_##name
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nGenerateTrustKey)(JNIEnv* env, jclass) {
  try {
    auto seed = mobile_controller::DeviceTrustIdentity::GeneratePrivateKey();
    auto result = env->NewStringUTF(seed.c_str());
    mobile_controller::DeviceTrustIdentity::ClearSecret(seed);
    return result;
  } catch (const std::exception&) { return nullptr; }
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nTrustInfo)(
    JNIEnv* env, jclass, jstring key, jstring device_id) {
  try {
    auto seed = String(env, key);
    // Clean the temporary JNI copy even when key validation fails.
    struct Clean { std::string& value; ~Clean() { mobile_controller::DeviceTrustIdentity::ClearSecret(value); } } clean{seed};
    mobile_controller::DeviceTrustIdentity trust(seed);
    const auto info = json{{"pairing", trust.PairingInfo(String(env, device_id), "CrossDesk Android")},
                           {"fingerprint", trust.Fingerprint()}}.dump();
    return env->NewStringUTF(info.c_str());
  } catch (const std::exception&) { return nullptr; }
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nValidAppVersion)(
    JNIEnv* env, jclass, jstring version) {
  return version && env->GetStringUTFLength(version) < 64 &&
         crossdesk::IsValidAppVersion(String(env, version));
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nHasAppUpdate)(
    JNIEnv* env, jclass, jstring version, jbyteArray release_json) {
  if (!release_json) return false;
  const auto size = env->GetArrayLength(release_json);
  if (size <= 0 || size > 256 * 1024) return false;
  std::string data(size, '\0');
  env->GetByteArrayRegion(release_json, 0, size, reinterpret_cast<jbyte*>(data.data()));
  if (env->ExceptionCheck()) return false;
  const auto latest = crossdesk::ParseVersionInfoJSON(data);
  return latest && crossdesk::AvailableAppUpdate(String(env, version), *latest).has_value();
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nCheckMobileUpdate)(
    JNIEnv* env, jclass, jstring version, jbyteArray release_json) {
  if (!version || !release_json) return nullptr;
  const auto size = env->GetArrayLength(release_json);
  if (size <= 0 || size > 256 * 1024) return nullptr;
  std::string data(size, '\0');
  env->GetByteArrayRegion(release_json, 0, size, reinterpret_cast<jbyte*>(data.data()));
  if (env->ExceptionCheck()) return nullptr;
  const auto result = crossdesk::CheckPlatformAppUpdate(
      String(env, version), data, "android-arm64");
  return result ? env->NewStringUTF(result->c_str()) : nullptr;
}
extern "C" JNIEXPORT jlong JNICALL JNI_METHOD(nCreate)(
    JNIEnv* env, jclass, jobject owner, jstring host, jint port, jstring identity,
    jstring log_path, jstring certificates, jstring trust_key, jboolean controller_only) {
  try {
    auto s = std::make_unique<Session>();
    s->owner = env->NewGlobalRef(owner);
    auto cls = env->GetObjectClass(owner);
    s->event_method = env->GetMethodID(cls, "onNativeEvent", "(I[B)V");
    s->audio_method = env->GetMethodID(cls, "onNativeAudio", "([B)V");
    s->frame_method = env->GetMethodID(cls, "onNativeVideoFrame", "(JDII)V");
    env->DeleteLocalRef(cls);
    s->microphone = std::make_unique<DesktopMicrophone>(std::make_unique<JavaMicrophone>(env, s->owner));
    s->gamepad = std::make_unique<DesktopGamepad>(std::make_unique<JavaGamepad>(env, s->owner));
    s->host = String(env, host); s->port = port;
    s->identity_login = String(env, identity); s->log_path = String(env, log_path);
    auto seed = String(env, trust_key);
    struct Clean { std::string& value; ~Clean() { mobile_controller::DeviceTrustIdentity::ClearSecret(value); } } clean{seed};
    s->trust = std::make_unique<mobile_controller::DeviceTrustIdentity>(seed);
    // The bundle is exported from Android's default TrustManager, never the
    // build machine's certificate store. MiniRTC on Android explicitly
    // loads this path: OpenSSL's default loader ignores SSL_CERT_FILE in an
    // Android app process (AT_SECURE=1). Chain and hostname checks stay enabled.
    const auto bundle = String(env, certificates);
    // An ID-based controller starts after the identity peer has configured TLS.
    if (!controller_only && (bundle.empty() || setenv("SSL_CERT_FILE", bundle.c_str(), 1) != 0))
      throw std::runtime_error("Unable to configure Android trust bundle");
    // MiniRTC's diagnostic log includes login identities. Keep credentials
    // solely in Keystore-backed storage; do not persist its session logging.
    if (MiniRtcConfigureLogging(MiniRtcLogOff, nullptr, nullptr) != 0)
      throw std::runtime_error("Unable to configure MiniRTC logging");
    if (controller_only) return reinterpret_cast<jlong>(s.release());
    auto params = Parameters(s.get(), false);
    s->identity = MiniRtcCreatePeer(&params);
    const auto announcement_cache = std::filesystem::path(s->log_path).parent_path() / "announcement_catalog";
    if (!s->identity) return 0;
    MiniRtcSetAnnouncementCacheDirectory(s->identity, announcement_cache.c_str());
    MiniRtcAddVideoStream(s->identity, "Display1");
    MiniRtcAddDataStream(s->identity, kDataStream, false);
    for (auto stream : {kControlStream, kMouseStream, kKeyboardStream}) MiniRtcAddDataStream(s->identity, stream, true);
    if (MiniRtcInit(s->identity) != 0) return 0;
    return reinterpret_cast<jlong>(s.release());
  } catch (const std::exception&) { return 0; }
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(directEndpoint)(JNIEnv* env, jclass, jstring input) {
  auto endpoint = mobile_controller::DirectConnection::Endpoint(String(env, input));
  return env->NewStringUTF(endpoint.c_str());
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(isDomainEndpoint)(JNIEnv* env, jclass, jstring input) {
  return mobile_controller::DirectConnection::IsDomain(String(env, input));
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nConnect)(
    JNIEnv* env, jclass, jlong handle, jstring identity, jstring remote, jstring password, jstring expectedKey, jboolean saved) {
  auto* s = From(handle);
  if (!s || s->controller) return false;
  s->controller_login = "C-" + String(env, identity);
  s->remote = String(env, remote);
  auto params = Parameters(s, true);
  s->controller = MiniRtcCreatePeer(&params);
  if (!s->controller) return false;
  MiniRtcAddAudioStream(s->controller, kAudioStream);
  MiniRtcAddAudioStream(s->controller, kMicrophoneAudioStream);
  MiniRtcAddDataStream(s->controller, kDataStream, false);
  MiniRtcAddDataStream(s->controller, kGamepadStream, false);
  for (const char* name : {kMouseStream, kKeyboardStream, kControlStream,
                          kClipboardStream, kClipboardPolicyStream, kFileStream, kFileFeedbackStream, kTerminalStream}) MiniRtcAddDataStream(s->controller, name, true);
  if (s->remote.find(':') != std::string::npos) {
    return s->direct.Start(s->controller, s->remote, String(env, password),
        String(env, expectedKey), saved, [s](MiniRtcConnectionStatus status, const std::string& detail) {
          s->Event(2, {{"status", status}, {"detail", detail}});
        });
  }
  if (MiniRtcInit(s->controller) != 0) return false;
  const auto join = s->remote + "@" + String(env, password);
  return MiniRtcJoinConnection(s->controller, join.c_str()) == 0;
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nReady)(JNIEnv* env, jclass, jlong handle, jbyteArray preferences) {
  auto* s = From(handle); if (!s || !s->controller) return;
  s->controller_ready = true;
  auto action = MakeHostInformation("CrossDesk Android", {}, true, "1.6.0", HostPlatform::Android);
  action.i.supports_video_codec_status = true;
  action.i.supports_clipboard_policy = true;
  if (preferences && env->GetArrayLength(preferences) <= 65536) {
    std::string bytes(env->GetArrayLength(preferences), '\0');
    env->GetByteArrayRegion(preferences, 0, bytes.size(), reinterpret_cast<jbyte*>(bytes.data()));
    if (!env->ExceptionCheck())
      ParseDisplayResolutionPreferences(bytes, action.preferred_display_resolutions);
  }
  s->Send(kControlStream, mobile_controller::DeviceTrustIdentity::Advertise(action.to_json()));
  FreeRemoteAction(action);
}
jbyteArray TerminalBytes(JNIEnv* env, std::string_view text) {
  auto result = env->NewByteArray(static_cast<jsize>(text.size()));
  if (result) env->SetByteArrayRegion(result, 0, text.size(), reinterpret_cast<const jbyte*>(text.data()));
  return result;
}
extern "C" JNIEXPORT jbyteArray JNICALL JNI_METHOD(nTerminalTick)(JNIEnv* env, jclass,
    jlong handle, jlong selected, jlong revision) {
  auto* s = From(handle);
  if (!s) return nullptr;
  s->TickTerminal();
  const auto epoch = s->control_epoch.load();
  return TerminalBytes(env, android_controller::TerminalSnapshot(s->terminal,
      {s->remote, "android-terminal-" + std::to_string(epoch), false}, epoch,
      std::max(jlong(0), selected), std::max(jlong(0), revision)).dump(-1, ' ', false, json::error_handler_t::replace));
}
extern "C" JNIEXPORT jlong JNICALL JNI_METHOD(nTerminalOperation)(JNIEnv* env, jclass,
    jlong handle, jlong epoch, jint operation, jlong tab, jint a, jint b, jbyteArray value) {
  auto* s = From(handle);
  if (!s || epoch <= 0 || tab < 0 || s->control_epoch.load() != static_cast<uint64_t>(epoch) || !s->ToolsReady()) return 0;
  const auto size = value ? env->GetArrayLength(value) : 0;
  if (size > 8000) return 0;
  std::string text(size, '\0');
  if (size) env->GetByteArrayRegion(value, 0, size, reinterpret_cast<jbyte*>(text.data()));
  if (env->ExceptionCheck()) return 0;
  return android_controller::TerminalOperation(s->terminal, s->TerminalLink(), operation, tab, a, b, text, s->TerminalSend());
}
extern "C" JNIEXPORT jbyteArray JNICALL JNI_METHOD(nTerminalHistory)(JNIEnv* env, jclass,
    jlong handle, jlong epoch, jlong tab) {
  auto* s = From(handle);
  if (!s || epoch <= 0 || tab <= 0 || s->control_epoch.load() != static_cast<uint64_t>(epoch)) return nullptr;
  auto* screen = s->terminal.Screen(tab);
  if (!screen) return nullptr;
  auto text = screen->Text(true);
  if (text.size() > 1024 * 1024) {
    size_t start = text.size() - 1024 * 1024;
    while (start < text.size() && (static_cast<unsigned char>(text[start]) & 0xc0) == 0x80) ++start;
    text.erase(0, start);
  }
  return TerminalBytes(env, text);
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nGamepadTick)(JNIEnv* env, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || !s->gamepad) return env->NewStringUTF("{}");
  s->TickGamepad();
  const auto epoch = s->control_epoch.load();
  const auto status = s->gamepad->Snapshot({s->remote, "android-gamepad-" + std::to_string(epoch), false});
  const auto report = json{{"known", status.known}, {"available", status.available},
      {"allowed", status.allowed}, {"waiting", status.waiting}, {"sending", status.sending},
      {"starting", status.starting}, {"error", status.error}, {"epoch", epoch}}.dump();
  return env->NewStringUTF(report.c_str());
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nGamepadStart)(JNIEnv*, jclass,
    jlong handle, jint device, jlong epoch) {
  auto* s = From(handle);
  if (!s || !s->gamepad || device < 0 || epoch <= 0 || s->control_epoch.load() != static_cast<uint64_t>(epoch) || !s->ToolsReady()) return false;
  return s->gamepad->Start({s->remote, "android-gamepad-" + std::to_string(epoch), false}, device, s->GamepadControl());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nGamepadStop)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || !s->gamepad) return;
  const auto status = s->gamepad->Snapshot(s->GamepadLink());
  if (status.sending || status.starting) s->gamepad->Stop(s->GamepadLink(), s->GamepadControl());
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nTcpTick)(JNIEnv* env, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s) return env->NewStringUTF("{}");
  s->TickTcp();
  const auto epoch = s->control_epoch.load();
  auto rules = json::array();
  for (const auto& rule : s->tcp_forward.Rules())
    rules.push_back({{"id", rule.id}, {"local", rule.local}, {"service", rule.service},
                     {"streams", rule.streams}, {"status", rule.status}});
  const auto report = json{{"ready", s->ToolsReady() && epoch == s->control_epoch.load()}, {"epoch", epoch},
                            {"rules", rules}}.dump();
  return env->NewStringUTF(report.c_str());
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nTcpAdd)(JNIEnv* env, jclass,
    jlong handle, jint local, jint service, jlong epoch) {
  auto* s = From(handle);
  if (!s || epoch <= 0 || s->control_epoch.load() != static_cast<uint64_t>(epoch) || !s->ToolsReady())
    return env->NewStringUTF("unavailable");
  if (local < 1 || local > 65535 || service < 1 || service > 65535)
    return env->NewStringUTF("invalid_port");
  s->TickTcp();
  const DesktopTcpForward::Link link{s->remote, "android-tcp-" + std::to_string(epoch), false};
  const auto error = s->tcp_forward.Add(link, static_cast<uint16_t>(local),
                                        static_cast<uint16_t>(service));
  return env->NewStringUTF(error.empty() ? "" : error == "端口已配置" ? "duplicate" :
      error == "转发规则已满" ? "limit" : "listen_failed");
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nTcpRemove)(JNIEnv*, jclass,
    jlong handle, jint id, jlong epoch) {
  auto* s = From(handle);
  if (!s || epoch <= 0 || s->control_epoch.load() != static_cast<uint64_t>(epoch)) return false;
  // Removing a local listener must still work if encryption readiness was lost.
  s->tcp_forward.Remove(id, s->TcpSend());
  return true;
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nPowerTick)(JNIEnv* env, jclass, jlong handle) {
  auto* s = reinterpret_cast<Session*>(handle);
  if (!s) return nullptr;
  s->TickPower();
  const auto epoch = s->control_epoch.load();
  const DesktopPowerControl::Link link{s->remote, "android-power-" + std::to_string(epoch), false};
  const auto status = s->power.Snapshot(link);
  const auto value = json{{"known", status.known}, {"supported", status.supported},
      {"allowed", status.allowed}, {"waiting", status.waiting}, {"state", status.state},
      {"action", status.action}, {"remaining", status.remaining_seconds},
      {"error", status.error}, {"epoch", epoch}}.dump();
  return env->NewStringUTF(value.c_str());
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nPowerRequest)(JNIEnv* env, jclass,
    jlong handle, jstring action, jint delay, jlong epoch) {
  auto* s = reinterpret_cast<Session*>(handle);
  if (!s || !action || delay < 0 || delay > 86400 || epoch <= 0 ||
      s->control_epoch.load() != static_cast<uint64_t>(epoch) || !s->controller ||
      !s->controller_ready || !s->controller_connected || !s->secure_control || s->stopping) return false;
  const DesktopPowerControl::Link link{s->remote, "android-power-" + std::to_string(epoch), false};
  return s->power.Request(link, String(env, action), static_cast<unsigned>(delay), s->PowerControl());
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nMicrophoneTick)(JNIEnv* env, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || !s->microphone) return nullptr;
  s->TickMicrophone();
  const auto status = s->microphone->Snapshot(s->MicrophoneLink());
  const auto report = json{{"known", status.known}, {"available", status.available},
      {"allowed", status.allowed}, {"sending", status.sending}, {"starting", status.starting},
      {"waiting", status.waiting}, {"error", status.error}}.dump();
  return env->NewStringUTF(report.c_str());
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nMicrophoneStart)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  return s && s->microphone && s->controller_ready && s->controller_connected &&
      s->microphone->Start(s->MicrophoneLink(), 1, s->MicrophoneControl());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nMicrophoneStop)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || !s->microphone) return;
  const auto status = s->microphone->Snapshot(s->MicrophoneLink());
  if (status.sending || status.starting) s->microphone->Stop(s->MicrophoneLink(), s->MicrophoneControl());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nTouch)(
    JNIEnv* env, jclass, jlong handle, jint display, jfloatArray values) {
  auto* session = From(handle);
  if (!session || !values) return;
  const int count = env->GetArrayLength(values);
  float points[4 * kMaxTouchContacts];
  if (count % 4 || count > 4 * kMaxTouchContacts) return;
  env->GetFloatArrayRegion(values, 0, count, points);
  RemoteAction frame{};
  frame.type = touch_frame;
  frame.touch_display = display;
  for (int i = 0; i < count; i += 4)
    frame.contacts.push_back({int(points[i]), TouchPhase(int(points[i+1])), points[i+2], points[i+3]});
  session->Send(kMouseStream, frame.to_json());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nPointer)(
    JNIEnv*, jclass, jlong handle, jfloat x, jfloat y, jint flag, jint wheel) {
  auto* s = From(handle); if (!s || flag < 0 || flag > 8 || !std::isfinite(x) || !std::isfinite(y)) return;
  RemoteAction action{}; action.type = mouse;
  action.cursor_feedback = true;
  action.m = {std::clamp(x, 0.f, 1.f), std::clamp(y, 0.f, 1.f), wheel, static_cast<MouseFlag>(flag)};
  s->game_pointer.x = action.m.x; s->game_pointer.y = action.m.y;
  if (s->TrackMouseButton(flag, Session::ButtonState::absolute_down)) s->Send(kMouseStream, action.to_json());
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(gameLayout)(JNIEnv* env, jclass, jbyteArray request) {
  if (!request || env->GetArrayLength(request) > 1024 * 1024) return nullptr;
  std::string bytes(env->GetArrayLength(request), '\0');
  env->GetByteArrayRegion(request, 0, bytes.size(), reinterpret_cast<jbyte*>(bytes.data()));
  return env->NewStringUTF(mobile_controller::UpdateGameLayout(bytes).c_str());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nGameInput)(
    JNIEnv*, jclass, jlong handle, jint control, jfloat x, jfloat y, jint binding,
    jboolean relative, jfloat pointer_x, jfloat pointer_y) {
  if (auto* s = From(handle)) {
    const auto& held = s->game.HeldBindings();
    // Only the first positioned button may rebase a gesture. Later button
    // edges, including reset, must use its last actual input position.
    if (!relative && pointer_x >= 0 && pointer_x <= 1 && pointer_y >= 0 && pointer_y <= 1 &&
        std::none_of(held.begin(), held.end(), [](int key) { return key < 0; }) &&
        std::all_of(s->buttons.begin(), s->buttons.end(), [](auto b) { return b == Session::ButtonState::up; })) {
      s->game_pointer.x = pointer_x;
      s->game_pointer.y = pointer_y;
    }
    s->game_pointer.relative = relative;
    s->GameEvent(control, x, y, binding);
  }
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nPointerRelative)(
    JNIEnv*, jclass, jlong handle, jint flag, jfloat dx, jfloat dy, jint wheel) {
  auto* s = From(handle); if (!s || std::abs(dx) > kMaxRelativeMouseDelta || std::abs(dy) > kMaxRelativeMouseDelta) return;
  const std::string message = android_controller::RelativeMouseMessage(flag, dx, dy, wheel);
  if (message.empty()) return;
  if (s->TrackMouseButton(flag, Session::ButtonState::relative_down)) s->Send(kMouseStream, message);
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nReleaseRelativeMouse)(JNIEnv*, jclass, jlong handle) {
  if (auto* s = From(handle)) {
    if (s->game_pointer.relative) s->GameEvent(static_cast<int>(mobile_controller::GameControl::reset), 0, 0, 0);
    s->ReleaseMouseButtons(true);
  }
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nKey)(JNIEnv*, jclass, jlong handle, jint key, jboolean down) {
  auto* s = From(handle); if (!s) return;
  RemoteAction action{}; action.type = keyboard;
  action.k = {static_cast<size_t>(key), 0, false, down ? key_down : key_up};
  if (down) s->pressed_keys.insert(key); else s->pressed_keys.erase(key);
  s->Send(kKeyboardStream, action.to_json());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nText)(JNIEnv* env, jclass, jlong handle, jbyteArray bytes) {
  auto* s = From(handle); if (!s || !bytes) return;
  const auto size = env->GetArrayLength(bytes);
  if (size <= 0 || static_cast<size_t>(size) > kMaxTextInputBytes) return;
  RemoteAction action{}; action.type = text_input;
  action.text.resize(size);
  env->GetByteArrayRegion(bytes, 0, size, reinterpret_cast<jbyte*>(action.text.data()));
  if (env->ExceptionCheck() || action.text.find('\0') != std::string::npos) return;
  // Java supplies standard UTF-8, including supplementary Unicode characters.
  s->Send(kKeyboardStream, action.to_json());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nControl)(
    JNIEnv*, jclass, jlong handle, jint type, jint value) {
  auto* s = From(handle); if (!s) return;
  RemoteAction action{};
  if (type == display_id && value >= 0 && value < 8) {
    { std::lock_guard<std::mutex> lock(s->render_mutex); s->display = value; ++s->video_generation; s->renderer.Clear(); s->DetachDecoderSurface(); s->width = s->height = 0; }
    action.type = display_id; action.d = value;
  } else if (type == audio_capture) {
    action.type = audio_capture; action.a = value != 0;
  } else return;
  s->Send(kControlStream, action.to_json());
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nVideoSettings)(
    JNIEnv*, jclass, jlong handle, jint quality, jint rate, jint preference, jlong request_id) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || request_id < 0 || request_id > UINT32_MAX) return false;
  const auto data = android_controller::VideoSettingsMessage(quality, rate, preference, static_cast<uint32_t>(request_id));
  if (data.empty()) return false;
  return MiniRtcSendReliableDataFrame(s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nVideoSubscription)(
    JNIEnv*, jclass, jlong handle, jint quality, jint rate, jint preference,
    jint bitrate_mbps, jboolean audio, jlong request_id) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || request_id <= 0 || request_id > UINT32_MAX) return false;
  const auto data = mobile_controller::VideoSubscriptionMessage(
      quality, rate, preference, bitrate_mbps, audio, static_cast<uint32_t>(request_id));
  return !data.empty() && MiniRtcSendReliableDataFrame(s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nDisplayResolution)(
    JNIEnv* env, jclass, jlong handle, jint display_id, jstring display_key,
    jint width, jint height, jlong request_id) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || request_id <= 0 || request_id > UINT32_MAX) return false;
  const auto data = mobile_controller::DisplayResolutionMessage(
      display_id, String(env, display_key), width, height, static_cast<uint32_t>(request_id));
  return !data.empty() && MiniRtcSendReliableDataFrame(
      s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nSecureAttention)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping) return false;
  const auto data = android_controller::SecureAttentionMessage();
  return MiniRtcSendReliableDataFrame(s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nPrivacy)(
    JNIEnv*, jclass, jlong handle, jint flag, jboolean block_input) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping) return false;
  const auto data = android_controller::PrivacyMessage(flag, block_input);
  return !data.empty() &&
      MiniRtcSendReliableDataFrame(s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nFileDirectory)(JNIEnv* env, jclass, jlong handle, jstring directory) {
  auto* s = From(handle); if (!s) return;
  const auto root = PathString(env, directory);
  s->files.SetDirectory(root);
  s->file_browser = std::make_unique<mobile_controller::MobileFileBrowser>(root,
      [s](uint32_t id, const auto& path) { return s->files.ReserveDirectory(id, path); });
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nSendFile)(JNIEnv* env, jclass, jlong handle, jstring path,
    jbyteArray name, jbyteArray destination, jlong epoch) {
  auto* s = From(handle);
  if (!s || !s->ToolsReady() || s->control_epoch != uint64_t(epoch) || !name || s->files.Sending()) return false;
  const auto size = env->GetArrayLength(name);
  if (!size || size > UINT16_MAX) return false;
  std::string label(size, '\0');
  env->GetByteArrayRegion(name, 0, size, reinterpret_cast<jbyte*>(label.data()));
  if (env->ExceptionCheck()) return false;
  if (destination && env->GetArrayLength(destination)) {
    const auto count = env->GetArrayLength(destination); if (count > 4096) return false;
    std::string target(count, '\0');
    env->GetByteArrayRegion(destination, 0, count, reinterpret_cast<jbyte*>(target.data()));
    return !env->ExceptionCheck() && s->file_browser && s->file_browser->UploadFile(epoch, PathString(env, path), target);
  }
  s->sending_name = label;
  return s->files.Start(PathString(env, path), label);
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nPumpFiles)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || s->stopping) return false;
  return s->PumpFiles();
}
extern "C" JNIEXPORT jbyteArray JNICALL JNI_METHOD(nFileBrowserTick)(JNIEnv* env, jclass, jlong handle, jlong revision) {
  auto* s = From(handle); if (!s || !s->file_browser || s->stopping) return nullptr;
  const auto epoch = s->control_epoch.load();
  s->file_browser->Connection(epoch, s->ToolsReady());
  json value{{"epoch", epoch}, {"ready", s->ToolsReady()}, {"events", s->file_browser->TakeEvents(epoch)}};
  value["flow_supported"] = s->file_browser->SupportsFlow();
  {
    std::lock_guard lock(s->file_state_mutex);
    value["revision"] = s->file_revision;
    if (uint64_t(revision) != s->file_revision) {
      value["transfers"] = json::array();
      for (const auto& [_, state] : s->file_states) value["transfers"].push_back(state);
    }
  }
  const auto bytes = value.dump(-1, ' ', false, json::error_handler_t::replace);
  auto result = env->NewByteArray(bytes.size());
  if (result) env->SetByteArrayRegion(result, 0, bytes.size(), reinterpret_cast<const jbyte*>(bytes.data()));
  return result;
}
extern "C" JNIEXPORT jlong JNICALL JNI_METHOD(nFileBrowserOperation)(JNIEnv* env, jclass, jlong handle,
    jlong epoch, jbyteArray input) {
  auto* s = From(handle);
  if (!s || !s->ToolsReady() || s->control_epoch != uint64_t(epoch) || !s->file_browser || !input) return 0;
  const auto count = env->GetArrayLength(input); if (!count || count > 16384) return 0;
  std::string bytes(count, '\0'); env->GetByteArrayRegion(input, 0, count, reinterpret_cast<jbyte*>(bytes.data()));
  if (env->ExceptionCheck()) return 0;
  try {
    const auto request = json::parse(bytes);
    const auto op = request.at("op").get<std::string>();
    if (op == "list") return s->file_browser->List(epoch, request.at("path").get<std::string>());
    if (op == "mkdir" || op == "rename" || op == "trash")
      return s->file_browser->Mutate(epoch, op, request.at("path").get<std::string>(), request.value("name", ""));
    if (op == "download") return s->file_browser->Download(epoch, request.at("path").get<std::string>());
    const auto id = request.at("id").get<uint64_t>(); if (!id || id > UINT32_MAX) return 0;
    const bool sending = request.at("sending").get<bool>();
    const auto state = s->files.Snapshot();
    if (sending && (state.id != id || state.status != file_transfer::Status::Sending)) return 0;
    if (op == "cancel") {
      if (sending) return s->files.CancelSend();
      s->files.CancelReceive(id); s->file_browser->CancelDownload(epoch, id); return 1;
    }
    if (op == "flow") {
      const bool paused = request.at("paused").get<bool>();
      const auto rate = request.at("rate").get<uint64_t>();
      if (rate > file_transfer::kMaximumFileRate || (rate && rate < 16384)) return 0;
      if (sending) return s->files.SetFlow(paused, rate);
      s->file_browser->ControlDownload(epoch, id, paused, rate); return 1;
    }
  } catch (...) { }
  return 0;
}
extern "C" JNIEXPORT jbyteArray JNICALL JNI_METHOD(nEnrollmentQr)(
    JNIEnv* env, jclass, jbyteArray label, jstring secret) {
  try {
    if (!label) return nullptr;
    std::string name(env->GetArrayLength(label), '\0');
    env->GetByteArrayRegion(label, 0, name.size(), reinterpret_cast<jbyte*>(name.data()));
    if (env->ExceptionCheck()) return nullptr;
    const auto qr = crossdesk::MakeEnrollmentQr(name, String(env, secret));
    auto result = env->NewByteArray(qr.pixels.size());
    if (result) env->SetByteArrayRegion(result, 0, qr.pixels.size(),
                                        reinterpret_cast<const jbyte*>(qr.pixels.data()));
    return result;
  } catch (...) { return nullptr; }
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nHostFactor)(
    JNIEnv* env, jclass, jstring directory, jstring operation, jstring secret, jstring code, jint seconds) {
  try {
    const auto op = String(env, operation);
    auto policy = android_host::Factor(String(env, directory));
    std::string result = "ok";
    if (op == "enabled") result = policy.Enabled() ? "on" : "off";
    else if (op == "seed") result = DeviceTotp::NewSecret();
    else if (op == "enable") policy.Enable(String(env, secret), String(env, code), seconds, std::time(nullptr));
    else if (op == "disable") result = policy.Disable(String(env, code), std::time(nullptr)) ? "ok" : "denied";
    else if (op == "revoke") policy.Revoke();
    else return nullptr;
    return env->NewStringUTF(result.c_str());
  } catch (...) { return nullptr; }
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nHostStart)(JNIEnv* env, jclass, jlong handle, jstring directory) {
  try { From(handle)->screen_host.Start(String(env, directory)); return true; }
  catch (...) { return false; }
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nHostStop)(JNIEnv* env, jclass, jlong handle, jstring identity) {
  auto* s = From(handle);
  auto local = String(env, identity);
  for (const auto& id : s->screen_host.Stop()) MiniRtcDisconnectPeerConnection(s->identity, local.c_str(), id.c_str());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nHostTick)(JNIEnv* env, jclass, jlong handle, jstring identity) {
  auto* s = From(handle);
  s->screen_host.Tick(s->identity, String(env, identity));
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nHostFrame)(JNIEnv* env, jclass, jlong handle, jobject buffer,
    jint stride, jint width, jint height) {
  const auto capacity = env->GetDirectBufferCapacity(buffer);
  if (width <= 0 || width > 1920 || height <= 0 || height > 1920 || stride < width * 4 ||
      capacity < static_cast<int64_t>(height - 1) * stride + width * 4) return;
  From(handle)->screen_host.Frame(static_cast<const uint8_t*>(env->GetDirectBufferAddress(buffer)), stride, width, height);
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nHostInputAllowed)(
    JNIEnv* env, jclass, jlong handle, jstring id, jstring epoch) {
  std::string current;
  return From(handle)->screen_host.MayInput(String(env,id), &current) && current == String(env,epoch);
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nSubmitOtp)(
    JNIEnv* env, jclass, jlong handle, jstring challenge, jstring input) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || !s->secure_control) return false;
  const auto nonce = String(env, challenge), code = String(env, input);
  std::lock_guard lock(s->otp_mutex);
  if (nonce.empty() || nonce != s->otp_nonce || code.size() != 6 ||
      code.find_first_not_of("0123456789") != std::string::npos) return false;
  const auto text = json{{"type","device_trust_totp_reply"},{"nonce",nonce},{"code",code}}.dump();
  return MiniRtcSendReliableDataFrame(s->controller, text.data(), text.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nAccountRequest)(
    JNIEnv* env, jclass, jlong handle, jbyteArray data) {
  auto* s = From(handle);
  if (!s || !s->identity || s->stopping || !data) return false;
  const auto size = env->GetArrayLength(data);
  if (size <= 0 || size > 4096) return false;
  std::string bytes(size, '\0');
  env->GetByteArrayRegion(data, 0, size, reinterpret_cast<jbyte*>(bytes.data()));
  if (env->ExceptionCheck()) return false;
  auto message = json::parse(bytes, nullptr, false);
  if (!message.is_object() || !message.contains("type") ||
      !message["type"].is_string() || message["type"] != "account_request") return false;
  return MiniRtcSendSignalMessage(s->identity, bytes.data(), bytes.size()) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nAnnouncementRequest)(
    JNIEnv* env, jclass, jlong handle, jbyteArray data) {
  auto* s = From(handle);
  if (!s || !s->identity || s->stopping || !data) return false;
  const auto size = env->GetArrayLength(data);
  if (size <= 0 || size > 4096) return false;
  std::string bytes(size, '\0');
  env->GetByteArrayRegion(data, 0, size, reinterpret_cast<jbyte*>(bytes.data()));
  if (env->ExceptionCheck()) return false;
  auto message = json::parse(bytes, nullptr, false);
  if (!message.is_object() || !message.contains("type") ||
      !message["type"].is_string() || message["type"] != "announcements_list") return false;
  return MiniRtcSendSignalMessage(s->identity, bytes.data(), bytes.size()) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nPresenceRequest)(
    JNIEnv* env, jclass, jlong handle, jbyteArray data) {
  auto* s = From(handle);
  if (!s || !s->identity || s->stopping || !data) return false;
  const auto size = env->GetArrayLength(data);
  if (size <= 0 || size > 4096) return false;
  std::string bytes(size, '\0');
  env->GetByteArrayRegion(data, 0, size, reinterpret_cast<jbyte*>(bytes.data()));
  if (env->ExceptionCheck()) return false;
  auto message = json::parse(bytes, nullptr, false);
  if (!message.is_object() || !message.contains("type") || !message["type"].is_string() ||
      message["type"] != "recent_connections_presence" ||
      !message.contains("user_id") || !message["user_id"].is_string() ||
      !message.contains("devices") || !message["devices"].is_array() ||
      !message.contains("subscribe") || message["subscribe"] != true) return false;
  return MiniRtcSendSignalMessage(s->identity, bytes.data(), bytes.size()) == 0;
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nClipboardPolicy)(
    JNIEnv*, jclass, jlong handle, jboolean send, jboolean receive) {
  auto* s = From(handle);
  if (!s || s->stopping) return;
  s->clipboard_policy.SetLocal({bool(send), bool(receive)});
  if (s->clipboard_policy.supported()) s->Send(kClipboardPolicyStream, s->clipboard_policy.Message());
}

extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nClipboard)(
    JNIEnv* env, jclass, jlong handle, jbyteArray data) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || !data || !s->clipboard_policy.Effective().send) return false;
  const auto size = env->GetArrayLength(data);
  if (!size || size > static_cast<int>(kMaxClipboardBytes)) return false;
  std::string bytes(size, '\0');
  env->GetByteArrayRegion(data, 0, size, reinterpret_cast<jbyte*>(bytes.data()));
  if (env->ExceptionCheck() || bytes.find('\0') != std::string::npos) return false;
  const auto id = s->remote.find(':') == std::string::npos ? s->remote : s->direct.RemotePeerId();
  return !id.empty() && MiniRtcSendReliableDataFrameToPeer(
      s->controller, bytes.data(), bytes.size(), kClipboardStream, id.data(), id.size()) == 0;
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nSurface)(JNIEnv* env, jclass, jlong handle, jobject surface) {
  if (auto* s = From(handle)) {
    s->Surface(env, surface);
    if (surface && s->controller && !s->stopping)
      MiniRtcRequestVideoKeyFrame(s->controller, MakeDisplayStreamId(s->display.load()).c_str());
  }
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nVerifySignaling)(JNIEnv*, jclass, jlong handle) {
  auto* session = From(handle);
  if (session->identity) MiniRtcVerifySignal(session->identity);
  if (session->controller && session->remote.find(':') == std::string::npos)
    MiniRtcVerifySignal(session->controller);
}

extern "C" JNIEXPORT void JNICALL JNI_METHOD(nDestroy)(JNIEnv*, jclass, jlong handle) { delete From(handle); }
