from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


@unittest.skipUnless(shutil.which("swiftc"), "requires Swift Foundation toolchain")
class RemoteGamepadTest(unittest.TestCase):
    def test_axis_trigger_limits_and_authorization(self):
        source = Path(__file__).parents[1] / "CrossDeskMobile/RemoteGamepad.swift"
        with tempfile.TemporaryDirectory(prefix="crossdesk-ios-gamepad-") as directory:
            root = Path(directory)
            harness = root / "main.swift"
            harness.write_text(r'''
import Foundation
func check(_ condition: @autoclosure () -> Bool, _ reason: String) {
    if !condition() { fatalError(reason) }
}
check(GamepadInputValues.axis(-1) == -32768 && GamepadInputValues.axis(1) == 32767, "Full stick range lost")
for value in [-Float.infinity, Float.infinity, Float.nan, 0, 0.1, -0.1] {
    check(GamepadInputValues.axis(value) == 0, "Noise or nonfinite axis accepted")
}
check(GamepadInputValues.axis(-9) == -32768 && GamepadInputValues.axis(9) == 32767, "Out-of-range axis overflow")
check(GamepadInputValues.axis(0.56) == 16384 && GamepadInputValues.axis(-0.56) == -16384, "Dead-zone rescaling incorrect")
check(GamepadInputValues.trigger(-1) == 0 && GamepadInputValues.trigger(2) == 255, "Trigger not clamped")
check(GamepadInputValues.trigger(.nan) == 0 && GamepadInputValues.trigger(.infinity) == 0, "Invalid trigger not neutralized")
var sample = GamepadInputValues()
check(sample.values.allSatisfy { $0.intValue == 0 }, "Default report not neutral")
sample.buttons = 0x9011; sample.leftTrigger = 255; sample.rightX = -32768
check(sample.values.map(\.intValue) == [0x9011, 255, 0, 0, 0, -32768, 0], "Independent controls overlap")
check(!RemoteGamepadState().canStart, "Unknown peer accepts gamepad")
var value: [String: Any] = ["known": true, "available": true, "allowed": true, "waiting": false,
    "sending": false, "starting": false, "error": "", "epoch": 2]
func state() -> RemoteGamepadState { RemoteGamepadState.read(try! JSONSerialization.data(withJSONObject: value))! }
check(state().canStart, "Authorized gamepad rejected")
value["available"] = false
check(!state().canStart, "Missing virtual driver allowed")
value["available"] = true; value["allowed"] = false
check(!state().canStart, "Revoked gamepad allowed")
value["allowed"] = true; value["starting"] = true
check(!state().canStart && state().active, "Repeated start allowed")
value["starting"] = false; value["epoch"] = 0
check(!state().canStart, "Disconnected epoch accepted")
print("iOS gamepad axis range, dead zone, triggers, report layout and permission gates passed")
''')
            binary = root / "gamepad-test"
            subprocess.run([shutil.which("swiftc"), str(source), str(harness), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


@unittest.skipUnless(shutil.which("swiftc"), "requires Swift Foundation toolchain")
class RemoteMouseInputTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix="crossdesk-ios-mouse-")
        cls.addClassCleanup(temp.cleanup)
        root = Path(temp.name)
        source = Path(__file__).parents[1] / "CrossDeskMobile/Input/RemoteMouseInput.swift"
        harness = root / "main.swift"
        harness.write_text(r'''
import Foundation
func check(_ condition: @autoclosure () -> Bool, _ reason: String) {
    if !condition() { fatalError(reason) }
}
let local = CGPoint(x: 0.25, y: 0.75)
let host = CGPoint(x: 0.875, y: 0.125)
let latest = CGPoint(x: 0.625, y: 0.5)
var feedback = RemoteCursorFeedback()
@discardableResult
func receive(_ seq: UInt32, _ time: TimeInterval, display: Int = 1, update: Bool = true,
             point: CGPoint? = host, visible: Bool = true, shape: Int = 7, mode: Int = 1,
             reason: Int = 0, offset: CGPoint = .zero, id: UInt32 = 0, image: RemoteCursorBitmap? = nil) -> Bool {
    feedback.receive(sequence: seq, display: display, selectedDisplay: 1, positionUpdate: update,
        position: point, visible: visible, shape: shape, renderMode: mode, hiddenReason: reason,
        visualOffset: offset, bitmapID: id, bitmap: image, at: time)
}
func draw(_ time: TimeInterval, _ mode: RemoteMouseMode = .remote, input: TimeInterval? = nil,
          dragging: Bool = false) -> RemoteCursorPresentation? {
    feedback.presentation(mode: mode, local: local, lastInput: input, dragging: dragging, at: time)
}
let mouse = RemoteMouseInput()
func echo(_ seq: UInt32, _ point: CGPoint, mode: Int = 1, age: TimeInterval = 0) {
    mouse.updateFeedback {
        $0.receive(sequence: seq, display: 0, selectedDisplay: 0, positionUpdate: true,
                   position: point, visible: true, shape: 3, renderMode: mode, hiddenReason: 0,
                   visualOffset: CGPoint(x: 0.01, y: -0.01), bitmapID: 0, bitmap: nil,
                   at: ProcessInfo.processInfo.systemUptime - age)
    }
}
func tick() { RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.12)) }

switch CommandLine.arguments[1] {
case "ordering":
    check(receive(.max - 1, 10) && receive(.max, 10.1) && receive(0, 10.2, point: latest), "Wrap lost")
    check(!receive(0, 10.3) && !receive(.max, 10.4) && !receive(1 << 31, 10.5), "Replay accepted")
    check(draw(10.5)?.position == latest, "Stale message overwrote position")
    check(receive(1, 10.6, update: false, shape: 6), "Shape update lost")
    check(draw(10.6)?.position == latest && draw(10.6)?.shape == 6, "Shape-only moved cursor")
    check(draw(11.7)?.position == local && draw(11.7)?.shape == 6, "Shape renewed stale position")
    receive(2, 12, display: 0, shape: 2)
    check(draw(12) == nil && draw(12, .local)?.shape != 2, "Other display leaked into selected display")
    receive(3, 12.1, display: -1, point: nil, mode: 0)
    check(draw(12.1)?.position == local && draw(12.1)?.shape == 7, "Legacy shape-only fallback")
    receive(4, 12.2, display: -1, point: CGPoint(x: -1, y: 2), mode: 0)
    check(draw(12.2)?.position == CGPoint(x: 0, y: 1), "Missing display ID or bounds")
    check(!receive(5, 12.3, point: CGPoint(x: CGFloat.nan, y: 0)), "Nonfinite position accepted")
    check(!receive(5, 12.3, offset: CGPoint(x: 0, y: CGFloat.infinity)), "Nonfinite offset accepted")
    check(!receive(5, 12.3, shape: 29) && receive(5, 12.3), "Invalid sample advanced sequence")
case "visibility":
    check(draw(10)?.position == local && draw(10)?.shape == 0, "No cursor support on old host")
    receive(1, 10, mode: 2)
    for mode in RemoteMouseMode.allCases { check(draw(10, mode) == nil, "Embedded cursor duplicated") }
    receive(2, 11, mode: 3, reason: 2)
    check(feedback.hiddenReason == .systemSuppressed && feedback.renderMode == .hidden, "Lost metadata")
    for mode in RemoteMouseMode.allCases { check(draw(11, mode) == nil, "Hidden cursor recreated") }
    receive(3, 11.3, mode: 4, reason: 4)
    receive(4, 12.4, mode: 4, reason: 4)
    check(!receive(3, 12.45) && draw(12.49) == nil, "Unavailable samples broke ordering or visibility")
    check(draw(12.5)?.position == local && draw(12.5)?.shape == 0, "Failures extended deadline")
    receive(5, 12.6)
    check(draw(12.6)?.position == host && draw(12.6)?.shape == 7, "Healthy feedback did not recover")
    receive(6, 13, visible: false, mode: 0)
    check(draw(13) == nil, "Legacy visible=false ignored")
    receive(7, 13.1, shape: 1, mode: 0)
    check(draw(13.1) == nil, "Legacy none became an arrow")
    receive(8, 13.2, shape: 3, mode: 99)
    check(draw(13.2)?.shape == 3, "Unknown extension did not fall back to legacy shape")
case "bitmap":
    func bitmap(width: Int = 4, hotspot: Int = 1, source: Int = 1600, count: Int = 32) -> RemoteCursorBitmap? {
        RemoteCursorBitmap(id: 42, width: width, height: 2, hotspotX: hotspot, hotspotY: 1,
            sourceWidth: source, sourceHeight: 800, rgba: Data(repeating: 127, count: count))
    }
    check(bitmap(width: Int.max) == nil && bitmap(hotspot: 4) == nil && bitmap(hotspot: -1) == nil,
          "Unbounded bitmap or hotspot")
    check(bitmap(source: 0) == nil && bitmap(source: 32769) == nil && bitmap(count: 31) == nil,
          "Invalid source or RGBA length")
    let offset = CGPoint(x: -0.125, y: 0.25)
    receive(1, 10, offset: offset, id: 42, image: bitmap())
    receive(2, 10.1, offset: offset, id: 42)
    let cursor = draw(10.1)!
    check(cursor.bitmap?.id == 42 && cursor.position == host, "ID-only update lost bitmap or moved input")
    let video = CGSize(width: 800, height: 200)
    let frame = cursor.frame(in: video, source: video)
    check(frame == CGRect(x: 599.5, y: 74.75, width: 2, height: 0.5), "Source scaling, visual offset or hotspot")
    let zoom = cursor.frame(in: CGSize(width: 1600, height: 400), source: video)
    check(zoom == CGRect(x: 1199, y: 149.5, width: 4, height: 1), "Zoom scaled hotspot twice")
    receive(3, 10.2, shape: 5, id: 99, image: bitmap())
    check(draw(10.2)?.bitmap == nil && draw(10.2)?.shape == 5, "Wrong image reused")
    receive(4, 10.3, id: 42, image: bitmap())
    check(draw(10.3)?.bitmap != nil && draw(11.8)?.bitmap == nil, "Heartbeat recovery or expiry failed")
    receive(5, 12, id: 0)
    check(draw(12)?.bitmap == nil, "Legacy sample retained bitmap")
    check(draw(12)?.frame(in: video, source: video) == CGRect(x: 684, y: 9, width: 32, height: 32),
          "Legacy text cursor must use the glyph center as its hotspot")
    let old = RemoteCursorBitmap(id: 17, width: 4, height: 2, hotspotX: 1, hotspotY: 1,
                                 sourceWidth: 0, sourceHeight: 0, rgba: Data(repeating: 255, count: 32))
    receive(6, 12.1, id: 17, image: old)
    check(draw(12.1)?.frame(in: video, source: video) == CGRect(x: 699, y: 24, width: 4, height: 2),
          "Missing source resolution must use the selected display")
case "modes":
    check(mouse.mode == .smart && RemoteMouseMode.allCases.count == 4, "Default mouse mode")
    check(RemoteMouseMode.game.resolved(supportsRelativeMouse: false) == .local &&
          RemoteMouseMode.game.resolved(supportsRelativeMouse: true) == .game, "Relative capability ignored")
    mouse.mode = .local
    mouse.showVirtualPointer(at: local)
    echo(1, host)
    check(mouse.cursor?.position == local && mouse.cursor?.shape == 3, "Local mouse followed host position")
    mouse.mode = .remote
    mouse.viewportSize = CGSize(width: 200, height: 100)
    var sent: [(Float, Float, Int)] = []
    mouse.send = { x, y, flag, _ in sent.append((x, y, flag)) }
    mouse.setVirtualButton(left: true, down: true)
    check(sent[0].0 == 0.875 && sent[0].1 == 0.125, "Click missed the host hotspot")
    mouse.moveVirtualPointer(by: CGSize(width: -75, height: 37.5))
    echo(2, latest)
    check(mouse.cursor?.position == latest && mouse.virtualPointer == CGPoint(x: 0.5, y: 0.5), "Host mouse steered drag")
    mouse.releaseAll()
    check(sent.map { $0.2 } == [1, 0, 2] && sent[2].0 == 0.5 && sent[2].1 == 0.5, "Release used drawn position or offset")
    mouse.scroll(1)
    check(sent.last?.0 == 0.625 && sent.last?.1 == 0.5, "Wheel missed the host hotspot")
    mouse.mode = .game
    check(mouse.cursor?.position == latest, "Game lost visible host cursor")
    echo(3, latest, mode: 3)
    check(mouse.cursor == nil, "Hidden game cursor recreated")
    check(draw(10, .game) == nil, "Game created a local pointer without feedback")
    mouse.resetCursor(newSession: true)
    check(mouse.mode == .smart && mouse.virtualPointer == nil && mouse.cursor == nil, "Session leaked cursor state")
    echo(1, latest)
    check(mouse.cursor?.position == latest, "Sequence did not reset")
case "hardware":
    var sent: [(Float, Float, Int)] = []
    mouse.send = { x, y, flag, _ in sent.append((x, y, flag)) }
    mouse.showVirtualPointer(at: local)
    let screen = CGPoint(x: 20, y: 40)
    check(mouse.shouldMoveHardware(to: screen, stationary: false), "First hover ignored")
    mouse.position(x: 0.25, y: 0.75)
    echo(1, host)
    tick()
    check(mouse.cursor?.position == host && mouse.virtualPointer == local, "Hardware correction moved the bar")
    check(!mouse.shouldMoveHardware(to: screen, stationary: true), "Stationary click replayed the OS position")
    mouse.setHardwareButtons(1)
    echo(2, latest)
    check(!mouse.shouldMoveHardware(to: screen, stationary: false), "Duplicate move steered a held press")
    check(!mouse.shouldMoveHardware(to: screen, stationary: true), "Wheel lost the held point")
    mouse.setHardwareButtons(3)
    mouse.setHardwareButtons(0)
    check(sent.map { $0.2 } == [1, 3, 2, 4] && sent.allSatisfy { $0.0 == 0.875 && $0.1 == 0.125 },
          "Physical button edges left the displayed hotspot")
    echo(3, latest)
    tick()
    check(!mouse.shouldMoveHardware(to: screen, stationary: true) && mouse.x == 0.625 && mouse.y == 0.5,
          "Physical wheel lost smart correction")
    mouse.setVirtualButton(left: true, down: true)
    echo(4, host)
    mouse.setVirtualButton(left: true, down: false)
    check(!mouse.showsHardwareCursor && mouse.virtualPointer == latest && sent.suffix(2).allSatisfy {
        $0.0 == 0.625 && $0.1 == 0.5 }, "Virtual keys restored an invisible old point")
    mouse.mode = .local
    check(mouse.shouldMoveHardware(to: CGPoint(x: 21, y: 40), stationary: false), "Real motion ignored")
    mouse.position(x: 0.5, y: 0.75)
    mouse.scroll(-1)
    check(sent.last?.2 == 7 && sent.last?.0 == 0.5 && sent.last?.1 == 0.75, "Wheel restored old virtual point")
    mouse.resetHardwarePointer()
    check(mouse.shouldMoveHardware(to: CGPoint(x: 21, y: 40), stationary: false), "Stale device location")
case "timing":
    receive(1, 10.01)
    receive(2, 10.04, point: latest)
    check(draw(10.063, .smart, input: 10)?.position == local, "Early correction")
    check(feedback.nextDeadline(mode: .smart, lastInput: 10, dragging: false, at: 10.04) == 10.064,
          "Missing idle wakeup")
    check(draw(10.064, .smart, input: 10)?.position == latest, "Did not apply latest feedback")
    check(draw(10.2, .smart, input: 10, dragging: true)?.position == local, "Dragging jumped")
    check(draw(10.2, .smart, input: 10.05)?.position == local, "Echo predating movement replayed")
    check(draw(10.2, .remote, input: 10.19, dragging: true)?.position == latest, "Remote drag used local coordinates")
    check(draw(11.54, .smart, input: 10)?.position == local, "Stale smart feedback")
case "timers":
    mouse.showVirtualPointer(at: local)
    mouse.position(x: 0.25, y: 0.75)
    echo(1, host)
    echo(2, latest)
    tick()
    check(mouse.cursor?.position == latest && mouse.virtualPointer == latest && mouse.x == 0.625,
          "No idle reconciliation without a second packet")
    mouse.setGestureLeft(true)
    echo(3, host)
    tick()
    check(mouse.cursor?.position == latest && mouse.x == 0.625, "Held gesture snapped back")
    mouse.releaseAll()
    mouse.setHardwareButtons(1)
    echo(4, host)
    tick()
    check(mouse.cursor?.position == latest, "Hardware drag snapped back")
    mouse.releaseAll()
    mouse.barDragging = true
    echo(5, host)
    tick()
    check(mouse.virtualPointer == latest, "Virtual mouse bar snapped back")
    mouse.surfaceDragging = true
    mouse.barDragging = false
    check(mouse.cursor?.position == latest, "Touch drag lost ownership")
    mouse.surfaceDragging = false
    check(mouse.cursor?.position == host, "Pending feedback was lost on lift")
    mouse.mode = .remote
    echo(6, latest, mode: 3, age: 1.44)
    check(mouse.cursor == nil, "Hidden sample ignored")
    tick()
    check(mouse.cursor?.position == host && mouse.cursor?.shape == 0 && mouse.cursor?.visualOffset == .zero,
          "No expiry timer or stale appearance")
    echo(7, latest)
    check(mouse.cursor?.position == latest && mouse.mode == .remote, "Failed to recover selected mode")
default: fatalError("Unknown case")
}
''')
        cls.binary = root / "mouse-test"
        subprocess.run([shutil.which("swiftc"), "-swift-version", "5", str(source), str(harness),
                        "-o", str(cls.binary)], check=True)

    def run_case(self, name):
        result = subprocess.run([str(self.binary), name], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_sequence_display_and_position_updates(self):
        self.run_case("ordering")

    def test_visibility_timeout_and_recovery(self):
        self.run_case("visibility")

    def test_bitmap_cache_scale_and_hotspot(self):
        self.run_case("bitmap")

    def test_modes_and_independent_operation_point(self):
        self.run_case("modes")

    def test_hardware_and_virtual_handoff(self):
        self.run_case("hardware")

    def test_smart_mouse_timing(self):
        self.run_case("timing")

    def test_idle_refresh_and_held_buttons(self):
        self.run_case("timers")


if __name__ == "__main__":
    unittest.main()
