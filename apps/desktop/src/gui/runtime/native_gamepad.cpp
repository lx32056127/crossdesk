#include "runtime/desktop_gamepad.h"
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#include <algorithm>
#include <atomic>
#ifdef _WIN32
#include <windows.h>
#include <ViGEm/Client.h>
#endif

namespace crossdesk {
namespace {
class Devices final : public GamepadDevices {
 public:
  ~Devices() override {
    CloseInput(); DestroyTarget();
#ifdef _WIN32
    if (bus_) { vigem_disconnect(bus_); vigem_free(bus_); }
#endif
    if (initialized_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
  }
  std::vector<Device> Inputs() override {
    if (!initialized_) initialized_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    std::vector<Device> result;
    if (!initialized_) return result;
    int count = 0;
    auto* ids = SDL_GetGamepads(&count);
    for (int i = 0; ids && i < count; ++i) {
      const auto* name = SDL_GetGamepadNameForID(ids[i]);
      if (name) result.push_back({ids[i], name});
    }
    SDL_free(ids); return result;
  }
  bool OpenInput(uint32_t id) override {
    CloseInput();
    const auto devices = Inputs();
    if (std::none_of(devices.begin(), devices.end(), [&](const auto& item) { return item.id == id; })) return false;
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    input_ = SDL_OpenGamepad(id);
    return input_ != nullptr;
  }
  std::optional<GamepadReport> Poll() override {
    if (!input_) return std::nullopt;
    SDL_UpdateGamepads();
    if (!SDL_GamepadConnected(input_)) return std::nullopt;
    GamepadReport report;
    // SDL uses physical positions; XUSB uses Xbox button bit masks.
    constexpr std::pair<SDL_GamepadButton, uint16_t> buttons[] = {
      {SDL_GAMEPAD_BUTTON_DPAD_UP, 0x0001}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, 0x0002},
      {SDL_GAMEPAD_BUTTON_DPAD_LEFT, 0x0004}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, 0x0008},
      {SDL_GAMEPAD_BUTTON_START, 0x0010}, {SDL_GAMEPAD_BUTTON_BACK, 0x0020},
      {SDL_GAMEPAD_BUTTON_LEFT_STICK, 0x0040}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, 0x0080},
      {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, 0x0100}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, 0x0200},
      {SDL_GAMEPAD_BUTTON_GUIDE, 0x0400}, {SDL_GAMEPAD_BUTTON_SOUTH, 0x1000},
      {SDL_GAMEPAD_BUTTON_EAST, 0x2000}, {SDL_GAMEPAD_BUTTON_WEST, 0x4000}, {SDL_GAMEPAD_BUTTON_NORTH, 0x8000}};
    for (const auto& [button, mask] : buttons) if (SDL_GetGamepadButton(input_, button)) report.buttons |= mask;
    const auto axis = [&](SDL_GamepadAxis axis) { return SDL_GetGamepadAxis(input_, axis); };
    const auto invert = [](int value) { return static_cast<int16_t>(std::clamp(-value, -32768, 32767)); };
    report.left_x = axis(SDL_GAMEPAD_AXIS_LEFTX); report.left_y = invert(axis(SDL_GAMEPAD_AXIS_LEFTY));
    report.right_x = axis(SDL_GAMEPAD_AXIS_RIGHTX); report.right_y = invert(axis(SDL_GAMEPAD_AXIS_RIGHTY));
    report.left_trigger = static_cast<uint8_t>(std::max(0, int(axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER))) * 255 / 32767);
    report.right_trigger = static_cast<uint8_t>(std::max(0, int(axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER))) * 255 / 32767);
    return report;
  }
  void Rumble(GamepadRumble rumble) override {
    if (input_) SDL_RumbleGamepad(input_, uint16_t(rumble.large_motor) * 257, uint16_t(rumble.small_motor) * 257, 250);
  }
  void CloseInput() override {
    if (input_) { Rumble({}); SDL_CloseGamepad(input_); input_ = nullptr; }
  }
  bool Available() override {
#ifdef _WIN32
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || session == 0) return false;
    if (bus_) return true;
    auto* bus = vigem_alloc();
    if (!bus) return false;
    if (!VIGEM_SUCCESS(vigem_connect(bus))) { vigem_free(bus); return false; }
    bus_ = bus; return true;
#else
    return false;
#endif
  }
  bool CreateTarget() override {
#ifdef _WIN32
    DestroyTarget();
    if (!Available()) return false;
    target_ = vigem_target_x360_alloc();
    if (!target_) return false;
    if (!VIGEM_SUCCESS(vigem_target_add(bus_, target_))) { DestroyTarget(); return false; }
    if (!VIGEM_SUCCESS(vigem_target_x360_register_notification(bus_, target_, OnRumble, this))) {
      DestroyTarget(); return false;
    }
    if (UpdateTarget({})) return true;
    DestroyTarget(); return false;
#else
    return false;
#endif
  }
  bool UpdateTarget(const GamepadReport& report) override {
#ifdef _WIN32
    if (!target_) return false;
    const XUSB_REPORT native{report.buttons, report.left_trigger, report.right_trigger,
        report.left_x, report.left_y, report.right_x, report.right_y};
    return VIGEM_SUCCESS(vigem_target_x360_update(bus_, target_, native));
#else
    return false;
#endif
  }
  GamepadRumble Feedback() override {
    const auto value = feedback_.load(std::memory_order_relaxed);
    return {static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
  }
  void DestroyTarget() override {
#ifdef _WIN32
    if (target_) {
      UpdateTarget({});
      vigem_target_x360_unregister_notification(target_);
      vigem_target_remove(bus_, target_);
      vigem_target_free(target_); target_ = nullptr;
    }
#endif
    feedback_.store(0, std::memory_order_relaxed);
  }
 private:
  bool initialized_ = false;
  SDL_Gamepad* input_ = nullptr;
  std::atomic<uint16_t> feedback_{0};
#ifdef _WIN32
  PVIGEM_CLIENT bus_ = nullptr;
  PVIGEM_TARGET target_ = nullptr;
  static void CALLBACK OnRumble(PVIGEM_CLIENT, PVIGEM_TARGET, UCHAR large_motor, UCHAR small_motor, UCHAR, LPVOID data) {
    static_cast<Devices*>(data)->feedback_.store((uint16_t(large_motor) << 8) | small_motor, std::memory_order_relaxed);
  }
#endif
};
}
std::unique_ptr<GamepadDevices> CreateGamepadDevices() { return std::make_unique<Devices>(); }
}  // namespace crossdesk
