import AppKit
import AVFoundation
import QuartzCore
import SwiftUI

final class VideoLayerHostView: NSView {
    private let displayLayer: AVSampleBufferDisplayLayer

    init(displayLayer: AVSampleBufferDisplayLayer) {
        self.displayLayer = displayLayer
        super.init(frame: .zero)
        wantsLayer = true
        layerContentsRedrawPolicy = .duringViewResize

        let rootLayer = CALayer()
        rootLayer.backgroundColor = NSColor.black.cgColor
        self.layer = rootLayer

        displayLayer.frame = bounds
        displayLayer.autoresizingMask = [.layerWidthSizable, .layerHeightSizable]
        rootLayer.addSublayer(displayLayer)
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override func layout() {
        super.layout()
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        displayLayer.frame = bounds
        CATransaction.commit()
    }
}

struct VideoPlayerView: NSViewRepresentable {
    let displayLayer: AVSampleBufferDisplayLayer

    func makeNSView(context: Context) -> VideoLayerHostView {
        VideoLayerHostView(displayLayer: displayLayer)
    }

    func updateNSView(_ nsView: VideoLayerHostView, context: Context) {
        // Frame updates happen automatically in VideoLayerHostView.layout()
    }
}
