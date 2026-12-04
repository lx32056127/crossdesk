import Foundation

struct RemoteTcpForwardState: Decodable, Equatable {
    struct Rule: Decodable, Equatable, Identifiable {
        let id: Int
        let local: Int
        let service: Int
        let streams: Int
        let status: String

        var message: String {
            if streams > 0 {
                return NSLocalizedString("活动连接：{0}", comment: "")
                    .replacingOccurrences(of: "{0}", with: String(streams))
            }
            switch status {
            case "对端未响应": return NSLocalizedString("远端未响应，请检查端口共享", comment: "")
            case "连接已关闭": return NSLocalizedString("连接已关闭，请检查远端服务与共享权限", comment: "")
            default: return NSLocalizedString("等待本机应用连接", comment: "")
            }
        }
    }
    var ready = false
    var epoch: UInt64 = 0
    var rules: [Rule] = []
    var error = ""

    static func validPort(_ value: Int) -> Bool { (1...65535).contains(value) }
    static func port(_ text: String) -> Int? {
        let value = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard (1...5).contains(value.utf8.count),
              value.utf8.allSatisfy({ (48...57).contains($0) }),
              let result = Int(value), validPort(result) else { return nil }
        return result
    }
    static func read(_ data: Data) -> Self? {
        guard data.count <= 32 * 1024,
              let value = try? JSONDecoder().decode(Self.self, from: data),
              value.rules.count <= 32, value.error.utf8.count <= 256,
              Set(value.rules.map(\.id)).count == value.rules.count,
              Set(value.rules.map(\.local)).count == value.rules.count,
              value.rules.allSatisfy({ $0.id > 0 && validPort($0.local) && validPort($0.service)
                  && (0...32).contains($0.streams) && $0.status.utf8.count <= 256 }) else { return nil }
        return value
    }
    var canStart: Bool { ready && epoch > 0 && rules.count < 32 }
    var errorMessage: String {
        switch error {
        case "": return ""
        case "duplicate": return NSLocalizedString("此本机端口已配置", comment: "")
        case "limit": return NSLocalizedString("最多保存或启动 32 条端口规则", comment: "")
        case "invalid_port": return NSLocalizedString("请输入 1–65535 的端口", comment: "")
        case "listen_failed": return NSLocalizedString("无法监听端口，请更换未占用的端口后重试", comment: "")
        default: return NSLocalizedString("操作不可用或权限已变化，请刷新后重试", comment: "")
        }
    }
}

// Persist configuration only. A restored rule never owns a socket or a grant.
struct RemoteTcpPreset: Codable, Equatable, Identifiable {
    let local: Int
    let service: Int
    var id: String { "\(local):\(service)" }
    var valid: Bool { RemoteTcpForwardState.validPort(local) && RemoteTcpForwardState.validPort(service) }

    static func read(_ data: Data?) -> [Self] {
        guard let data, data.count <= 32 * 1024,
              let values = try? JSONDecoder().decode([Self].self, from: data) else { return [] }
        var result: [Self] = []
        for value in values.prefix(256) where value.valid && !result.contains(value) {
            result.append(value)
            if result.count == 32 { break }
        }
        return result
    }

    static func write(_ values: [Self]) -> Data? {
        var result: [Self] = []
        for value in values where value.valid && !result.contains(value) {
            result.append(value)
            if result.count == 32 { break }
        }
        return try? JSONEncoder().encode(result)
    }
}
