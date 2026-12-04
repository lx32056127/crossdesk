"""Run the production iOS power request gate with the Swift Foundation runtime."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


@unittest.skipUnless(shutil.which("swiftc"), "requires Swift Foundation toolchain")
class RemotePowerTest(unittest.TestCase):
    def test_authorization_confirmation_and_reconnect(self):
        source = Path(__file__).parents[1] / "CrossDeskMobile/RemotePower.swift"
        with tempfile.TemporaryDirectory(prefix="crossdesk-ios-power-") as directory:
            root = Path(directory)
            harness = root / "main.swift"
            harness.write_text(r'''
import Foundation
func check(_ condition: @autoclosure () -> Bool, _ reason: String) {
    if !condition() { fatalError(reason) }
}
func status(epoch: UInt64, allowed: Bool = true, state: String = "idle") -> RemotePowerState {
    let data = try! JSONSerialization.data(withJSONObject: ["known": true, "supported": true,
        "allowed": allowed, "waiting": false, "state": state, "action": "", "error": "",
        "remaining": 0, "epoch": epoch])
    return RemotePowerState.read(data)!
}
var state = RemotePowerState()
check(!state.begin("shutdown", delay: 0, epoch: 1), "Unknown peer accepted a power request")
state = status(epoch: 1, allowed: false)
check(!state.begin("shutdown", delay: 0, epoch: 1), "Unapproved peer accepted a power request")
state = status(epoch: 2)
check(!state.begin("shutdown", delay: 0, epoch: 1), "Old confirmation acted on a new session")
check(!state.begin("shutdown", delay: -1, epoch: 2), "Negative delay accepted")
check(!state.begin("shutdown", delay: 86401, epoch: 2), "Unbounded delay accepted")
check(!state.begin("hibernate", delay: 0, epoch: 2), "Unknown command accepted")
check(state.begin("restart", delay: 86400, epoch: 2), "Authorized schedule failed")
check(!state.begin("shutdown", delay: 0, epoch: 2), "Repeated tap created another request")
state = status(epoch: 2, state: "scheduled")
check(!state.begin("restart", delay: 0, epoch: 2), "Schedule overwritten without cancellation")
check(!state.begin("cancel", delay: 10, epoch: 2), "Cancellation accepted a misleading delay")
check(state.begin("cancel", delay: 0, epoch: 2), "Cancellation rejected")
check(RemotePowerState.read(Data("{}".utf8)) == nil, "Malformed status gained defaults")
print("iOS power authorization, delayed requests, repeated taps and stale confirmations passed")
''')
            binary = root / "power-test"
            subprocess.run([shutil.which("swiftc"), str(source), str(harness), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)
