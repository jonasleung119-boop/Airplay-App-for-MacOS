import AppKit
import Combine
import CUxPlay
import Foundation
import os

enum ReceiverStatus: Equatable {
    case stopped
    case starting
    case advertising(port: UInt16)
    case connecting(deviceName: String)
    case streaming(deviceName: String, model: String)
    case error(String)

    var badgeText: String {
        switch self {
        case .stopped:
            return "Stopped"
        case .starting:
            return "Starting..."
        case .advertising(let port):
            return "Ready • Port \(port)"
        case .connecting(let name):
            return "Connecting \(name)..."
        case .streaming(let name, _):
            return name.isEmpty ? "Streaming" : name
        case .error(let msg):
            return "Error: \(msg)"
        }
    }

    var isStreaming: Bool {
        if case .streaming = self { return true }
        return false
    }
}

struct DebugMetrics: Equatable {
    var fps: Double = 0
    var videoBitrateMbps: Double = 0
    var audioBitrateKbps: Double = 0
    var networkLatencyMs: Double?
    var enqueueTimeMs: Double = 0
    var lastFrameKB: Double = 0
    var framesTotal: UInt64 = 0
    var droppedVideoPackets: UInt64 = 0
    var audioCodec: String = "Idle"
    var audioPacketsTotal: UInt64 = 0
    var audioPendingBuffers: Int = 0
    var audioDroppedBacklog: UInt64 = 0
    var audioVolumeDB: Float = 0
    var port: UInt16 = 0
    var deviceID: String = ""
    var usingRealTimeVT: Bool = false
}

/// Manages one independent AirPlay receiver endpoint (Bonjour + RAOP/Mirroring + Audio/Video renderers) for a single tab.
@MainActor
final class AirPlayReceiverSession: ObservableObject, Identifiable {
    let id = UUID()

    @Published var receiverName: String
    @Published var status: ReceiverStatus = .stopped
    @Published var videoSize: CGSize = .zero
    @Published var codecLabel: String = "H.264"
    @Published var fps: Double = 0
    @Published var activeDeviceName: String = ""
    @Published var activeDeviceModel: String = ""
    @Published var pinCodeDisplay: String?
    @Published var isMuted: Bool = false {
        didSet { audioRenderer.setUserVolume(volume, muted: isMuted) }
    }
    @Published var volume: Float = 1.0 {
        didSet { audioRenderer.setUserVolume(volume, muted: isMuted) }
    }
    @Published var enableH265: Bool = true
    @Published var requirePin: Bool = false
    @Published var lowLatencyMode: Bool = true {
        didSet {
            audioRenderer.setLowLatencyMode(lowLatencyMode)
        }
    }
    @Published var isAlwaysOnTop: Bool = false
    @Published var showDebugInfo: Bool = false
    @Published var isDebugWindowOpen: Bool = false
    @Published var verboseLogs: Bool = false {
        didSet {
            if let server {
                ux_server_set_log_level(server, verboseLogs ? 7 : 5)
            }
        }
    }
    @Published var debugMetrics = DebugMetrics()
    @Published var recentLogs: [String] = []

    let videoRenderer = VideoStreamRenderer()
    let audioRenderer = AudioStreamRenderer()

    private let hwAddress: [UInt8]
    private let deviceIDString: String
    private var server: OpaquePointer?
    private var callbackBoxRef: Unmanaged<CallbackBox>?
    private var dnssdSources: [DispatchSourceRead] = []
    private let dnssdQueue = DispatchQueue(label: "com.airplaytab.dnssd", qos: .utility)

    private var statsTimer: Timer?
    private var lastSampleTime: CFAbsoluteTime = 0
    private var openConnections = 0
    private var storedPort: UInt16 = 0
    private let streamingNotifiedLock = OSAllocatedUnfairLock(initialState: false)
    private var latencyActivity: NSObjectProtocol?

    private final class CallbackBox {
        weak var session: AirPlayReceiverSession?
        init(session: AirPlayReceiverSession) {
            self.session = session
        }
    }

    init(tabIndex: Int, customName: String? = nil) {
        let hostName = Host.current().localizedName ?? ProcessInfo.processInfo.hostName
        let cleanHost = hostName.replacingOccurrences(of: ".local", with: "")
        if let customName, !customName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            self.receiverName = customName
        } else {
            self.receiverName = "\(cleanHost) (Tab \(tabIndex))"
        }
        let mac = Self.generateUniqueLocalMAC()
        self.hwAddress = mac
        self.deviceIDString = mac.map { String(format: "%02X", $0) }.joined(separator: ":")
        self.debugMetrics.deviceID = self.deviceIDString

