import Foundation

struct RemoteTerminalState: Decodable, Equatable {
    struct Tab: Decodable, Equatable, Identifiable {
        let id: UInt64
        let shell: String
        let state: String
        let error: String
        let exit: Int
        var label: String {
            let name = shell == "powershell" ? "PowerShell" : "CMD"
            let status: String
            switch state {
            case "opening": status = NSLocalizedString("正在连接", comment: "")
            case "open": status = NSLocalizedString("已连接", comment: "")
            case "exited": status = NSLocalizedString("已退出", comment: "") + " (\(exit))"
            case "detached": status = NSLocalizedString("已断开", comment: "")
            case "closed": status = NSLocalizedString("已关闭", comment: "")
            default: status = NSLocalizedString("操作失败", comment: "")
            }
            return "\(name) #\(id) · \(status)"
        }
    }
    struct Span: Decodable, Equatable {
        let row: Int
        let column: Int
        let width: Int
        let text: String
        let foreground: UInt32
        let background: UInt32
        let bold: Bool
        init(from decoder: Decoder) throws {
            var values = try decoder.unkeyedContainer()
            row = try values.decode(Int.self)
            column = try values.decode(Int.self)
            width = try values.decode(Int.self)
            text = try values.decode(String.self)
            foreground = try values.decode(UInt32.self)
            background = try values.decode(UInt32.self)
            bold = try values.decode(Bool.self)
            guard values.isAtEnd else { throw DecodingError.dataCorruptedError(in: values, debugDescription: "Invalid span") }
        }
    }
    struct Frame: Decodable, Equatable {
        let id: UInt64
        let revision: UInt64
        let columns: Int
        let rows: Int
        let spans: [Span]
        var valid: Bool {
            (20...240).contains(columns) && (5...100).contains(rows) && spans.count <= columns * rows &&
                spans.allSatisfy { (0..<rows).contains($0.row) && (0..<columns).contains($0.column) &&
                    $0.width > 0 && $0.width <= columns - $0.column && $0.text.utf8.count <= 8192 &&
                    $0.foreground <= 0xffffff && $0.background <= 0xffffff }
        }
    }
    var known = false
    var allowed = false
    var unavailable = ""
    var epoch: UInt64 = 0
    var tabs: [Tab] = []
    var selected: UInt64 = 0
    var frame: Frame?
    var error = ""

    static func read(_ data: Data, previous: Self) -> Self? {
        guard data.count <= 4 * 1024 * 1024,
              var result = try? JSONDecoder().decode(Self.self, from: data), result.tabs.count <= 5,
              Set(result.tabs.map(\.id)).count == result.tabs.count, result.unavailable.utf8.count <= 256,
              result.error.utf8.count <= 256,
              result.tabs.allSatisfy({ $0.id > 0 && ["powershell", "cmd"].contains($0.shell) &&
                  $0.state.utf8.count <= 32 && $0.error.utf8.count <= 256 }) else { return nil }
        if let frame = result.frame, !frame.valid || frame.id != result.selected { return nil }
        if result.frame == nil && result.epoch == previous.epoch && result.selected == previous.selected {
            result.frame = previous.frame
        }
        if !result.tabs.contains(where: { $0.id == result.selected }) {
            result.selected = 0
            result.frame = nil
        }
        return result
    }
    var permitted: Bool { epoch > 0 && known && allowed && unavailable.isEmpty }
    var canOpen: Bool { permitted && tabs.count < 5 }
    var canInput: Bool { permitted && tabs.contains { $0.id == selected && $0.state == "open" } }
    static func input(_ text: String) -> Data? {
        guard !text.contains("\0"), text.utf8.count <= 8000 else { return nil }
        return Data(text.utf8)
    }
    var message: String {
        if !error.isEmpty { return NSLocalizedString("终端操作失败，请检查连接和授权后重试", comment: "") }
        if !known { return NSLocalizedString("正在查询终端能力…", comment: "") }
        if !unavailable.isEmpty { return NSLocalizedString("被控端需使用 Windows，并以管理员身份运行 CrossDesk", comment: "") }
        if !allowed { return NSLocalizedString("请在被控端为当前连接授予管理员终端权限", comment: "") }
        return NSLocalizedString("已授权，可新建 PowerShell 或 CMD", comment: "")
    }
}
