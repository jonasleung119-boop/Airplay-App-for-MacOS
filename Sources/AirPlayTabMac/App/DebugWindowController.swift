import AppKit
import Combine
import SwiftUI

@MainActor
final class DebugWindowController: NSWindowController, NSWindowDelegate {
    let session: AirPlayReceiverSession
    private var cancellable: AnyCancellable?
    private var onClose: ((UUID) -> Void)?

    init(session: AirPlayReceiverSession, onClose: @escaping (UUID) -> Void) {
        self.session = session
        self.onClose = onClose

        let window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 560, height: 540),
            styleMask: [.titled, .closable, .miniaturizable, .resizable],
            backing: .buffered,
            defer: false
        )
        window.title = "Debug Info — \(session.receiverName)"
        window.isReleasedWhenClosed = false
        window.minSize = NSSize(width: 480, height: 420)
        window.appearance = NSAppearance(named: .darkAqua)

        super.init(window: window)
        window.delegate = self
        window.contentViewController = NSHostingController(rootView: DebugInspectorView(session: session))

        session.isDebugWindowOpen = true
        session.showDebugInfo = false

        cancellable = session.$receiverName
            .receive(on: RunLoop.main)
            .sink { [weak self] name in
                self?.window?.title = "Debug Info — \(name)"
            }
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    func windowWillClose(_ notification: Notification) {
        session.isDebugWindowOpen = false
        onClose?(session.id)
    }
}
