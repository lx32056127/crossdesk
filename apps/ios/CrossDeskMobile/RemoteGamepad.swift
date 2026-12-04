import Foundation

struct RemoteGamepadState: Decodable, Equatable {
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
        if starting { return NSLocalizedString("正在连接手柄…", comment: "") }
        if sending { return NSLocalizedString("手柄正在控制远端", comment: "") }
        if !error.isEmpty {
            switch error {
            case "input_failed", "input_disconnected": return NSLocalizedString("手柄不可用或已断开，请重新选择", comment: "")
            case "permission_required": return NSLocalizedString("请先在被控端授权手柄", comment: "")
            case "driver_unavailable", "output_failed": return NSLocalizedString("请在被控端安装 ViGEmBus 驱动", comment: "")
            case "busy": return NSLocalizedString("远端手柄正在被其他会话使用", comment: "")
            case "timeout": return NSLocalizedString("远端未响应手柄请求，请确认版本和连接", comment: "")
            default: return NSLocalizedString("手柄传送已停止，请检查连接后重试", comment: "")
            }
        }
        if !known { return NSLocalizedString("正在查询远端手柄能力…", comment: "") }
        if !available { return NSLocalizedString("请在被控端安装 ViGEmBus 驱动", comment: "") }
        if !allowed { return NSLocalizedString("请先在被控端授权手柄", comment: "") }
        return NSLocalizedString("手柄已关闭", comment: "")
    }
}

struct GamepadInputValues: Equatable {
    var buttons: UInt16 = 0
    var leftTrigger: UInt8 = 0
    var rightTrigger: UInt8 = 0
    var leftX: Int16 = 0
    var leftY: Int16 = 0
    var rightX: Int16 = 0
    var rightY: Int16 = 0
    static func axis(_ input: Float) -> Int16 {
        guard input.isFinite else { return 0 }
        let value = max(-1, min(1, input))
        let absolute = abs(value)
        guard absolute > 0.12 else { return 0 }
        let normalized = (absolute - 0.12) / 0.88
        return Int16((normalized * (value < 0 ? -32768 : 32767)).rounded())
    }
    static func trigger(_ input: Float) -> UInt8 {
        guard input.isFinite else { return 0 }
        return UInt8((max(0, min(1, input)) * 255).rounded())
    }
    var values: [NSNumber] {
        [NSNumber(value: buttons), NSNumber(value: leftTrigger), NSNumber(value: rightTrigger),
         NSNumber(value: leftX), NSNumber(value: leftY), NSNumber(value: rightX), NSNumber(value: rightY)]
    }
}
