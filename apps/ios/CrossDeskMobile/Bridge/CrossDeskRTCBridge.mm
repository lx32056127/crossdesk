#import "CrossDeskRTCBridge.h"

#import <CoreMedia/CoreMedia.h>
#import <Security/Security.h>
#import <UIKit/UIKit.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <display_stream_id.h>
#include <app_version.h>
#include <file_transfer_format.h>
#include "../../../../libs/controller/include/file_transfer_core.h"
#include <remote_action.h>
#include <clipboard_policy.h>
#include <stream_names.h>
#include "minirtc.h"
#include "runtime/desktop_power_control.h"
#include "runtime/desktop_microphone.h"
#include "runtime/desktop_gamepad.h"
#include "../../../../libs/controller/include/mobile_game_input.h"
#include "../../../../libs/controller/include/mobile_controller_protocol.h"
#include "../../../../libs/controller/include/mobile_terminal_controller.h"
#include "../../../../libs/controller/include/mobile_device_trust.h"
#include "../../../../libs/controller/include/mobile_direct_connection.h"
#include "../../../../libs/controller/include/history_server_endpoint.h"

namespace {

using crossdesk::mobile_controller::DeviceTrustIdentity;
using crossdesk::mobile_controller::DirectConnection;

using crossdesk::ControlType;
using crossdesk::KeyFlag;
using crossdesk::MouseFlag;
using crossdesk::RemoteAction;
using crossdesk::ServiceCommandFlag;
using crossdesk::kAudioStream;
using crossdesk::kClipboardStream;
using crossdesk::kControlStream;
using crossdesk::kDataStream;
using crossdesk::kFileChunkSize;
using crossdesk::kFileFeedbackStream;
using crossdesk::kFileStream;
using crossdesk::kKeyboardStream;
using crossdesk::kMaxClipboardBytes;
using crossdesk::kMouseStream;

enum class PeerRole { Identity, Controller };

struct CallbackContext {
  __weak CrossDeskRTCBridge *owner = nil;
  PeerRole role = PeerRole::Identity;
  DirectConnection *direct = nullptr;
  uint64_t generation = 0;
};

struct PresenceRequest {
  uint64_t generation;
  bool subscription;
};

class IosMicrophone final : public crossdesk::MicrophoneDevices {
 public:
  explicit IosMicrophone(CrossDeskRTCBridge *owner) : owner_(owner) {}
  std::vector<Device> Inputs() override { return {{1, "iOS microphone"}}; }
  std::vector<Device> CableOutputs() override { return {}; }
  bool Capture(uint32_t input) override {
    id<CrossDeskMicrophoneSource> source = owner_.microphoneSource;
    return input == 1 && source && [source startCapture];
  }
  void StopCapture() override { [owner_.microphoneSource stopCapture]; }
  size_t Read(char* output, size_t size) override {
    if (!output || size != 960) return 0;
    NSData *pcm = [owner_.microphoneSource readCapture];
    if (pcm.length != size) return 0;
    std::memcpy(output, pcm.bytes, size);
    return size;
  }
  bool Play(uint32_t) override { return false; }
  bool Push(const char*, size_t) override { return false; }
  void StopPlayback() override {}
 private:
  __weak CrossDeskRTCBridge *owner_;
};

class IosGamepad final : public crossdesk::GamepadDevices {
 public:
  explicit IosGamepad(CrossDeskRTCBridge *owner) : owner_(owner) {}
  std::vector<Device> Inputs() override { return {}; }
  bool OpenInput(uint32_t id) override { return [owner_.gamepadSource openGamepad:id]; }
  void CloseInput() override { [owner_.gamepadSource closeGamepad]; }
  std::optional<crossdesk::GamepadReport> Poll() override {
    NSArray<NSNumber *> *values = [owner_.gamepadSource pollGamepad];
    if (values.count != 7) return {};
    int64_t data[7]{};
    for (size_t i = 0; i < 7; ++i) data[i] = values[i].longLongValue;
    if (data[0] < 0 || data[0] > 65535 || data[1] < 0 || data[1] > 255 || data[2] < 0 || data[2] > 255) return {};
    for (size_t i = 3; i < 7; ++i) if (data[i] < INT16_MIN || data[i] > INT16_MAX) return {};
    return crossdesk::GamepadReport{uint16_t(data[0]), uint8_t(data[1]), uint8_t(data[2]),
        int16_t(data[3]), int16_t(data[4]), int16_t(data[5]), int16_t(data[6])};
  }
  void Rumble(crossdesk::GamepadRumble value) override {
    [owner_.gamepadSource rumbleGamepad:value.large_motor small:value.small_motor];
  }
  bool Available() override { return false; }
  bool CreateTarget() override { return false; }
  bool UpdateTarget(const crossdesk::GamepadReport&) override { return false; }
  crossdesk::GamepadRumble Feedback() override { return {}; }
  void DestroyTarget() override {}
 private:
  __weak CrossDeskRTCBridge *owner_;
};

struct RTCState {
  // Controller only. No local power executor is linked into the iOS app.
  crossdesk::DesktopPowerControl power{false, {}};
  crossdesk::DesktopTcpForward tcp_forward;
  std::unique_ptr<crossdesk::DesktopMicrophone> microphone;
  std::atomic<uint64_t> microphone_request_epoch{1};
  std::string last_microphone_status;
  std::unique_ptr<crossdesk::DesktopGamepad> gamepad;
  std::atomic<uint64_t> gamepad_request_epoch{1};
  std::string last_gamepad_status;
  crossdesk::DesktopTerminal terminal{std::make_unique<crossdesk::mobile_controller::NoTerminalProcesses>()};
  std::atomic<bool> terminal_visible{false};
  std::atomic<uint64_t> terminal_ui_epoch{1};
  uint64_t terminal_selected = 0, terminal_revision = 0;
  std::string last_terminal_status, terminal_error;
  bool tools_connected = false, tools_secure = false;
  std::atomic<uint64_t> tools_epoch{1};
  std::atomic<bool> tools_foreground{false};
  std::atomic<uint64_t> tools_foreground_epoch{1};
  std::string last_power_status;
  std::string last_tcp_status, tcp_error;
  int tools_timer_ms = 200;
  crossdesk::DesktopPowerControl::Link PowerLink() const {
    return {pending_remote_id, "ios-power-" + std::to_string(tools_epoch.load()), false};
  }
  bool ToolsReady() const { return controller_peer && tools_connected && tools_secure; }
  crossdesk::DesktopPowerControl::Send PowerSend() {
    return [this](const auto& link, std::string_view bytes) {
      return link == PowerLink() && ToolsReady() &&
          MiniRtcSendReliableDataFrame(controller_peer, bytes.data(), bytes.size(), kControlStream) == 0;
    };
  }
  crossdesk::DesktopTcpForward::Link TcpLink() const {
    return {pending_remote_id, "ios-tcp-" + std::to_string(tools_epoch.load()), false};
  }
  crossdesk::DesktopTcpForward::Send TcpSend() {
    return [this](const auto& link, std::string_view bytes) {
      return link == TcpLink() && ToolsReady() &&
          MiniRtcSendReliableDataFrame(controller_peer, bytes.data(), bytes.size(), kControlStream) == 0;
    };
  }
  crossdesk::DesktopTerminal::Link TerminalLink() const {
    return {pending_remote_id, "ios-terminal-" + std::to_string(tools_epoch.load()), false};
  }
  crossdesk::DesktopTerminal::Send TerminalSend() {
    return [this](const auto& link, std::string_view bytes) {
      return link == TerminalLink() && ToolsReady() &&
          MiniRtcSendReliableDataFrame(controller_peer, bytes.data(), bytes.size(), crossdesk::kTerminalStream) == 0;
    };
  }
  crossdesk::DesktopMicrophone::Link MicrophoneLink() const {
    return {pending_remote_id, "ios-microphone-" + std::to_string(tools_epoch.load()), false};
  }
  crossdesk::DesktopMicrophone::Send MicrophoneControl() {
    return [this](const auto& link, std::string_view bytes) {
      return link == MicrophoneLink() && ToolsReady() &&
          MiniRtcSendReliableDataFrame(controller_peer, bytes.data(), bytes.size(), kControlStream) == 0;
    };
  }
  crossdesk::DesktopMicrophone::Send MicrophoneAudio() {
    return [this](const auto& link, std::string_view pcm) {
      if (link != MicrophoneLink() || !ToolsReady() || !tools_foreground.load() || pcm.size() != 960) return false;
      MiniRtcAudioFrame frame{};
      frame.data = pcm.data(); frame.size = pcm.size();
      frame.captured_timestamp = MiniRtcGetSystemTimeMicros(controller_peer);
      return MiniRtcSendAudioFrame(controller_peer, &frame, crossdesk::kMicrophoneAudioStream) == 0;
    };
  }
  crossdesk::DesktopGamepad::Link GamepadLink() const {
    return {pending_remote_id, "ios-gamepad-" + std::to_string(tools_epoch.load()), false};
  }
  crossdesk::DesktopGamepad::Send GamepadControl() {
    return [this](const auto& link, std::string_view bytes) {
      return link == GamepadLink() && ToolsReady() &&
          MiniRtcSendReliableDataFrame(controller_peer, bytes.data(), bytes.size(), kControlStream) == 0;
    };
  }
  crossdesk::DesktopGamepad::Send GamepadInput() {
    return [this](const auto& link, std::string_view bytes) {
      return link == GamepadLink() && ToolsReady() && tools_foreground.load() &&
          MiniRtcSendDataFrame(controller_peer, bytes.data(), bytes.size(), crossdesk::kGamepadStream) == 0;
    };
  }
  crossdesk::ClipboardPolicyState clipboard_policy;
  crossdesk::mobile_controller::GameInput game;
  crossdesk::mobile_controller::GamePointer game_pointer;
  void GameEvent(crossdesk::mobile_controller::GameControl control, float x = 0,
                 float y = 0, int binding = 0) {
    game.Update(control, x, y, binding, game_pointer, [this](RemoteAction& action) {
      if (!controller_peer) return;
      if (action.type == ControlType::mouse && !action.m.relative) action.cursor_feedback = true;
      const auto bytes = action.to_json();
      MiniRtcSendReliableDataFrame(controller_peer, bytes.data(), bytes.size(),
                                   action.type == ControlType::mouse ? kMouseStream : kKeyboardStream);
    });
  }
  DirectConnection direct;
  std::unique_ptr<DeviceTrustIdentity> trust;
  MiniRtcPeerPtr *identity_peer = nullptr;
  MiniRtcPeerPtr *controller_peer = nullptr;
  CallbackContext identity_context;
  CallbackContext controller_context;
  std::string signal_host;
  int signal_port = 0;
  MiniRtcVideoDegradationPreference video_adaptation_policy =
      MiniRtcVideoDegradationPreference::MaintainResolution;
  bool identity_ready = false;
  std::deque<PresenceRequest> presence_requests;
  bool identity_recovery_attempted = false;
  std::string identity_with_password;
  std::string identity_base;
  std::string controller_login;
  std::string pending_remote_id;
  std::vector<crossdesk::DisplayResolutionPreference> preferred_display_resolutions;
  uint64_t pending_controller_generation = 0;
  std::string pending_password, expected_host_key;
  bool using_saved_password = false;
  std::string transmission_id;
  std::string log_path;
  std::unique_ptr<crossdesk::file_transfer::Session> files;
};

char kRTCQueueSpecificKey;

bool IsReusableIdentity(const std::string &identity) {
  const size_t separator = identity.find('@');
  return separator != std::string::npos && separator > 0 &&
         separator + 1 < identity.size();
}

std::string ProvisionedIdentityCredential(const std::string &received,
                                          const std::string &current) {
  // A successful re-login can acknowledge the ID without echoing its password.
  // Retain the credential used to authenticate that same ID.
  if (!IsReusableIdentity(received) && IsReusableIdentity(current) &&
      current.substr(0, current.find('@')) == received) return current;
  return received;
}

NSString *IdentityCredentialAccount(NSString *host, NSInteger port) {
  // Preserve the old server-scoped key so upgrades retain the same identity.
  return [NSString stringWithFormat:@"CrossDeskIdentity.%@.%ld", host, (long)port];
}

NSMutableDictionary *IdentityCredentialQuery(NSString *account) {
  return [@{
    (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: @"cn.crossdesk.mobile.signaling-identity",
    (__bridge id)kSecAttrAccount: account,
    (__bridge id)kSecAttrSynchronizable: @NO,
  } mutableCopy];
}

bool IsReusableIdentityValue(NSString *value) {
  return [value isKindOfClass:NSString.class] && value.UTF8String &&
         IsReusableIdentity(std::string(value.UTF8String));
}

OSStatus SaveIdentityCredential(NSString *account, NSString *value) {
  if (!IsReusableIdentityValue(value)) return errSecParam;
  NSMutableDictionary *query = IdentityCredentialQuery(account);
  NSDictionary *attributes = @{
    (__bridge id)kSecValueData: [value dataUsingEncoding:NSUTF8StringEncoding],
    (__bridge id)kSecAttrAccessible:
        (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly,
  };
  // Update in place: deleting first could lose a valid credential on failure.
  OSStatus status = SecItemUpdate((__bridge CFDictionaryRef)query,
                                  (__bridge CFDictionaryRef)attributes);
  if (status == errSecItemNotFound) {
    NSMutableDictionary *item = [query mutableCopy];
    [item addEntriesFromDictionary:attributes];
    status = SecItemAdd((__bridge CFDictionaryRef)item, nullptr);
    if (status == errSecDuplicateItem) {
      status = SecItemUpdate((__bridge CFDictionaryRef)query,
                             (__bridge CFDictionaryRef)attributes);
    }
  }
  if (status == errSecSuccess) {
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:account];
  }
  return status;
}

OSStatus LoadIdentityCredential(NSString *account, NSString **value) {
  *value = nil;
  NSMutableDictionary *query = IdentityCredentialQuery(account);
  query[(__bridge id)kSecReturnData] = @YES;
  query[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
  CFTypeRef result = nullptr;
  OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
  id object = CFBridgingRelease(result);
  NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
  if (status == errSecSuccess) {
    NSString *stored = [object isKindOfClass:NSData.class]
        ? [[NSString alloc] initWithData:object encoding:NSUTF8StringEncoding] : nil;
    if (!IsReusableIdentityValue(stored)) return errSecDecode;
    *value = stored;
    // A Keychain value wins over a stale copy left by an interrupted migration.
    [defaults removeObjectForKey:account];
    return errSecSuccess;
  }
  if (status != errSecItemNotFound) return status;

  NSString *legacy = [defaults objectForKey:account];
  if (!legacy) return errSecItemNotFound;
  if (!IsReusableIdentityValue(legacy)) {
    // Older passwordless IDs cannot authenticate on a subsequent app launch.
    [defaults removeObjectForKey:account];
    return errSecItemNotFound;
  }
  status = SaveIdentityCredential(account, legacy);
  if (status == errSecSuccess) *value = legacy;
  return status;
}

OSStatus MigrateLegacyIdentityCredentials() {
  OSStatus first_error = errSecSuccess;
  for (NSString *key in NSUserDefaults.standardUserDefaults.dictionaryRepresentation) {
    if (![key hasPrefix:@"CrossDeskIdentity."]) continue;
    NSString *unused = nil;
    OSStatus status = LoadIdentityCredential(key, &unused);
    if (status != errSecSuccess && status != errSecItemNotFound &&
        first_error == errSecSuccess) first_error = status;
  }
  return first_error;
}

OSStatus RemoveIdentityCredential(NSString *account) {
  OSStatus status = SecItemDelete((__bridge CFDictionaryRef)IdentityCredentialQuery(account));
  if (status == errSecSuccess || status == errSecItemNotFound) {
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:account];
    return errSecSuccess;
  }
  return status;
}

std::unique_ptr<DeviceTrustIdentity> LoadDeviceTrustIdentity() {
  // Pairing export and all bridges share one installation-wide Keychain item.
  static std::mutex mutex;
  std::lock_guard<std::mutex> lock(mutex);
  NSDictionary *query = @{
    (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: @"cn.crossdesk.mobile.device-trust",
    (__bridge id)kSecAttrAccount: @"v1",
    (__bridge id)kSecAttrSynchronizable: @NO,
  };
  for (int attempt = 0; attempt < 2; ++attempt) {
    NSMutableDictionary *read = [query mutableCopy];
    read[(__bridge id)kSecReturnData] = @YES;
    read[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
    CFTypeRef result = nullptr;
    OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)read, &result);
    id object = CFBridgingRelease(result);
    std::string seed;
    struct Clean { std::string& value; ~Clean() { DeviceTrustIdentity::ClearSecret(value); } } clean{seed};
    if (status == errSecSuccess && [object isKindOfClass:NSData.class]) {
      NSData *data = object;
      seed.assign(static_cast<const char *>(data.bytes), data.length);
    } else if (status == errSecItemNotFound &&
        ![NSUserDefaults.standardUserDefaults boolForKey:@"CrossDeskDeviceTrustInitialized.v1"]) {
      seed = DeviceTrustIdentity::GeneratePrivateKey();
      NSMutableDictionary *item = [query mutableCopy];
      item[(__bridge id)kSecValueData] = [NSData dataWithBytes:seed.data() length:seed.size()];
      item[(__bridge id)kSecAttrAccessible] = (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly;
      status = SecItemAdd((__bridge CFDictionaryRef)item, nullptr);
      if (status == errSecDuplicateItem) continue;
      if (status != errSecSuccess) throw std::runtime_error("Device signing identity save failed");
    } else {
      throw std::runtime_error("Device signing identity unavailable");
    }
    auto identity = std::make_unique<DeviceTrustIdentity>(seed);
    [NSUserDefaults.standardUserDefaults setBool:YES forKey:@"CrossDeskDeviceTrustInitialized.v1"];
    return identity;
  }
  throw std::runtime_error("Device signing identity unavailable");
}

void CopyCString(char *destination, size_t capacity,
                 const std::string &source) {
  if (!destination || capacity == 0) return;
  std::strncpy(destination, source.c_str(), capacity - 1);
  destination[capacity - 1] = '\0';
}

std::string BaseIdentity(const std::string &identity) {
  const size_t separator = identity.find('@');
  return separator == std::string::npos ? identity
                                        : identity.substr(0, separator);
}

std::string MouseJSON(float x, float y, int wheel, int flag) {
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.cursor_feedback = true;
  action.m = {std::clamp(x, 0.0f, 1.0f), std::clamp(y, 0.0f, 1.0f),
              wheel, static_cast<MouseFlag>(flag)};
  return action.to_json();
}

std::string KeyJSON(NSUInteger key_code, bool is_down) {
  RemoteAction action{};
  action.type = ControlType::keyboard;
  action.k = {static_cast<std::size_t>(key_code), 0, false,
              is_down ? KeyFlag::key_down : KeyFlag::key_up};
  return action.to_json();
}

struct KeyMapping {
  NSUInteger key_code = 0;
  bool shift = false;
  bool valid = false;
};

KeyMapping MapASCII(unsigned char character) {
  if (character >= 'a' && character <= 'z') {
    return {static_cast<NSUInteger>(character - 'a' + 'A'), false, true};
  }
  if (character >= 'A' && character <= 'Z') {
    return {static_cast<NSUInteger>(character), true, true};
  }
  if (character >= '0' && character <= '9') {
    return {static_cast<NSUInteger>(character), false, true};
  }
  switch (character) {
    case ' ': return {0x20, false, true};
    case '\n': return {0x0D, false, true};
    case '\t': return {0x09, false, true};
    case '-': return {0xBD, false, true};
    case '_': return {0xBD, true, true};
    case '=': return {0xBB, false, true};
    case '+': return {0xBB, true, true};
    case '[': return {0xDB, false, true};
    case '{': return {0xDB, true, true};
    case ']': return {0xDD, false, true};
    case '}': return {0xDD, true, true};
    case '\\': return {0xDC, false, true};
    case '|': return {0xDC, true, true};
    case ';': return {0xBA, false, true};
    case ':': return {0xBA, true, true};
    case '\'': return {0xDE, false, true};
    case '"': return {0xDE, true, true};
    case ',': return {0xBC, false, true};
    case '<': return {0xBC, true, true};
    case '.': return {0xBE, false, true};
    case '>': return {0xBE, true, true};
    case '/': return {0xBF, false, true};
    case '?': return {0xBF, true, true};
    case '`': return {0xC0, false, true};
    case '~': return {0xC0, true, true};
    case '!': return {'1', true, true};
    case '@': return {'2', true, true};
    case '#': return {'3', true, true};
    case '$': return {'4', true, true};
    case '%': return {'5', true, true};
    case '^': return {'6', true, true};
    case '&': return {'7', true, true};
    case '*': return {'8', true, true};
    case '(': return {'9', true, true};
    case ')': return {'0', true, true};
    default: return {};
  }
}

void DispatchMain(dispatch_block_t block) {
  if ([NSThread isMainThread]) {
    block();
  } else {
    dispatch_async(dispatch_get_main_queue(), block);
  }
}

}  // namespace

@interface CrossDeskRTCBridge ()
- (void)handleSignalState:(CrossDeskSignalState)state
                     role:(PeerRole)role
               generation:(uint64_t)generation;
- (void)handleSignalMessage:(const char *)message
                       size:(size_t)size
                       role:(PeerRole)role
                 generation:(uint64_t)generation;
- (void)handleProvisionedIdentity:(const std::string &)identity
                       generation:(uint64_t)generation;
- (void)handleConnectionState:(CrossDeskConnectionState)state
                      remoteID:(const std::string &)remoteID
                    generation:(uint64_t)generation;
- (void)handleConnectionState:(CrossDeskConnectionState)state
                     remoteID:(const std::string &)remoteID
                   generation:(uint64_t)generation
                       detail:(NSString *)detail;
- (BOOL)isControllerGenerationActive:(uint64_t)generation;
- (BOOL)isControllerGenerationCurrent:(uint64_t)generation;
- (void)handleVideoFrame:(const MiniRtcVideoFrame *)frame
                sourceID:(const char *)sourceID
            sourceIDSize:(size_t)sourceIDSize;
- (void)enqueueVideoPixelBuffer:(CVPixelBufferRef)pixelBuffer
                           width:(NSInteger)width
                          height:(NSInteger)height
                   captureUptime:(NSTimeInterval)captureUptime;
- (void)resetVideoDelivery;
- (void)notifyVideoSettings:(crossdesk::VideoSettings)settings
                generation:(uint64_t)generation;
- (void)handleAudio:(const char *)data size:(size_t)size generation:(uint64_t)generation;
- (void)handleData:(const char *)data
              size:(size_t)size
          sourceID:(const char *)sourceID
      sourceIDSize:(size_t)sourceIDSize
        generation:(uint64_t)generation;
- (void)handleStats:(const MiniRtcNetTrafficStats *)stats
               mode:(MiniRtcTraversalMode)mode
         generation:(uint64_t)generation;
- (void)sendMessage:(const std::string &)message
            reliable:(BOOL)reliable
              stream:(const char *)stream;
- (void)tickRemoteTools;
- (BOOL)ensureFileSession:(uint64_t)generation;
- (void)releaseFileAccess;
- (void)createIdentityPeer;
- (void)createControllerPeer;
- (void)destroyIdentityPeer;
- (void)reportIdentityStorageStatus:(OSStatus)status;
- (void)destroyControllerPeer;
@end

namespace {

void OnVideoFrame(const MiniRtcVideoFrame *frame, const char *, size_t,
                  const char *source_id, size_t source_id_size,
                  void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner && context->role == PeerRole::Controller && frame &&
      [owner isControllerGenerationActive:context->generation]) {
    [owner handleVideoFrame:frame
                   sourceID:source_id
               sourceIDSize:source_id_size];
  }
}

void OnAudioBuffer(const char *data, size_t size, const char *, size_t,
                   const char *source, size_t source_size, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner && context->role == PeerRole::Controller && data && size > 0 &&
      crossdesk::mobile_controller::IsPlaybackStream(source, source_size) &&
      [owner isControllerGenerationActive:context->generation]) {
    [owner handleAudio:data size:size generation:context->generation];
  }
}

void OnDataBuffer(const char *data, size_t size, const char *, size_t,
                  const char *source_id, size_t source_id_size,
                  void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner && context->role == PeerRole::Controller &&
      [owner isControllerGenerationActive:context->generation]) {
    [owner handleData:data
                 size:size
             sourceID:source_id
         sourceIDSize:source_id_size
           generation:context->generation];
  }
}

