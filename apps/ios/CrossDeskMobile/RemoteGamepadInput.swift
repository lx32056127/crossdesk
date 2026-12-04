import Foundation
import Combine
import GameController
import CoreHaptics

final class RemoteGamepadInput: NSObject, ObservableObject, CrossDeskGamepadSource {
    struct Device: Identifiable { let id: UInt32; let name: String }
    @Published private(set) var devices: [Device] = []
    private let queue = DispatchQueue(label: "cn.crossdesk.mobile.gamepad")
    private var controllers: [UInt32: GCController] = [:]
    private var nextID: UInt32 = 0
    private var selected: UInt32 = 0
    private var focused = false
    private var report = GamepadInputValues()
    private var observers: [NSObjectProtocol] = []
    private var engines: [(CHHapticEngine, Float)] = []
    private var players: [CHHapticPatternPlayer] = []

    override init() {
        super.init()
        for name in [NSNotification.Name.GCControllerDidConnect, NSNotification.Name.GCControllerDidDisconnect] {
            observers.append(NotificationCenter.default.addObserver(forName: name, object: nil, queue: .main) { [weak self] _ in self?.refresh() })
        }
    }
    deinit {
        observers.forEach { NotificationCenter.default.removeObserver($0) }
        for controller in controllers.values { controller.extendedGamepad?.valueChangedHandler = nil }
        stopRumble()
    }

    func refresh() {
        let connected = GCController.controllers().filter { $0.extendedGamepad != nil }
        devices = queue.sync {
            for (id, controller) in Array(controllers) where !connected.contains(where: { $0 === controller }) {
                controller.extendedGamepad?.valueChangedHandler = nil
                controllers.removeValue(forKey: id)
                if selected == id { closeLocked() }
            }
            for controller in connected where !controllers.values.contains(where: { $0 === controller }) {
                guard controllers.count < 16, nextID < UInt32.max else { continue }
                nextID += 1
                let id = nextID
                controllers[id] = controller
                controller.handlerQueue = queue
                controller.extendedGamepad?.valueChangedHandler = { [weak self] pad, _ in
                    guard let self, self.selected == id, self.focused else { return }
                    self.report = Self.sample(pad)
                }
            }
            return controllers.map { Device(id: $0.key, name: $0.value.vendorName ?? "Gamepad") }.sorted { $0.id < $1.id }
        }
    }
    func setFocused(_ focused: Bool) {
        queue.sync {
            self.focused = focused
            report = GamepadInputValues()
            if !focused { stopRumble() }
        }
    }
    func openGamepad(_ id: UInt32) -> Bool {
        queue.sync {
            closeLocked()
            guard controllers[id]?.extendedGamepad != nil else { return false }
            selected = id
            return true
        }
    }
    func closeGamepad() { queue.sync { closeLocked() } }
    func pollGamepad() -> [NSNumber]? {
        queue.sync {
            guard selected > 0, controllers[selected] != nil else { return nil }
            return (focused ? report : GamepadInputValues()).values
        }
    }
    func rumbleGamepad(_ large: UInt8, small: UInt8) {
        // Serialize with controller events and focus changes. A stale feedback
        // callback cannot outlive deselection or keep a motor running.
        queue.sync {
            guard selected > 0, focused, large > 0 || small > 0,
                  let haptics = controllers[selected]?.haptics else { stopRumble(); return }
            do {
                if engines.isEmpty {
                    if haptics.supportedLocalities.contains(.leftHandle), haptics.supportedLocalities.contains(.rightHandle) {
                        if let engine = haptics.createEngine(withLocality: .leftHandle) { engines.append((engine, 0)) }
                        if let engine = haptics.createEngine(withLocality: .rightHandle) { engines.append((engine, 1)) }
                    } else if let engine = haptics.createEngine(withLocality: .handles) { engines.append((engine, 2)) }
                }
                players.forEach { try? $0.stop(atTime: CHHapticTimeImmediate) }
                players.removeAll()
                for (engine, side) in engines {
                    let intensity = Float(side == 0 ? large : side == 1 ? small : max(large, small)) / 255
                    guard intensity > 0 else { continue }
                    try engine.start()
                    let event = CHHapticEvent(eventType: .hapticContinuous,
                        parameters: [CHHapticEventParameter(parameterID: .hapticIntensity, value: intensity),
                                     CHHapticEventParameter(parameterID: .hapticSharpness, value: side == 0 ? 0.2 : 0.8)],
                        relativeTime: 0, duration: 0.25)
                    let player = try engine.makePlayer(with: CHHapticPattern(events: [event], parameters: []))
                    try player.start(atTime: CHHapticTimeImmediate)
                    players.append(player)
                }
            } catch { stopRumble() }
        }
    }
    private func closeLocked() {
        selected = 0
        report = GamepadInputValues()
        stopRumble()
    }
    private func stopRumble() {
        players.forEach { try? $0.stop(atTime: CHHapticTimeImmediate) }
        players.removeAll()
        for (engine, _) in engines { engine.stop(completionHandler: nil) }
        engines.removeAll()
    }
    private static func sample(_ pad: GCExtendedGamepad) -> GamepadInputValues {
        var result = GamepadInputValues()
        let buttons: [(GCControllerButtonInput?, UInt16)] = [
            (pad.dpad.up, 0x0001), (pad.dpad.down, 0x0002), (pad.dpad.left, 0x0004), (pad.dpad.right, 0x0008),
            (pad.buttonMenu, 0x0010), (pad.buttonOptions, 0x0020),
            (pad.leftThumbstickButton, 0x0040), (pad.rightThumbstickButton, 0x0080),
            (pad.leftShoulder, 0x0100), (pad.rightShoulder, 0x0200),
            (pad.buttonA, 0x1000), (pad.buttonB, 0x2000), (pad.buttonX, 0x4000), (pad.buttonY, 0x8000)]
        for (button, mask) in buttons where button?.isPressed == true { result.buttons |= mask }
        result.leftTrigger = GamepadInputValues.trigger(pad.leftTrigger.value)
        result.rightTrigger = GamepadInputValues.trigger(pad.rightTrigger.value)
        result.leftX = GamepadInputValues.axis(pad.leftThumbstick.xAxis.value)
        result.leftY = GamepadInputValues.axis(pad.leftThumbstick.yAxis.value)
        result.rightX = GamepadInputValues.axis(pad.rightThumbstick.xAxis.value)
        result.rightY = GamepadInputValues.axis(pad.rightThumbstick.yAxis.value)
        return result
    }
}
