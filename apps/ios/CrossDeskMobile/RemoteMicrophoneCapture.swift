import AVFoundation
import Foundation

// Both audio engines configure the single iOS audio session through this lock.
// Playback cannot switch a running microphone back to the playback-only category.
enum RemoteAudioSession {
    private static let lock = NSRecursiveLock()
    private static var recording = false
    private static var playback = false

    static func beginPlayback() throws {
        lock.lock(); defer { lock.unlock() }
        let audio = AVAudioSession.sharedInstance()
        if !recording { try audio.setCategory(.playback, mode: .moviePlayback, options: [.mixWithOthers]) }
        try audio.setActive(true)
        playback = true
    }
    static func endPlayback() {
        lock.lock(); defer { lock.unlock() }
        playback = false
        if !recording { try? AVAudioSession.sharedInstance().setActive(false, options: [.notifyOthersOnDeactivation]) }
    }
    static func beginCapture() throws {
        lock.lock(); defer { lock.unlock() }
        let audio = AVAudioSession.sharedInstance()
        try audio.setCategory(.playAndRecord, mode: .voiceChat, options: [.defaultToSpeaker, .allowBluetooth])
        try audio.setPreferredSampleRate(48_000)
        try audio.setPreferredIOBufferDuration(0.01)
        try audio.setActive(true)
        recording = true
    }
    static func endCapture() {
        lock.lock(); defer { lock.unlock() }
        recording = false
        let audio = AVAudioSession.sharedInstance()
        if playback {
            try? audio.setCategory(.playback, mode: .moviePlayback, options: [.mixWithOthers])
        } else { try? audio.setActive(false, options: [.notifyOthersOnDeactivation]) }
    }
}

final class RemoteMicrophoneCapture: NSObject, CrossDeskMicrophoneSource {
    private let queue = DispatchQueue(label: "cn.crossdesk.mobile.microphone")
    private let pcm = MicrophonePcmQueue()
    private var engine: AVAudioEngine?
    private var observers: [NSObjectProtocol] = []

    override init() {
        super.init()
        for name in [AVAudioSession.interruptionNotification, AVAudioSession.routeChangeNotification,
                     AVAudioSession.mediaServicesWereResetNotification] {
            observers.append(NotificationCenter.default.addObserver(forName: name, object: nil, queue: nil) { [weak self] notification in
                // Starting or stopping playAndRecord also changes the category.
                // A physical device change requires an explicit retry.
                if name == AVAudioSession.routeChangeNotification,
                   let reason = notification.userInfo?[AVAudioSessionRouteChangeReasonKey] as? UInt,
                   reason == AVAudioSession.RouteChangeReason.categoryChange.rawValue { return }
                self?.queue.async { [weak self] in self?.stopLocked() }
            })
        }
    }
    deinit {
        observers.forEach { NotificationCenter.default.removeObserver($0) }
        pcm.stop()
        if let engine {
            engine.inputNode.removeTap(onBus: 0)
            engine.stop()
            RemoteAudioSession.endCapture()
        }
    }

    func startCapture() -> Bool {
        queue.sync {
            stopLocked()
            guard AVAudioSession.sharedInstance().recordPermission == .granted else { return false }
            do {
                try RemoteAudioSession.beginCapture()
                let next = AVAudioEngine()
                let input = next.inputNode
                let format = input.outputFormat(forBus: 0)
                guard format.sampleRate > 0, format.channelCount > 0,
                      let target = AVAudioFormat(commonFormat: .pcmFormatInt16, sampleRate: 48_000,
                                                 channels: 1, interleaved: false),
                      let converter = AVAudioConverter(from: format, to: target) else {
                    RemoteAudioSession.endCapture(); return false
                }
                let token = pcm.start()
                converter.primeMethod = .none
                input.installTap(onBus: 0, bufferSize: 480, format: format) { [weak self] buffer, _ in
                    guard let self, buffer.frameLength > 0 else { return }
                    let capacity = ceil(Double(buffer.frameLength) * 48_000 / format.sampleRate) + 32
                    guard capacity <= 16384,
                          let output = AVAudioPCMBuffer(pcmFormat: target, frameCapacity: AVAudioFrameCount(capacity)) else { return }
                    var supplied = false
                    var error: NSError?
                    let status = converter.convert(to: output, error: &error) { _, state in
                        if supplied { state.pointee = .noDataNow; return nil }
                        supplied = true; state.pointee = .haveData; return buffer
                    }
                    guard status != .error, error == nil, output.frameLength > 0,
                          let samples = output.int16ChannelData?[0] else { return }
                    self.pcm.append(Data(bytes: samples, count: Int(output.frameLength) * 2), generation: token)
                }
                engine = next
                next.prepare()
                try next.start()
                return true
            } catch {
                stopLocked()
                RemoteAudioSession.endCapture()
                return false
            }
        }
    }

    func stopCapture() {
        // Invalidate the audio callback before waiting for engine teardown.
        pcm.stop()
        queue.sync { stopLocked() }
    }
    func readCapture() -> Data? { pcm.read() }
    private func stopLocked() {
        pcm.stop()
        guard let old = engine else { return }
        engine = nil
        old.inputNode.removeTap(onBus: 0)
        old.stop()
        RemoteAudioSession.endCapture()
    }
}