void OnSignalState(MiniRtcSignalStatus status, const char *, size_t, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner &&
      (context->role == PeerRole::Identity ||
       [owner isControllerGenerationActive:context->generation])) {
    [owner handleSignalState:static_cast<CrossDeskSignalState>(status)
                        role:context->role
                  generation:context->generation];
  }
}

void OnSignalMessage(const char *message, size_t size, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner && message && size > 0) {
    [owner handleSignalMessage:message size:size role:context->role
                     generation:context->generation];
  }
}

void OnConnectionState(MiniRtcConnectionStatus status, const char *remote_id,
                       size_t remote_id_size, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (!owner || context->role != PeerRole::Controller ||
      ![owner isControllerGenerationActive:context->generation]) {
    return;
  }
  if (context->direct && context->direct->Status(status)) return;
  const std::string identifier(remote_id ? remote_id : "", remote_id_size);
  [owner handleConnectionState:static_cast<CrossDeskConnectionState>(status)
                       remoteID:identifier
                     generation:context->generation];
}

void OnNetworkStats(const char *peer_id, size_t peer_id_size,
                    MiniRtcTraversalMode mode, const MiniRtcNetTrafficStats *stats,
                    const char *, size_t, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (!owner) return;
  if (context->role == PeerRole::Identity && mode == MiniRtcTraversalMode::MiniRtcTraversalUnknown &&
      peer_id && peer_id_size > 0) {
    [owner handleProvisionedIdentity:std::string(peer_id, peer_id_size)
                           generation:context->generation];
  } else if (context->role == PeerRole::Controller && stats &&
             [owner isControllerGenerationActive:context->generation]) {
    [owner handleStats:stats mode:mode generation:context->generation];
  }
}

MiniRtcParams MakeParams(const RTCState &state, const std::string &user_id,
                  CallbackContext *context) {
  MiniRtcParams params{};
  params.use_cfg_file = false;
  CopyCString(params.signal_server_ip, sizeof(params.signal_server_ip),
              state.signal_host);
  params.signal_server_port = state.signal_port;
  CopyCString(params.log_path, sizeof(params.log_path), state.log_path);
  // iOS H.264 is provided exclusively by VideoToolbox.
  params.hardware_acceleration = true;
  params.native_video_output = true;
  params.av1_encoding = false;
  params.turn_mode = MiniRtcTurnMode::MiniRtcTurnAutoUdpTcp;
  params.enable_srtp = true;
  params.video_content_type = MiniRtcVideoContentType::ScreenContent;
  params.video_quality = MiniRtcVideoQuality::MiniRtcVideoQualityHigh;
  params.video_frame_rate = 60;
  params.video_degradation_preference = state.video_adaptation_policy;
  params.on_receive_video_buffer = nullptr;
  params.on_receive_audio_buffer = OnAudioBuffer;
  params.on_receive_data_buffer = OnDataBuffer;
  params.on_receive_video_frame = OnVideoFrame;
  params.on_signal_status = OnSignalState;
  params.on_signal_message = OnSignalMessage;
  params.on_connection_status = OnConnectionState;
  params.on_net_status_report = OnNetworkStats;
  params.user_id = user_id.c_str();
  params.user_data = context;
  return params;
}

}  // namespace

@implementation CrossDeskRTCBridge {
  std::unique_ptr<RTCState> _state;
  dispatch_queue_t _rtcQueue;
  dispatch_source_t _toolsTimer;
  CVPixelBufferPoolRef _videoPool;
  size_t _videoPoolWidth;
  size_t _videoPoolHeight;
  std::mutex _videoPoolMutex;
  std::mutex _pendingVideoMutex;
  CVPixelBufferRef _pendingVideoBuffer;
  NSInteger _pendingVideoWidth;
  NSInteger _pendingVideoHeight;
  NSTimeInterval _pendingVideoCaptureUptime;
  bool _videoDeliveryScheduled;
  uint64_t _videoDeliveryGeneration;
  NSURL *_fileAccessURL;
  BOOL _fileAccessScoped;
  uint64_t _fileSessionGeneration;
  std::atomic<size_t> _fileQueuedPackets;
  std::atomic<int> _selectedDisplay;
  std::atomic<uint64_t> _receivedVideoFrames;
  std::atomic<uint64_t> _controllerGenerationCounter;
  std::atomic<uint64_t> _activeControllerGeneration;
  std::atomic<uint64_t> _identityGeneration;
  std::atomic<uint64_t> _signalGeneration;
  std::atomic<uint64_t> _presenceGeneration;
  std::atomic<uint64_t> _networkingGeneration;
}

+ (NSString *)gameLayout:(NSString *)request {
  return [NSString stringWithUTF8String:crossdesk::mobile_controller::UpdateGameLayout(request.UTF8String ?: "").c_str()];
}

+ (NSString *)historyEndpoint:(NSString *)host port:(NSInteger)port {
  const auto endpoint = crossdesk::HistoryServerEndpoint(host.UTF8String ?: "", static_cast<int>(port));
  return [NSString stringWithUTF8String:endpoint.c_str()];
}

+ (BOOL)isDomainEndpoint:(NSString *)input {
  return DirectConnection::IsDomain(
      std::string(input.UTF8String ?: "", [input lengthOfBytesUsingEncoding:NSUTF8StringEncoding]));
}
+ (nullable NSString *)directEndpoint:(NSString *)input {
  const auto endpoint = DirectConnection::Endpoint(
      std::string(input.UTF8String ?: "", [input lengthOfBytesUsingEncoding:NSUTF8StringEncoding]));
  return endpoint.empty() ? nil : [NSString stringWithUTF8String:endpoint.c_str()];
}

+ (nullable NSDictionary<NSString *, NSString *> *)deviceTrustInfoForDeviceID:(NSString *)deviceID {
  try {
    auto trust = LoadDeviceTrustIdentity();
    auto pairing = trust->PairingInfo(BaseIdentity(deviceID.UTF8String ?: ""), "CrossDesk iOS");
    return @{@"pairing": [NSString stringWithUTF8String:pairing.c_str()],
             @"fingerprint": [NSString stringWithUTF8String:trust->Fingerprint().c_str()]};
  } catch (const std::exception&) { return nil; }
}

+ (nullable NSString *)availableUpdateForAppVersion:(NSString *)appVersion
                                       releaseJSON:(NSData *)releaseJSON {
  const auto latest = crossdesk::ParseVersionInfoJSON(std::string_view(
      static_cast<const char *>(releaseJSON.bytes), releaseJSON.length));
  if (!latest) return nil;
  const auto update = crossdesk::AvailableAppUpdate(appVersion.UTF8String ?: "",
                                                   *latest);
  return update ? [NSString stringWithUTF8String:update->c_str()] : nil;
}

