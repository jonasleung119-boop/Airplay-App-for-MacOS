import AudioToolbox
import AVFoundation
import Foundation

/// Decodes AirPlay audio packets (PCM, ALAC, AAC-LC, AAC-ELD) via AudioToolbox and plays them via `AVAudioEngine`.
final class AudioStreamRenderer {
    private let queue = DispatchQueue(label: "com.airplaytab.audio.decode", qos: .userInteractive)

    private var engine = AVAudioEngine()
    private var playerNode = AVAudioPlayerNode()
    private let outputFormat = AVAudioFormat(
        commonFormat: .pcmFormatFloat32,
        sampleRate: 44_100,
        channels: 2,
        interleaved: false
    )!

    private var currentCompressionType: UInt8 = 0
    private var converter: AudioConverterRef?
    private var isEngineConfigured = false

    private var airplayVolume: Float = 1.0
    private var userVolume: Float = 1.0
    private var isMuted: Bool = false

    init() {
        configureEngineIfNeeded()
    }

    deinit {
        stop()
    }

    func setAirPlayVolumeDB(_ db: Float) {
        queue.async { [weak self] in
            guard let self else { return }
            if db <= -144.0 {
                self.airplayVolume = 0.0
            } else {
                let linear = pow(10.0, Double(db) / 20.0)
                self.airplayVolume = Float(min(max(linear, 0.0), 1.0))
            }
            self.applyEffectiveVolume()
        }
    }

    func setUserVolume(_ volume: Float, muted: Bool) {
        queue.async { [weak self] in
            guard let self else { return }
            self.userVolume = min(max(volume, 0.0), 1.0)
            self.isMuted = muted
            self.applyEffectiveVolume()
        }
    }

    func configureFormat(compressionType: UInt8) {
        queue.async { [weak self] in
            self?.ensureConverter(for: compressionType)
        }
    }

    func enqueuePacket(compressionType: UInt8, data: Data) {
        queue.async { [weak self] in
            guard let self, !data.isEmpty else { return }
            self.configureEngineIfNeeded()
            if !self.engine.isRunning {
                try? self.engine.start()
            }
            if !self.playerNode.isPlaying {
                self.playerNode.play()
            }

            if self.currentCompressionType != compressionType || (compressionType != 1 && self.converter == nil) {
                self.ensureConverter(for: compressionType)
            }

            guard let pcmBuffer = self.decodeToPCM(compressionType: compressionType, data: data) else {
                return
            }
            self.playerNode.scheduleBuffer(pcmBuffer, completionHandler: nil)
        }
    }

    func flush() {
        queue.async { [weak self] in
            guard let self else { return }
            self.playerNode.stop()
            if let converter = self.converter {
                AudioConverterReset(converter)
            }
            if self.engine.isRunning {
                self.playerNode.play()
            }
        }
    }

    func stop() {
        queue.sync {
            playerNode.stop()
            engine.stop()
            if let converter {
                AudioConverterDispose(converter)
                self.converter = nil
            }
            currentCompressionType = 0
        }
    }

    private func configureEngineIfNeeded() {
        guard !isEngineConfigured else { return }
        engine.attach(playerNode)
        engine.connect(playerNode, to: engine.mainMixerNode, format: outputFormat)
        isEngineConfigured = true
        applyEffectiveVolume()
    }

    private func applyEffectiveVolume() {
        let effective = isMuted ? 0.0 : (airplayVolume * userVolume)
        playerNode.volume = effective
    }

