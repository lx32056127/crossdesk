import Foundation

// UI state comes only from the shared, authenticated native controller. The
// epoch travels with confirmations so an old dialog cannot act on a new peer.
struct RemotePowerState: Decodable, Equatable {
    var known = false
    var supported = false
    var allowed = false
    var waiting = false
    var state = "idle"
    var action = ""
    var error = ""
    var remaining = 0
    var epoch: UInt64 = 0

    static func read(_ data: Data) -> Self? {
        guard data.count <= 4096,
              let value = try? JSONDecoder().decode(Self.self, from: data),
              (0...86400).contains(value.remaining), value.state.utf8.count <= 64,
              value.action.utf8.count <= 32, value.error.utf8.count <= 256 else { return nil }
        return value
    }

    func canRequest(_ command: String) -> Bool {
        guard known, supported, allowed, !waiting, epoch > 0 else { return false }
        if command == "cancel" { return state == "scheduled" }
        return ["lock", "restart", "shutdown"].contains(command) && state != "scheduled"
    }

    mutating func begin(_ action: String, delay: Int, epoch expectedEpoch: UInt64) -> Bool {
        guard expectedEpoch == epoch, canRequest(action), (0...86400).contains(delay),
              action != "cancel" || delay == 0 else { return false }
        waiting = true
        return true
    }

    static func label(_ action: String) -> String {
        switch action {
        case "lock": return NSLocalizedString("锁定远端", comment: "")
        case "restart": return NSLocalizedString("重启远端", comment: "")
        case "shutdown": return NSLocalizedString("关闭远端", comment: "")
        case "cancel": return NSLocalizedString("取消电源计划", comment: "")
        default: return NSLocalizedString("电源管理", comment: "")
        }
    }

    var message: String {
        if !error.isEmpty {
            switch error {
            case "unsupported": return NSLocalizedString("远端不支持电源管理", comment: "")
            case "permission_required": return NSLocalizedString("请先在被控端授权电源管理", comment: "")
            case "timeout": return NSLocalizedString("远端未响应电源请求，请确认版本和连接", comment: "")
            case "busy": return NSLocalizedString("远端已有电源计划，请先取消", comment: "")
            case "no_scheduled_operation": return NSLocalizedString("当前会话没有可取消的电源计划", comment: "")
            default: return NSLocalizedString("电源请求失败，请检查远端状态后重试", comment: "")
            }
        }
        if !known { return NSLocalizedString("正在查询远端电源管理能力…", comment: "") }
        if !supported { return NSLocalizedString("远端不支持电源管理", comment: "") }
        if !allowed { return NSLocalizedString("请先在被控端授权电源管理", comment: "") }
        if waiting { return NSLocalizedString("正在等待远端确认…", comment: "") }
        switch state {
        case "scheduled":
            return NSLocalizedString("{0}：约 {1} 秒后执行", comment: "")
                .replacingOccurrences(of: "{0}", with: Self.label(action))
                .replacingOccurrences(of: "{1}", with: String(remaining))
        case "accepted": return NSLocalizedString("远端系统已接受电源请求", comment: "")
        case "cancelled": return NSLocalizedString("电源计划已取消", comment: "")
        case "failed": return NSLocalizedString("电源请求失败，请检查远端状态后重试", comment: "")
        default: return NSLocalizedString("远端已授权电源管理", comment: "")
        }
    }
}
