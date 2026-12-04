import SwiftUI

struct RemoteTcpForwardPanel: View {
    @ObservedObject var session: RemoteSessionModel
    @State private var localPort = ""
    @State private var servicePort = ""

    private var preset: RemoteTcpPreset? {
        guard let local = RemoteTcpForwardState.port(localPort),
              let service = RemoteTcpForwardState.port(servicePort) else { return nil }
        return RemoteTcpPreset(local: local, service: service)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(NSLocalizedString("请先在电脑上共享目标服务。手机仅监听 127.0.0.1，进入后台后停止转发；返回后需手动启动。", comment: ""))
                .font(.caption).foregroundStyle(.secondary)
            if !session.remoteTcpForward.errorMessage.isEmpty {
                Text(session.remoteTcpForward.errorMessage).font(.caption).foregroundStyle(.red)
            }
            TextField(NSLocalizedString("本机端口", comment: ""), text: $localPort)
                .keyboardType(.numberPad).textFieldStyle(.roundedBorder)
            TextField(NSLocalizedString("电脑共享的服务端口", comment: ""), text: $servicePort)
                .keyboardType(.numberPad).textFieldStyle(.roundedBorder)
            HStack {
                Button(NSLocalizedString("启动转发", comment: "")) {
                    if let preset { session.startTcpForward(preset) }
                }.disabled(preset == nil || !session.isConnected || !session.remoteTcpForward.canStart)
                Spacer()
                Button(NSLocalizedString("保存规则", comment: "")) {
                    if let preset { session.saveTcpPreset(preset) }
                }.disabled(preset == nil || session.tcpPresets.count >= 32)
            }.buttonStyle(.bordered)
            ForEach(session.remoteTcpForward.rules) { rule in
                HStack {
                    VStack(alignment: .leading) {
                        Text("127.0.0.1:\(rule.local) → \(rule.service)").font(.caption.monospaced())
                        Text(rule.message).font(.caption2).foregroundStyle(.secondary)
                    }
                    Spacer()
                    Button(NSLocalizedString("停止", comment: "")) {
                        session.stopTcpForward(rule.id)
                    }
                }
            }
            if !session.tcpPresets.isEmpty {
                Text(NSLocalizedString("已保存的规则", comment: "")).font(.caption.bold())
                ForEach(session.tcpPresets) { saved in
                    HStack {
                        Button("\(saved.local) → \(saved.service)") {
                            localPort = String(saved.local)
                            servicePort = String(saved.service)
                        }.font(.caption.monospaced())
                        Spacer()
                        Button(NSLocalizedString("删除", comment: "")) { session.deleteTcpPreset(saved) }
                    }
                }
                Text(NSLocalizedString("点选规则仅填入端口，点击启动后才建立转发。", comment: ""))
                    .font(.caption2).foregroundStyle(.secondary)
            }
        }
        .onAppear { session.loadTcpPresets() }
    }
}
