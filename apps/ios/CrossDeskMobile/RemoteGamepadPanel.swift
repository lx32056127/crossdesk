import SwiftUI

struct RemoteGamepadPanel: View {
    @ObservedObject var session: RemoteSessionModel
    @ObservedObject var input: RemoteGamepadInput
    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(session.remoteGamepad.message).font(.caption).foregroundStyle(.secondary)
            Picker(NSLocalizedString("实体手柄", comment: ""), selection: $session.selectedGamepad) {
                Text(NSLocalizedString("请选择手柄", comment: "")).tag(UInt32(0))
                ForEach(input.devices) { device in Text(device.name).tag(device.id) }
            }.disabled(session.remoteGamepad.active || session.remoteGamepad.waiting)
            if session.remoteGamepad.active {
                Button(NSLocalizedString("停止手柄", comment: "")) { session.stopGamepad() }.buttonStyle(.bordered)
            } else {
                Button(NSLocalizedString("启用手柄", comment: "")) { session.startGamepad() }.buttonStyle(.bordered)
                    .disabled(!session.isConnected || !session.remoteGamepad.canStart || session.selectedGamepad == 0)
            }
            Text(NSLocalizedString("请先在系统设置中连接手柄。关闭控制栏后开始控制；后台或断线后需手动启用。", comment: ""))
                .font(.caption2).foregroundStyle(.secondary)
        }
        .onAppear { input.refresh() }
        .onChange(of: input.devices.map(\.id)) { ids in
            if !ids.contains(session.selectedGamepad) { session.selectedGamepad = 0 }
        }
    }
}