- (instancetype)init {
  self = [super init];
  if (self) {
    _state = std::make_unique<RTCState>();
    _state->microphone = std::make_unique<crossdesk::DesktopMicrophone>(std::make_unique<IosMicrophone>(self));
    _state->gamepad = std::make_unique<crossdesk::DesktopGamepad>(std::make_unique<IosGamepad>(self));
    _state->identity_context.owner = self;
    _state->identity_context.role = PeerRole::Identity;
    _state->controller_context.owner = self;
    _state->controller_context.role = PeerRole::Controller;
    _state->controller_context.direct = &_state->direct;
    _rtcQueue = dispatch_queue_create("cn.crossdesk.mobile.minirtc",
                                      DISPATCH_QUEUE_SERIAL);
    dispatch_queue_set_specific(_rtcQueue, &kRTCQueueSpecificKey,
                                _state.get(), nullptr);
    _toolsTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, _rtcQueue);
    __weak CrossDeskRTCBridge *toolsOwner = self;
    dispatch_source_set_timer(_toolsTimer, dispatch_time(DISPATCH_TIME_NOW, 0),
                             200 * NSEC_PER_MSEC, 20 * NSEC_PER_MSEC);
    dispatch_source_set_event_handler(_toolsTimer, ^{ [toolsOwner tickRemoteTools]; });
    dispatch_resume(_toolsTimer);
    _videoPool = nullptr;
    _videoPoolWidth = 0;
    _videoPoolHeight = 0;
    _pendingVideoBuffer = nullptr;
    _pendingVideoWidth = 0;
    _pendingVideoHeight = 0;
    _pendingVideoCaptureUptime = 0;
    _videoDeliveryScheduled = false;
    _videoDeliveryGeneration = 0;
    _selectedDisplay.store(0);
    _receivedVideoFrames.store(0);
    _controllerGenerationCounter.store(0);
    _activeControllerGeneration.store(0);
    _identityGeneration.store(0);
    _signalGeneration.store(0);
    _presenceGeneration.store(0);
    _networkingGeneration.store(0);
    _fileQueuedPackets.store(0);
  }
  return self;
}

- (void)dealloc {
  if (_toolsTimer) dispatch_source_cancel(_toolsTimer);
  _activeControllerGeneration.store(0);
  _state->identity_context.owner = nil;
  _state->controller_context.owner = nil;
  if (dispatch_get_specific(&kRTCQueueSpecificKey) == _state.get()) {
    [self destroyControllerPeer];
    [self destroyIdentityPeer];
  } else {
    dispatch_sync(_rtcQueue, ^{
      [self destroyControllerPeer];
      [self destroyIdentityPeer];
    });
  }
  [self resetVideoDelivery];
  std::lock_guard<std::mutex> lock(_videoPoolMutex);
  if (_videoPool) {
    CVPixelBufferPoolRelease(_videoPool);
    _videoPool = nullptr;
  }
}

- (void)configureWithSignalHost:(NSString *)host
                     signalPort:(NSInteger)signalPort {
  NSString *trimmed = [host stringByTrimmingCharactersInSet:
                                NSCharacterSet.whitespaceAndNewlineCharacterSet];
  const char *host_c_string = trimmed.UTF8String;
  const std::string host_value = host_c_string ? host_c_string : "";
  if (host_value.empty() || signalPort <= 0) return;

  NSString *cache = NSSearchPathForDirectoriesInDomains(
                        NSCachesDirectory, NSUserDomainMask, YES)
                        .firstObject;
  NSString *logDirectory = [cache stringByAppendingPathComponent:
                                     @"CrossDeskMobile/MiniRTC"];
  [[NSFileManager defaultManager] createDirectoryAtPath:logDirectory
                           withIntermediateDirectories:YES
                                            attributes:nil
                                                 error:nil];
  const char *log_c_string = logDirectory.UTF8String;
  const std::string log_path = log_c_string ? log_c_string : "logs";

  const uint64_t networking_generation = _networkingGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (networking_generation != self->_networkingGeneration.load()) return;
    const bool unchanged = self->_state->signal_host == host_value &&
                           self->_state->signal_port == signalPort &&
                           self->_state->identity_peer != nullptr;
    const OSStatus migration_status = MigrateLegacyIdentityCredentials();
    [self reportIdentityStorageStatus:migration_status];
    if (unchanged) {
      if (IsReusableIdentity(self->_state->identity_with_password)) {
        NSString *value = [NSString stringWithUTF8String:self->_state->identity_with_password.c_str()];
        [self reportIdentityStorageStatus:SaveIdentityCredential(
            IdentityCredentialAccount(trimmed, signalPort), value)];
      }
      return;
    }

    [self destroyControllerPeer];
    [self destroyIdentityPeer];
    self->_state->signal_host = host_value;
    self->_state->signal_port = static_cast<int>(signalPort);
    self->_state->log_path = log_path;
    self->_state->identity_ready = false;
    self->_state->identity_recovery_attempted = false;
    self->_state->identity_with_password.clear();
    self->_state->identity_base.clear();

    try {
      self->_state->trust = LoadDeviceTrustIdentity();
    } catch (const std::exception&) {
      [self reportIdentityStorageStatus:errSecDecode];
      [self handleSignalState:CrossDeskSignalStateCredentialUnavailable
                        role:PeerRole::Identity generation:self->_identityGeneration.load()];
      return;
    }

    NSString *cached = nil;
    OSStatus load_status = LoadIdentityCredential(
        IdentityCredentialAccount(trimmed, signalPort), &cached);
    if (load_status == errSecSuccess) {
      self->_state->identity_with_password = cached.UTF8String;
      self->_state->identity_base = BaseIdentity(self->_state->identity_with_password);
    } else if (load_status != errSecItemNotFound) {
      [self reportIdentityStorageStatus:load_status];
      // Locked/unavailable Keychain is not the same as a missing identity.
      [self handleSignalState:CrossDeskSignalStateCredentialUnavailable
                         role:PeerRole::Identity
                   generation:self->_identityGeneration.load()];
      return;
    }
    [self createIdentityPeer];
    if (load_status == errSecSuccess) {
      NSString *identifier = [NSString stringWithUTF8String:self->_state->identity_base.c_str()];
      const uint64_t identity_generation = self->_identityGeneration.load();
      DispatchMain(^{
        if (networking_generation != self->_networkingGeneration.load() ||
            identity_generation != self->_identityGeneration.load()) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didProvisionIdentity:)]) {
          [delegate rtcBridge:self didProvisionIdentity:identifier];
        }
      });
    }
  });
}

- (void)setVideoAdaptationPolicy:(CrossDeskVideoAdaptationPolicy)policy {
  dispatch_async(_rtcQueue, ^{
    switch (policy) {
      case CrossDeskVideoAdaptationPolicyFrameRatePriority:
        self->_state->video_adaptation_policy =
            MiniRtcVideoDegradationPreference::MaintainFrameRate;
        break;
      case CrossDeskVideoAdaptationPolicyBalanced:
        self->_state->video_adaptation_policy =
            MiniRtcVideoDegradationPreference::Balanced;
        break;
      case CrossDeskVideoAdaptationPolicyQualityPriority:
      default:
        self->_state->video_adaptation_policy =
            MiniRtcVideoDegradationPreference::MaintainResolution;
        break;
    }
  });
}

- (void)invalidatePresence {
  _presenceGeneration.fetch_add(1);
}

- (void)sendAnnouncementRequest:(NSData *)request requestID:(NSString *)requestID {
  NSData *payload = [request copy];
  NSString *identifier = [requestID copy];
  const uint64_t generation = _identityGeneration.load();
  const uint64_t signal_generation = _signalGeneration.load();
  const uint64_t networking_generation = _networkingGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_identityGeneration.load() ||
        signal_generation != self->_signalGeneration.load() ||
        networking_generation != self->_networkingGeneration.load()) return;
    if (self->_state->identity_peer && self->_state->identity_ready &&
        !self->_state->identity_base.empty() &&
        MiniRtcSendSignalMessage(self->_state->identity_peer,
                          static_cast<const char *>(payload.bytes), payload.length) == 0) return;
    DispatchMain(^{
      if (generation != self->_identityGeneration.load() ||
          signal_generation != self->_signalGeneration.load() ||
          networking_generation != self->_networkingGeneration.load()) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didFailAnnouncementRequest:)]) {
        [delegate rtcBridge:self didFailAnnouncementRequest:identifier];
      }
    });
  });
}

- (void)sendVideoSettingsWithQuality:(NSInteger)quality
                          frameRate:(NSInteger)frameRate
                         preference:(NSInteger)preference
                          requestID:(uint32_t)requestID {
  if (quality < 0 || quality > 2 || !crossdesk::IsVideoFrameRate(frameRate) ||
      preference < 0 || preference > 2) return;
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    RemoteAction action{};
    action.type = ControlType::video_settings;
    action.vs = {static_cast<int>(quality), static_cast<int>(frameRate),
                 static_cast<int>(preference), requestID, false};
    const auto message = action.to_json();
    if (MiniRtcSendReliableDataFrame(self->_state->controller_peer, message.data(),
                              message.size(), kControlStream) != 0) {
      [self notifyVideoSettings:action.vs generation:generation];
    }
  });
}

- (void)sendVideoSubscriptionWithQuality:(NSInteger)quality
                              frameRate:(NSInteger)frameRate
                             preference:(NSInteger)preference
                            bitrateMbps:(NSInteger)bitrateMbps
                           audioEnabled:(BOOL)audioEnabled
                              requestID:(uint32_t)requestID {
  if (quality < 0 || quality > 2 || !crossdesk::IsVideoFrameRate(frameRate) ||
      preference < 0 || preference > 2 || bitrateMbps < 0 || bitrateMbps > 100 || !requestID) return;
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || !self->_state->controller_peer) return;
    const auto message = crossdesk::mobile_controller::VideoSubscriptionMessage(
        static_cast<int>(quality), static_cast<int>(frameRate), static_cast<int>(preference),
        static_cast<int>(bitrateMbps), audioEnabled, requestID);
    if (MiniRtcSendReliableDataFrame(self->_state->controller_peer, message.data(),
                                    message.size(), kControlStream) != 0) {
      const auto failed = nlohmann::json{{"type", "deskhub_preview_status"}, {"version", 1},
                                        {"request_id", requestID}, {"accepted", false}}.dump();
      NSData *status = [NSData dataWithBytes:failed.data() length:failed.size()];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveVideoSubscription:)])
          [delegate rtcBridge:self didReceiveVideoSubscription:status];
      });
    }
  });
}

- (void)sendDisplayResolution:(NSInteger)displayID
                  displayKey:(NSString *)displayKey
                       width:(NSInteger)width
                      height:(NSInteger)height
                   requestID:(uint32_t)requestID {
  if (displayID < 0 || displayID >= crossdesk::kMaxResolutionDisplays ||
      width <= 0 || width > 32768 || height <= 0 || height > 32768 || !requestID) return;
  NSString *key = [displayKey copy];
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    RemoteAction action{};
    action.type = ControlType::display_resolution;
    action.resolution_change = {int(displayID), key.UTF8String ?: "",
                                {int(width), int(height)}, requestID, false};
    const auto message = action.to_json();
    if (message.empty() || MiniRtcSendReliableDataFrame(self->_state->controller_peer,
            message.data(), message.size(), kControlStream) != 0) {
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didFailDisplayResolutionRequest:)])
          [delegate rtcBridge:self didFailDisplayResolutionRequest:requestID];
      });
    }
  });
}

- (void)notifyVideoSettings:(crossdesk::VideoSettings)settings
                generation:(uint64_t)generation {
  DispatchMain(^{
    if (![self isControllerGenerationActive:generation]) return;
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:
            @selector(rtcBridge:didReceiveVideoSettingsQuality:frameRate:
                                preference:requestID:accepted:)]) {
      [delegate rtcBridge:self
          didReceiveVideoSettingsQuality:settings.quality
                              frameRate:settings.frame_rate
                             preference:settings.preference
                              requestID:settings.request_id
                               accepted:settings.accepted];
    }
  });
}

- (void)requestPresenceForRemoteIDs:(NSArray<NSString *> *)remoteIDs
                         subscribe:(BOOL)subscribe {
  NSArray<NSString *> *owned_ids = [remoteIDs copy];
  const uint64_t generation = _presenceGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_presenceGeneration.load() ||
        !self->_state->identity_peer || !self->_state->identity_ready ||
        self->_state->identity_base.empty()) {
      return;
    }

    NSMutableArray<NSString *> *devices =
        [NSMutableArray arrayWithCapacity:owned_ids.count];
    for (NSString *remote_id in owned_ids) {
      if (![remote_id isKindOfClass:NSString.class]) continue;
      NSString *trimmed = [remote_id
          stringByTrimmingCharactersInSet:
              NSCharacterSet.whitespaceAndNewlineCharacterSet];
      if (trimmed.length > 0) [devices addObject:trimmed];
    }
    NSString *user_id = [NSString
        stringWithUTF8String:self->_state->identity_base.c_str()];
    NSDictionary *request = @{
      @"type" : @"recent_connections_presence",
      @"user_id" : user_id ?: @"",
      @"devices" : devices,
      @"subscribe" : @(subscribe),
    };
    NSData *payload = [NSJSONSerialization dataWithJSONObject:request
                                                      options:0
                                                        error:nil];
    if (!payload) return;
    if (MiniRtcSendSignalMessage(self->_state->identity_peer,
                           static_cast<const char *>(payload.bytes),
                           payload.length) == 0) {
      // Both old and new servers return snapshots in request order. Retain the
      // epoch so a pre-foreground response cannot satisfy a fresh query.
      self->_state->presence_requests.push_back({generation, bool(subscribe)});
    }
  });
}

- (void)connectToRemoteID:(NSString *)remoteID
                 password:(NSString *)password
              expectedKey:(NSString *)expectedKey
                    saved:(BOOL)saved
       displayResolutions:(NSData *)displayResolutions {
  std::vector<crossdesk::DisplayResolutionPreference> preferences;
  if (displayResolutions.length > 0 && displayResolutions.length <= 65536) {
    const auto *bytes = static_cast<const char *>(displayResolutions.bytes);
    crossdesk::ParseDisplayResolutionPreferences(
        std::string(bytes, displayResolutions.length), preferences);
  }
  NSString *cleanID = [remoteID
      stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  NSString *cleanPassword = [password
      stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  const char *identifier_c_string = cleanID.UTF8String;
  const char *password_c_string = cleanPassword.UTF8String;
  const std::string identifier =
      identifier_c_string ? identifier_c_string : "";
  const std::string password_value =
      password_c_string ? password_c_string : "";
  if (identifier.empty()) return;

  // Invalidate queued callbacks immediately, before asynchronous teardown. A
  // canceled attempt for the same remote must not close a newly started one.
  const uint64_t generation = _controllerGenerationCounter.fetch_add(1) + 1;
  _activeControllerGeneration.store(0);
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_controllerGenerationCounter.load()) return;
    self->_state->pending_remote_id = identifier;
    self->_state->preferred_display_resolutions = preferences;
    self->_state->pending_controller_generation = generation;
    self->_state->pending_password = password_value;
    self->_state->expected_host_key = expectedKey.UTF8String ?: "";
    self->_state->using_saved_password = saved;
    [self destroyControllerPeer];
    if (identifier.find(':') != std::string::npos ||
        (self->_state->identity_ready && !self->_state->identity_base.empty())) {
      [self createControllerPeer];
    }
  });
}