        videoRenderer.onDimensionsChanged = { [weak self] size in
            Task { @MainActor [weak self] in
                self?.videoSize = size
            }
        }
    }

    deinit {
        if let server {
            ux_server_stop(server)
            self.server = nil
        }
        callbackBoxRef?.release()
        callbackBoxRef = nil
    }

    func start() {
        stop()
        status = .starting
        pinCodeDisplay = nil
        streamingNotifiedLock.withLock { $0 = false }
        videoRenderer.resetTelemetryStats()
        audioRenderer.resetTelemetryStats()
        audioRenderer.setLowLatencyMode(lowLatencyMode)

        let box = CallbackBox(session: self)
        let unmanaged = Unmanaged.passRetained(box)
        self.callbackBoxRef = unmanaged

        let pin = requirePin ? Int32.random(in: 1000...9999) : -1
        if pin >= 0 {
            pinCodeDisplay = String(format: "%04d", pin)
        }

        let displayRefresh = Int32(NSScreen.main?.maximumFramesPerSecond ?? 60)
        let targetFPS = UInt16(min(max(displayRefresh, 60), 120))

        var config = ux_server_config_t()
        config.hw_addr = (hwAddress[0], hwAddress[1], hwAddress[2], hwAddress[3], hwAddress[4], hwAddress[5])
        config.port = 0
        config.width = enableH265 ? 3840 : 1920
        config.height = enableH265 ? 2160 : 1080
        config.refresh_rate = targetFPS
        config.max_fps = targetFPS
        config.h265_support = enableH265
        config.legacy_pairing = false
        config.peer_to_peer = false
        config.nohold = 1
        config.pin_code = pin
        config.log_level = verboseLogs ? 7 : 5
        config.audio_delay_micros = lowLatencyMode ? 50_000 : 250_000

        var callbacks = Self.makeCallbacks()
        var boundPort: UInt16 = 0
        var errCode: Int32 = 0

        let startedServer: OpaquePointer? = receiverName.withCString { namePtr in
            deviceIDString.withCString { idPtr in
                config.server_name = namePtr
                config.device_id = idPtr
                return ux_server_start(&config, &callbacks, unmanaged.toOpaque(), &boundPort, &errCode)
            }
        }

        guard let startedServer else {
            unmanaged.release()
            self.callbackBoxRef = nil
            status = .error("Failed to start AirPlay server (code \(errCode))")
            appendLog("Failed to start AirPlay server (code \(errCode))")
            return
        }

        self.server = startedServer
        self.storedPort = boundPort
        self.openConnections = 0
        self.debugMetrics.port = boundPort
        self.status = .advertising(port: boundPort)
        appendLog("Advertising '\(receiverName)' on port \(boundPort) (\(deviceIDString)) • LowLatency=\(lowLatencyMode)")

        attachDNSSDSources(server: startedServer)
        startTelemetryTimer()
    }

    func stop() {
        statsTimer?.invalidate()
        statsTimer = nil

        for src in dnssdSources {
            src.cancel()
        }
        dnssdSources.removeAll()

        if let server {
            ux_server_stop(server)
            self.server = nil
        }

        endLatencyActivity()
        callbackBoxRef?.release()
        callbackBoxRef = nil

        streamingNotifiedLock.withLock { $0 = false }
        videoRenderer.flush(removeImage: true)
        audioRenderer.stop()
        videoSize = .zero
        fps = 0
        storedPort = 0
        activeDeviceName = ""
        activeDeviceModel = ""
        pinCodeDisplay = nil
        debugMetrics = DebugMetrics(deviceID: deviceIDString)
        status = .stopped
    }

    func restart() {
        start()
    }

    func disconnectClient() {
        guard let server else { return }
        ux_server_disconnect(server)
        streamingNotifiedLock.withLock { $0 = false }
        videoRenderer.flush(removeImage: true)
        audioRenderer.flush()
    }

    func renameReceiver(_ newName: String) {
        let trimmed = newName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty, trimmed != receiverName else { return }
        receiverName = trimmed
        if server != nil {
            restart()
        }
    }

    func clearLogs() {
        recentLogs.removeAll()
    }

    func copyLogsToPasteboard() {
        let text = recentLogs.joined(separator: "\n")
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(text, forType: .string)
    }

    // MARK: - Private

    private func beginLatencyActivityIfNeeded() {
        guard latencyActivity == nil else { return }
        latencyActivity = ProcessInfo.processInfo.beginActivity(
            options: [.userInitiated, .latencyCritical, .idleDisplaySleepDisabled],
            reason: "Live AirPlay Screen Mirroring"
        )
    }

    private func endLatencyActivity() {
        if let activity = latencyActivity {
            ProcessInfo.processInfo.endActivity(activity)
            latencyActivity = nil
        }
    }

    private func startTelemetryTimer() {
        statsTimer?.invalidate()
        lastSampleTime = CFAbsoluteTimeGetCurrent()
        statsTimer = Timer.scheduledTimer(withTimeInterval: 0.25, repeats: true) { [weak self] _ in
            Task { @MainActor [weak self] in
                self?.refreshTelemetry()
            }
        }
    }

    private func refreshTelemetry() {
        let now = CFAbsoluteTimeGetCurrent()
        let dt = max(now - lastSampleTime, 0.05)
        lastSampleTime = now

        let v = videoRenderer.consumeIntervalSnapshot()
        let a = audioRenderer.consumeIntervalSnapshot()

        let instantFPS = Double(v.framesInterval) / dt
        let smoothedFPS = fps == 0 ? instantFPS : (fps * 0.55 + instantFPS * 0.45)
        self.fps = v.framesInterval == 0 && instantFPS == 0 ? (fps * 0.4 < 0.5 ? 0 : fps * 0.4) : smoothedFPS

        let vMbps = (Double(v.bytesInterval) * 8.0) / (dt * 1_000_000.0)
        let aKbps = (Double(a.bytesInterval) * 8.0) / (dt * 1_000.0)

        debugMetrics = DebugMetrics(
            fps: self.fps,
            videoBitrateMbps: vMbps,
            audioBitrateKbps: aKbps,
            networkLatencyMs: v.networkLatencyMs,
            enqueueTimeMs: v.enqueueTimeMs,
            lastFrameKB: Double(v.lastFrameBytes) / 1024.0,
            framesTotal: v.framesTotal,
            droppedVideoPackets: v.droppedPackets,
            audioCodec: a.codecName,
            audioPacketsTotal: a.packetsTotal,
            audioPendingBuffers: a.pendingBuffers,
            audioDroppedBacklog: a.droppedBacklog,
            audioVolumeDB: a.airplayDB,
            port: storedPort,
            deviceID: deviceIDString,
            usingRealTimeVT: v.usingRealTimeVT
        )

        if status.isStreaming {
            beginLatencyActivityIfNeeded()
        } else {
            endLatencyActivity()
        }
    }

    private func attachDNSSDSources(server: OpaquePointer) {
        for service in [Int32(0), Int32(1)] {
            let fd = ux_server_get_dnssd_fd(server, service)
            guard fd >= 0 else { continue }
            let source = DispatchSource.makeReadSource(fileDescriptor: fd, queue: dnssdQueue)
            source.setEventHandler { [weak self] in
                guard let self else { return }
                _ = ux_server_process_dnssd(server, service)
                _ = self
            }
            source.resume()
            dnssdSources.append(source)
        }
    }

    private func appendLog(_ message: String) {
        recentLogs.append(message)
        if recentLogs.count > 120 {
            recentLogs.removeFirst(recentLogs.count - 120)
        }
    }

    private static func generateUniqueLocalMAC() -> [UInt8] {
        var bytes = (0..<6).map { _ in UInt8.random(in: 0...255) }
        bytes[0] = (bytes[0] & 0xFC) | 0x02
        return bytes
    }

    private static func makeCallbacks() -> ux_callbacks_t {
        var cbs = ux_callbacks_t()

        cbs.on_log = { userData, level, msgPtr in
            guard let userData, let msgPtr else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            let msg = String(cString: msgPtr)
            Task { @MainActor in
                guard let session = box.session else { return }
                let threshold: Int32 = session.verboseLogs ? 7 : 5
                if level <= threshold {
                    session.appendLog(msg)
                }
            }
        }

        cbs.on_client_request = { userData, deviceIDPtr, modelPtr, namePtr, admitPtr in
            guard let userData else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            let name = namePtr.map { String(cString: $0) } ?? "Apple Device"
            let model = modelPtr.map { String(cString: $0) } ?? ""
            let devID = deviceIDPtr.map { String(cString: $0) } ?? ""
            admitPtr?.pointee = true

            Task { @MainActor in
                guard let session = box.session else { return }
                session.activeDeviceName = name
                session.activeDeviceModel = model
                if !session.status.isStreaming {
                    session.status = .connecting(deviceName: name)
                }
                session.appendLog("Client request: \(name) (\(model)) [\(devID)]")
            }
        }

        cbs.on_display_pin = { userData, pinPtr in
            guard let userData, let pinPtr else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            let pin = String(cString: pinPtr)
            Task { @MainActor in
                box.session?.pinCodeDisplay = pin
                box.session?.appendLog("Display PIN: \(pin)")
            }
        }

        cbs.on_conn_init = { userData in
            guard let userData else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            Task { @MainActor in
                guard let session = box.session else { return }
                session.openConnections += 1
                if session.activeDeviceName.isEmpty {
                    session.activeDeviceName = "Apple Device"
                }
            }
        }

        cbs.on_conn_destroy = { userData in
            guard let userData else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            Task { @MainActor in
                guard let session = box.session else { return }
                session.openConnections = max(0, session.openConnections - 1)
                if session.openConnections == 0 {
                    session.streamingNotifiedLock.withLock { $0 = false }
                    session.videoRenderer.flush(removeImage: true)
                    session.audioRenderer.stop()
                    session.videoSize = .zero
                    session.fps = 0
                    session.activeDeviceName = ""
                    session.activeDeviceModel = ""
                    if session.server != nil {
                        session.status = .advertising(port: session.storedPort)
                    }
                }
            }
        }

        cbs.on_conn_reset = { userData, reason in
            guard let userData else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            Task { @MainActor in
                guard let session = box.session else { return }
                session.streamingNotifiedLock.withLock { $0 = false }
                session.videoRenderer.flush(removeImage: true)
                session.audioRenderer.flush()
                session.videoSize = .zero
                session.fps = 0
                session.openConnections = 0
                session.appendLog("Connection reset (reason \(reason))")
                if session.server != nil {
                    session.status = .advertising(port: session.storedPort)
                }
            }
        }

        cbs.on_video_codec_and_size = { userData, isH265, widthSrc, heightSrc, _, _, width, height in
            guard let userData else { return 0 }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            guard let session = box.session else { return 0 }
            let w = Int(width > 0 ? width : widthSrc)
            let h = Int(height > 0 ? height : heightSrc)
            session.videoRenderer.updateCodecAndSize(isH265: isH265 != 0, width: w, height: h)
            session.streamingNotifiedLock.withLock { $0 = true }
            Task { @MainActor in
                session.codecLabel = (isH265 != 0) ? "HEVC" : "H.264"
                let devName = session.activeDeviceName.isEmpty ? "Apple Device" : session.activeDeviceName
                session.status = .streaming(deviceName: devName, model: session.activeDeviceModel)
            }
            return 0
        }

        cbs.on_video_frame = { userData, isH265, dataPtr, dataLen, _, ntpLocal, _ in
            guard let userData, let dataPtr, dataLen > 0 else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            guard let session = box.session else { return }
            let nowNs = ux_get_local_time_ns()
            session.videoRenderer.enqueueAnnexBBytes(
                dataPtr,
                count: Int(dataLen),
                isH265: isH265 != 0,
                ntpLocal: ntpLocal,
                localNowNs: nowNs
            )
            // Only notify MainActor once on transition into streaming.
            let shouldNotify = session.streamingNotifiedLock.withLock { notified -> Bool in
                if notified { return false }
                notified = true
                return true
            }
            if shouldNotify {
                Task { @MainActor in
                    let devName = session.activeDeviceName.isEmpty ? "Apple Device" : session.activeDeviceName
                    session.status = .streaming(deviceName: devName, model: session.activeDeviceModel)
                    session.codecLabel = (isH265 != 0) ? "HEVC" : "H.264"
                }
            }
        }

        cbs.on_video_flush = { userData in
            guard let userData else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            box.session?.videoRenderer.flush(removeImage: false)
        }

        cbs.on_video_reset = { userData, _ in
            guard let userData else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            guard let session = box.session else { return }
            session.streamingNotifiedLock.withLock { $0 = false }
            session.videoRenderer.flush(removeImage: true)
            Task { @MainActor in
                session.videoSize = .zero
                session.fps = 0
                if session.server != nil, session.status.isStreaming {
                    session.status = .advertising(port: session.storedPort)
                }
            }
        }

        cbs.on_audio_format = { userData, ct, _, _, _, _ in
            guard let userData else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            box.session?.audioRenderer.configureFormat(compressionType: ct)
        }

        cbs.on_audio_packet = { userData, ct, dataPtr, dataLen, _, _, _, _ in
            guard let userData, let dataPtr, dataLen > 0 else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            box.session?.audioRenderer.enqueuePacketBytes(
                compressionType: ct,
                pointer: dataPtr,
                count: Int(dataLen)
            )
        }

        cbs.on_audio_flush = { userData in
            guard let userData else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            box.session?.audioRenderer.flush()
        }

        cbs.on_audio_set_volume = { userData, dbVolume in
            guard let userData else { return }
            let box = Unmanaged<CallbackBox>.fromOpaque(userData).takeUnretainedValue()
            box.session?.audioRenderer.setAirPlayVolumeDB(dbVolume)
        }

        return cbs
    }
}
