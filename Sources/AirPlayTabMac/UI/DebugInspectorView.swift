import SwiftUI

struct DebugInspectorView: View {
    @ObservedObject var session: AirPlayReceiverSession

    var body: some View {
        let m = session.debugMetrics

        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 10) {
                Image(systemName: "ladybug.fill")
                    .font(.title3)
                    .foregroundStyle(.green)

                VStack(alignment: .leading, spacing: 2) {
                    Text(session.receiverName)
                        .font(.headline)
                    Text(session.status.badgeText)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }

                Spacer()

                Button {
                    session.restart()
                } label: {
                    Label("Restart", systemImage: "arrow.clockwise")
                }
                .buttonStyle(.bordered)
                .controlSize(.small)
            }

            Divider()

            HStack(spacing: 16) {
                Toggle("Low Latency (50ms)", isOn: Binding(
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

                Toggle("Verbose C Logs", isOn: $session.verboseLogs)
                    .toggleStyle(.switch)
            }
            .font(.caption)

            GroupBox("Live Telemetry") {
                Grid(alignment: .leading, horizontalSpacing: 18, verticalSpacing: 6) {
                    GridRow {
                        Text("Device").foregroundStyle(.secondary)
                        Text(session.activeDeviceName.isEmpty
                             ? "Waiting for client"
                             : "\(session.activeDeviceName)\(session.activeDeviceModel.isEmpty ? "" : " (\(session.activeDeviceModel))")")
                    }
                    GridRow {
                        Text("Video").foregroundStyle(.secondary)
                        Text("\(session.videoSize.width > 0 ? "\(Int(session.videoSize.width))×\(Int(session.videoSize.height))" : "--") • \(session.codecLabel) • \(String(format: "%.1f", m.fps)) fps")
                    }
                    GridRow {
                        Text("Decoder").foregroundStyle(.secondary)
                        Text(m.usingRealTimeVT ? "VideoToolbox RealTime (IOSurface)" : "SampleBuffer Direct")
                    }
                    GridRow {
                        Text("Bitrate").foregroundStyle(.secondary)
                        Text(String(format: "%.2f Mbps • Last Frame %.1f KB", m.videoBitrateMbps, m.lastFrameKB))
                    }
                    GridRow {
                        Text("Net Latency").foregroundStyle(.secondary)
                        if let netMs = m.networkLatencyMs {
                            Text(String(format: "%.1f ms", netMs))
                                .foregroundStyle(netMs < 40 ? .green : (netMs < 100 ? .yellow : .orange))
                        } else {
                            Text(session.status.isStreaming ? "Syncing…" : "--")
                                .foregroundStyle(.secondary)
                        }
                    }
                    GridRow {
                        Text("Decode Time").foregroundStyle(.secondary)
                        Text(String(format: "%.2f ms • Frames %llu • Drops %llu", m.enqueueTimeMs, m.framesTotal, m.droppedVideoPackets))
                    }
                    GridRow {
                        Text("Audio").foregroundStyle(.secondary)
                        Text(String(format: "%@ • %.0f kbps • Queue %d • Backlog Drops %llu", m.audioCodec, m.audioBitrateKbps, m.audioPendingBuffers, m.audioDroppedBacklog))
                    }
                    GridRow {
                        Text("Endpoint").foregroundStyle(.secondary)
                        Text("Port \(m.port > 0 ? "\(m.port)" : "--") • \(m.deviceID) • \(session.lowLatencyMode ? "TCP_NODELAY + 50ms" : "Standard")")
                    }
                }
                .font(.system(size: 11.5, design: .monospaced))
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(6)
            }

            HStack {
                Text("Protocol & Pipeline Logs")
                    .font(.caption.weight(.semibold))
                    .foregroundStyle(.secondary)
                Spacer()
                Button("Copy Logs") { session.copyLogsToPasteboard() }
                    .buttonStyle(.bordered)
                    .controlSize(.mini)
                Button("Clear") { session.clearLogs() }
                    .buttonStyle(.bordered)
                    .controlSize(.mini)
            }

            ScrollViewReader { proxy in
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 3) {
                        ForEach(Array(session.recentLogs.enumerated()), id: \.offset) { idx, line in
                            Text(line)
                                .font(.system(size: 11, design: .monospaced))
                                .foregroundStyle(.primary.opacity(0.88))
                                .textSelection(.enabled)
                                .id(idx)
                        }
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(10)
                }
                .background(Color.black.opacity(0.35), in: RoundedRectangle(cornerRadius: 8))
                .onChange(of: session.recentLogs.count) { _, newCount in
                    if newCount > 0 {
                        proxy.scrollTo(newCount - 1, anchor: .bottom)
                    }
                }
            }
        }
        .padding(16)
        .frame(minWidth: 500, minHeight: 460)
        .preferredColorScheme(.dark)
    }
}
