import AudioToolbox
import AVFoundation
import Foundation
import os

struct AudioTelemetrySnapshot: Equatable {
    var codecName: String = "Idle"
    var packetsTotal: UInt64 = 0
    var packetsInterval: UInt64 = 0
    var bytesInterval: UInt64 = 0
    var droppedBacklog: UInt64 = 0
    var pendingBuffers: Int = 0
    var airplayDB: Float = 0
}

/// Decodes AirPlay audio packets (PCM, ALAC, AAC-LC, AAC-ELD) directly via AudioToolbox and schedules them on `AVAudioEngine`.
final class AudioStreamRenderer {
    private struct State {
        var engine = AVAudioEngine()
        var playerNode = AVAudioPlayerNode()
        var currentCompressionType: UInt8 = 0
        var converter: AudioConverterRef?
        var isEngineConfigured = false
        var airplayVolume: Float = 1.0
        var airplayDB: Float = 0.0
        var userVolume: Float = 1.0
        var isMuted: Bool = false
        var lowLatencyMode: Bool = true

        var packetsTotal: UInt64 = 0
        var packetsInterval: UInt64 = 0
        var bytesInterval: UInt64 = 0
        var droppedBacklog: UInt64 = 0
    }

    private let stateLock = OSAllocatedUnfairLock(initialState: State())
    private let pendingLock = OSAllocatedUnfairLock(initialState: 0)
    private let outputFormat = AVAudioFormat(
        commonFormat: .pcmFormatFloat32,
        sampleRate: 44_100,
        channels: 2,
        interleaved: false
    )!

    init() {
        stateLock.withLock { state in
            Self.configureEngineIfNeeded(&state, outputFormat: outputFormat)
        }
    }

    deinit {
        stop()
    }

    func setLowLatencyMode(_ enabled: Bool) {
        stateLock.withLock { state in
            state.lowLatencyMode = enabled
        }
    }

    func setAirPlayVolumeDB(_ db: Float) {
        stateLock.withLock { state in
            state.airplayDB = db
            if db <= -144.0 {
                state.airplayVolume = 0.0
            } else {
                let linear = pow(10.0, Double(db) / 20.0)
                state.airplayVolume = Float(min(max(linear, 0.0), 1.0))
            }
            Self.applyEffectiveVolume(&state)
        }
    }

    func setUserVolume(_ volume: Float, muted: Bool) {
        stateLock.withLock { state in
            state.userVolume = min(max(volume, 0.0), 1.0)
            state.isMuted = muted
            Self.applyEffectiveVolume(&state)
        }
    }

    func configureFormat(compressionType: UInt8) {
        stateLock.withLock { state in
            Self.ensureConverter(&state, compressionType: compressionType)
        }
    }

    func enqueuePacketBytes(compressionType: UInt8, pointer: UnsafePointer<UInt8>, count: Int) {
        guard count > 0 else { return }

        let queuedCount = pendingLock.withLock { $0 }
        let pcmBuffer: AVAudioPCMBuffer? = stateLock.withLock { state in
            state.bytesInterval += UInt64(count)
            Self.configureEngineIfNeeded(&state, outputFormat: outputFormat)
            if !state.engine.isRunning {
                try? state.engine.start()
            }
            if !state.playerNode.isPlaying {
                state.playerNode.play()
            }

            if state.currentCompressionType != compressionType || (compressionType != 1 && state.converter == nil) {
                Self.ensureConverter(&state, compressionType: compressionType)
            }

            // Cap queued audio backlog so audio stays tight with low-latency video.
            let maxQueuedBuffers = state.lowLatencyMode ? 5 : 16
            if queuedCount >= maxQueuedBuffers {
                state.droppedBacklog += 1
                return nil
            }

            guard let decoded = Self.decodeToPCM(
                converter: state.converter,
                outputFormat: outputFormat,
                compressionType: compressionType,
                pointer: pointer,
                count: count
            ) else {
                return nil
            }

            state.packetsTotal += 1
            state.packetsInterval += 1
            return decoded
        }

        guard let pcmBuffer else { return }

        pendingLock.withLock { $0 += 1 }
        let playerNode = stateLock.withLock { $0.playerNode }
        playerNode.scheduleBuffer(pcmBuffer) { [weak self] in
            self?.pendingLock.withLock { count in
                count = max(0, count - 1)
            }
        }
    }

    func flush() {
        stateLock.withLock { state in
            state.playerNode.stop()
            if let converter = state.converter {
                AudioConverterReset(converter)
            }
            if state.engine.isRunning {
                state.playerNode.play()
            }
        }
        pendingLock.withLock { $0 = 0 }
    }

