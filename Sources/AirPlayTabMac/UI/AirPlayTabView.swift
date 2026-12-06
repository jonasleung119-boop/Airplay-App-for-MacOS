import SwiftUI

struct AirPlayTabView: View {
    @ObservedObject var session: AirPlayReceiverSession
    var onNewTab: () -> Void
    var onFitAspectRatio: () -> Void
    var onToggleAlwaysOnTop: (Bool) -> Void
    var onOpenDebugWindow: () -> Void

    @State private var isHoveringCanvas = false
    @State private var isEditingName = false
    @State private var draftName = ""

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()

            if session.status.isStreaming {
                VideoPlayerView(displayLayer: session.videoRenderer.displayLayer)
                    .ignoresSafeArea()
                    .overlay(alignment: .topTrailing) {
                        if session.showDebugInfo && !session.isDebugWindowOpen {
                            debugOverlayCard
                                .padding(14)
                                .transition(.opacity.combined(with: .scale(scale: 0.96, anchor: .topTrailing)))
                        }
                    }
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
        VStack(spacing: 18) {
            Spacer()

            ZStack {
                Circle()
                    .fill(Color.accentColor.opacity(0.14))
                    .frame(width: 82, height: 82)
                Image(systemName: "airplayvideo")
                    .font(.system(size: 36, weight: .medium))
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
                .frame(maxWidth: 440)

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
                    if session.isDebugWindowOpen {
                        onOpenDebugWindow()
                    } else {
                        withAnimation(.easeInOut(duration: 0.16)) {
                            session.showDebugInfo.toggle()
                        }
                    }
                } label: {
                    Label(session.isDebugWindowOpen ? "Focus Debug Window" : (session.showDebugInfo ? "Hide Debug" : "Debug Info"), systemImage: "ladybug")
                }
                .buttonStyle(.bordered)

                Button {
                    onOpenDebugWindow()
                } label: {
                    Label("Debug Window", systemImage: "macwindow.on.rectangle")
                }
                .buttonStyle(.bordered)
            }

            HStack(spacing: 16) {
                Toggle("Low Latency", isOn: Binding(
                    get: { session.lowLatencyMode },
                    set: { newVal in
                        session.lowLatencyMode = newVal
                        session.restart()
                    }
                ))
                .toggleStyle(.switch)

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
            .padding(.top, 2)

            if session.showDebugInfo && !session.isDebugWindowOpen {
                standbyDebugPanel
                    .transition(.opacity.combined(with: .move(edge: .bottom)))
            }

            Spacer()
        }
        .padding(26)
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
            if session.lowLatencyMode {
                Text("• Low Latency")
                    .font(.caption2.weight(.medium))
                    .foregroundStyle(.green.opacity(0.9))
            }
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

    // MARK: - Debug Views

    private var standbyDebugPanel: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack {
                Label("Debug Info", systemImage: "ladybug.fill")
                    .font(.caption.weight(.semibold))
                    .foregroundStyle(.white)
                Spacer()
                Toggle("Verbose C Logs", isOn: $session.verboseLogs)
                    .toggleStyle(.switch)
                    .controlSize(.mini)
                    .font(.caption2)
                Button("Pop Out") { onOpenDebugWindow() }
                    .buttonStyle(.bordered)
                    .controlSize(.mini)
                Button("Copy") { session.copyLogsToPasteboard() }
                    .buttonStyle(.bordered)
                    .controlSize(.mini)
                Button("Clear") { session.clearLogs() }
                    .buttonStyle(.bordered)
                    .controlSize(.mini)
            }

            HStack(spacing: 16) {
                debugMetricCell("Port", session.debugMetrics.port > 0 ? "\(session.debugMetrics.port)" : "--")
                debugMetricCell("Device ID", session.debugMetrics.deviceID)
                debugMetricCell("Mode", session.lowLatencyMode ? "Low Latency (50ms)" : "Standard (250ms)")
                debugMetricCell("Codec", session.enableH265 ? "HEVC / H.264" : "H.264")
            }

            ScrollView {
                LazyVStack(alignment: .leading, spacing: 3) {
                    ForEach(Array(session.recentLogs.enumerated()), id: \.offset) { _, line in
                        Text(line)
                            .font(.system(size: 11, design: .monospaced))
                            .foregroundStyle(.white.opacity(0.82))
                            .textSelection(.enabled)
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(8)
            }
            .frame(maxWidth: 620, maxHeight: 135)
            .background(Color.black.opacity(0.45), in: RoundedRectangle(cornerRadius: 8))
        }
        .padding(12)
        .frame(maxWidth: 640)
        .background(Color.white.opacity(0.07), in: RoundedRectangle(cornerRadius: 12))
    }

    private var debugOverlayCard: some View {
        let m = session.debugMetrics
        return VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 8) {
                Image(systemName: "ladybug.fill")
                    .foregroundStyle(.green)
                Text("Stream Debug")
                    .font(.caption.weight(.semibold))
                Spacer()
                Toggle("Verbose", isOn: $session.verboseLogs)
                    .toggleStyle(.switch)
                    .controlSize(.mini)
                    .font(.caption2)
                Button {
                    onOpenDebugWindow()
                } label: {
                    Image(systemName: "arrow.up.forward.square")
                        .font(.caption.weight(.semibold))
                        .foregroundStyle(.secondary)
                }
                .buttonStyle(.plain)
                .help("Open in Separate Window (⇧⌘D)")
                Button {
                    withAnimation(.easeInOut(duration: 0.16)) {
                        session.showDebugInfo = false
                    }
                } label: {
                    Image(systemName: "xmark")
                        .font(.caption2.weight(.bold))
                        .foregroundStyle(.secondary)
                }
                .buttonStyle(.plain)
            }

            Divider().opacity(0.3)

            Grid(alignment: .leading, horizontalSpacing: 14, verticalSpacing: 4) {
                GridRow {
                    Text("Device").foregroundStyle(.secondary)
                    Text("\(session.activeDeviceName)\(session.activeDeviceModel.isEmpty ? "" : " (\(session.activeDeviceModel))")")
                }
                GridRow {
                    Text("Video").foregroundStyle(.secondary)
                    Text("\(session.videoSize.width > 0 ? "\(Int(session.videoSize.width))×\(Int(session.videoSize.height))" : "--") • \(session.codecLabel) • \(String(format: "%.1f", m.fps)) fps")
                }
                GridRow {
                    Text("Decoder").foregroundStyle(.secondary)
                    Text(m.usingRealTimeVT ? "VT RealTime (IOSurface)" : "SampleBuffer Direct")
                }
                GridRow {
                    Text("Bitrate").foregroundStyle(.secondary)
                    Text(String(format: "%.2f Mbps • Frame %.1f KB", m.videoBitrateMbps, m.lastFrameKB))
                }
                GridRow {
                    Text("Net Latency").foregroundStyle(.secondary)
                    if let netMs = m.networkLatencyMs {
                        Text(String(format: "%.1f ms", netMs))
                            .foregroundStyle(netMs < 40 ? .green : (netMs < 100 ? .yellow : .orange))
                    } else {
                        Text("Syncing…").foregroundStyle(.secondary)
                    }
                }
                GridRow {
                    Text("Decode Queue").foregroundStyle(.secondary)
                    Text(String(format: "%.2f ms • Frames %llu (Drop %llu)", m.enqueueTimeMs, m.framesTotal, m.droppedVideoPackets))
                }
                GridRow {
                    Text("Audio").foregroundStyle(.secondary)
                    Text(String(format: "%@ • %.0f kbps • Q %d (Drop %llu)", m.audioCodec, m.audioBitrateKbps, m.audioPendingBuffers, m.audioDroppedBacklog))
                }
                GridRow {
                    Text("Endpoint").foregroundStyle(.secondary)
                    Text("Port \(m.port) • \(session.lowLatencyMode ? "TCP_NODELAY + 50ms" : "Standard")")
                }
            }
            .font(.system(size: 11, design: .monospaced))

            if !session.recentLogs.isEmpty {
                Divider().opacity(0.3)
                HStack {
                    Text("Recent Log")
                        .font(.caption2.weight(.semibold))
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button("Copy") { session.copyLogsToPasteboard() }
                        .buttonStyle(.borderless)
                        .font(.caption2)
                }
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 2) {
                        ForEach(Array(session.recentLogs.suffix(12).enumerated()), id: \.offset) { _, line in
                            Text(line)
                                .font(.system(size: 10, design: .monospaced))
                                .foregroundStyle(.white.opacity(0.8))
                                .textSelection(.enabled)
                        }
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                }
                .frame(height: 74)
            }
        }
        .padding(12)
        .frame(width: 340)
        .background(.ultraThinMaterial, in: RoundedRectangle(cornerRadius: 12))
        .overlay(RoundedRectangle(cornerRadius: 12).strokeBorder(Color.white.opacity(0.16), lineWidth: 1))
        .shadow(radius: 14)
    }

    private func debugMetricCell(_ label: String, _ value: String) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(label)
                .font(.caption2)
                .foregroundStyle(.secondary)
            Text(value)
                .font(.system(size: 11, design: .monospaced).weight(.medium))
                .foregroundStyle(.white)
        }
    }

    // MARK: - Streaming HUD

    private var streamingHUD: some View {
        HStack(spacing: 13) {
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
                    if let netMs = session.debugMetrics.networkLatencyMs {
                        Text(String(format: "• %.0f ms", netMs))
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
            .frame(width: 68)

            Button {
                if session.isDebugWindowOpen {
                    onOpenDebugWindow()
                } else {
                    withAnimation(.easeInOut(duration: 0.16)) {
                        session.showDebugInfo.toggle()
                    }
                }
            } label: {
                Image(systemName: (session.showDebugInfo || session.isDebugWindowOpen) ? "ladybug.fill" : "ladybug")
                    .foregroundStyle((session.showDebugInfo || session.isDebugWindowOpen) ? .green : .white)
            }
            .buttonStyle(.plain)
            .help("Toggle Debug Info (⌘D) • Separate Window (⇧⌘D)")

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
