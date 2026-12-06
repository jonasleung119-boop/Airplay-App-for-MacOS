import AppKit

@MainActor
final class AppDelegate: NSObject, NSApplicationDelegate {
    private var windowControllers: [AirPlayWindowController] = []
    private var debugWindowControllers: [UUID: DebugWindowController] = [:]
    private var nextTabNumber = 1

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSWindow.allowsAutomaticWindowTabbing = true
        buildMainMenu()
        openNewTab(in: nil)
        NSApp.activate(ignoringOtherApps: true)
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        false
    }

    func applicationWillTerminate(_ notification: Notification) {
        for controller in windowControllers {
            controller.session.stop()
        }
    }

    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        if !flag {
            openNewTab(in: nil)
        }
        return true
    }

    // MARK: - Tab & Window Management

    @objc func newTabAction(_ sender: Any?) {
        let hostWindow = NSApp.keyWindow ?? windowControllers.last?.window
        openNewTab(in: hostWindow)
    }

    @objc func newWindowForTab(_ sender: Any?) {
        newTabAction(sender)
    }

    @objc func newWindowAction(_ sender: Any?) {
        openNewTab(in: nil)
    }

    @objc func fitAspectAction(_ sender: Any?) {
        activeController()?.fitWindowToVideoAspect()
    }

    @objc func toggleMuteAction(_ sender: Any?) {
        activeController()?.session.isMuted.toggle()
    }

    @objc func toggleAlwaysOnTopAction(_ sender: Any?) {
        guard let controller = activeController() else { return }
        controller.session.isAlwaysOnTop.toggle()
        controller.window?.level = controller.session.isAlwaysOnTop ? .floating : .normal
    }

    @objc func disconnectClientAction(_ sender: Any?) {
        activeController()?.session.disconnectClient()
    }

    @objc func toggleDebugInfoAction(_ sender: Any?) {
        guard let session = activeController()?.session else { return }
        if session.isDebugWindowOpen {
            openDebugWindow(for: session)
        } else {
            session.showDebugInfo.toggle()
        }
    }

    @objc func openDebugWindowAction(_ sender: Any?) {
        guard let session = activeController()?.session else { return }
        if let existing = debugWindowControllers[session.id], existing.window?.isVisible == true {
            existing.close()
        } else {
            openDebugWindow(for: session)
        }
    }

    @objc func toggleLowLatencyAction(_ sender: Any?) {
        guard let session = activeController()?.session else { return }
        session.lowLatencyMode.toggle()
        session.restart()
    }

    @objc func renameReceiverAction(_ sender: Any?) {
        guard let controller = activeController(), let window = controller.window else { return }
        let alert = NSAlert()
        alert.messageText = "Rename AirPlay Receiver Tab"
        alert.informativeText = "Enter the name shown in Control Center → Screen Mirroring on your Apple devices."
        alert.addButton(withTitle: "Rename")
        alert.addButton(withTitle: "Cancel")

        let input = NSTextField(frame: NSRect(x: 0, y: 0, width: 260, height: 24))
        input.stringValue = controller.session.receiverName
        alert.accessoryView = input

        alert.beginSheetModal(for: window) { response in
            if response == .alertFirstButtonReturn {
                controller.session.renameReceiver(input.stringValue)
            }
        }
    }

    private func openNewTab(in hostWindow: NSWindow?) {
        let tabIndex = nextTabNumber
        nextTabNumber += 1

        let controller = AirPlayWindowController(
            tabIndex: tabIndex,
            onNewTabRequested: { [weak self] parentWin in
                self?.openNewTab(in: parentWin)
            },
            onOpenDebugWindowRequested: { [weak self] session in
                self?.openDebugWindow(for: session)
            },
            onCloseRequested: { [weak self] closed in
                self?.debugWindowControllers.removeValue(forKey: closed.session.id)?.close()
                self?.windowControllers.removeAll { $0 === closed }
            }
        )

        windowControllers.append(controller)

        if let hostWindow, let newWindow = controller.window {
            hostWindow.addTabbedWindow(newWindow, ordered: .above)
            newWindow.makeKeyAndOrderFront(nil)
        } else {
            controller.showWindow(nil)
            controller.window?.makeKeyAndOrderFront(nil)
            if let win = controller.window, win.tabGroup?.isTabBarVisible == false {
                win.toggleTabBar(nil)
            }
        }

        controller.startReceiver()
    }

    private func openDebugWindow(for session: AirPlayReceiverSession) {
        if let existing = debugWindowControllers[session.id] {
            existing.showWindow(nil)
            existing.window?.makeKeyAndOrderFront(nil)
            return
        }
        let debugWC = DebugWindowController(session: session) { [weak self] sessionID in
            self?.debugWindowControllers.removeValue(forKey: sessionID)
        }
        if let mainFrame = activeController()?.window?.frame {
            debugWC.window?.setFrameOrigin(NSPoint(x: mainFrame.maxX + 16, y: mainFrame.minY))
        } else {
            debugWC.window?.center()
        }
        debugWindowControllers[session.id] = debugWC
        debugWC.showWindow(nil)
        debugWC.window?.makeKeyAndOrderFront(nil)
    }

    private func activeController() -> AirPlayWindowController? {
        guard let keyWindow = NSApp.keyWindow else { return windowControllers.last }
        return windowControllers.first { $0.window === keyWindow }
    }

    // MARK: - Menu Bar

    private func buildMainMenu() {
        let mainMenu = NSMenu()

        // App menu
        let appMenuItem = NSMenuItem()
        mainMenu.addItem(appMenuItem)
        let appMenu = NSMenu()
        appMenuItem.submenu = appMenu
        appMenu.addItem(withTitle: "About AirPlay Tab", action: #selector(NSApplication.orderFrontStandardAboutPanel(_:)), keyEquivalent: "")
        appMenu.addItem(.separator())
        appMenu.addItem(withTitle: "Hide AirPlay Tab", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
        let hideOthers = appMenu.addItem(withTitle: "Hide Others", action: #selector(NSApplication.hideOtherApplications(_:)), keyEquivalent: "h")
        hideOthers.keyEquivalentModifierMask = [.command, .option]
        appMenu.addItem(withTitle: "Show All", action: #selector(NSApplication.unhideAllApplications(_:)), keyEquivalent: "")
        appMenu.addItem(.separator())
        appMenu.addItem(withTitle: "Quit AirPlay Tab", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")

        // File menu
        let fileMenuItem = NSMenuItem()
        mainMenu.addItem(fileMenuItem)
        let fileMenu = NSMenu(title: "File")
        fileMenuItem.submenu = fileMenu
        fileMenu.addItem(withTitle: "New Receiver Tab", action: #selector(newTabAction(_:)), keyEquivalent: "t")
        fileMenu.addItem(withTitle: "New Receiver Window", action: #selector(newWindowAction(_:)), keyEquivalent: "n")
        fileMenu.addItem(.separator())
        fileMenu.addItem(withTitle: "Rename Receiver…", action: #selector(renameReceiverAction(_:)), keyEquivalent: "r")
        fileMenu.addItem(.separator())
        fileMenu.addItem(withTitle: "Close Tab", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w")

        // Stream menu
        let streamMenuItem = NSMenuItem()
        mainMenu.addItem(streamMenuItem)
        let streamMenu = NSMenu(title: "Stream")
        streamMenuItem.submenu = streamMenu
        streamMenu.addItem(withTitle: "Fit Window to Device Aspect", action: #selector(fitAspectAction(_:)), keyEquivalent: "f")
        let muteItem = streamMenu.addItem(withTitle: "Mute / Unmute Audio", action: #selector(toggleMuteAction(_:)), keyEquivalent: "m")
        muteItem.keyEquivalentModifierMask = [.command, .shift]
        let pinItem = streamMenu.addItem(withTitle: "Always on Top", action: #selector(toggleAlwaysOnTopAction(_:)), keyEquivalent: "t")
        pinItem.keyEquivalentModifierMask = [.command, .option]
        streamMenu.addItem(withTitle: "Show / Hide Debug Overlay", action: #selector(toggleDebugInfoAction(_:)), keyEquivalent: "d")
        let debugWinItem = streamMenu.addItem(withTitle: "Open / Close Debug Window", action: #selector(openDebugWindowAction(_:)), keyEquivalent: "d")
        debugWinItem.keyEquivalentModifierMask = [.command, .shift]
        streamMenu.addItem(withTitle: "Toggle Low Latency Mode", action: #selector(toggleLowLatencyAction(_:)), keyEquivalent: "l")
        streamMenu.addItem(.separator())
        streamMenu.addItem(withTitle: "Disconnect Device", action: #selector(disconnectClientAction(_:)), keyEquivalent: "")

        // Window menu (AppKit automatically populates native tab actions here)
        let windowMenuItem = NSMenuItem()
        mainMenu.addItem(windowMenuItem)
        let windowMenu = NSMenu(title: "Window")
        windowMenuItem.submenu = windowMenu
        windowMenu.addItem(withTitle: "Minimize", action: #selector(NSWindow.performMiniaturize(_:)), keyEquivalent: "m")
        windowMenu.addItem(withTitle: "Zoom", action: #selector(NSWindow.performZoom(_:)), keyEquivalent: "")
        windowMenu.addItem(.separator())
        windowMenu.addItem(withTitle: "Show All Tabs", action: #selector(NSWindow.toggleTabOverview(_:)), keyEquivalent: "\\")
        windowMenu.addItem(withTitle: "Show/Hide Tab Bar", action: #selector(NSWindow.toggleTabBar(_:)), keyEquivalent: "")
        windowMenu.addItem(withTitle: "Merge All Windows", action: #selector(NSWindow.mergeAllWindows(_:)), keyEquivalent: "")
        windowMenu.addItem(withTitle: "Move Tab to New Window", action: #selector(NSWindow.moveTabToNewWindow(_:)), keyEquivalent: "")
        windowMenu.addItem(.separator())
        windowMenu.addItem(withTitle: "Bring All to Front", action: #selector(NSApplication.arrangeInFront(_:)), keyEquivalent: "")

        NSApp.mainMenu = mainMenu
        NSApp.windowsMenu = windowMenu
    }
}
