from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


@unittest.skipUnless(shutil.which("swiftc"), "requires Swift Foundation toolchain")
class RemoteMicrophoneTest(unittest.TestCase):
    def test_permissions_pcm_limits_and_capture_generation(self):
        source = Path(__file__).parents[1] / "CrossDeskMobile/RemoteMicrophone.swift"
        with tempfile.TemporaryDirectory(prefix="crossdesk-ios-microphone-") as directory:
            root = Path(directory)
            harness = root / "main.swift"
            harness.write_text(r'''
import Foundation
func check(_ condition: @autoclosure () -> Bool, _ reason: String) {
    if !condition() { fatalError(reason) }
}
let queue = MicrophonePcmQueue()
let first = queue.start()
let block = Data(repeating: 1, count: 960)
queue.append(Data(repeating: 1, count: 480), generation: first, now: 1)
check(queue.read(now: 1) == nil, "Partial audio emitted")
queue.append(Data(repeating: 1, count: 480), generation: first, now: 1.001)
check(queue.read(now: 1.002) == block, "10 ms chunk corrupted")
for index in 0..<20 { queue.append(Data(repeating: UInt8(index), count: 960), generation: first, now: 2) }
for index in 12..<20 { check(queue.read(now: 2) == Data(repeating: UInt8(index), count: 960), "80 ms queue did not retain latest audio") }
check(queue.read(now: 2) == nil, "Queue exceeded 80 ms")
queue.append(block, generation: first, now: 3)
check(queue.read(now: 3.101) == nil, "Stale audio emitted")
queue.append(Data(repeating: 1, count: 480), generation: first, now: 4)
queue.append(Data(repeating: 2, count: 480), generation: first, now: 4.2)
check(queue.read(now: 4.2) == nil, "Stale partial audio spliced into new samples")
queue.stop()
queue.append(block, generation: first, now: 5)
check(queue.read(now: 5) == nil, "Stopped capture accepted late callback")
let second = queue.start()
queue.append(block, generation: first, now: 6)
check(queue.read(now: 6) == nil, "Old callback crossed capture restart")
queue.append(Data(repeating: 0, count: 960), generation: second, now: 6)
check(queue.read(now: 6)?.count == 960, "Silent PCM incorrectly treated as device failure")
queue.append(Data(repeating: 1, count: 959), generation: second, now: 7)
check(queue.read(now: 7) == nil, "Odd PCM length accepted")
check(!RemoteMicrophoneState().canStart, "Unknown peer permits recording")
var value: [String: Any] = ["known": true, "available": true, "allowed": true, "waiting": false,
    "sending": false, "starting": false, "error": "", "epoch": 3]
func state() -> RemoteMicrophoneState { RemoteMicrophoneState.read(try! JSONSerialization.data(withJSONObject: value))! }
check(state().canStart, "Authorized microphone blocked")
value["allowed"] = false
check(!state().canStart, "Revoked microphone permitted")
value["allowed"] = true; value["starting"] = true
check(!state().canStart && state().active, "Start handshake allows another start")
value["starting"] = false; value["epoch"] = 0
check(!state().canStart, "Disconnected microphone enabled")
print("iOS microphone permissions, bounded PCM, expiry, silence and stale capture isolation passed")
''')
            binary = root / "microphone-test"
            subprocess.run([shutil.which("swiftc"), str(source), str(harness), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
