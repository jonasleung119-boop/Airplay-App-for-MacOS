import AppKit
import AVFoundation
import CoreMedia
import Foundation
import QuartzCore

/// Hardware-accelerated H.264 / HEVC Annex-B video decoder and renderer backed by `AVSampleBufferDisplayLayer`.
final class VideoStreamRenderer {
    let displayLayer: AVSampleBufferDisplayLayer

    var onDimensionsChanged: ((CGSize) -> Void)?
    var onFrameDecoded: (() -> Void)?

    private let decodeQueue = DispatchQueue(label: "com.airplaytab.video.decode", qos: .userInteractive)

    private var currentCodecIsH265: Bool = false
    private var formatDescription: CMVideoFormatDescription?
    private var latestVPS: Data?
    private var latestSPS: Data?
    private var latestPPS: Data?
    private var lastReportedDimensions: CGSize = .zero
    private var frameIndex: Int64 = 0

    init() {
        let layer = AVSampleBufferDisplayLayer()
        layer.videoGravity = .resizeAspect
        layer.backgroundColor = NSColor.black.cgColor
        self.displayLayer = layer
    }

    func updateCodecAndSize(isH265: Bool, width: Int, height: Int) {
        decodeQueue.async { [weak self] in
            guard let self else { return }
            if self.currentCodecIsH265 != isH265 {
                self.currentCodecIsH265 = isH265
                self.resetParameterSets()
            }
            if width > 0 && height > 0 {
                let newSize = CGSize(width: width, height: height)
                if newSize != self.lastReportedDimensions {
                    self.lastReportedDimensions = newSize
                    DispatchQueue.main.async {
                        self.onDimensionsChanged?(newSize)
                    }
                }
            }
        }
    }

    func enqueueAnnexBFrame(data: Data, isH265: Bool) {
        decodeQueue.async { [weak self] in
            self?.processPacket(data: data, isH265: isH265)
        }
    }

    func flush(removeImage: Bool) {
        decodeQueue.async { [weak self] in
            guard let self else { return }
            if removeImage {
                self.displayLayer.sampleBufferRenderer.flush(removingDisplayedImage: true, completionHandler: nil)
                self.resetParameterSets()
                self.lastReportedDimensions = .zero
            } else {
                self.displayLayer.sampleBufferRenderer.flush()
            }
        }
    }

    private func resetParameterSets() {
        formatDescription = nil
        latestVPS = nil
        latestSPS = nil
        latestPPS = nil
        frameIndex = 0
    }