    private func ensureConverter(for compressionType: UInt8) {
        if currentCompressionType == compressionType && (compressionType == 1 || converter != nil) {
            return
        }

        if let existing = converter {
            AudioConverterDispose(existing)
            converter = nil
        }
        currentCompressionType = compressionType

        if compressionType == 1 {
            // Raw S16LE PCM; converted directly without AudioConverter.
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
            inDesc.mFormatFlags = 1 // 16-bit source
            magicCookie = [
                0x00, 0x00, 0x00, 0x24, 0x61, 0x6C, 0x61, 0x63,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x60,
                0x00, 0x10, 0x28, 0x0A, 0x0E, 0x02, 0x00, 0xFF,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0xAC, 0x44
            ]
        case 4: // AAC-LC 44100/2 spf=1024, ASC=0x12 0x10
            inDesc.mFormatID = kAudioFormatMPEG4AAC
            inDesc.mFramesPerPacket = 1024
            magicCookie = Self.makeESDSCookie(audioSpecificConfig: [0x12, 0x10])
        case 8: // AAC-ELD 44100/2 spf=480, ASC=0xF8 0xE8 0x50 0x00
            inDesc.mFormatID = kAudioFormatMPEG4AAC_ELD
            inDesc.mFramesPerPacket = 480
            magicCookie = Self.makeESDSCookie(audioSpecificConfig: [0xF8, 0xE8, 0x50, 0x00])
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
        converter = newConverter
    }

    private func decodeToPCM(compressionType: UInt8, data: Data) -> AVAudioPCMBuffer? {
        if compressionType == 1 {
            // S16LE interleaved -> Float32 non-interleaved
            let frameCount = data.count / 4
            guard frameCount > 0,
                  let buffer = AVAudioPCMBuffer(pcmFormat: outputFormat, frameCapacity: AVAudioFrameCount(frameCount)),
                  let left = buffer.floatChannelData?[0],
                  let right = buffer.floatChannelData?[1] else {
                return nil
            }
            buffer.frameLength = AVAudioFrameCount(frameCount)
            data.withUnsafeBytes { raw in
                let samples = raw.bindMemory(to: Int16.self)
                let scale: Float = 1.0 / 32768.0
                for i in 0..<frameCount {
                    left[i] = Float(Int16(littleEndian: samples[i * 2])) * scale
                    right[i] = Float(Int16(littleEndian: samples[i * 2 + 1])) * scale
                }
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

        var ioOutputDataPackets = maxFrames

        let status: OSStatus = data.withUnsafeBytes { rawInput in
            guard let basePtr = rawInput.baseAddress else { return -1 }
            let context = DecodeContext(basePtr: basePtr, byteCount: data.count)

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
            return AudioConverterFillComplexBuffer(
                converter,
                inputProc,
                unmanaged.toOpaque(),
                &ioOutputDataPackets,
                pcmBuffer.mutableAudioBufferList,
                nil
            )
        }

        // Note: AudioConverterFillComplexBuffer may return noErr or kAudioConverterErr_InvalidInputSize/EOF on partial; check produced frames.
        if status != noErr && ioOutputDataPackets == 0 {
            return nil
        }
        guard ioOutputDataPackets > 0 else { return nil }
        pcmBuffer.frameLength = ioOutputDataPackets
        return pcmBuffer
    }

    private static func makeESDSCookie(audioSpecificConfig asc: [UInt8]) -> [UInt8] {
        // Minimal MP4 esds box payload for AudioConverter MPEG-4 AAC
        let ascLen = UInt8(asc.count)
        let decConfigLen = UInt8(13 + 2 + asc.count)
        let esLen = UInt8(3 + 2 + Int(decConfigLen) + 3)
        var cookie: [UInt8] = [
            0x03, esLen, 0x00, 0x00, 0x00, // ES_Descriptor
            0x04, decConfigLen,            // DecoderConfigDescriptor
            0x40, 0x15,                    // MPEG-4 Audio, AudioStream
            0x00, 0x00, 0x00,              // bufferSizeDB
            0x00, 0x00, 0x00, 0x00,        // maxBitrate
            0x00, 0x00, 0x00, 0x00,        // avgBitrate
            0x05, ascLen                   // DecoderSpecificInfo
        ]
        cookie.append(contentsOf: asc)
        cookie.append(contentsOf: [0x06, 0x01, 0x02]) // SLConfigDescriptor
        return cookie
    }
}