- (void)disconnect {
  _controllerGenerationCounter.fetch_add(1);
  _activeControllerGeneration.store(0);
  dispatch_async(_rtcQueue, ^{
    self->_state->pending_remote_id.clear();
    self->_state->pending_password.clear();
    [self destroyControllerPeer];
  });
}

- (void)verifySignaling {
  dispatch_async(_rtcQueue, ^{
    if (self->_state->identity_peer) MiniRtcVerifySignal(self->_state->identity_peer);
    if (self->_state->controller_peer && self->_state->pending_remote_id.find(':') == std::string::npos)
      MiniRtcVerifySignal(self->_state->controller_peer);
  });
}

- (void)stopNetworking {
  _networkingGeneration.fetch_add(1);
  _controllerGenerationCounter.fetch_add(1);
  _activeControllerGeneration.store(0);
  _identityGeneration.fetch_add(1);
  _signalGeneration.fetch_add(1);
  _presenceGeneration.fetch_add(1);
  dispatch_async(_rtcQueue, ^{
    self->_state->pending_remote_id.clear();
    self->_state->pending_password.clear();
    [self destroyControllerPeer];
    [self destroyIdentityPeer];
    self->_state->signal_host.clear();
    self->_state->identity_with_password.clear();
    self->_state->identity_base.clear();
  });
}

- (void)requestKeyFrame {
  dispatch_async(_rtcQueue, ^{
    if (self->_state->controller_peer) {
      const std::string stream = crossdesk::MakeDisplayStreamId(
          static_cast<size_t>(self->_selectedDisplay.load()));
      MiniRtcRequestVideoKeyFrame(self->_state->controller_peer, stream.c_str());
    }
  });
}

- (void)gameControl:(NSInteger)control x:(float)x y:(float)y binding:(NSInteger)binding
           pointerX:(float)pointerX pointerY:(float)pointerY {
  const auto generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    const auto input = static_cast<crossdesk::mobile_controller::GameControl>(control);
    self->_state->game_pointer.x = pointerX;
    self->_state->game_pointer.y = pointerY;
    self->_state->GameEvent(input, x, y, static_cast<int>(binding));
  });
}

- (void)sendTouchContacts:(NSArray<NSArray<NSNumber *> *> *)contacts display:(NSInteger)display {
  RemoteAction frame{};
  frame.type = ControlType::touch_frame;
  frame.touch_display = static_cast<int>(display);
  for (NSArray<NSNumber *> *point in contacts) {
    frame.contacts.push_back({point[0].intValue, static_cast<crossdesk::TouchPhase>(point[1].intValue),
                              point[2].floatValue, point[3].floatValue});
  }
  [self sendMessage:frame.to_json() reliable:YES stream:kMouseStream];
}

- (void)sendPointerAtX:(float)x
                     y:(float)y
                action:(CrossDeskPointerAction)action {
  const std::string message = MouseJSON(x, y, 0, static_cast<int>(action));
  // Keep movement, button transitions, and scrolling ordered on the reliable
  // mouse stream.
#if DEBUG
  if (action != CrossDeskPointerActionMove) {
    NSLog(@"CrossDesk pointer action=%ld normalized=(%.5f, %.5f)",
          static_cast<long>(action), x, y);
  }
#endif
  [self sendMessage:message reliable:YES stream:kMouseStream];
}

- (void)sendScrollX:(float)x
                   y:(float)y
              deltaX:(NSInteger)deltaX
              deltaY:(NSInteger)deltaY {
  const bool vertical = std::abs(deltaY) >= std::abs(deltaX);
  const NSInteger raw_delta = vertical ? deltaY : deltaX;
  if (raw_delta == 0) return;
  const int flag = vertical ? 7 : 8;
  const int wheel = static_cast<int>(std::clamp<NSInteger>(raw_delta, -120, 120));
  const std::string message = MouseJSON(x, y, wheel, flag);
  [self sendMessage:message reliable:YES stream:kMouseStream];
}

- (void)sendWindowsKeyCode:(NSUInteger)keyCode isDown:(BOOL)isDown {
  [self sendMessage:KeyJSON(keyCode, isDown)
           reliable:YES
             stream:kKeyboardStream];
}

- (void)sendKeyChord:(NSUInteger)keyCode modifiers:(NSArray<NSNumber *> *)modifiers {
  if (!keyCode || keyCode > 255 || modifiers.count > 4) return;
  std::vector<NSUInteger> keys;
  for (NSUInteger code : {17u, 16u, 18u, 91u}) {
    if ([modifiers containsObject:@(code)]) keys.push_back(code);
  }
  std::vector<std::string> messages;
  for (NSUInteger code : keys) messages.push_back(KeyJSON(code, true));
  messages.push_back(KeyJSON(keyCode, true));
  messages.push_back(KeyJSON(keyCode, false));
  for (auto it = keys.rbegin(); it != keys.rend(); ++it)
    messages.push_back(KeyJSON(*it, false));
  const uint64_t generation = _activeControllerGeneration.load();
  // A whole chord shares one RTC task and can never spill into a new session.
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    for (const auto& message : messages) {
      MiniRtcSendReliableDataFrame(self->_state->controller_peer,
                                  message.data(), message.size(), kKeyboardStream);
    }
  });
}

- (void)sendText:(NSString *)text {
  NSData *utf8 = [text dataUsingEncoding:NSUTF8StringEncoding];
  if (!utf8.length) return;
  const std::string bytes(static_cast<const char *>(utf8.bytes), utf8.length);
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    for (unsigned char character : bytes) {
      KeyMapping mapping = MapASCII(character);
      if (!mapping.valid) continue;
      if (mapping.shift) {
        const std::string shift_down = KeyJSON(0x10, true);
        MiniRtcSendReliableDataFrame(self->_state->controller_peer,
                              shift_down.data(), shift_down.size(),
                              kKeyboardStream);
      }
      const std::string key_down = KeyJSON(mapping.key_code, true);
      const std::string key_up = KeyJSON(mapping.key_code, false);
      MiniRtcSendReliableDataFrame(self->_state->controller_peer, key_down.data(),
                            key_down.size(), kKeyboardStream);
      MiniRtcSendReliableDataFrame(self->_state->controller_peer, key_up.data(),
                            key_up.size(), kKeyboardStream);
      if (mapping.shift) {
        const std::string shift_up = KeyJSON(0x10, false);
        MiniRtcSendReliableDataFrame(self->_state->controller_peer, shift_up.data(),
                              shift_up.size(), kKeyboardStream);
      }
    }
  });
}

- (void)sendCommittedText:(NSString *)text {
  NSData *utf8 = [text dataUsingEncoding:NSUTF8StringEncoding];
  if (!utf8.length || utf8.length > crossdesk::kMaxTextInputBytes ||
      std::memchr(utf8.bytes, '\0', utf8.length)) return;
  RemoteAction action{};
  action.type = ControlType::text_input;
  action.text.assign(static_cast<const char *>(utf8.bytes), utf8.length);
  [self sendMessage:action.to_json() reliable:YES stream:kKeyboardStream];
}

- (void)switchToDisplay:(NSInteger)displayIndex {
  if (displayIndex < 0 || displayIndex >= 8) return;
  [self resetVideoDelivery];
  _selectedDisplay.store(static_cast<int>(displayIndex));
  _receivedVideoFrames.store(0);
  RemoteAction action{};
  action.type = ControlType::display_id;
  action.d = static_cast<int>(displayIndex);
  [self sendMessage:action.to_json() reliable:YES stream:kControlStream];
  [self requestKeyFrame];
}

- (void)setAudioEnabled:(BOOL)enabled {
  RemoteAction action{};
  action.type = ControlType::audio_capture;
  action.a = enabled;
  [self sendMessage:action.to_json() reliable:YES stream:kControlStream];
}

- (void)setClipboardSendEnabled:(BOOL)send receiveEnabled:(BOOL)receive {
  _state->clipboard_policy.SetLocal({bool(send), bool(receive)});
  if (_state->clipboard_policy.supported())
    [self sendMessage:_state->clipboard_policy.Message() reliable:YES stream:crossdesk::kClipboardPolicyStream];
}

- (void)sendClipboardText:(NSString *)text {
  if (!_state->clipboard_policy.Effective().send) return;
  NSData *utf8 = [text dataUsingEncoding:NSUTF8StringEncoding];
  if (!utf8.length || utf8.length > kMaxClipboardBytes) return;
  const std::string bytes(static_cast<const char *>(utf8.bytes), utf8.length);
  [self sendMessage:bytes reliable:YES stream:kClipboardStream];
}

- (void)releaseFileAccess {
  if (_fileAccessScoped) [_fileAccessURL stopAccessingSecurityScopedResource];
  _fileAccessScoped = NO;
  _fileAccessURL = nil;
}

// All file-engine operations run on _rtcQueue. Callback ingress is bounded;
// the engine permits only 1 MiB of unacknowledged output and one chunk per pump.
- (BOOL)ensureFileSession:(uint64_t)generation {
  if (![self isControllerGenerationActive:generation] || !_state->ToolsReady()) return NO;
  if (_state->files && _fileSessionGeneration == generation) return YES;
  if (_state->files) _state->files->Cancel();
  [self releaseFileAccess];
  NSURL *documents = [[NSFileManager defaultManager] URLsForDirectory:NSDocumentDirectory
                                                          inDomains:NSUserDomainMask].firstObject;
  NSURL *directory = [documents URLByAppendingPathComponent:@"Received" isDirectory:YES];
  if (!directory.path.fileSystemRepresentation) return NO;
  _fileSessionGeneration = generation;
  __weak CrossDeskRTCBridge *weakOwner = self;
  _state->files = std::make_unique<crossdesk::file_transfer::Session>(
      [weakOwner, generation](const char *stream, const char *bytes, size_t length) {
        CrossDeskRTCBridge *owner = weakOwner;
        if (!owner || ![owner isControllerGenerationActive:generation] || !owner->_state->ToolsReady()) return -1;
        return MiniRtcSendReliableDataFrame(owner->_state->controller_peer, bytes, length, stream);
      },
      [weakOwner, generation](const std::string& name, double progress, bool sending, const std::string& path) {
        CrossDeskRTCBridge *owner = weakOwner;
        if (!owner) return;
        if (sending && (progress < 0 || progress >= 1) && owner->_fileSessionGeneration == generation)
          [owner releaseFileAccess];
        NSString *label = [NSString stringWithUTF8String:name.c_str()] ?: @"file";
        NSString *published = path.empty() ? nil : [NSString stringWithUTF8String:path.c_str()];
        NSURL *url = !sending && progress >= 1 && published ? [NSURL fileURLWithPath:published] : nil;
        DispatchMain(^{
          if (![owner isControllerGenerationActive:generation]) return;
          id<CrossDeskRTCBridgeDelegate> delegate = owner.delegate;
          if ([delegate respondsToSelector:@selector(rtcBridge:didUpdateFileTransfer:progress:sending:)])
            [delegate rtcBridge:owner didUpdateFileTransfer:label progress:progress sending:sending];
          if (url && [delegate respondsToSelector:@selector(rtcBridge:didReceiveFileAtURL:)])
            [delegate rtcBridge:owner didReceiveFileAtURL:url];
        });
      }, crossdesk::file_transfer::Options{false, false, 4});
  _state->files->SetDirectory(directory.path.fileSystemRepresentation);
  return YES;
}

- (void)sendFileAtURL:(NSURL *)fileURL {
  if (!fileURL.isFileURL) return;
  NSURL *url = [fileURL copy];
  NSString *fileName = url.lastPathComponent.length > 0 ? url.lastPathComponent : @"file";
  const uint64_t generation = _activeControllerGeneration.load();
  // Hold the document-provider extension for the entire acknowledged transfer.
  const BOOL scoped = [url startAccessingSecurityScopedResource];
  dispatch_async(_rtcQueue, ^{
    if (![self ensureFileSession:generation] || self->_state->files->Sending()) {
      if (scoped) [url stopAccessingSecurityScopedResource];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didUpdateFileTransfer:progress:sending:)])
          [delegate rtcBridge:self didUpdateFileTransfer:fileName progress:-1 sending:YES];
      });
      return;
    }
    self->_fileAccessURL = url; self->_fileAccessScoped = scoped;
    const char *path = url.path.fileSystemRepresentation;
    NSData *name = [fileName dataUsingEncoding:NSUTF8StringEncoding];
    const bool started = path && name.length && name.length <= UINT16_MAX &&
        self->_state->files->Start(path, std::string(static_cast<const char *>(name.bytes), name.length));
    if (!started) {
      [self releaseFileAccess];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didUpdateFileTransfer:progress:sending:)])
          [delegate rtcBridge:self didUpdateFileTransfer:fileName progress:-1 sending:YES];
      });
    }
    [self tickRemoteTools];
  });
}

- (void)sendPrivacyCommand:(BOOL)enable
                      lock:(BOOL)lock
           blockLocalInput:(BOOL)blockLocalInput
                 requestID:(uint32_t)requestID {
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    RemoteAction action{};
    action.type = ControlType::privacy_command;
    action.pc = {lock ? crossdesk::PrivacyCommandFlag::lock
                        : enable ? crossdesk::PrivacyCommandFlag::enable
                        : crossdesk::PrivacyCommandFlag::disable,
                 static_cast<bool>(blockLocalInput)};
    const auto message = action.to_json();
    const BOOL success = self->_state->controller_peer &&
        MiniRtcSendReliableDataFrame(self->_state->controller_peer, message.data(),
                              message.size(), kControlStream) == 0;
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didSendPrivacyRequest:success:)])
        [delegate rtcBridge:self didSendPrivacyRequest:requestID success:success];
    });
  });
}

- (void)sendSecureAttentionSequence {
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    RemoteAction action{};
    action.type = ControlType::service_command;
    action.c.flag = ServiceCommandFlag::send_sas;
    const auto message = action.to_json();
    const BOOL success = self->_state->controller_peer &&
        MiniRtcSendReliableDataFrame(self->_state->controller_peer, message.data(), message.size(), kControlStream) == 0;
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didSendSecureAttention:)]) {
        [delegate rtcBridge:self didSendSecureAttention:success];
      }
    });
  });
}

- (void)sendMessage:(const std::string &)message
            reliable:(BOOL)reliable
              stream:(const char *)stream {
  // This method always hops to the RTC queue. Own both values before the
  // caller's stack frame disappears; several callers pass local/temporary
  // std::strings.
  const std::string owned_message(message);
  const std::string owned_stream(stream ? stream : "");
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    if (owned_stream == kClipboardStream && !self->_state->clipboard_policy.Effective().send) return;
    if (reliable) {
      MiniRtcSendReliableDataFrame(self->_state->controller_peer,
                            owned_message.data(), owned_message.size(),
                            owned_stream.c_str());
    } else {
      MiniRtcSendDataFrame(self->_state->controller_peer, owned_message.data(),
                    owned_message.size(), owned_stream.c_str());
    }
  });
}

- (void)reportIdentityStorageStatus:(OSStatus)status {
  const BOOL has_error = status != errSecSuccess;
  if (has_error) {
    // Log only the OSStatus, never an account, credential or Keychain payload.
    NSLog(@"CrossDesk identity Keychain operation failed (%d)", (int)status);
  }
  DispatchMain(^{
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:@selector(rtcBridge:didChangeIdentityStorageError:)]) {
      [delegate rtcBridge:self didChangeIdentityStorageError:has_error];
    }
  });
}

