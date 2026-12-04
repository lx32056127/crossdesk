import SwiftUI

struct RemoteMicrophonePanel: View {
    @ObservedObject var session: RemoteSessionModel
    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(session.remoteMicrophone.message).font(.caption).foregroundStyle(.secondary)
            if session.microphonePermissionDenied {
                Text(NSLocalizedString("请在系统设置中允许 CrossDesk 使用麦克风。", comment: ""))
                    .font(.caption).foregroundStyle(.red)
            }
            if session.remoteMicrophone.active || session.microphonePermissionPending {
                Button(NSLocalizedString("关闭麦克风", comment: "")) { session.stopMicrophone() }
                    .buttonStyle(.bordered)
            } else {
                Button(NSLocalizedString("开启麦克风", comment: "")) { session.startMicrophone() }
                    .buttonStyle(.bordered)
                    .disabled(!session.isConnected || !session.remoteMicrophone.canStart)
            }
            Text(NSLocalizedString("仅传送到当前电脑。后台、画中画或断线后停止；返回后需手动开启。", comment: ""))
                .font(.caption2).foregroundStyle(.secondary)
        }
    }
}
