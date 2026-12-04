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


if __name__ == "__main__":
    unittest.main()
