"""Exercise the production live-video settings state with the Swift Foundation runtime."""

from pathlib import Path
import subprocess
import shutil
import tempfile
import unittest


@unittest.skipUnless(shutil.which("swiftc"), "requires Swift Foundation toolchain")
class VideoSettingsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="crossdesk-video-settings-tests-")
        cls.addClassCleanup(cls.temp.cleanup)
        root = Path(cls.temp.name)
        harness = root / "VideoSettingsTests.swift"
        harness.write_text(r'''
import Foundation
func expect(_ condition: @autoclosure () -> Bool, _ message: String) {
    if !condition() { fatalError(message) }
}

@main
enum VideoSettingsTests {
    static func main() {
        let test = CommandLine.arguments[1]
        let initial = RemoteVideoSettings(preference: 0)
        let first = RemoteVideoSettings(quality: 1, frameRate: 30, preference: 2)
        let second = RemoteVideoSettings(quality: 0, frameRate: 60, preference: 1)
        var state = RemoteVideoSettingsState(preference: 0)
        expect(state.selection == initial, "Session starts with the saved preference")
        expect(state.begin(first) == nil, "Old hosts cannot receive live settings")
        state.setSupported(true)

        if test == "invalid" {
            for quality in -1...3 {
                for frameRate in [0, 24, 30, 60, 120] {
                    for preference in -1...3 {
                        let settings = RemoteVideoSettings(quality: quality,
                            frameRate: frameRate, preference: preference)
                        let valid = (0...2).contains(quality) &&
                            [30, 60].contains(frameRate) && (0...2).contains(preference)
                        expect((state.begin(settings) != nil) == valid,
                               "Only desktop protocol values can be submitted")
                    }
                }
            }
            return
        }

        if test == "bitrate" {
            state.setSupported(true, highFrameRate: true)
            state.setBitrateSupported(true)
            let game = RemoteVideoSettings(quality: 1, frameRate: 144, preference: 0, bitrateMbps: 20)
            let office = RemoteVideoSettings(quality: 2, frameRate: 60, preference: 1, bitrateMbps: 40)
            let gameID = state.begin(game)!, officeID = state.begin(office)!
            func reply(_ id: UInt32, _ accepted: Bool) -> Data {
                return try! JSONSerialization.data(withJSONObject: ["type": "deskhub_preview_status",
                    "version": 1, "request_id": id, "accepted": accepted])
            }
            state.receive(game, requestID: officeID, accepted: true)
            expect(state.pending && state.applied == initial, "Wrong protocol cannot acknowledge a subscription")
            state.receiveSubscription(reply(officeID + 1, true))
            expect(state.pending, "Unknown reply is ignored")
            state.receiveSubscription(reply(gameID, true))
            expect(state.selection == office && state.applied == game, "Old success establishes rollback only")
            state.receiveSubscription(reply(officeID, false))
            expect(state.selection == game && state.failed, "Rejection restores bitrate and video together")
            let retry = state.begin(office)!
            state.expire(requestID: retry)
            state.receiveSubscription(reply(retry, true))
            expect(state.selection == office && !state.failed, "Late confirmation preserves bitrate")
            expect(state.begin(RemoteVideoSettings(bitrateMbps: 101)) == nil, "Ceiling is bounded")
            state.setSupported(false)
            state.receiveSubscription(reply(retry, true))
            expect(!state.pending && !state.supportsBitrate, "Capability loss disables bitrate")
            return
        }
        if test == "profiles" {
            let defaults = UserDefaults(suiteName: "CrossDeskVideoSettingsTests")!
            defer { defaults.removePersistentDomain(forName: "CrossDeskVideoSettingsTests") }
            defaults.set(Data(#"{"quality":1,"frameRate":30,"preference":0}"#.utf8), forKey: "videoProfile:host:0")
            let migrated = RemoteVideoProfileStore.load(mode: 0, key: "host", defaults: defaults)
            expect(migrated.quality == 1 && migrated.frameRate == 30 && migrated.bitrateMbps == 0, "Old profiles migrate")
            let game = RemoteVideoSettings(quality: 1, frameRate: 144, preference: 0, bitrateMbps: 20)
            let office = RemoteVideoSettings(quality: 2, frameRate: 60, preference: 1, bitrateMbps: 40)
            RemoteVideoProfileStore.remember(game, key: "host", defaults: defaults)
            RemoteVideoProfileStore.remember(office, key: "host", defaults: defaults)
            expect(RemoteVideoProfileStore.load(mode: 0, key: "host", defaults: defaults) == game, "Game profile isolated")
            expect(RemoteVideoProfileStore.selected(key: "host", fallback: 0, defaults: defaults) == office, "Office profile restored")
            return
        }

        let firstID = state.begin(first)!
        expect(state.pending && state.selection == first, "Selection is optimistic")
        expect(state.applied == initial, "Submission is not confirmation")

        if test == "accepted" {
            state.receive(first, requestID: firstID, accepted: true)
            expect(!state.pending && !state.failed && state.selection == first,
                   "An accepted response commits the selection")
            state.expire(requestID: firstID)
            expect(!state.failed, "A completed request cannot time out")
        } else if test == "rejected" {
            state.receive(first, requestID: firstID, accepted: false)
            expect(state.failed && !state.pending && state.selection == initial,
                   "Rejection rolls back the optimistic selection")
            expect(state.begin(first) != nil && !state.failed && state.pending,
                   "A failed selection can be retried")
        } else if test == "superseded" {
            let secondID = state.begin(second)!
            state.receive(first, requestID: firstID, accepted: true)
            state.expire(requestID: firstID)
            expect(state.selection == second && state.pending,
                   "An old reply or timeout cannot overwrite a newer selection")
            state.receive(second, requestID: secondID, accepted: false)
            expect(state.selection == first && state.failed,
                   "Rollback uses the most recently acknowledged settings")
        } else if test == "out_of_order" {
            let secondID = state.begin(second)!
            state.receive(second, requestID: secondID, accepted: true)
            state.receive(first, requestID: firstID, accepted: true)
            expect(state.selection == second && state.applied == second && !state.failed,
                   "A stale success cannot revert a newer success")
            state.receive(first, requestID: secondID + 1, accepted: true)
            expect(state.applied == second, "Unsent request IDs are ignored")
        } else if test == "timeout" {
            state.expire(requestID: firstID)
            expect(state.failed && !state.pending && state.selection == initial,
                   "Timeout restores the last applied settings")
            state.receive(first, requestID: firstID, accepted: true)
            expect(state.selection == first && !state.failed,
                   "A late confirmation reconciles the actual remote state")
        } else if test == "unsupported" {
            state.setSupported(false)
            state.receive(first, requestID: firstID, accepted: true)
            state.expire(requestID: firstID)
            expect(!state.pending && !state.failed && state.selection == initial,
                   "Losing capability clears pending feedback and ignores replies")
            expect(state.begin(second) == nil, "Unavailable controls cannot send")
            state = RemoteVideoSettingsState(preference: 2)
            expect(!state.supported && state.requestID == 0 &&
                   state.selection == RemoteVideoSettings(preference: 2),
                   "A new session resets capability, request IDs and settings")
        } else {
            fatalError("Unknown test")
        }
    }
}
''')
        source = Path(__file__).resolve().parents[1] / "CrossDeskMobile/RemoteVideoSettings.swift"
        cls.binary = root / "video-settings-tests"
        subprocess.run([shutil.which("swiftc"), str(source), str(harness),
                        "-o", str(cls.binary)], check=True, capture_output=True, text=True)

    def test_bitrate_replies(self):
        self.run_case("bitrate")

    def test_profile_migration_and_modes(self):
        self.run_case("profiles")

    def test_protocol_values(self):
        self.run_case("invalid")

    def test_acceptance(self):
        self.run_case("accepted")

    def test_rejection_and_retry(self):
        self.run_case("rejected")

    def test_rapid_changes(self):
        self.run_case("superseded")

    def test_out_of_order_responses(self):
        self.run_case("out_of_order")

    def test_timeout_and_late_confirmation(self):
        self.run_case("timeout")

    def test_unsupported_and_new_session(self):
        self.run_case("unsupported")

    def run_case(self, name):
        subprocess.run([str(self.binary), name], check=True, capture_output=True, text=True)


if __name__ == "__main__":
    unittest.main()