- (void)createIdentityPeer {
  if (_state->identity_peer || _state->signal_host.empty()) return;
  _state->identity_context.generation = _identityGeneration.fetch_add(1) + 1;
  MiniRtcParams params = MakeParams(*_state, _state->identity_with_password,
                             &_state->identity_context);
  _state->identity_peer = MiniRtcCreatePeer(&params);
  NSString *cache = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES).firstObject;
  MiniRtcSetAnnouncementCacheDirectory(_state->identity_peer,
      [cache stringByAppendingPathComponent:@"CrossDeskMobile/AnnouncementCatalog"].fileSystemRepresentation);
  if (!_state->identity_peer || MiniRtcInit(_state->identity_peer) != 0) {
    [self destroyIdentityPeer];
    [self handleSignalState:CrossDeskSignalStateFailed
                       role:PeerRole::Identity
                 generation:_identityGeneration.load()];
  }
}

- (void)tickRemoteTools {
  const auto generation = _state->controller_context.generation;
  const bool active = _state->ToolsReady() && [self isControllerGenerationActive:generation];
  if (active && _state->files) _state->files->Pump();
  std::vector<crossdesk::DesktopPowerControl::Link> links;
  if (active) links.push_back(_state->PowerLink());
  _state->power.Tick(links, _state->PowerSend());
  std::vector<crossdesk::DesktopMicrophone::Link> microphone_links;
  if (active) microphone_links.push_back(_state->MicrophoneLink());
  if (!_state->tools_foreground.load()) {
    const auto mic = _state->microphone->Snapshot(_state->MicrophoneLink());
    if (mic.sending || mic.starting) _state->microphone->Stop(_state->MicrophoneLink(), _state->MicrophoneControl());
  }
  _state->microphone->Tick(microphone_links, _state->MicrophoneControl(), _state->MicrophoneAudio());
  std::vector<crossdesk::DesktopGamepad::Link> gamepad_links;
  if (active) gamepad_links.push_back(_state->GamepadLink());
  if (!_state->tools_foreground.load()) {
    const auto pad = _state->gamepad->Snapshot(_state->GamepadLink());
    if (pad.sending || pad.starting) _state->gamepad->Stop(_state->GamepadLink(), _state->GamepadControl());
  }
  _state->gamepad->Tick(gamepad_links, _state->GamepadControl(), _state->GamepadInput());
  std::vector<crossdesk::DesktopTerminal::Link> terminal_links;
  if (active) terminal_links.push_back(_state->TerminalLink());
  _state->terminal.Tick(terminal_links, _state->TerminalSend());
  std::vector<crossdesk::DesktopTcpForward::Link> tcp_links;
  const bool tcp_ready = active && _state->tools_foreground.load();
  if (tcp_ready) tcp_links.push_back(_state->TcpLink());
  _state->tcp_forward.Tick(tcp_links, _state->TcpSend());
  const auto rules = _state->tcp_forward.Rules();
  const auto mic = _state->microphone->Snapshot(_state->MicrophoneLink());
  const auto pad = _state->gamepad->Snapshot(_state->GamepadLink());
  const int interval = !rules.empty() || mic.sending || mic.starting || pad.sending || pad.starting ||
      (active && _state->files && _state->files->Sending()) ? 5 :
      _state->terminal_visible.load() ? 20 : 200;
  if (interval != _state->tools_timer_ms) {
    _state->tools_timer_ms = interval;
    // A 200 ms power poll must not become the forwarding data pump interval.
    dispatch_source_set_timer(_toolsTimer, dispatch_time(DISPATCH_TIME_NOW, 0),
                             interval * NSEC_PER_MSEC, (interval == 5 ? 1 : 5) * NSEC_PER_MSEC);
  }
  if (![self isControllerGenerationActive:generation]) return;
  const uint64_t epoch = _state->tools_epoch.load();
  const std::string pad_packet = nlohmann::json({{"known", pad.known}, {"available", pad.available},
      {"allowed", pad.allowed}, {"sending", pad.sending}, {"starting", pad.starting},
      {"waiting", pad.waiting}, {"error", pad.error}, {"epoch", active ? epoch : 0}}).dump();
  if (pad_packet != _state->last_gamepad_status) {
    _state->last_gamepad_status = pad_packet;
    NSData *message = [NSData dataWithBytes:pad_packet.data() length:pad_packet.size()];
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation] || self->_state->tools_epoch.load() != epoch) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveGamepadStatus:)])
        [delegate rtcBridge:self didReceiveGamepadStatus:message];
    });
  }
  const std::string mic_packet = nlohmann::json({{"known", mic.known}, {"available", mic.available},
      {"allowed", mic.allowed}, {"sending", mic.sending}, {"starting", mic.starting},
      {"waiting", mic.waiting}, {"error", mic.error}, {"epoch", active ? epoch : 0}}).dump();
  if (mic_packet != _state->last_microphone_status) {
    _state->last_microphone_status = mic_packet;
    NSData *message = [NSData dataWithBytes:mic_packet.data() length:mic_packet.size()];
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation] || self->_state->tools_epoch.load() != epoch) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveMicrophoneStatus:)])
        [delegate rtcBridge:self didReceiveMicrophoneStatus:message];
    });
  }
  if (_state->terminal_visible.load() && _state->tools_foreground.load()) {
    const auto tabs = _state->terminal.Tabs();
    if (std::none_of(tabs.begin(), tabs.end(), [selected = _state->terminal_selected](const auto& tab) { return tab.id == selected; })) {
      _state->terminal_selected = tabs.empty() ? 0 : tabs.front().id;
      _state->terminal_revision = 0;
    }
    auto snapshot = crossdesk::mobile_controller::TerminalSnapshot(_state->terminal, _state->TerminalLink(),
        active ? epoch : 0, _state->terminal_selected, _state->terminal_revision);
    snapshot["selected"] = _state->terminal_selected;
    snapshot["error"] = _state->terminal_error;
    const std::string packet = snapshot.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    const bool has_frame = snapshot.contains("frame");
    if (has_frame) _state->terminal_revision = snapshot["frame"]["revision"].get<uint64_t>();
    snapshot.erase("frame");
    const std::string metadata = snapshot.dump();
    if (has_frame || metadata != _state->last_terminal_status) {
      _state->last_terminal_status = metadata;
      const uint64_t view_epoch = _state->terminal_ui_epoch.load();
      NSData *message = [NSData dataWithBytes:packet.data() length:packet.size()];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation] || self->_state->tools_epoch.load() != epoch ||
            self->_state->terminal_ui_epoch.load() != view_epoch || !self->_state->terminal_visible.load()) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveTerminalStatus:)])
          [delegate rtcBridge:self didReceiveTerminalStatus:message];
      });
    }
  }
  nlohmann::json tcp_rules = nlohmann::json::array();
  for (const auto& rule : rules) {
    tcp_rules.push_back({{"id", rule.id}, {"local", rule.local}, {"service", rule.service},
                         {"streams", rule.streams}, {"status", rule.status}});
  }
  const std::string tcp_packet = nlohmann::json({{"ready", tcp_ready}, {"epoch", active ? epoch : 0},
      {"rules", tcp_rules}, {"error", _state->tcp_error}}).dump();
  if (tcp_packet != _state->last_tcp_status) {
    _state->last_tcp_status = tcp_packet;
    NSData *tcp_message = [NSData dataWithBytes:tcp_packet.data() length:tcp_packet.size()];
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation] || self->_state->tools_epoch.load() != epoch) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveTcpForwardStatus:)])
        [delegate rtcBridge:self didReceiveTcpForwardStatus:tcp_message];
    });
  }
  const auto status = _state->power.Snapshot(_state->PowerLink());
  const std::string packet = nlohmann::json({{"known", status.known}, {"supported", status.supported},
      {"allowed", status.allowed}, {"waiting", status.waiting}, {"state", status.state},
      {"action", status.action}, {"error", status.error}, {"remaining", status.remaining_seconds},
      {"epoch", active ? epoch : 0}}).dump();
  if (packet == _state->last_power_status) return;
  _state->last_power_status = packet;
  NSData *message = [NSData dataWithBytes:packet.data() length:packet.size()];
  DispatchMain(^{
    if (![self isControllerGenerationActive:generation] || self->_state->tools_epoch.load() != epoch) return;
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:@selector(rtcBridge:didReceivePowerStatus:)])
      [delegate rtcBridge:self didReceivePowerStatus:message];
  });
}

- (void)requestPowerAction:(NSString *)action delaySeconds:(NSInteger)delay epoch:(uint64_t)epoch {
  if (delay < 0 || delay > 86400 || !epoch || !action) return;
  const std::string command = action.UTF8String ?: "";
  const auto requested = crossdesk::DesktopPowerControl::Clock::now();
  const uint64_t generation = _activeControllerGeneration.load();
  const uint64_t foreground = _state->tools_foreground_epoch.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || self->_state->tools_epoch.load() != epoch) return;
    if (!self->_state->ToolsReady() || !self->_state->tools_foreground.load() ||
        self->_state->tools_foreground_epoch.load() != foreground ||
        crossdesk::DesktopPowerControl::Clock::now() - requested > std::chrono::seconds(5)) {
      self->_state->last_power_status.clear(); [self tickRemoteTools]; return;
    }
    self->_state->power.Request(self->_state->PowerLink(), command, unsigned(delay), self->_state->PowerSend());
    self->_state->last_power_status.clear();
    [self tickRemoteTools];
  });
}

- (void)setToolsForegroundActive:(BOOL)active {
  // Invalidate queued operations synchronously, before the RTC queue drains.
  _state->tools_foreground.store(active);
  ++_state->tools_foreground_epoch;
  if (!active) {
    ++_state->gamepad_request_epoch;
    [self.gamepadSource closeGamepad];
    ++_state->microphone_request_epoch;
    [self.microphoneSource stopCapture];
    _state->terminal_visible.store(false);
    ++_state->terminal_ui_epoch;
  }
  dispatch_async(_rtcQueue, ^{
    if (!active) {
      const auto pad = self->_state->gamepad->Snapshot(self->_state->GamepadLink());
      if (pad.sending || pad.starting) self->_state->gamepad->Stop(self->_state->GamepadLink(), self->_state->GamepadControl());
      const auto mic = self->_state->microphone->Snapshot(self->_state->MicrophoneLink());
      if (mic.sending || mic.starting) self->_state->microphone->Stop(self->_state->MicrophoneLink(), self->_state->MicrophoneControl());
    }
    // Even a fast background/foreground transition must close old listeners.
    if (!active) self->_state->tcp_forward.Tick({}, self->_state->TcpSend());
    [self tickRemoteTools];
  });
}

- (void)setGamepadEnabled:(BOOL)enabled device:(uint32_t)device epoch:(uint64_t)epoch {
  const uint64_t request = ++_state->gamepad_request_epoch;
  const uint64_t generation = _activeControllerGeneration.load();
  const uint64_t foreground = _state->tools_foreground_epoch.load();
  const auto requested = crossdesk::DesktopGamepad::Clock::now();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || self->_state->gamepad_request_epoch.load() != request) return;
    if (!enabled) {
      const auto status = self->_state->gamepad->Snapshot(self->_state->GamepadLink());
      if (status.sending || status.starting) self->_state->gamepad->Stop(self->_state->GamepadLink(), self->_state->GamepadControl());
    } else if (device && epoch && self->_state->tools_epoch.load() == epoch && self->_state->ToolsReady() &&
               self->_state->tools_foreground.load() && self->_state->tools_foreground_epoch.load() == foreground &&
               crossdesk::DesktopGamepad::Clock::now() - requested <= std::chrono::seconds(5)) {
      self->_state->gamepad->Start(self->_state->GamepadLink(), device, self->_state->GamepadControl());
    }
    self->_state->last_gamepad_status.clear();
    [self tickRemoteTools];
  });
}

- (void)setMicrophoneEnabled:(BOOL)enabled epoch:(uint64_t)epoch {
  const uint64_t request = ++_state->microphone_request_epoch;
  const uint64_t generation = _activeControllerGeneration.load();
  const uint64_t foreground = _state->tools_foreground_epoch.load();
  const auto requested = crossdesk::DesktopMicrophone::Clock::now();
  if (!enabled) [self.microphoneSource stopCapture];
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || self->_state->microphone_request_epoch.load() != request) return;
    if (!enabled) {
      const auto status = self->_state->microphone->Snapshot(self->_state->MicrophoneLink());
      if (status.sending || status.starting) self->_state->microphone->Stop(self->_state->MicrophoneLink(), self->_state->MicrophoneControl());
    } else if (epoch && self->_state->tools_epoch.load() == epoch && self->_state->ToolsReady() &&
               self->_state->tools_foreground.load() && self->_state->tools_foreground_epoch.load() == foreground &&
               crossdesk::DesktopMicrophone::Clock::now() - requested <= std::chrono::seconds(5)) {
      self->_state->microphone->Start(self->_state->MicrophoneLink(), 1, self->_state->MicrophoneControl());
    }
    self->_state->last_microphone_status.clear();
    [self tickRemoteTools];
  });
}

- (void)setTerminalVisible:(BOOL)visible selectedTab:(uint64_t)tab {
  _state->terminal_visible.store(visible);
  const uint64_t view_epoch = ++_state->terminal_ui_epoch;
  dispatch_async(_rtcQueue, ^{
    if (self->_state->terminal_ui_epoch.load() != view_epoch) return;
    self->_state->terminal_selected = tab;
    self->_state->terminal_revision = 0;
    self->_state->last_terminal_status.clear();
    [self tickRemoteTools];
  });
}

- (void)terminalOperation:(NSInteger)operation tab:(uint64_t)tab a:(NSInteger)a b:(NSInteger)b
                    text:(NSData *)text epoch:(uint64_t)epoch {
  if (operation < 1 || operation > 6 || text.length > 8000 || a < 0 || a > 240 || b < 0 || b > 100) return;
  const std::string bytes(text.length ? static_cast<const char*>(text.bytes) : "", text.length);
  const auto requested = crossdesk::DesktopTerminal::Clock::now();
  const uint64_t generation = _activeControllerGeneration.load();
  const uint64_t foreground = _state->tools_foreground_epoch.load();
  const uint64_t view_epoch = _state->terminal_ui_epoch.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || !epoch || self->_state->tools_epoch.load() != epoch ||
        self->_state->tools_foreground_epoch.load() != foreground || !self->_state->tools_foreground.load() ||
        self->_state->terminal_ui_epoch.load() != view_epoch || !self->_state->terminal_visible.load()) return;
    self->_state->terminal_error.clear();
    const bool selected = operation == 1 || tab == self->_state->terminal_selected;
    uint64_t result = 0;
    if (selected && self->_state->ToolsReady() &&
        crossdesk::DesktopTerminal::Clock::now() - requested <= std::chrono::seconds(5))
      result = crossdesk::mobile_controller::TerminalOperation(self->_state->terminal, self->_state->TerminalLink(),
          int(operation), tab, int(a), int(b), bytes, self->_state->TerminalSend());
    if (!result) self->_state->terminal_error = "unavailable";
    if (result && operation == 1) {
      self->_state->terminal_selected = result;
      self->_state->terminal_revision = 0;
    }
    [self tickRemoteTools];
  });
}

