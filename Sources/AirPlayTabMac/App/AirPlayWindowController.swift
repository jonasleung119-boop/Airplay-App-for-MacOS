import AppKit
import Combine
import SwiftUI

@MainActor
final class AirPlayWindowController: NSWindowController, NSWindowDelegate {
    let session: AirPlayReceiverSession
    private var cancellables: Set<AnyCancellable> = []
    private var onNewTabRequested: ((NSWindow?) -> Void)?
    private var onCloseRequested: ((AirPlayWindowController) -> Void)?
    private var onOpenDebugWindowRequested: ((AirPlayReceiverSession) -> Void)?

    init(
        tabIndex: Int,
        customName: String? = nil,
        onNewTabRequested: @escaping (NSWindow?) -> Void,
        onOpenDebugWindowRequested: @escaping (AirPlayReceiverSession) -> Void,
        onCloseRequested: @escaping (AirPlayWindowController) -> Void
    ) {
        let session = AirPlayReceiverSession(tabIndex: tabIndex, customName: customName)
        self.session = session
        self.onNewTabRequested = onNewTabRequested
        self.onOpenDebugWindowRequested = onOpenDebugWindowRequested
        self.onCloseRequested = onCloseRequested

        let window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 880, height: 620),
            styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView],
            backing: .buffered,
            defer: false
        )
        window.tabbingMode = .preferred
        window.tabbingIdentifier = "AirPlayReceiverTabGroup"
        window.title = session.receiverName
        window.tab.title = session.receiverName
        window.backgroundColor = .black
        window.isReleasedWhenClosed = false
        window.minSize = NSSize(width: 420, height: 320)
        window.center()

        super.init(window: window)
        window.delegate = self

        let rootView = AirPlayTabView(
            session: session,
            onNewTab: { [weak self] in
                guard let self else { return }
                self.onNewTabRequested?(self.window)
            },
            onFitAspectRatio: { [weak self] in
                self?.fitWindowToVideoAspect()
            },
            onToggleAlwaysOnTop: { [weak self] pinned in
                self?.window?.level = pinned ? .floating : .normal
            },
            onOpenDebugWindow: { [weak self] in
                guard let self else { return }
                self.onOpenDebugWindowRequested?(self.session)
            }
        )

        window.contentViewController = NSHostingController(rootView: rootView)
        bindSessionTitleUpdates()
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    func startReceiver() {
        session.start()
    }

    func fitWindowToVideoAspect() {
        guard let window, session.videoSize.width > 0, session.videoSize.height > 0 else { return }
        let aspect = session.videoSize.width / session.videoSize.height
        let currentFrame = window.frame
        let contentRect = window.contentRect(forFrameRect: currentFrame)
        let titleBarChromeHeight = currentFrame.height - contentRect.height

        var newWidth = contentRect.width
        var newHeight = newWidth / aspect

        if let screenFrame = window.screen?.visibleFrame {
            let maxContentHeight = screenFrame.height * 0.88 - titleBarChromeHeight
            let maxContentWidth = screenFrame.width * 0.88
            if newHeight > maxContentHeight {
                newHeight = maxContentHeight
                newWidth = newHeight * aspect
            }
            if newWidth > maxContentWidth {
                newWidth = maxContentWidth
                newHeight = newWidth / aspect
            }
        }

        let targetContent = NSRect(x: contentRect.origin.x, y: contentRect.origin.y, width: newWidth, height: newHeight)
        var targetFrame = window.frameRect(forContentRect: targetContent)
        targetFrame.origin.y = currentFrame.maxY - targetFrame.height
        window.setFrame(targetFrame, display: true, animate: true)
    }

    private func bindSessionTitleUpdates() {
        Publishers.CombineLatest3(session.$receiverName, session.$status, session.$activeDeviceName)
            .receive(on: RunLoop.main)
            .sink { [weak self] receiverName, status, activeDevice in
                guard let self, let window = self.window else { return }
                switch status {
                case .streaming(let name, _):
                    let device = name.isEmpty ? activeDevice : name
                    let title = device.isEmpty ? receiverName : "\(device) — \(receiverName)"
                    window.title = title
                    window.tab.title = device.isEmpty ? receiverName : device
                case .connecting(let name):
                    window.title = "Connecting \(name)… — \(receiverName)"
                    window.tab.title = "\(receiverName) (Connecting…)"
                case .advertising(let port):
                    window.title = "\(receiverName) (Port \(port))"
                    window.tab.title = receiverName
                case .error:
                    window.title = "\(receiverName) (Error)"
                    window.tab.title = "\(receiverName) (!)"
                case .starting, .stopped:
                    window.title = receiverName
                    window.tab.title = receiverName
                }
            }
            .store(in: &cancellables)
    }

    // MARK: - NSWindowDelegate & Tabbing

    @objc override func newWindowForTab(_ sender: Any?) {
        onNewTabRequested?(window)
    }

    func windowWillClose(_ notification: Notification) {
        session.stop()
        onCloseRequested?(self)
    }
}