    private func processPacket(data: Data, isH265: Bool) {
        if currentCodecIsH265 != isH265 {
            currentCodecIsH265 = isH265
            resetParameterSets()
        }

        // UxPlay marks failed decryption by overwriting byte 0 with 1.
        guard data.count >= 5 else { return }
        let nalus = splitAnnexBNALUs(data)
        guard !nalus.isEmpty else { return }

        var sampleNALUs: [Data] = []
        sampleNALUs.reserveCapacity(nalus.count)

        var paramSetsChanged = false

        for nalu in nalus {
            guard !nalu.isEmpty else { continue }
            if isH265 {
                let nalType = (nalu[0] >> 1) & 0x3F
                switch nalType {
                case 32: // VPS
                    if latestVPS != nalu {
                        latestVPS = nalu
                        paramSetsChanged = true
                    }
                case 33: // SPS
                    if latestSPS != nalu {
                        latestSPS = nalu
                        paramSetsChanged = true
                    }
                case 34: // PPS
                    if latestPPS != nalu {
                        latestPPS = nalu
                        paramSetsChanged = true
                    }
                default:
                    sampleNALUs.append(nalu)
                }
            } else {
                let nalType = nalu[0] & 0x1F
                switch nalType {
                case 7: // SPS
                    if latestSPS != nalu {
                        latestSPS = nalu
                        paramSetsChanged = true
                    }
                case 8: // PPS
                    if latestPPS != nalu {
                        latestPPS = nalu
                        paramSetsChanged = true
                    }
                default:
                    sampleNALUs.append(nalu)
                }
            }
        }

        if paramSetsChanged {
            rebuildFormatDescription(isH265: isH265)
        }

        guard let formatDescription, !sampleNALUs.isEmpty else { return }

        // Pack VCL/SEI NALUs into length-prefixed AVCC/HVCC buffer.
        var totalLength = 0
        for nalu in sampleNALUs {
            totalLength += 4 + nalu.count
        }

        guard let rawBuffer = malloc(totalLength) else { return }
        var writeOffset = 0
        for nalu in sampleNALUs {
            var bigEndianLength = UInt32(nalu.count).bigEndian
            memcpy(rawBuffer.advanced(by: writeOffset), &bigEndianLength, 4)
            writeOffset += 4
            nalu.withUnsafeBytes { src in
                if let base = src.baseAddress {
                    memcpy(rawBuffer.advanced(by: writeOffset), base, nalu.count)
                }
            }
            writeOffset += nalu.count
        }

        var blockBuffer: CMBlockBuffer?
        let blockStatus = CMBlockBufferCreateWithMemoryBlock(
            allocator: kCFAllocatorDefault,
            memoryBlock: rawBuffer,
            blockLength: totalLength,
            blockAllocator: kCFAllocatorMalloc,
            customBlockSource: nil,
            offsetToData: 0,
            dataLength: totalLength,
            flags: 0,
            blockBufferOut: &blockBuffer
        )

        guard blockStatus == kCMBlockBufferNoErr, let blockBuffer else {
            free(rawBuffer)
            return
        }

        var sampleBuffer: CMSampleBuffer?
        var sampleSize = totalLength
        let pts = CMTime(value: frameIndex, timescale: 60)
        frameIndex += 1
        var timingInfo = CMSampleTimingInfo(
            duration: CMTime(value: 1, timescale: 60),
            presentationTimeStamp: pts,
            decodeTimeStamp: .invalid
        )

        let sampleStatus = CMSampleBufferCreateReady(
            allocator: kCFAllocatorDefault,
            dataBuffer: blockBuffer,
            formatDescription: formatDescription,
            sampleCount: 1,
            sampleTimingEntryCount: 1,
            sampleTimingArray: &timingInfo,
            sampleSizeEntryCount: 1,
            sampleSizeArray: &sampleSize,
            sampleBufferOut: &sampleBuffer
        )

        guard sampleStatus == noErr, let sampleBuffer else { return }

        if let attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, createIfNecessary: true),
           CFArrayGetCount(attachments) > 0 {
            let dict = unsafeBitCast(CFArrayGetValueAtIndex(attachments, 0), to: CFMutableDictionary.self)
            CFDictionarySetValue(
                dict,
                Unmanaged.passUnretained(kCMSampleAttachmentKey_DisplayImmediately).toOpaque(),
                Unmanaged.passUnretained(kCFBooleanTrue).toOpaque()
            )
        }

        let renderer = displayLayer.sampleBufferRenderer
        if renderer.status == .failed {
            renderer.flush()
        }
        renderer.enqueue(sampleBuffer)