- (void)requestTerminalHistory:(uint64_t)tab epoch:(uint64_t)epoch {
  const uint64_t generation = _activeControllerGeneration.load();
  const uint64_t view_epoch = _state->terminal_ui_epoch.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || !epoch || self->_state->tools_epoch.load() != epoch ||
        !self->_state->terminal_visible.load() || self->_state->terminal_ui_epoch.load() != view_epoch ||
        self->_state->terminal_selected != tab) return;
    const auto* screen = self->_state->terminal.Screen(tab);
    if (!screen) return;
    auto text = screen->Text(true);
    if (text.size() > 1024 * 1024) {
      size_t start = text.size() - 1024 * 1024;
      while (start < text.size() && (uint8_t(text[start]) & 0xc0) == 0x80) ++start;
      text.erase(0, start);
    }
    NSData *message = [NSData dataWithBytes:text.data() length:text.size()];
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation] || self->_state->tools_epoch.load() != epoch ||
          !self->_state->terminal_visible.load() || self->_state->terminal_ui_epoch.load() != view_epoch) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveTerminalHistory:tab:epoch:)])
        [delegate rtcBridge:self didReceiveTerminalHistory:message tab:tab epoch:epoch];
    });
  });
}

- (void)startTcpForwardLocalPort:(NSInteger)local servicePort:(NSInteger)service epoch:(uint64_t)epoch {
  const auto requested = crossdesk::DesktopPowerControl::Clock::now();
  const uint64_t generation = _activeControllerGeneration.load();
  const uint64_t foreground = _state->tools_foreground_epoch.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || !epoch || self->_state->tools_epoch.load() != epoch) return;
    self->_state->tcp_error.clear();
    if (!self->_state->ToolsReady() || !self->_state->tools_foreground.load() ||
        self->_state->tools_foreground_epoch.load() != foreground ||
        crossdesk::DesktopPowerControl::Clock::now() - requested > std::chrono::seconds(5)) {
      self->_state->tcp_error = "unavailable";
    } else if (local <= 0 || local > 65535 || service <= 0 || service > 65535) {
      self->_state->tcp_error = "invalid_port";
    } else {
      const auto error = self->_state->tcp_forward.Add(self->_state->TcpLink(), uint16_t(local), uint16_t(service));
      if (!error.empty()) self->_state->tcp_error = error == "端口已配置" ? "duplicate" :
          error == "转发规则已满" ? "limit" : "listen_failed";
    }
    [self tickRemoteTools];
  });
}

- (void)stopTcpForwardRule:(NSInteger)rule epoch:(uint64_t)epoch {
  if (rule <= 0 || rule > std::numeric_limits<int>::max()) return;
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || !epoch || self->_state->tools_epoch.load() != epoch) return;
    self->_state->tcp_forward.Remove(int(rule), self->_state->TcpSend());
    self->_state->tcp_error.clear();
    [self tickRemoteTools];
  });
}

- (void)createControllerPeer {
  _state->clipboard_policy.ResetRemote();
  const bool direct = _state->pending_remote_id.find(':') != std::string::npos;
  if (_state->controller_peer || _state->pending_remote_id.empty() ||
      (!direct && _state->identity_base.empty())) {
    return;
  }
  const uint64_t generation = _state->pending_controller_generation;
  if (generation == 0 || generation != _controllerGenerationCounter.load()) return;
  _state->controller_context.generation = generation;
  _activeControllerGeneration.store(generation);
  _state->controller_login = "C-" + _state->identity_base;
  MiniRtcParams params = MakeParams(*_state, _state->controller_login,
                             &_state->controller_context);
  _state->controller_peer = MiniRtcCreatePeer(&params);
  if (!_state->controller_peer) {
    _activeControllerGeneration.store(0);
    [self handleConnectionState:CrossDeskConnectionStateFailed
                        remoteID:_state->pending_remote_id
                      generation:generation];
    return;
  }

  // This native iOS peer is controller-only and does not publish a local
  // display. Remote display receivers are created from the host's SDP.
  MiniRtcAddAudioStream(_state->controller_peer, kAudioStream);
  MiniRtcAddAudioStream(_state->controller_peer, crossdesk::kMicrophoneAudioStream);
  MiniRtcAddDataStream(_state->controller_peer, kDataStream, false);
  MiniRtcAddDataStream(_state->controller_peer, kMouseStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kKeyboardStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kControlStream, true);
  MiniRtcAddDataStream(_state->controller_peer, crossdesk::kTerminalStream, true);
  MiniRtcAddDataStream(_state->controller_peer, crossdesk::kGamepadStream, false);
  MiniRtcAddDataStream(_state->controller_peer, kFileStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kFileFeedbackStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kClipboardStream, true);
  MiniRtcAddDataStream(_state->controller_peer, crossdesk::kClipboardPolicyStream, true);

  if (direct) {
    __weak CrossDeskRTCBridge *owner = self;
    const auto endpoint = _state->pending_remote_id;
    dispatch_queue_t queue = _rtcQueue;
    auto notify = [owner, queue, endpoint, generation](MiniRtcConnectionStatus status,
                                                       const std::string &detail) {
      NSString *info = [NSString stringWithUTF8String:detail.c_str()];
      const std::string remote = endpoint;
      const uint64_t attempt = generation;
      __weak CrossDeskRTCBridge *bridge = owner;
      dispatch_async(queue, ^{
        [bridge handleConnectionState:static_cast<CrossDeskConnectionState>(status)
                             remoteID:remote
                           generation:attempt
                               detail:info];
      });
    };
    if (!_state->trust ||
        !_state->direct.Start(_state->controller_peer, endpoint, _state->pending_password,
                              _state->expected_host_key, _state->using_saved_password, notify))
      notify(MiniRtcConnectionFailed, {});
    _state->pending_password.clear();
    return;
  }
  if (MiniRtcInit(_state->controller_peer) != 0) {
    [self destroyControllerPeer];
    [self handleConnectionState:CrossDeskConnectionStateFailed
                        remoteID:_state->pending_remote_id
                      generation:generation];
    return;
  }
  const std::string join_id = _state->pending_remote_id + "@" +
                              _state->pending_password;
  MiniRtcJoinConnection(_state->controller_peer, join_id.c_str());

  // Joining authenticates with "remote-id@password", while leaving is routed
  // by the remote peer ID alone (the same contract used by the desktop app).
  _state->transmission_id = _state->pending_remote_id;
}

- (void)destroyIdentityPeer {
  _identityGeneration.fetch_add(1);
  _presenceGeneration.fetch_add(1);
  _state->presence_requests.clear();
  if (_state->identity_peer) {
    MiniRtcDestroyPeer(&_state->identity_peer);
  }
  _state->identity_ready = false;
}

- (void)destroyControllerPeer {
  ++_state->gamepad_request_epoch;
  _state->gamepad->Stop(_state->GamepadLink(), _state->GamepadControl());
  _state->gamepad->Tick({}, _state->GamepadControl(), _state->GamepadInput());
  _state->last_gamepad_status.clear();
  ++_state->microphone_request_epoch;
  _state->microphone->Stop(_state->MicrophoneLink(), _state->MicrophoneControl());
  _state->microphone->Tick({}, _state->MicrophoneControl(), _state->MicrophoneAudio());
  _state->last_microphone_status.clear();
  for (const auto& tab : _state->terminal.Tabs()) _state->terminal.Close(tab.id, _state->TerminalSend());
  _state->terminal.Tick({}, _state->TerminalSend());
  _state->terminal_visible.store(false);
  ++_state->terminal_ui_epoch;
  _state->terminal_selected = _state->terminal_revision = 0;
  _state->last_terminal_status.clear();
  _state->terminal_error.clear();
  _state->tools_connected = _state->tools_secure = false;
  ++_state->tools_epoch;
  _state->power.Tick({}, _state->PowerSend());
  _state->tcp_forward.Tick({}, _state->TcpSend());
  _state->last_power_status.clear();
  _state->last_tcp_status.clear();
  _state->tcp_error.clear();
  _state->GameEvent(crossdesk::mobile_controller::GameControl::reset);
  _state->game_pointer = {};
  _activeControllerGeneration.store(0);
  if (_state->files) { _state->files->Cancel(); _state->files.reset(); }
  [self releaseFileAccess]; _fileSessionGeneration = 0;
  if (_state->controller_peer) {
    _state->direct.Stop();
    if (!_state->transmission_id.empty()) {
      MiniRtcLeaveConnection(_state->controller_peer,
                      _state->transmission_id.c_str());
    }
    MiniRtcDestroyPeer(&_state->controller_peer);
  }
  _state->controller_login.clear();
  _state->transmission_id.clear();
  _selectedDisplay.store(0);
  _receivedVideoFrames.store(0);
  [self resetVideoDelivery];
}

- (void)handleSignalState:(CrossDeskSignalState)state
                     role:(PeerRole)role
               generation:(uint64_t)generation {
  // Only the long-lived identity peer drives presence and the home indicator.
  if (role != PeerRole::Identity || generation != _identityGeneration.load()) {
    return;
  }
  const uint64_t signal_generation = _signalGeneration.fetch_add(1) + 1;
  _presenceGeneration.fetch_add(1);
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_identityGeneration.load() ||
        signal_generation != self->_signalGeneration.load()) return;
    self->_state->presence_requests.clear();
    if (role == PeerRole::Identity) {
      self->_state->identity_ready = state == CrossDeskSignalStateConnected;
      if (self->_state->identity_ready && self->_state->identity_peer) {
        // The server records client_info on the persistent identity peer,
        // before any remote session starts and again after reconnecting.
        constexpr char client_info[] =
            "{\"type\":\"client_info\",\"version\":\"ios-native\","
            "\"platform\":\"ios\"}";
        MiniRtcSendSignalMessage(self->_state->identity_peer, client_info,
                          sizeof(client_info) - 1);
      }
      if (state == CrossDeskSignalStateFailed &&
          !self->_state->identity_with_password.empty() &&
          !self->_state->identity_recovery_attempted) {
        // The saved credential can become invalid after a server-side reset or
        // an interrupted password change. Retry once with an empty identity so
        // the signaling server provisions a new credential.
        self->_state->identity_recovery_attempted = true;
        NSString *host = [NSString stringWithUTF8String:
                                  self->_state->signal_host.c_str()];
        OSStatus status = RemoveIdentityCredential(
            IdentityCredentialAccount(host, self->_state->signal_port));
        [self reportIdentityStorageStatus:status];
        if (status != errSecSuccess) {
          [self destroyIdentityPeer];
          [self handleSignalState:CrossDeskSignalStateCredentialUnavailable
                             role:PeerRole::Identity
                       generation:self->_identityGeneration.load()];
          return;
        }
        [self destroyIdentityPeer];
        self->_state->identity_with_password.clear();
        self->_state->identity_base.clear();
        [self createIdentityPeer];
      }
      if (self->_state->identity_ready &&
          !self->_state->identity_base.empty() &&
          !self->_state->pending_remote_id.empty() &&
          !self->_state->controller_peer) {
        [self createControllerPeer];
      }
    }
    // The home-page signal indicator represents the long-lived identity peer.
    // A controller peer is created and destroyed for each session; forwarding
    // its shutdown would incorrectly make the server look disconnected.
    if (role == PeerRole::Identity) {
      DispatchMain(^{
        if (generation != self->_identityGeneration.load() ||
            signal_generation != self->_signalGeneration.load()) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:
                @selector(rtcBridge:didChangeSignalState:)]) {
          [delegate rtcBridge:self didChangeSignalState:state];
        }
      });
    }
  });
}

- (void)handleSignalMessage:(const char *)message
                       size:(size_t)size
                       role:(PeerRole)role
                 generation:(uint64_t)generation {
  // Twenty 8 KiB bodies may expand substantially when JSON-escaped.
  constexpr size_t kMaxSignalMessageSize = 1024 * 1024;
  if ((role == PeerRole::Identity && generation != _identityGeneration.load()) ||
      (role == PeerRole::Controller && ![self isControllerGenerationActive:generation]) ||
      !message || size == 0 ||
      size > kMaxSignalMessageSize) {
    return;
  }

  const uint64_t signal_generation = _signalGeneration.load();
  const uint64_t presence_generation = _presenceGeneration.load();

  NSData *payload = [NSData dataWithBytes:message length:size];
  id decoded = [NSJSONSerialization JSONObjectWithData:payload
                                                options:0
                                                  error:nil];
  if (![decoded isKindOfClass:NSDictionary.class]) return;
  NSDictionary *object = static_cast<NSDictionary *>(decoded);
  NSString *type = object[@"type"];
  if (![type isKindOfClass:NSString.class]) return;

  if (role == PeerRole::Controller) {
    NSString *remote = object[@"transmission_id"];
    NSString *status = nil;
    if ([type isEqualToString:@"join_delivery"]) status = object[@"status"];
    if ([type isEqualToString:@"user_join_transmission"] &&
        [object[@"error_code"] isEqual:@"REMOTE_UNRESPONSIVE"]) status = @"unresponsive";
    if ([remote isKindOfClass:NSString.class] && [status isKindOfClass:NSString.class]) {
      DispatchMain(^{
        if ([self isControllerGenerationActive:generation] &&
            [self.delegate respondsToSelector:@selector(rtcBridge:joinDelivery:remoteID:)])
          [self.delegate rtcBridge:self joinDelivery:status remoteID:remote];
      });
    }
    return;
  }

  if ([type isEqualToString:@"announcements"] ||
      [type isEqualToString:@"announcements_changed"]) {
    DispatchMain(^{
      if (generation != self->_identityGeneration.load() ||
          signal_generation != self->_signalGeneration.load()) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveAnnouncementMessage:)]) {
        [delegate rtcBridge:self didReceiveAnnouncementMessage:payload];
      }
    });
    return;
  }

  NSMutableDictionary<NSString *, NSNumber *> *presence =
      [NSMutableDictionary dictionary];
  if ([type isEqualToString:@"presence"]) {
    NSArray *devices = object[@"devices"];
    if (![devices isKindOfClass:NSArray.class]) return;
    for (id value in devices) {
      if (![value isKindOfClass:NSDictionary.class]) continue;
      NSDictionary *device = static_cast<NSDictionary *>(value);
      NSString *remote_id = device[@"id"];
      NSNumber *online = device[@"online"];
      if ([remote_id isKindOfClass:NSString.class] && remote_id.length > 0 &&
          [online isKindOfClass:NSNumber.class]) {
        presence[remote_id] = @([online boolValue]);
      }
    }
  } else if ([type isEqualToString:@"presence_update"]) {
    NSString *remote_id = object[@"id"];
    NSNumber *online = object[@"online"];
    if ([remote_id isKindOfClass:NSString.class] && remote_id.length > 0 &&
        [online isKindOfClass:NSNumber.class]) {
      presence[remote_id] = @([online boolValue]);
    }
  } else {
    return;
  }
  NSDictionary<NSString *, NSNumber *> *result = [presence copy];
  const bool response = [type isEqualToString:@"presence"];
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_identityGeneration.load() ||
        signal_generation != self->_signalGeneration.load() ||
        !self->_state->identity_ready) return;
    uint64_t delivery_generation = presence_generation;
    BOOL snapshot = NO;
    if (response) {
      if (self->_state->presence_requests.empty()) return;
      const auto request = self->_state->presence_requests.front();
      self->_state->presence_requests.pop_front();
      delivery_generation = request.generation;
      snapshot = request.subscription;
    }
    if (delivery_generation != self->_presenceGeneration.load()) return;
    DispatchMain(^{
      if (generation != self->_identityGeneration.load() ||
          signal_generation != self->_signalGeneration.load() ||
          delivery_generation != self->_presenceGeneration.load()) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:
              @selector(rtcBridge:didReceivePresence:snapshot:)]) {
        [delegate rtcBridge:self didReceivePresence:result snapshot:snapshot];
      }
    });
  });
}

