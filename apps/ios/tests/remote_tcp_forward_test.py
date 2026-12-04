"""Run iOS forwarding state/preset validation using the production Swift code."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


@unittest.skipUnless(shutil.which("swiftc"), "requires Swift Foundation toolchain")
class RemoteTcpForwardTest(unittest.TestCase):
    def test_ports_state_and_presets(self):
        source = Path(__file__).parents[1] / "CrossDeskMobile/RemoteTcpForward.swift"
        with tempfile.TemporaryDirectory(prefix="crossdesk-ios-tcp-") as directory:
            root = Path(directory)
            harness = root / "main.swift"
            harness.write_text(r'''
import Foundation
func check(_ condition: @autoclosure () -> Bool, _ reason: String) {
    if !condition() { fatalError(reason) }
}
func data(_ value: Any) -> Data { try! JSONSerialization.data(withJSONObject: value) }
let invalid = ["", "0", "65536", "-1", "1.5", "+80", "80abc", "８０", "123456789012345"]
for text in invalid { check(RemoteTcpForwardState.port(text) == nil, "Invalid port: \(text)") }
check(RemoteTcpForwardState.port(" 65535 ") == 65535, "Maximum port rejected")
check(RemoteTcpForwardState.port("1") == 1, "Minimum port rejected")
check(!RemoteTcpForwardState().canStart, "Unknown connection can start forwarding")
let rule: [String: Any] = ["id": 1, "local": 8000, "service": 80, "streams": 2, "status": "监听中"]
var status: [String: Any] = ["ready": true, "epoch": 12, "error": "", "rules": [rule]]
var state = RemoteTcpForwardState.read(data(status))!
check(state.canStart && state.rules[0].streams == 2, "Valid listener not exposed")
status["epoch"] = 0
check(!RemoteTcpForwardState.read(data(status))!.canStart, "Disconnected epoch enabled start")
status["rules"] = [rule, rule]
check(RemoteTcpForwardState.read(data(status)) == nil, "Duplicate listeners accepted")
status["rules"] = [rule.merging(["local": 8000.5]) { _, new in new }]
check(RemoteTcpForwardState.read(data(status)) == nil, "Fractional port truncated")
status["rules"] = [rule.merging(["streams": 33]) { _, new in new }]
check(RemoteTcpForwardState.read(data(status)) == nil, "Unbounded stream count accepted")
check(RemoteTcpForwardState.read(Data("{}".utf8)) == nil, "Missing native state accepted")
let preset = RemoteTcpPreset(local: 8080, service: 80)
let saved = RemoteTcpPreset.write([preset, preset, RemoteTcpPreset(local: 0, service: 1)])!
check(RemoteTcpPreset.read(saved) == [preset], "Invalid or duplicate preset persisted")
let json = try! JSONSerialization.jsonObject(with: saved) as! [[String: Any]]
check(Set(json[0].keys) == Set(["local", "service"]), "A session grant was persisted")
let restored = RemoteTcpPreset.read(data([["local": 8080, "service": 80, "epoch": 999, "enabled": true]]))
check(restored == [preset] && !RemoteTcpForwardState().canStart, "Restore activated a listener")
for value in ["80", 1.5, -1, 65536] as [Any] {
    check(RemoteTcpPreset.read(data([["local": value, "service": 80]])).isEmpty, "Invalid saved port accepted")
}
let many = (1...100).map { RemoteTcpPreset(local: $0, service: 80) }
check(RemoteTcpPreset.read(RemoteTcpPreset.write(many)).count == 32, "Preset limit ignored")
check(RemoteTcpPreset.read(Data(repeating: 32, count: 32769)).isEmpty, "Oversized preset accepted")
print("iOS TCP ports, native status, preset limits and inactive restore passed")
''')
            binary = root / "tcp-test"
            subprocess.run([shutil.which("swiftc"), str(source), str(harness), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
