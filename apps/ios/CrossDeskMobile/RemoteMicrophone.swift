import Foundation

struct RemoteMicrophoneState: Decodable, Equatable {
    var known = false
    var available = false
    var allowed = false
    var sending = false
    var starting = false
    var waiting = false
    var error = ""
    var epoch: UInt64 = 0
    var active: Bool { sending || starting }
    var canStart: Bool { known && available && allowed && !active && !waiting && epoch > 0 }
    static func read(_ data: Data) -> Self? {
        guard data.count <= 4096, let value = try? JSONDecoder().decode(Self.self, from: data),
              value.error.utf8.count <= 256 else { return nil }
        return value
    }
    var message: String {
        if starting { return NSLocalizedString("正在开启麦克风…", comment: "") }
        if sending { return NSLocalizedString("麦克风正在传送到远端", comment: "") }
        if !error.isEmpty {
            switch error {
            case "capture_failed": return NSLocalizedString("无法打开麦克风，请检查录音权限及设备占用", comment: "")
            case "capture_timeout": return NSLocalizedString("麦克风没有提供音频，请重新开启", comment: "")
            case "permission_required": return NSLocalizedString("请先在被控端授权麦克风", comment: "")
            case "cable_unavailable", "output_failed": return NSLocalizedString("请在被控端安装并选择 VB-CABLE", comment: "")
            case "busy": return NSLocalizedString("远端麦克风正在被其他会话使用", comment: "")
            case "timeout": return NSLocalizedString("远端未响应麦克风请求，请确认版本和连接", comment: "")
            default: return NSLocalizedString("麦克风传送已停止，请检查连接后重试", comment: "")
            }
        }
        if !known { return NSLocalizedString("正在查询远端麦克风能力…", comment: "") }
        if !available { return NSLocalizedString("请在被控端安装并选择 VB-CABLE", comment: "") }
        if !allowed { return NSLocalizedString("请先在被控端授权麦克风", comment: "") }
        return NSLocalizedString("麦克风已关闭", comment: "")
    }
}

// Audio callbacks never wait for the network. Keep at most 80 ms of 48 kHz mono
// S16 audio and reject callbacks from a stopped or replaced capture session.
final class MicrophonePcmQueue {
    private let lock = NSLock()
    private var generation: UInt64 = 0
    private var active = false
    private var partial = Data()
    private var partialTime = 0.0
    private var frames: [(Data, Double)] = []

    func start() -> UInt64 {
        lock.lock(); defer { lock.unlock() }
        generation &+= 1
        active = true
        frames.removeAll(); partial.removeAll()
        return generation
    }
    func stop() {
        lock.lock(); defer { lock.unlock() }
        generation &+= 1
        active = false
        frames.removeAll(); partial.removeAll()
    }
    func append(_ data: Data, generation expected: UInt64, now: Double = ProcessInfo.processInfo.systemUptime) {
        guard !data.isEmpty, data.count <= 32768, data.count.isMultiple(of: 2), now.isFinite else { return }
        lock.lock(); defer { lock.unlock() }
        guard active, generation == expected else { return }
        if now - partialTime > 0.1 { partial.removeAll() }
        if partial.isEmpty { partialTime = now }
        partial.append(data)
        while partial.count >= 960 {
            frames.append((Data(partial.prefix(960)), partialTime))
            partial.removeFirst(960)
            partialTime = now
        }
        if frames.count > 8 { frames.removeFirst(frames.count - 8) }
    }
    func read(now: Double = ProcessInfo.processInfo.systemUptime) -> Data? {
        lock.lock(); defer { lock.unlock() }
        guard active, now.isFinite else { return nil }
        frames.removeAll { now < $0.1 || now - $0.1 > 0.1 }
        return frames.isEmpty ? nil : frames.removeFirst().0
    }
}