    func stop() {
        stateLock.withLock { state in
            state.playerNode.stop()
            state.engine.stop()
            if let converter = state.converter {
                AudioConverterDispose(converter)
                state.converter = nil
            }
            state.currentCompressionType = 0
            state.packetsInterval = 0
            state.bytesInterval = 0
        }
        pendingLock.withLock { $0 = 0 }
    }

    func resetTelemetryStats() {
        stateLock.withLock { state in
            state.packetsTotal = 0
            state.packetsInterval = 0
            state.bytesInterval = 0
            state.droppedBacklog = 0
        }
    }

    func consumeIntervalSnapshot() -> AudioTelemetrySnapshot {
        let pending = pendingLock.withLock { $0 }
        return stateLock.withLock { state in
            let codecName: String
            switch state.currentCompressionType {
            case 1: codecName = "PCM"
            case 2: codecName = "ALAC"
            case 4: codecName = "AAC-LC"
            case 8: codecName = "AAC-ELD"
            default: codecName = "Idle"
            }
            let snap = AudioTelemetrySnapshot(
                codecName: codecName,
                packetsTotal: state.packetsTotal,
                packetsInterval: state.packetsInterval,
                bytesInterval: state.bytesInterval,
                droppedBacklog: state.droppedBacklog,
                pendingBuffers: pending,
                airplayDB: state.airplayDB
            )
            state.packetsInterval = 0
            state.bytesInterval = 0
            return snap
        }
    }

    // MARK: - Private Helpers

    private static func configureEngineIfNeeded(_ state: inout State, outputFormat: AVAudioFormat) {
        guard !state.isEngineConfigured else { return }
        state.engine.attach(state.playerNode)
        state.engine.connect(state.playerNode, to: state.engine.mainMixerNode, format: outputFormat)
        state.isEngineConfigured = true
        applyEffectiveVolume(&state)
    }

    private static func applyEffectiveVolume(_ state: inout State) {
        state.playerNode.volume = state.isMuted ? 0.0 : (state.airplayVolume * state.userVolume)
    }

    private static func ensureConverter(_ state: inout State, compressionType: UInt8) {
        if state.currentCompressionType == compressionType && (compressionType == 1 || state.converter != nil) {
            return
        }

        if let existing = state.converter {
            AudioConverterDispose(existing)
            state.converter = nil
        }
        state.currentCompressionType = compressionType

        if compressionType == 1 {
            return
        }

        var inDesc = AudioStreamBasicDescription()
        inDesc.mSampleRate = 44_100
        inDesc.mChannelsPerFrame = 2

        var magicCookie: [UInt8] = []

        switch compressionType {
        case 2: // ALAC 44100/16/2 spf=352
            inDesc.mFormatID = kAudioFormatAppleLossless
            inDesc.mFramesPerPacket = 352
            inDesc.mFormatFlags = 1
            magicCookie = [
                0x00, 0x00, 0x00, 0x24, 0x61, 0x6C, 0x61, 0x63,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x60,
                0x00, 0x10, 0x28, 0x0A, 0x0E, 0x02, 0x00, 0xFF,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0xAC, 0x44
            ]
        case 4: // AAC-LC 44100/2 spf=1024
            inDesc.mFormatID = kAudioFormatMPEG4AAC
            inDesc.mFramesPerPacket = 1024
            magicCookie = makeESDSCookie(audioSpecificConfig: [0x12, 0x10])
        case 8: // AAC-ELD 44100/2 spf=480
            inDesc.mFormatID = kAudioFormatMPEG4AAC_ELD
            inDesc.mFramesPerPacket = 480
            magicCookie = makeESDSCookie(audioSpecificConfig: [0xF8, 0xE8, 0x50, 0x00])
        default:
            return
        }

        var outDesc = AudioStreamBasicDescription(
            mSampleRate: 44_100,
            mFormatID: kAudioFormatLinearPCM,
            mFormatFlags: kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagIsNonInterleaved,
            mBytesPerPacket: 4,
            mFramesPerPacket: 1,
            mBytesPerFrame: 4,
            mChannelsPerFrame: 2,
            mBitsPerChannel: 32,
            mReserved: 0
        )

        var newConverter: AudioConverterRef?
        let status = AudioConverterNew(&inDesc, &outDesc, &newConverter)
        guard status == noErr, let newConverter else {
            return
        }

        if !magicCookie.isEmpty {
            _ = magicCookie.withUnsafeBytes { ptr in
                AudioConverterSetProperty(
                    newConverter,
                    kAudioConverterDecompressionMagicCookie,
                    UInt32(magicCookie.count),
                    ptr.baseAddress!
                )
            }
        }
        state.converter = newConverter
    }

