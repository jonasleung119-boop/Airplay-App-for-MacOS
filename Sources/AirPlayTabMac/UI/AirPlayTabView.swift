import SwiftUI

struct AirPlayTabView: View {
    @ObservedObject var session: AirPlayReceiverSession
    var onNewTab: () -> Void
    var onFitAspectRatio: () -> Void
    var onToggleAlwaysOnTop: (Bool) -> Void

    @State private var isHoveringCanvas = false
    @State private var isEditingName = false
    @State private var draftName = ""
    @State private var showLogs = false

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()

            if session.status.isStreaming {
                VideoPlayerView(displayLayer: session.videoRenderer.displayLayer)
                    .ignoresSafeArea()
                    .overlay(alignment: .bottom) {
                        if isHoveringCanvas {
                            streamingHUD
                                .padding(.bottom, 20)
                                .transition(.opacity.combined(with: .move(edge: .bottom)))
                        }
                    }
            } else {
                standbyView
            }
        }
        .onHover { hovering in
            withAnimation(.easeInOut(duration: 0.18)) {
                isHoveringCanvas = hovering
            }
        }
        .frame(minWidth: 420, minHeight: 320)
    }

    // MARK: - Standby / Idle View

    private var standbyView: some View {
        VStack(spacing: 22) {
            Spacer()

            ZStack {
                Circle()
                    .fill(Color.accentColor.opacity(0.14))
                    .frame(width: 88, height: 88)
                Image(systemName: "airplayvideo")
                    .font(.system(size: 38, weight: .medium))
                    .foregroundStyle(Color.accentColor)
            }

            VStack(spacing: 8) {
                if isEditingName {
                    HStack(spacing: 8) {
                        TextField("Receiver Name", text: $draftName)
                            .textFieldStyle(.roundedBorder)
                            .frame(width: 240)
                            .onSubmit { commitRename() }
                        Button("Save") { commitRename() }
                            .buttonStyle(.borderedProminent)
                        Button("Cancel") { isEditingName = false }
                            .buttonStyle(.bordered)
                    }
                } else {
                    HStack(spacing: 8) {
                        Text(session.receiverName)
                            .font(.title2.weight(.semibold))
                            .foregroundStyle(.white)
                        Button {
                            draftName = session.receiverName
                            isEditingName = true
                        } label: {
                            Image(systemName: "pencil")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                        .buttonStyle(.plain)
                        .help("Rename this AirPlay tab")
                    }
                }

                statusBadge

                if let pin = session.pinCodeDisplay {
                    HStack(spacing: 6) {
                        Image(systemName: "lock.fill")
                            .foregroundStyle(.yellow)
                        Text("AirPlay PIN:")
                            .foregroundStyle(.secondary)
                        Text(pin)
                            .font(.system(.title3, design: .monospaced).weight(.bold))
                            .foregroundStyle(.yellow)
                    }
                    .padding(.top, 4)
                }
            }

            Text("On your iPhone, iPad, or Mac, open Control Center → Screen Mirroring and select **\(session.receiverName)**.")
                .font(.callout)
                .foregroundStyle(.secondary)
                .multilineTextAlignment(.center)
                .frame(maxWidth: 420)

            HStack(spacing: 12) {
                Button {
                    onNewTab()
                } label: {
                    Label("New Receiver Tab", systemImage: "plus.rectangle.on.rectangle")
                }
                .buttonStyle(.borderedProminent)
                .keyboardShortcut("t", modifiers: .command)

                Button {
                    session.restart()
                } label: {
                    Label("Restart", systemImage: "arrow.clockwise")
                }
                .buttonStyle(.bordered)

                Button {
                    showLogs.toggle()
                } label: {
                    Label(showLogs ? "Hide Logs" : "Logs", systemImage: "terminal")
                }
                .buttonStyle(.bordered)
            }

            HStack(spacing: 18) {
                Toggle("HEVC (4K)", isOn: Binding(
                    get: { session.enableH265 },
                    set: { newVal in
                        session.enableH265 = newVal
                        session.restart()
                    }
                ))
                .toggleStyle(.switch)

                Toggle("PIN", isOn: Binding(
                    get: { session.requirePin },
                    set: { newVal in
                        session.requirePin = newVal
                        session.restart()
                    }
                ))
                .toggleStyle(.switch)

                Toggle("Always on Top", isOn: Binding(
                    get: { session.isAlwaysOnTop },
                    set: { newVal in
                        session.isAlwaysOnTop = newVal
                        onToggleAlwaysOnTop(newVal)
                    }
                ))
                .toggleStyle(.switch)
            }
            .font(.caption)
            .foregroundStyle(.secondary)
            .padding(.top, 4)

            if showLogs {
                logDrawer
            }

            Spacer()
        }
        .padding(28)
        .background(
            LinearGradient(
                colors: [Color(white: 0.11), Color.black],
                startPoint: .top,
                endPoint: .bottom
            )
        )
    }

    private var statusBadge: some View {
        HStack(spacing: 6) {
            Circle()
                .fill(statusColor)
                .frame(width: 8, height: 8)
            Text(session.status.badgeText)
                .font(.caption.weight(.medium))
                .foregroundStyle(.secondary)
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 4)
        .background(Color.white.opacity(0.08), in: Capsule())
    }

    private var statusColor: Color {
        switch session.status {
        case .advertising: return .green
        case .connecting: return .orange
        case .streaming: return .blue
        case .error: return .red
        case .stopped, .starting: return .gray
        }
    }

    private var logDrawer: some View {
        ScrollView {
            LazyVStack(alignment: .leading, spacing: 3) {
                ForEach(Array(session.recentLogs.enumerated()), id: \.offset) { _, line in
                    Text(line)
                        .font(.system(size: 11, design: .monospaced))
                        .foregroundStyle(.white.opacity(0.8))
                        .textSelection(.enabled)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(10)
        }
        .frame(maxWidth: 540, maxHeight: 140)
        .background(Color.white.opacity(0.06), in: RoundedRectangle(cornerRadius: 8))
    }

    // MARK: - Streaming HUD

    private var streamingHUD: some View {
        HStack(spacing: 14) {
            VStack(alignment: .leading, spacing: 2) {
                Text(session.activeDeviceName.isEmpty ? session.receiverName : session.activeDeviceName)
                    .font(.caption.weight(.semibold))
                    .foregroundStyle(.white)
                HStack(spacing: 6) {
                    if session.videoSize.width > 0 {
                        Text("\(Int(session.videoSize.width))×\(Int(session.videoSize.height))")
                    }
                    Text("• \(session.codecLabel)")
                    if session.fps > 0 {
                        Text("• \(Int(session.fps.rounded())) fps")
                    }
                }
                .font(.caption2.monospacedDigit())
                .foregroundStyle(.white.opacity(0.75))
            }

            Divider().frame(height: 22)

            Button {
                session.isMuted.toggle()
            } label: {
                Image(systemName: session.isMuted ? "speaker.slash.fill" : "speaker.wave.2.fill")
                    .foregroundStyle(session.isMuted ? .red : .white)
            }
            .buttonStyle(.plain)
            .help(session.isMuted ? "Unmute" : "Mute")

            Slider(value: Binding(
                get: { Double(session.volume) },
                set: { session.volume = Float($0) }
            ), in: 0...1)
            .frame(width: 72)

            Button {
                onFitAspectRatio()
            } label: {
                Image(systemName: "aspectratio")
                    .foregroundStyle(.white)
            }
            .buttonStyle(.plain)
            .help("Fit Window to Device Aspect Ratio")

            Button {
                session.isAlwaysOnTop.toggle()
                onToggleAlwaysOnTop(session.isAlwaysOnTop)
            } label: {
                Image(systemName: session.isAlwaysOnTop ? "pin.fill" : "pin")
                    .foregroundStyle(session.isAlwaysOnTop ? Color.accentColor : .white)
            }
            .buttonStyle(.plain)
            .help("Always on Top")

            Button {
                onNewTab()
            } label: {
                Image(systemName: "plus.square.on.square")
                    .foregroundStyle(.white)
            }
            .buttonStyle(.plain)
            .help("New AirPlay Tab (⌘T)")

            Button {
                session.disconnectClient()
            } label: {
                Image(systemName: "xmark.circle.fill")
                    .foregroundStyle(.red.opacity(0.9))
            }
            .buttonStyle(.plain)
            .help("Disconnect Device")
        }
        .padding(.horizontal, 14)
        .padding(.vertical, 8)
        .background(.ultraThinMaterial, in: Capsule())
        .overlay(Capsule().strokeBorder(Color.white.opacity(0.15), lineWidth: 1))
        .shadow(radius: 12)
    }

    private func commitRename() {
        session.renameReceiver(draftName)
        isEditingName = false
    }
}