- (void)handleProvisionedIdentity:(const std::string &)identity
                       generation:(uint64_t)generation {
  if (identity.empty()) return;
  const std::string identity_copy = identity;
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_identityGeneration.load()) return;
    const std::string credential = ProvisionedIdentityCredential(
        identity_copy, self->_state->identity_with_password);
    self->_state->identity_with_password = credential;
    self->_state->identity_base = BaseIdentity(credential);
    NSString *host = [NSString stringWithUTF8String:
                                self->_state->signal_host.c_str()];
    NSString *account = IdentityCredentialAccount(host, self->_state->signal_port);
    NSString *value = [NSString stringWithUTF8String:credential.c_str()];
    OSStatus status = IsReusableIdentity(credential)
        ? SaveIdentityCredential(account, value)
        : RemoveIdentityCredential(account);
    [self reportIdentityStorageStatus:status];
    // Only the public device ID crosses into UI state; keep its password here.
    NSString *identifier = [NSString stringWithUTF8String:self->_state->identity_base.c_str()];
    DispatchMain(^{
      if (generation != self->_identityGeneration.load()) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didProvisionIdentity:)]) {
        [delegate rtcBridge:self didProvisionIdentity:identifier];
      }
    });
  });
}

- (void)handleConnectionState:(CrossDeskConnectionState)state
                      remoteID:(const std::string &)remoteID
                    generation:(uint64_t)generation {
  [self handleConnectionState:state remoteID:remoteID generation:generation detail:@""];
}
- (void)handleConnectionState:(CrossDeskConnectionState)state
                     remoteID:(const std::string &)remoteID
                   generation:(uint64_t)generation
                       detail:(NSString *)detail {
  if (![self isControllerGenerationCurrent:generation]) return;
  if (state != CrossDeskConnectionStateFailed &&
      ![self isControllerGenerationActive:generation]) return;
  const std::string remote_copy = remoteID;
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationCurrent:generation]) return;
    const bool connected = state == CrossDeskConnectionStateConnected;
    if (connected != self->_state->tools_connected) {
      ++self->_state->tools_epoch;
      self->_state->terminal_revision = 0;
      self->_state->last_terminal_status.clear();
    }
    self->_state->tools_connected = connected;
    if (!self->_state->tools_connected) {
      self->_state->tools_secure = false;
      self->_state->power.Tick({}, self->_state->PowerSend());
      self->_state->tcp_forward.Tick({}, self->_state->TcpSend());
      self->_state->terminal.Tick({}, self->_state->TerminalSend());
      ++self->_state->gamepad_request_epoch;
      self->_state->gamepad->Tick({}, self->_state->GamepadControl(), self->_state->GamepadInput());
      self->_state->last_gamepad_status.clear();
      ++self->_state->microphone_request_epoch;
      self->_state->microphone->Tick({}, self->_state->MicrophoneControl(), self->_state->MicrophoneAudio());
      self->_state->last_microphone_status.clear();
      self->_state->last_power_status.clear();
      self->_state->last_tcp_status.clear();
      self->_state->tcp_error.clear();
    }
  });
  if (state == CrossDeskConnectionStateConnected) {
    dispatch_async(_rtcQueue, ^{
      if (![self isControllerGenerationActive:generation] ||
          !self->_state->controller_peer) {
        return;
      }
      const std::string controller_name =
          self->_state->identity_base.empty()
              ? "iPhone"
              : "iPhone-" + self->_state->identity_base;
      RemoteAction action{};
      action.type = ControlType::host_infomation;
      action.preferred_display_resolutions = self->_state->preferred_display_resolutions;
      action.i.platform = crossdesk::HostPlatform::IOS;
      action.i.supports_privacy_screen = true;
      action.i.supports_video_codec_status = true;
      action.i.supports_clipboard_policy = true;
      CopyCString(action.i.host_name, sizeof(action.i.host_name),
                  controller_name);
      action.i.host_name_size = std::strlen(action.i.host_name);
      NSString *appVersion = [[NSBundle mainBundle]
          objectForInfoDictionaryKey:@"CFBundleShortVersionString"];
      CopyCString(action.i.app_version, sizeof(action.i.app_version),
                  appVersion.UTF8String ?: "");
      action.i.display_list = nullptr;
      action.i.display_num = 0;
      action.i.left = nullptr;
      action.i.top = nullptr;
      action.i.right = nullptr;
      action.i.bottom = nullptr;
      const std::string host_info = DeviceTrustIdentity::Advertise(action.to_json());
      MiniRtcSendReliableDataFrame(self->_state->controller_peer, host_info.data(),
                            host_info.size(), kControlStream);
      const std::string stream = crossdesk::MakeDisplayStreamId(
          static_cast<size_t>(self->_selectedDisplay.load()));
      MiniRtcRequestVideoKeyFrame(self->_state->controller_peer, stream.c_str());
    });
  }
  DispatchMain(^{
    if (![self isControllerGenerationCurrent:generation]) return;
    if (state != CrossDeskConnectionStateFailed &&
        ![self isControllerGenerationActive:generation]) {
      return;
    }
    NSString *identifier = [NSString stringWithUTF8String:remote_copy.c_str()];
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:@selector(rtcBridge:
                                         didChangeConnectionState:remoteID:detail:)]) {
      [delegate rtcBridge:self didChangeConnectionState:state remoteID:identifier detail:detail];
    }
  });
}

- (BOOL)isControllerGenerationActive:(uint64_t)generation {
  return generation != 0 &&
         _controllerGenerationCounter.load() == generation &&
         _activeControllerGeneration.load() == generation;
}

- (BOOL)isControllerGenerationCurrent:(uint64_t)generation {
  if (generation == 0 ||
      _controllerGenerationCounter.load() != generation) {
    return NO;
  }
  const uint64_t active = _activeControllerGeneration.load();
  return active == 0 || active == generation;
}

- (void)handleVideoFrame:(const MiniRtcVideoFrame *)frame
                sourceID:(const char *)sourceID
            sourceIDSize:(size_t)sourceIDSize {
  if (!frame || frame->width == 0 || frame->height == 0) return;
  if (sourceID && sourceIDSize > 0) {
    const std::string source(sourceID, sourceIDSize);
    const std::string expected = crossdesk::MakeDisplayStreamId(
        static_cast<size_t>(_selectedDisplay.load()));
    if (source != expected) return;
  }
  // Translate the transport's calibrated capture time once, while the peer is
  // alive. Carry it with the exact pixels through coalescing and UI submission.
  const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
  const int64_t peer_now = MiniRtcGetSystemTimeMicros(_state->controller_peer);
  NSTimeInterval capture_uptime = 0;
  if (frame->captured_timestamp > 0 && peer_now > 0 &&
      frame->captured_timestamp <= static_cast<uint64_t>(peer_now) &&
      static_cast<uint64_t>(peer_now) - frame->captured_timestamp <= 5'000'000) {
    capture_uptime = now -
        (static_cast<uint64_t>(peer_now) - frame->captured_timestamp) / 1'000'000.0;
  }
  const MiniRtcNativeVideoFrame *native_frame = frame->native_frame;
  const bool has_native_pixel_buffer =
      native_frame &&
      native_frame->struct_size >=
          static_cast<uint32_t>(sizeof(MiniRtcNativeVideoFrame)) &&
      native_frame->type == MiniRtcNativeVideoFrameCVPixelBuffer &&
      native_frame->payload.cv_pixel_buffer;
  if (has_native_pixel_buffer) {
    CVPixelBufferRef pixel_buffer =
        static_cast<CVPixelBufferRef>(
            native_frame->payload.cv_pixel_buffer);
    [self enqueueVideoPixelBuffer:pixel_buffer
                            width:frame->width
                           height:frame->height
                    captureUptime:capture_uptime];
    return;
  }

  if (!frame->data) return;
  const size_t y_size = static_cast<size_t>(frame->width) * frame->height;
  const size_t required_size = y_size + y_size / 2;
  if (frame->size < required_size) return;

  CVPixelBufferRef pixel_buffer = nullptr;
  CVReturn result = kCVReturnError;
  {
    std::lock_guard<std::mutex> lock(_videoPoolMutex);
    if (!_videoPool || _videoPoolWidth != frame->width ||
        _videoPoolHeight != frame->height) {
      if (_videoPool) CVPixelBufferPoolRelease(_videoPool);
      _videoPool = nullptr;
      _videoPoolWidth = frame->width;
      _videoPoolHeight = frame->height;
      NSDictionary *poolAttributes = @{
        (NSString *)kCVPixelBufferPoolMinimumBufferCountKey : @3,
      };
      NSDictionary *pixelAttributes = @{
        (NSString *)kCVPixelBufferWidthKey : @(frame->width),
        (NSString *)kCVPixelBufferHeightKey : @(frame->height),
        (NSString *)kCVPixelBufferPixelFormatTypeKey :
            @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
        (NSString *)kCVPixelBufferIOSurfacePropertiesKey : @{},
        (NSString *)kCVPixelBufferMetalCompatibilityKey : @YES,
      };
      CVPixelBufferPoolCreate(kCFAllocatorDefault,
                              (__bridge CFDictionaryRef)poolAttributes,
                              (__bridge CFDictionaryRef)pixelAttributes,
                              &_videoPool);
    }
    if (_videoPool) {
      result = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault,
                                                   _videoPool, &pixel_buffer);
    }
  }
  if (result != kCVReturnSuccess || !pixel_buffer) return;

  CVPixelBufferLockBaseAddress(pixel_buffer, 0);
  const uint8_t *source_y = reinterpret_cast<const uint8_t *>(frame->data);
  const uint8_t *source_uv = source_y + y_size;
  uint8_t *destination_y = static_cast<uint8_t *>(
      CVPixelBufferGetBaseAddressOfPlane(pixel_buffer, 0));
  uint8_t *destination_uv = static_cast<uint8_t *>(
      CVPixelBufferGetBaseAddressOfPlane(pixel_buffer, 1));
  const size_t y_stride = CVPixelBufferGetBytesPerRowOfPlane(pixel_buffer, 0);
  const size_t uv_stride = CVPixelBufferGetBytesPerRowOfPlane(pixel_buffer, 1);
  for (size_t row = 0; row < frame->height; ++row) {
    std::memcpy(destination_y + row * y_stride,
                source_y + row * frame->width, frame->width);
  }
  for (size_t row = 0; row < frame->height / 2; ++row) {
    std::memcpy(destination_uv + row * uv_stride,
                source_uv + row * frame->width, frame->width);
  }
  CVPixelBufferUnlockBaseAddress(pixel_buffer, 0);
  CVBufferSetAttachment(pixel_buffer, kCVImageBufferYCbCrMatrixKey,
                        kCVImageBufferYCbCrMatrix_ITU_R_601_4,
                        kCVAttachmentMode_ShouldPropagate);

  const NSInteger frame_width = frame->width;
  const NSInteger frame_height = frame->height;
  if (_receivedVideoFrames.load() == 0) {
    uint8_t minimum_luma = std::numeric_limits<uint8_t>::max();
    uint8_t maximum_luma = std::numeric_limits<uint8_t>::min();
    uint64_t luma_total = 0;
    size_t luma_samples = 0;
    const size_t row_step = std::max<size_t>(1, frame->height / 96);
    const size_t column_step = std::max<size_t>(1, frame->width / 96);
    for (size_t row = 0; row < frame->height; row += row_step) {
      for (size_t column = 0; column < frame->width; column += column_step) {
        const uint8_t luma = source_y[row * frame->width + column];
        minimum_luma = std::min(minimum_luma, luma);
        maximum_luma = std::max(maximum_luma, luma);
        luma_total += luma;
        ++luma_samples;
      }
    }
    const double average_luma = luma_samples
                                    ? static_cast<double>(luma_total) /
                                          static_cast<double>(luma_samples)
                                    : 0.0;
    NSLog(@"CrossDesk first-frame luma min=%u max=%u average=%.1f",
          minimum_luma, maximum_luma, average_luma);
  }

  [self enqueueVideoPixelBuffer:pixel_buffer
                          width:frame_width
                         height:frame_height
                  captureUptime:capture_uptime];
  CVPixelBufferRelease(pixel_buffer);
}

- (void)enqueueVideoPixelBuffer:(CVPixelBufferRef)pixelBuffer
                           width:(NSInteger)width
                          height:(NSInteger)height
                   captureUptime:(NSTimeInterval)captureUptime {
  if (!pixelBuffer) return;

  CVPixelBufferRetain(pixelBuffer);
  bool should_schedule = false;
  uint64_t generation = 0;
  {
    std::lock_guard<std::mutex> lock(_pendingVideoMutex);
    if (_pendingVideoBuffer) {
      CVPixelBufferRelease(_pendingVideoBuffer);
    }
    _pendingVideoBuffer = pixelBuffer;
    _pendingVideoWidth = width;
    _pendingVideoHeight = height;
    _pendingVideoCaptureUptime = captureUptime;
    generation = _videoDeliveryGeneration;
    if (!_videoDeliveryScheduled) {
      _videoDeliveryScheduled = true;
      should_schedule = true;
    }
  }

  if (!should_schedule) return;
  dispatch_async(dispatch_get_main_queue(), ^{
    CVPixelBufferRef latest_buffer = nullptr;
    NSInteger latest_width = 0;
    NSInteger latest_height = 0;
    NSTimeInterval latest_capture_uptime = 0;
    {
      std::lock_guard<std::mutex> lock(self->_pendingVideoMutex);
      if (generation != self->_videoDeliveryGeneration) return;
      latest_buffer = self->_pendingVideoBuffer;
      latest_width = self->_pendingVideoWidth;
      latest_height = self->_pendingVideoHeight;
      latest_capture_uptime = self->_pendingVideoCaptureUptime;
      self->_pendingVideoBuffer = nullptr;
      self->_pendingVideoWidth = 0;
      self->_pendingVideoHeight = 0;
      self->_pendingVideoCaptureUptime = 0;
      self->_videoDeliveryScheduled = false;
    }

    if (!latest_buffer) return;
    const uint64_t frame_count = ++self->_receivedVideoFrames;
    if (frame_count == 1 || frame_count % 300 == 0) {
      NSLog(@"CrossDesk delivered latest frame %llu (%ld x %ld)",
            static_cast<unsigned long long>(frame_count), (long)latest_width,
            (long)latest_height);
    }
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:
            @selector(rtcBridge:didReceivePixelBuffer:width:height:captureUptime:)]) {
      [delegate rtcBridge:self
          didReceivePixelBuffer:latest_buffer
                         width:latest_width
                        height:latest_height
                  captureUptime:latest_capture_uptime];
    }
    CVPixelBufferRelease(latest_buffer);
  });
}

- (void)resetVideoDelivery {
  CVPixelBufferRef pending_buffer = nullptr;
  {
    std::lock_guard<std::mutex> lock(_pendingVideoMutex);
    ++_videoDeliveryGeneration;
    pending_buffer = _pendingVideoBuffer;
    _pendingVideoBuffer = nullptr;
    _pendingVideoWidth = 0;
    _pendingVideoHeight = 0;
    _pendingVideoCaptureUptime = 0;
    _videoDeliveryScheduled = false;
  }
  if (pending_buffer) CVPixelBufferRelease(pending_buffer);
}