        DispatchQueue.main.async { [weak self] in
            self?.onFrameDecoded?()
        }
    }

    private func rebuildFormatDescription(isH265: Bool) {
        if isH265 {
            guard let vps = latestVPS, let sps = latestSPS, let pps = latestPPS else { return }
            var newDesc: CMFormatDescription?
            let status: OSStatus = vps.withUnsafeBytes { vpsBuf in
                sps.withUnsafeBytes { spsBuf in
                    pps.withUnsafeBytes { ppsBuf in
                        guard let vpsPtr = vpsBuf.baseAddress?.assumingMemoryBound(to: UInt8.self),
                              let spsPtr = spsBuf.baseAddress?.assumingMemoryBound(to: UInt8.self),
                              let ppsPtr = ppsBuf.baseAddress?.assumingMemoryBound(to: UInt8.self) else {
                            return kCMFormatDescriptionError_InvalidParameter
                        }
                        let pointers: [UnsafePointer<UInt8>] = [vpsPtr, spsPtr, ppsPtr]
                        let sizes: [Int] = [vps.count, sps.count, pps.count]
                        return CMVideoFormatDescriptionCreateFromHEVCParameterSets(
                            allocator: kCFAllocatorDefault,
                            parameterSetCount: 3,
                            parameterSetPointers: pointers,
                            parameterSetSizes: sizes,
                            nalUnitHeaderLength: 4,
                            extensions: nil,
                            formatDescriptionOut: &newDesc
                        )
                    }
                }
            }
            if status == noErr, let newDesc {
                formatDescription = newDesc
                reportDimensions(from: newDesc)
            }
        } else {
            guard let sps = latestSPS, let pps = latestPPS else { return }
            var newDesc: CMFormatDescription?
            let status: OSStatus = sps.withUnsafeBytes { spsBuf in
                pps.withUnsafeBytes { ppsBuf in
                    guard let spsPtr = spsBuf.baseAddress?.assumingMemoryBound(to: UInt8.self),
                          let ppsPtr = ppsBuf.baseAddress?.assumingMemoryBound(to: UInt8.self) else {
                        return kCMFormatDescriptionError_InvalidParameter
                    }
                    let pointers: [UnsafePointer<UInt8>] = [spsPtr, ppsPtr]
                    let sizes: [Int] = [sps.count, pps.count]
                    return CMVideoFormatDescriptionCreateFromH264ParameterSets(
                        allocator: kCFAllocatorDefault,
                        parameterSetCount: 2,
                        parameterSetPointers: pointers,
                        parameterSetSizes: sizes,
                        nalUnitHeaderLength: 4,
                        formatDescriptionOut: &newDesc
                    )
                }
            }
            if status == noErr, let newDesc {
                formatDescription = newDesc
                reportDimensions(from: newDesc)
            }
        }
    }

    private func reportDimensions(from desc: CMFormatDescription) {
        let dims = CMVideoFormatDescriptionGetDimensions(desc)
        guard dims.width > 0 && dims.height > 0 else { return }
        let size = CGSize(width: Int(dims.width), height: Int(dims.height))
        if size != lastReportedDimensions {
            lastReportedDimensions = size
            DispatchQueue.main.async { [weak self] in
                self?.onDimensionsChanged?(size)
            }
        }
    }

    private func splitAnnexBNALUs(_ data: Data) -> [Data] {
        var result: [Data] = []
        data.withUnsafeBytes { raw in
            guard let bytes = raw.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return }
            let count = raw.count
            var i = 0

            func startCodeLength(at idx: Int) -> Int {
                if idx + 3 < count && bytes[idx] == 0 && bytes[idx + 1] == 0 && bytes[idx + 2] == 0 && bytes[idx + 3] == 1 {
                    return 4
                }
                if idx + 2 < count && bytes[idx] == 0 && bytes[idx + 1] == 0 && bytes[idx + 2] == 1 {
                    return 3
                }
                return 0
            }

            // Must begin with a valid start code; otherwise packet is invalid/corrupt.
            let initialLen = startCodeLength(at: 0)
            guard initialLen > 0 else { return }
            i = initialLen
            var naluStart = i

            while i < count {
                let scLen = startCodeLength(at: i)
                if scLen > 0 {
                    if i > naluStart {
                        result.append(Data(bytes: bytes + naluStart, count: i - naluStart))
                    }
                    i += scLen
                    naluStart = i
                } else {
                    i += 1
                }
            }

            if naluStart < count {
                result.append(Data(bytes: bytes + naluStart, count: count - naluStart))
            }
        }
        return result
    }
}
