import AppKit
import AVFoundation
import CoreMedia
import Foundation
import os
import QuartzCore

struct VideoTelemetrySnapshot: Equatable {
    var framesTotal: UInt64 = 0
    var droppedPackets: UInt64 = 0
    var bytesInterval: UInt64 = 0
    var framesInterval: UInt64 = 0
    var enqueueTimeMs: Double = 0
    var networkLatencyMs: Double?
    var lastFrameBytes: Int = 0
    var codecName: String = "H.264"
    var dimensions: CGSize = .zero
}

/// Hardware-accelerated, zero-extra-copy H.264 / HEVC Annex-B video decoder and renderer backed by `AVSampleBufferDisplayLayer`.
final class VideoStreamRenderer {
    let displayLayer: AVSampleBufferDisplayLayer

    var onDimensionsChanged: ((CGSize) -> Void)?

    private struct State {
        var currentCodecIsH265: Bool = false
        var formatDescription: CMVideoFormatDescription?
        var latestVPS: Data?
        var latestSPS: Data?
        var latestPPS: Data?
        var lastReportedDimensions: CGSize = .zero

        var framesTotal: UInt64 = 0
        var droppedPackets: UInt64 = 0
        var bytesInterval: UInt64 = 0
        var framesInterval: UInt64 = 0
        var enqueueTimeMsEMA: Double = 0
        var networkLatencyMsEMA: Double?
        var lastFrameBytes: Int = 0
        var naluSlices: [(offset: Int, length: Int)] = []
    }

    private let stateLock = OSAllocatedUnfairLock(initialState: State())
    private let hostClock = CMClockGetHostTimeClock()

    init() {
        let layer = AVSampleBufferDisplayLayer()
        layer.videoGravity = .resizeAspect
        layer.backgroundColor = NSColor.black.cgColor
        self.displayLayer = layer
    }

    func updateCodecAndSize(isH265: Bool, width: Int, height: Int) {
        var changedSize: CGSize?
        stateLock.withLock { state in
            if state.currentCodecIsH265 != isH265 {
                state.currentCodecIsH265 = isH265
                Self.resetParameterSets(&state)
            }
            if width > 0 && height > 0 {
                let newSize = CGSize(width: width, height: height)
                if newSize != state.lastReportedDimensions {
                    state.lastReportedDimensions = newSize
                    changedSize = newSize
                }
            }
        }
        if let changedSize {
            DispatchQueue.main.async { [weak self] in
                self?.onDimensionsChanged?(changedSize)
            }
        }
    }