    private static func decodeToPCM(
        converter: AudioConverterRef?,
        outputFormat: AVAudioFormat,
        compressionType: UInt8,
        pointer: UnsafePointer<UInt8>,
        count: Int
    ) -> AVAudioPCMBuffer? {
        if compressionType == 1 {
            let frameCount = count / 4
            guard frameCount > 0,
                  let buffer = AVAudioPCMBuffer(pcmFormat: outputFormat, frameCapacity: AVAudioFrameCount(frameCount)),
                  let left = buffer.floatChannelData?[0],
                  let right = buffer.floatChannelData?[1] else {
                return nil
            }
            buffer.frameLength = AVAudioFrameCount(frameCount)
            let rawPtr = UnsafeRawPointer(pointer)
            let samples = rawPtr.bindMemory(to: Int16.self, capacity: frameCount * 2)
            let scale: Float = 1.0 / 32768.0
            for i in 0..<frameCount {
                left[i] = Float(Int16(littleEndian: samples[i * 2])) * scale
                right[i] = Float(Int16(littleEndian: samples[i * 2 + 1])) * scale
            }
            return buffer
        }

        guard let converter else { return nil }

        let maxFrames: UInt32
        switch compressionType {
        case 2: maxFrames = 352
        case 4: maxFrames = 1024
        case 8: maxFrames = 480
        default: maxFrames = 1024
        }

        guard let pcmBuffer = AVAudioPCMBuffer(pcmFormat: outputFormat, frameCapacity: maxFrames) else {
            return nil
        }

        final class DecodeContext {
            let basePtr: UnsafeMutableRawPointer
            let byteCount: UInt32
            var consumed = false
            var packetDesc = AudioStreamPacketDescription()
            init(basePtr: UnsafeRawPointer, byteCount: Int) {
                self.basePtr = UnsafeMutableRawPointer(mutating: basePtr)
                self.byteCount = UInt32(byteCount)
                self.packetDesc.mStartOffset = 0
                self.packetDesc.mVariableFramesInPacket = 0
                self.packetDesc.mDataByteSize = UInt32(byteCount)
            }
        }

        let context = DecodeContext(basePtr: UnsafeRawPointer(pointer), byteCount: count)
        var ioOutputDataPackets = maxFrames

        let inputProc: AudioConverterComplexInputDataProc = { _, ioNumberDataPackets, ioData, outDataPacketDescription, inUserData in
            guard let inUserData else {
                ioNumberDataPackets.pointee = 0
                return -1
            }
            let ctx = Unmanaged<DecodeContext>.fromOpaque(inUserData).takeUnretainedValue()
            if ctx.consumed {
                ioNumberDataPackets.pointee = 0
                return noErr
            }
            ctx.consumed = true
            ioNumberDataPackets.pointee = 1
            ioData.pointee.mNumberBuffers = 1
            ioData.pointee.mBuffers.mNumberChannels = 2
            ioData.pointee.mBuffers.mDataByteSize = ctx.byteCount
            ioData.pointee.mBuffers.mData = ctx.basePtr
            if let outDataPacketDescription {
                outDataPacketDescription.pointee = withUnsafeMutablePointer(to: &ctx.packetDesc) { $0 }
            }
            return noErr
        }

        let unmanaged = Unmanaged.passUnretained(context)
        let status = AudioConverterFillComplexBuffer(
            converter,
            inputProc,
            unmanaged.toOpaque(),
            &ioOutputDataPackets,
            pcmBuffer.mutableAudioBufferList,
            nil
        )

        if status != noErr && ioOutputDataPackets == 0 {
            return nil
        }
        guard ioOutputDataPackets > 0 else { return nil }
        pcmBuffer.frameLength = ioOutputDataPackets
        return pcmBuffer
    }

    private static func makeESDSCookie(audioSpecificConfig asc: [UInt8]) -> [UInt8] {
        let ascLen = UInt8(asc.count)
        let decConfigLen = UInt8(13 + 2 + asc.count)
        let esLen = UInt8(3 + 2 + Int(decConfigLen) + 3)
        var cookie: [UInt8] = [
            0x03, esLen, 0x00, 0x00, 0x00,
            0x04, decConfigLen,
            0x40, 0x15,
            0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00,
            0x05, ascLen
        ]
        cookie.append(contentsOf: asc)
        cookie.append(contentsOf: [0x06, 0x01, 0x02])
        return cookie
    }
}
