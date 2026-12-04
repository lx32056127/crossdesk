"""Run production iOS terminal parsing and input boundaries with Swift."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


@unittest.skipUnless(shutil.which("swiftc"), "requires Swift Foundation toolchain")
class RemoteTerminalTest(unittest.TestCase):
    def test_authorization_frames_tabs_and_input(self):
        source = Path(__file__).parents[1] / "CrossDeskMobile/RemoteTerminal.swift"
        with tempfile.TemporaryDirectory(prefix="crossdesk-ios-terminal-") as directory:
            root = Path(directory)
            harness = root / "main.swift"
            harness.write_text(r'''
import Foundation
func check(_ condition: @autoclosure () -> Bool, _ reason: String) {
    if !condition() { fatalError(reason) }
}
func data(_ value: Any) -> Data { try! JSONSerialization.data(withJSONObject: value) }
let tab: [String: Any] = ["id": 1, "shell": "powershell", "state": "open", "error": "", "exit": 0]
let span: [Any] = [0, 0, 4, "中文", 0xff00ff, 0, true]
let frame: [String: Any] = ["id": 1, "revision": 42, "columns": 80, "rows": 24, "spans": [span]]
var payload: [String: Any] = ["known": true, "allowed": true, "unavailable": "", "epoch": 10,
    "tabs": [tab], "selected": 1, "error": "", "frame": frame]
let empty = RemoteTerminalState()
check(!empty.canInput && !empty.canOpen, "Unknown peer enabled terminal")
let state = RemoteTerminalState.read(data(payload), previous: empty)!
check(state.canInput && state.canOpen && state.frame?.spans[0].text == "中文", "Authorized Unicode frame lost")
payload.removeValue(forKey: "frame")
check(RemoteTerminalState.read(data(payload), previous: state)?.frame == state.frame, "Metadata dropped unchanged screen")
payload["epoch"] = 11
check(RemoteTerminalState.read(data(payload), previous: state)?.frame == nil, "Old screen crossed reconnect")
payload["allowed"] = false
check(!RemoteTerminalState.read(data(payload), previous: state)!.canInput, "Revocation kept input enabled")
payload["allowed"] = true
payload["tabs"] = [tab.merging(["state": "detached"]) { _, new in new }]
check(!RemoteTerminalState.read(data(payload), previous: state)!.canInput, "Detached terminal accepts input")
payload["tabs"] = [tab, tab]
check(RemoteTerminalState.read(data(payload), previous: state) == nil, "Duplicate IDs accepted")
payload["tabs"] = (1...5).map { id in tab.merging(["id": id]) { _, new in new } }
check(!RemoteTerminalState.read(data(payload), previous: state)!.canOpen, "Sixth session allowed")
payload["tabs"] = [tab]
payload["frame"] = frame.merging(["spans": [[0, 79, 4, "中文", 1, 0, false]]]) { _, new in new }
check(RemoteTerminalState.read(data(payload), previous: empty) == nil, "Out-of-grid span accepted")
payload["frame"] = frame.merging(["rows": 1000000]) { _, new in new }
check(RemoteTerminalState.read(data(payload), previous: empty) == nil, "Unbounded grid accepted")
check(RemoteTerminalState.input("hello\0world") == nil, "NUL command accepted")
check(RemoteTerminalState.input(String(repeating: "中", count: 2666))?.count == 7998, "Valid UTF-8 boundary rejected")
check(RemoteTerminalState.input(String(repeating: "中", count: 2667)) == nil, "UTF-8 byte limit bypassed")
check(RemoteTerminalState.input(String(repeating: "a", count: 8000))?.count == 8000, "Exact byte boundary rejected")
check(RemoteTerminalState.input(String(repeating: "a", count: 8001)) == nil, "Oversized input accepted")
print("iOS terminal permissions, frame continuity, reconnect isolation, five tabs and UTF-8 input passed")
''')
            binary = root / "terminal-test"
            subprocess.run([shutil.which("swiftc"), str(source), str(harness), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
