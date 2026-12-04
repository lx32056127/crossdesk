import SwiftUI

struct RemoteTerminalPanel: View {
    @ObservedObject var session: RemoteSessionModel
    @Environment(\.dismiss) private var dismiss
    @Environment(\.scenePhase) private var scenePhase
    @State private var input = ""
    @State private var showHistory = false

    var body: some View {
        NavigationStack {
            VStack(spacing: 8) {
                Text(session.remoteTerminal.message).font(.caption).foregroundStyle(.secondary)
                HStack {
                    Menu(NSLocalizedString("新建终端", comment: "")) {
                        Button("PowerShell") { session.terminalOperation(1, a: 0) }
                        Button("CMD") { session.terminalOperation(1, a: 1) }
                    }.disabled(!session.remoteTerminal.canOpen)
                    Spacer()
                    Button(NSLocalizedString("历史记录", comment: "")) {
                        session.requestTerminalHistory()
                        showHistory = true
                    }.disabled(session.remoteTerminal.selected == 0)
                    Button(NSLocalizedString("结束会话", comment: ""), role: .destructive) {
                        session.terminalOperation(2)
                    }.disabled(session.remoteTerminal.selected == 0)
                }
                if !session.remoteTerminal.tabs.isEmpty {
                    Picker(NSLocalizedString("终端会话", comment: ""), selection: Binding(
                        get: { session.remoteTerminal.selected }, set: { session.selectTerminal($0) })) {
                        ForEach(session.remoteTerminal.tabs) { tab in Text(tab.label).tag(tab.id) }
                    }
                    if session.remoteTerminal.tabs.contains(where: { $0.id == session.remoteTerminal.selected && $0.state == "detached" }) {
                        Button(NSLocalizedString("恢复终端", comment: "")) { session.terminalOperation(6) }
                            .disabled(!session.remoteTerminal.permitted)
                    }
                }
                GeometryReader { geometry in
                    let columns = max(20, min(240, Int(geometry.size.width / 8)))
                    let rows = max(5, min(100, Int(geometry.size.height / 18)))
                    RemoteTerminalCanvas(frame: session.remoteTerminal.frame)
                        .task(id: "\(columns):\(rows):\(session.remoteTerminal.selected):\(session.remoteTerminal.canInput)") {
                            do { try await Task.sleep(nanoseconds: 150_000_000) } catch { return }
                            if session.remoteTerminal.frame?.columns != columns || session.remoteTerminal.frame?.rows != rows {
                                session.terminalOperation(5, a: columns, b: rows)
                            }
                        }
                }.frame(minHeight: 90).background(Color.black)
                ScrollView(.horizontal) {
                    HStack {
                        ForEach(Array(["Enter", "Tab", "Esc", "⌫", "↑", "↓", "←", "→", "Home", "End", "Del", "PgUp", "PgDn", "Ctrl+C"].enumerated()), id: \.offset) { key in
                            Button(key.element) { session.terminalOperation(4, a: key.offset) }
                        }
                    }.buttonStyle(.bordered)
                }.disabled(!session.remoteTerminal.canInput)
                TextEditor(text: $input).font(.system(.body, design: .monospaced)).frame(height: 60)
                    .autocorrectionDisabled().textInputAutocapitalization(.never)
                    .disabled(!session.remoteTerminal.canInput)
                    .overlay(RoundedRectangle(cornerRadius: 5).stroke(.secondary.opacity(0.4)))
                HStack {
                    Button(NSLocalizedString("发送文本", comment: "")) { send(enter: false) }
                    Spacer()
                    Button(NSLocalizedString("发送并回车", comment: "")) { send(enter: true) }
                }.buttonStyle(.bordered)
                    .disabled(!session.remoteTerminal.canInput || RemoteTerminalState.input(input) == nil)
            }
            .padding()
            .navigationTitle(NSLocalizedString("远程终端", comment: ""))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button(NSLocalizedString("关闭", comment: "")) { dismiss() }
                }
            }
            .sheet(isPresented: $showHistory) {
                NavigationStack {
                    ScrollView([.horizontal, .vertical]) {
                        Text(session.terminalHistory).font(.system(.caption, design: .monospaced))
                            .textSelection(.enabled).padding()
                    }.navigationTitle(NSLocalizedString("历史记录", comment: ""))
                        .toolbar {
                            ToolbarItem(placement: .navigationBarTrailing) {
                                Button(NSLocalizedString("关闭", comment: "")) { showHistory = false }
                            }
                        }
                }
            }
        }
        .onAppear { session.setTerminalVisible(true) }
        .onDisappear { session.setTerminalVisible(false); input = "" }
        .onChange(of: session.remoteTerminal.selected) { _ in input = ""; showHistory = false }
        .onChange(of: session.remoteTerminal.epoch) { _ in input = ""; showHistory = false }
        .onChange(of: session.isConnected) { if !$0 { dismiss() } }
        .onChange(of: scenePhase) { if $0 != .active { session.setTerminalVisible(false); dismiss() } }
    }

    private func send(enter: Bool) {
        if session.terminalOperation(3, a: enter ? 1 : 0, text: input) { input = "" }
    }
}

private struct RemoteTerminalCanvas: View {
    let frame: RemoteTerminalState.Frame?
    private func color(_ rgb: UInt32) -> Color {
        Color(red: Double((rgb >> 16) & 255) / 255,
              green: Double((rgb >> 8) & 255) / 255, blue: Double(rgb & 255) / 255)
    }
    var body: some View {
        Canvas { context, size in
            guard let frame else { return }
            // The fixed grid follows the parser's cell widths, including CJK.
            let cell = CGFloat(8), row = CGFloat(18)
            for span in frame.spans {
                let rect = CGRect(x: CGFloat(span.column) * cell, y: CGFloat(span.row) * row,
                                  width: CGFloat(span.width) * cell, height: row)
                context.fill(Path(rect), with: .color(color(span.background)))
                let text = Text(span.text).font(.system(size: 13, weight: span.bold ? .bold : .regular, design: .monospaced))
                    .foregroundColor(color(span.foreground))
                let resolved = context.resolve(text)
                let measured = resolved.measure(in: CGSize(width: CGFloat.greatestFiniteMagnitude, height: row))
                var glyphs = context
                glyphs.translateBy(x: rect.minX, y: rect.midY)
                if measured.width > 0 { glyphs.scaleBy(x: rect.width / measured.width, y: 1) }
                glyphs.draw(resolved, at: .zero, anchor: .leading)
            }
        }.clipped().accessibilityLabel(NSLocalizedString("远程终端", comment: ""))
    }
}