- (void)handleAudio:(const char *)data size:(size_t)size generation:(uint64_t)generation {
  if (!data || size < sizeof(int16_t) || size % sizeof(int16_t) != 0) return;
  NSData *pcm = [NSData dataWithBytes:data length:size];
  DispatchMain(^{
    if (![self isControllerGenerationActive:generation]) return;
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:
            @selector(rtcBridge:didReceiveAudioPCM:)]) {
      [delegate rtcBridge:self didReceiveAudioPCM:pcm];
    }
  });
}

- (void)handleData:(const char *)data
              size:(size_t)size
          sourceID:(const char *)sourceID
      sourceIDSize:(size_t)sourceIDSize
        generation:(uint64_t)generation {
  if (!data || size == 0 || !sourceID) return;
  const std::string source(sourceID, sourceIDSize);
  if (source == crossdesk::kTerminalStream) {
    if (!crossdesk::DesktopTerminal::IsFrame(data, size)) return;
    const std::string message(data, size);
    const uint64_t epoch = _state->tools_epoch.load();
    const auto received = crossdesk::DesktopTerminal::Clock::now();
    dispatch_async(_rtcQueue, ^{
      if (![self isControllerGenerationActive:generation] || !self->_state->ToolsReady() ||
          self->_state->tools_epoch.load() != epoch) return;
      self->_state->terminal.Receive(self->_state->TerminalLink(), message.data(), message.size(), received);
      [self tickRemoteTools];
    });
    return;
  }
  if (source == kControlStream && crossdesk::DesktopTcpForward::IsFrame(data, size)) {
    const std::string message(data, size);
    const uint64_t epoch = _state->tools_epoch.load();
    const uint64_t foreground = _state->tools_foreground_epoch.load();
    dispatch_async(_rtcQueue, ^{
      if (![self isControllerGenerationActive:generation] || !self->_state->ToolsReady() ||
          self->_state->tools_epoch.load() != epoch || !self->_state->tools_foreground.load() ||
          self->_state->tools_foreground_epoch.load() != foreground) return;
      self->_state->tcp_forward.Receive(self->_state->TcpLink(), message.data(), message.size());
      [self tickRemoteTools];
    });
    return;
  }
  if (source == kControlStream) {
    if (crossdesk::DesktopGamepad::IsFrame(data, size)) {
      const std::string message(data, size);
      const uint64_t epoch = _state->tools_epoch.load();
      const auto received = crossdesk::DesktopGamepad::Clock::now();
      dispatch_async(_rtcQueue, ^{
        if (![self isControllerGenerationActive:generation] || !self->_state->ToolsReady() ||
            self->_state->tools_epoch.load() != epoch) return;
        self->_state->gamepad->Receive(self->_state->GamepadLink(), message.data(), message.size(), false, received);
        [self tickRemoteTools];
      });
      return;
    }
    if (crossdesk::DesktopMicrophone::IsFrame(data, size)) {
      const std::string message(data, size);
      const uint64_t epoch = _state->tools_epoch.load();
      const auto received = crossdesk::DesktopMicrophone::Clock::now();
      dispatch_async(_rtcQueue, ^{
        if (![self isControllerGenerationActive:generation] || !self->_state->ToolsReady() ||
            self->_state->tools_epoch.load() != epoch) return;
        self->_state->microphone->Receive(self->_state->MicrophoneLink(), message.data(), message.size(), received);
        [self tickRemoteTools];
      });
      return;
    }
    if (crossdesk::DesktopPowerControl::IsFrame(data, size)) {
      if (size > 16 * 1024) return;
      const std::string message(data, size);
      const auto received = crossdesk::DesktopPowerControl::Clock::now();
      const uint64_t epoch = _state->tools_epoch.load();
      dispatch_async(_rtcQueue, ^{
        if (![self isControllerGenerationActive:generation] || !self->_state->ToolsReady() ||
            self->_state->tools_epoch.load() != epoch) return;
        self->_state->power.Receive(self->_state->PowerLink(), message.data(), message.size(), received);
        [self tickRemoteTools];
      });
      return;
    }
    if (DeviceTrustIdentity::IsChallenge(std::string_view(data, size))) {
      const std::string challenge(data, size);
      dispatch_async(_rtcQueue, ^{
        if (![self isControllerGenerationActive:generation] || !self->_state->controller_peer ||
            !self->_state->trust) return;
        auto proof = self->_state->trust->ChallengeResponse(challenge,
            self->_state->identity_base, "CrossDesk iOS");
        if (proof && !proof->empty())
          MiniRtcSendReliableDataFrame(self->_state->controller_peer, proof->data(), proof->size(), kControlStream);
      });
      return;
    }
    if (size <= 1024 && crossdesk::mobile_controller::IsVideoSubscriptionStatus(
            nlohmann::json::parse(data, data + size, nullptr, false))) {
      NSData *status = [NSData dataWithBytes:data length:size];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveVideoSubscription:)])
          [delegate rtcBridge:self didReceiveVideoSubscription:status];
      });
      return;
    }
    RemoteAction action{};
    if (!action.from_json(std::string(data, size))) return;
    if (action.type == ControlType::video_codec_status) {
      NSString *encoder = [NSString stringWithUTF8String:action.vcs.encoder];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didUpdateRemoteVideoEncoder:)])
          [delegate rtcBridge:self didUpdateRemoteVideoEncoder:encoder ?: @""];
      });
      return;
    }
    if (action.type == ControlType::privacy_status) {
      const auto message = action.to_json();
      NSData *status = [NSData dataWithBytes:message.data() length:message.size()];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceivePrivacyStatus:)])
          [delegate rtcBridge:self didReceivePrivacyStatus:status];
      });
      return;
    }
    if (action.type == ControlType::display_resolution_status ||
        action.type == ControlType::host_infomation) {
      const auto message = action.to_json();
      NSData *payload = [NSData dataWithBytes:message.data() length:message.size()];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveDisplayResolutions:)])
          [delegate rtcBridge:self didReceiveDisplayResolutions:payload];
      });
      if (action.type == ControlType::display_resolution_status) return;
    }
    if (action.type == ControlType::video_settings_status) {
      [self notifyVideoSettings:action.vs generation:generation];
      return;
    }
    if (action.type == ControlType::service_status) {
      const BOOL available = action.ss.available;
      NSString *stage = [NSString stringWithUTF8String:action.ss.interactive_stage];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveServiceAvailable:interactiveStage:)]) {
          [delegate rtcBridge:self didReceiveServiceAvailable:available interactiveStage:stage ?: @""];
        }
      });
      return;
    }
    if (action.type != ControlType::host_infomation) return;
    _state->clipboard_policy.SetSupported(action.i.supports_clipboard_policy);
    if (action.i.supports_clipboard_policy)
      [self sendMessage:_state->clipboard_policy.Message() reliable:YES stream:crossdesk::kClipboardPolicyStream];
    const BOOL supports_video_settings = action.i.supports_video_settings;
    const BOOL supports_high_frame_rate = action.i.supports_high_frame_rate;
    const BOOL supports_text_input = action.i.supports_text_input;
    const BOOL supports_touch = action.i.supports_native_touch;
    const BOOL supports_relative_mouse = action.i.supports_relative_mouse;
    dispatch_async(_rtcQueue, ^{
      if (![self isControllerGenerationActive:generation]) return;
      if (self->_state->game_pointer.relative != supports_relative_mouse) {
        // Release held bindings with the same packet format used to press them.
        self->_state->GameEvent(crossdesk::mobile_controller::GameControl::reset);
        self->_state->game_pointer.relative = supports_relative_mouse;
      }
    });
    NSString *platform = [NSString stringWithUTF8String:
        crossdesk::HostPlatformName(action.i.platform)];
    NSString *host_name = [[NSString alloc]
        initWithBytes:action.i.host_name
               length:action.i.host_name_size
             encoding:NSUTF8StringEncoding];
    NSString *app_version = crossdesk::IsValidAppVersion(action.i.app_version)
        ? [NSString stringWithUTF8String:action.i.app_version] : nil;
    NSMutableArray<NSString *> *display_names =
        [NSMutableArray arrayWithCapacity:action.i.display_num];
    NSMutableArray<NSValue *> *display_sizes =
        [NSMutableArray arrayWithCapacity:action.i.display_num];
    for (std::size_t index = 0; index < action.i.display_num; ++index) {
      NSString *name = action.i.display_list && action.i.display_list[index]
          ? [NSString stringWithUTF8String:action.i.display_list[index]]
          : nil;
      [display_names addObject:name ?: @""];
      const int width = action.i.left && action.i.right
          ? std::max(action.i.right[index] - action.i.left[index], 0)
          : 0;
      const int height = action.i.top && action.i.bottom
          ? std::max(action.i.bottom[index] - action.i.top[index], 0)
          : 0;
      [display_sizes addObject:[NSValue valueWithCGSize:CGSizeMake(width,
                                                                  height)]];
    }
    crossdesk::FreeRemoteAction(action);
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:
              @selector(rtcBridge:didReceiveHostName:appVersion:platform:displayNames:
                                  displaySizes:supportsVideoSettings:supportsHighFrameRate:supportsTextInput:supportsRelativeMouse:supportsNativeTouch:)]) {
        [delegate rtcBridge:self
            didReceiveHostName:host_name ?: @""
                    appVersion:app_version ?: @""
                      platform:platform
                  displayNames:display_names
                  displaySizes:display_sizes
         supportsVideoSettings:supports_video_settings
         supportsHighFrameRate:supports_high_frame_rate
             supportsTextInput:supports_text_input
         supportsRelativeMouse:supports_relative_mouse supportsNativeTouch:supports_touch];
      }
    });
    return;
  }

  if (source == kMouseStream) {
    if (size > 64 * 1024) return;
    const int display = _selectedDisplay.load();
    CrossDeskCursorState cursor{};
    cursor.receivedUptime = NSProcessInfo.processInfo.systemUptime;
    RemoteAction action{};
    if (!action.from_json(std::string(data, size))) return;
    if (action.type != ControlType::cursor_state) {
      crossdesk::FreeRemoteAction(action);
      return;
    }
    const auto& state = action.cs;
    cursor.sequence = state.seq;
    cursor.visible = state.visible;
    cursor.shape = static_cast<NSInteger>(state.shape);
    cursor.renderMode = static_cast<NSInteger>(state.render_mode);
    cursor.hiddenReason = static_cast<NSInteger>(state.hidden_reason);
    cursor.positionUpdate = state.position_update;
    cursor.positionValid = state.position_valid;
    cursor.x = state.x;
    cursor.y = state.y;
    cursor.visualOffsetX = state.visual_offset_x;
    cursor.visualOffsetY = state.visual_offset_y;
    cursor.displayIndex = state.display_id;
    cursor.bitmapID = state.bitmap_id;
    NSData *rgba = nil;
    const auto& image = action.cursor_bitmap;
    if (cursor.bitmapID && !image.argb_runs.empty()) {
      // The wire decoder has validated the run lengths, bounds and bitmap ID.
      const auto pixels = image.DecodeRgba();
      if (!pixels.empty()) {
        cursor.width = image.width;
        cursor.height = image.height;
        cursor.hotspotX = image.hotspot_x;
        cursor.hotspotY = image.hotspot_y;
        cursor.sourceWidth = image.source_width;
        cursor.sourceHeight = image.source_height;
        rgba = [NSData dataWithBytes:pixels.data() length:pixels.size()];
      }
    }
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation] || self->_selectedDisplay.load() != display) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveCursor:rgba:)]) {
        [delegate rtcBridge:self didReceiveCursor:cursor rgba:rgba];
      }
    });
    return;
  }

  if (source == crossdesk::kClipboardPolicyStream) {
    _state->clipboard_policy.Receive(data, size);
    return;
  }
  if (source == kClipboardStream) {
    if (!_state->clipboard_policy.Effective().receive) return;
    if (size > kMaxClipboardBytes || std::memchr(data, '\0', size)) return;
    NSString *text = [[NSString alloc] initWithBytes:data
                                              length:size
                                            encoding:NSUTF8StringEncoding];
    if (!text) return;
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      if (!self->_state->clipboard_policy.Effective().receive) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:
              @selector(rtcBridge:didReceiveClipboardText:)]) {
        [delegate rtcBridge:self didReceiveClipboardText:text];
      }
    });
    return;
  }

  if (source != kFileStream && source != kFileFeedbackStream) return;
  if (![self isControllerGenerationActive:generation] ||
      size > sizeof(crossdesk::FileChunkHeader) + UINT16_MAX + kFileChunkSize) return;
  // Reliable senders wait for file ACKs. Bound the callback queue even if a
  // malformed peer ignores that window; rejected packets never allocate disk.
  if (_fileQueuedPackets.fetch_add(1) >= 64) { --_fileQueuedPackets; return; }
  const std::string packet(data, size);
  const bool feedback = source == kFileFeedbackStream;
  const uint64_t epoch = _state->tools_epoch.load();
  dispatch_async(_rtcQueue, ^{
    --self->_fileQueuedPackets;
    if (self->_state->tools_epoch.load() != epoch || ![self ensureFileSession:generation]) return;
    if (feedback) self->_state->files->Ack(packet.data(), packet.size());
    else self->_state->files->Receive(packet.data(), packet.size());
  });
}

- (void)handleStats:(const MiniRtcNetTrafficStats *)stats
               mode:(MiniRtcTraversalMode)mode
         generation:(uint64_t)generation {
  if (!stats) return;
  const bool secure = stats->srtp_active;
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    if (self->_state->tools_secure && !secure) {
      ++self->_state->tools_epoch;
      self->_state->terminal_revision = 0;
      self->_state->last_terminal_status.clear();
    }
    self->_state->tools_secure = secure;
    [self tickRemoteTools];
  });
  const auto traffic = [](const MiniRtcInboundStats &inbound,
                          const MiniRtcOutboundStats &outbound) {
    return CrossDeskTrafficStats{inbound.bitrate, outbound.bitrate,
                                 inbound.loss_rate};
  };
  const CrossDeskNetworkStats snapshot{
      traffic(stats->video_inbound_stats, stats->video_outbound_stats),
      traffic(stats->audio_inbound_stats, stats->audio_outbound_stats),
      traffic(stats->data_inbound_stats, stats->data_outbound_stats),
      traffic(stats->total_inbound_stats, stats->total_outbound_stats),
      stats->rtt_ms, static_cast<BOOL>(stats->srtp_active),
      mode == MiniRtcTraversalMode::MiniRtcTraversalP2P ? CrossDeskTraversalModeDirect
      : mode == MiniRtcTraversalMode::MiniRtcTraversalRelay ? CrossDeskTraversalModeRelay
                                    : CrossDeskTraversalModeUnknown};
  NSString *decoder = [[NSString alloc]
      initWithBytes:stats->video_decoder
             length:strnlen(stats->video_decoder, sizeof(stats->video_decoder))
           encoding:NSUTF8StringEncoding];
  NSString *localEndpoint = [NSString stringWithUTF8String:stats->local_endpoint];
  NSString *remoteEndpoint = [NSString stringWithUTF8String:stats->remote_endpoint];
  DispatchMain(^{
    // Disconnect/reconnect can happen while this report waits on the UI queue.
    if (![self isControllerGenerationActive:generation]) return;
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:
            @selector(rtcBridge:didUpdateNetworkStats:localDecoder:localEndpoint:remoteEndpoint:)]) {
      [delegate rtcBridge:self didUpdateNetworkStats:snapshot localDecoder:decoder ?: @""
            localEndpoint:localEndpoint remoteEndpoint:remoteEndpoint];
    }
  });
}

@end