    /// Hot-path video packet ingestion directly from C callback buffer without intermediate `Data` copies or queue hops.
    func enqueueAnnexBBytes(
        _ ptr: UnsafePointer<UInt8>,
        count: Int,
        isH265: Bool,
        ntpLocal: UInt64,
        localNowNs: UInt64
    ) {
        let startTime = CACurrentMediaTime()
        var reportedSize: CGSize?

        stateLock.withLock { state in
            if state.currentCodecIsH265 != isH265 {
                state.currentCodecIsH265 = isH265
                Self.resetParameterSets(&state)
            }

            state.bytesInterval += UInt64(max(0, count))
            state.lastFrameBytes = count

            if ntpLocal > 0 && localNowNs >= ntpLocal {
                let deltaNs = localNowNs - ntpLocal
                if deltaNs <= 2_000_000_000 {
                    let sampleMs = Double(deltaNs) / 1_000_000.0
                    if let prev = state.networkLatencyMsEMA {
                        state.networkLatencyMsEMA = prev * 0.85 + sampleMs * 0.15
                    } else {
                        state.networkLatencyMsEMA = sampleMs
                    }
                }
            }

            guard count >= 5 else {
                state.droppedPackets += 1
                return
            }

            Self.scanAnnexBNALUs(ptr: ptr, count: count, into: &state.naluSlices)
            guard !state.naluSlices.isEmpty else {
                // UxPlay sets byte[0] = 1 when decryption fails.
                state.droppedPackets += 1
                return
            }

            var paramSetsChanged = false
            var totalSampleLength = 0
            var sampleSliceIndices: [Int] = []
            sampleSliceIndices.reserveCapacity(state.naluSlices.count)

            for (idx, slice) in state.naluSlices.enumerated() {
                guard slice.length > 0 else { continue }
                let firstByte = ptr[slice.offset]
                if isH265 {
                    let nalType = (firstByte >> 1) & 0x3F
                    switch nalType {
                    case 32: // VPS
                        let nalu = Data(bytes: ptr.advanced(by: slice.offset), count: slice.length)
                        if state.latestVPS != nalu {
                            state.latestVPS = nalu
                            paramSetsChanged = true
                        }
                    case 33: // SPS
                        let nalu = Data(bytes: ptr.advanced(by: slice.offset), count: slice.length)
                        if state.latestSPS != nalu {
                            state.latestSPS = nalu
                            paramSetsChanged = true
                        }
                    case 34: // PPS
                        let nalu = Data(bytes: ptr.advanced(by: slice.offset), count: slice.length)
                        if state.latestPPS != nalu {
                            state.latestPPS = nalu
                            paramSetsChanged = true
                        }
                    default:
                        sampleSliceIndices.append(idx)
                        totalSampleLength += 4 + slice.length
                    }
                } else {
                    let nalType = firstByte & 0x1F
                    switch nalType {
                    case 7: // SPS
                        let nalu = Data(bytes: ptr.advanced(by: slice.offset), count: slice.length)
                        if state.latestSPS != nalu {
                            state.latestSPS = nalu
                            paramSetsChanged = true
                        }
                    case 8: // PPS
                        let nalu = Data(bytes: ptr.advanced(by: slice.offset), count: slice.length)
                        if state.latestPPS != nalu {
                            state.latestPPS = nalu
                            paramSetsChanged = true
                        }
                    default:
                        sampleSliceIndices.append(idx)
                        totalSampleLength += 4 + slice.length
                    }
                }
            }

            if paramSetsChanged {
                reportedSize = Self.rebuildFormatDescription(state: &state, isH265: isH265)
            }

            guard let formatDescription = state.formatDescription, !sampleSliceIndices.isEmpty, totalSampleLength > 0 else {
                return
            }

            guard let rawBuffer = malloc(totalSampleLength) else {
                state.droppedPackets += 1
                return
            }

            var writeOffset = 0
            for idx in sampleSliceIndices {
                let slice = state.naluSlices[idx]
                var bigEndianLength = UInt32(slice.length).bigEndian
                memcpy(rawBuffer.advanced(by: writeOffset), &bigEndianLength, 4)
                writeOffset += 4
                memcpy(rawBuffer.advanced(by: writeOffset), ptr.advanced(by: slice.offset), slice.length)
                writeOffset += slice.length
            }

            var blockBuffer: CMBlockBuffer?
            let blockStatus = CMBlockBufferCreateWithMemoryBlock(
                allocator: kCFAllocatorDefault,
                memoryBlock: rawBuffer,
                blockLength: totalSampleLength,
                blockAllocator: kCFAllocatorMalloc,
                customBlockSource: nil,
                offsetToData: 0,
                dataLength: totalSampleLength,
                flags: 0,
                blockBufferOut: &blockBuffer
            )

            guard blockStatus == kCMBlockBufferNoErr, let blockBuffer else {
                free(rawBuffer)
                state.droppedPackets += 1
                return
            }

            var sampleBuffer: CMSampleBuffer?
            var sampleSize = totalSampleLength
            let pts = CMClockGetTime(hostClock)
            var timingInfo = CMSampleTimingInfo(
                duration: .invalid,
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

            guard sampleStatus == noErr, let sampleBuffer else {
                state.droppedPackets += 1
                return
            }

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

            state.framesTotal += 1
            state.framesInterval += 1
            let elapsedMs = (CACurrentMediaTime() - startTime) * 1000.0
            state.enqueueTimeMsEMA = state.enqueueTimeMsEMA == 0
                ? elapsedMs
                : (state.enqueueTimeMsEMA * 0.85 + elapsedMs * 0.15)
        }

        if let reportedSize {
            DispatchQueue.main.async { [weak self] in
                self?.onDimensionsChanged?(reportedSize)
            }
        }
    }

    func flush(removeImage: Bool) {
        stateLock.withLock { state in
            if removeImage {
                displayLayer.sampleBufferRenderer.flush(removingDisplayedImage: true, completionHandler: nil)
                Self.resetParameterSets(&state)
                state.lastReportedDimensions = .zero
                state.networkLatencyMsEMA = nil
                state.enqueueTimeMsEMA = 0
                state.bytesInterval = 0
                state.framesInterval = 0
            } else {
                displayLayer.sampleBufferRenderer.flush()
            }
        }
    }

    func resetTelemetryStats() {
        stateLock.withLock { state in
            state.framesTotal = 0
            state.droppedPackets = 0
            state.bytesInterval = 0
            state.framesInterval = 0
            state.enqueueTimeMsEMA = 0
            state.networkLatencyMsEMA = nil
            state.lastFrameBytes = 0
        }
    }

    func consumeIntervalSnapshot() -> VideoTelemetrySnapshot {
        stateLock.withLock { state in
            let snap = VideoTelemetrySnapshot(
                framesTotal: state.framesTotal,
                droppedPackets: state.droppedPackets,
                bytesInterval: state.bytesInterval,
                framesInterval: state.framesInterval,
                enqueueTimeMs: state.enqueueTimeMsEMA,
                networkLatencyMs: state.networkLatencyMsEMA,
                lastFrameBytes: state.lastFrameBytes,
                codecName: state.currentCodecIsH265 ? "HEVC" : "H.264",
                dimensions: state.lastReportedDimensions
            )
            state.bytesInterval = 0
            state.framesInterval = 0
            return snap
        }
    }

    // MARK: - Private Helpers

    private static func resetParameterSets(_ state: inout State) {
        state.formatDescription = nil
        state.latestVPS = nil
        state.latestSPS = nil
        state.latestPPS = nil
    }

    private static func rebuildFormatDescription(state: inout State, isH265: Bool) -> CGSize? {
        if isH265 {
            guard let vps = state.latestVPS, let sps = state.latestSPS, let pps = state.latestPPS else { return nil }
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
                state.formatDescription = newDesc
                return updateDimensions(state: &state, from: newDesc)
            }
        } else {
            guard let sps = state.latestSPS, let pps = state.latestPPS else { return nil }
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
                state.formatDescription = newDesc
                return updateDimensions(state: &state, from: newDesc)
            }
        }
        return nil
    }

    private static func updateDimensions(state: inout State, from desc: CMFormatDescription) -> CGSize? {
        let dims = CMVideoFormatDescriptionGetDimensions(desc)
        guard dims.width > 0 && dims.height > 0 else { return nil }
        let size = CGSize(width: Int(dims.width), height: Int(dims.height))
        if size != state.lastReportedDimensions {
            state.lastReportedDimensions = size
            return size
        }
        return nil
    }

    private static func scanAnnexBNALUs(
        ptr: UnsafePointer<UInt8>,
        count: Int,
        into outSlices: inout [(offset: Int, length: Int)]
    ) {
        outSlices.removeAll(keepingCapacity: true)

        @inline(__always)
        func startCodeLength(at idx: Int) -> Int {
            if idx + 3 < count && ptr[idx] == 0 && ptr[idx + 1] == 0 && ptr[idx + 2] == 0 && ptr[idx + 3] == 1 {
                return 4
            }
            if idx + 2 < count && ptr[idx] == 0 && ptr[idx + 1] == 0 && ptr[idx + 2] == 1 {
                return 3
            }
            return 0
        }

        let initialLen = startCodeLength(at: 0)
        guard initialLen > 0 else { return }

        var i = initialLen
        var naluStart = i

        while i < count {
            if ptr[i] == 0 {
                let scLen = startCodeLength(at: i)
                if scLen > 0 {
                    if i > naluStart {
                        outSlices.append((offset: naluStart, length: i - naluStart))
                    }
                    i += scLen
                    naluStart = i
                    continue
                }
            }
            i += 1
        }

        if naluStart < count {
            outSlices.append((offset: naluStart, length: count - naluStart))
        }
    }
}
