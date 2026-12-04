import SwiftUI

struct RemotePowerPanel: View {
    @ObservedObject var session: RemoteSessionModel
    @State private var delayText = "0"
    @State private var confirmation: Confirmation?
    @Environment(\.scenePhase) private var scenePhase

    private struct Confirmation: Identifiable {
        let id = UUID()
        let action: String
        let delay: Int
        let epoch: UInt64
        let target: String
    }

    private var delayMinutes: Int? {
        let value = delayText.trimmingCharacters(in: .whitespacesAndNewlines)
        guard (1...4).contains(value.utf8.count), value.utf8.allSatisfy({ (48...57).contains($0) }),
              let minutes = Int(value), (0...1440).contains(minutes) else { return nil }
        return minutes
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(session.remotePower.message)
                .font(.caption).foregroundStyle(.secondary)
                .frame(maxWidth: .infinity, alignment: .leading)
            Text(NSLocalizedString("延迟（分钟，0 为立即执行）", comment: "")).font(.caption)
            TextField("0–1440", text: $delayText)
                .keyboardType(.numberPad).textFieldStyle(.roundedBorder)
                .disabled(session.remotePower.waiting || session.remotePower.state == "scheduled")
            ForEach(["lock", "restart", "shutdown"], id: \.self) { action in
                Button(RemotePowerState.label(action)) {
                    guard let delayMinutes else { return }
                    confirmation = Confirmation(action: action, delay: delayMinutes * 60,
                                                epoch: session.remotePower.epoch, target: session.powerTargetName)
                }
                .buttonStyle(.bordered)
                .frame(maxWidth: .infinity)
                .disabled(!session.isConnected || delayMinutes == nil || !session.remotePower.canRequest(action))
            }
            if session.remotePower.state == "scheduled" {
                Button(RemotePowerState.label("cancel")) {
                    session.requestPower("cancel", delay: 0, epoch: session.remotePower.epoch)
                }
                .disabled(!session.isConnected || !session.remotePower.canRequest("cancel"))
            }
            Text(NSLocalizedString("断开连接或撤销授权会取消本会话的电源计划。", comment: ""))
                .font(.caption2).foregroundStyle(.secondary)
        }
        .alert(item: $confirmation) { request in
            let timing = request.delay == 0 ? NSLocalizedString("立即执行", comment: "") :
                NSLocalizedString("{0} 分钟后执行", comment: "")
                    .replacingOccurrences(of: "{0}", with: String(request.delay / 60))
            return Alert(title: Text(RemotePowerState.label(request.action)), message: Text(request.target + "\n" + timing),
                         primaryButton: .destructive(Text(NSLocalizedString("确认", comment: ""))) {
                             guard scenePhase == .active else { return }
                             session.requestPower(request.action, delay: request.delay, epoch: request.epoch)
                         }, secondaryButton: .cancel(Text(NSLocalizedString("取消", comment: ""))))
        }
        .onChange(of: session.remotePower.epoch) { _ in confirmation = nil }
        .onChange(of: session.isConnected) { if !$0 { confirmation = nil } }
        .onChange(of: scenePhase) { if $0 != .active { confirmation = nil } }
    }
}
