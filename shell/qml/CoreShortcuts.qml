import QtQuick
import Ravel.Shell

// Global keyboard shortcuts loaded across ALL chrome modes ("sidebar" and "none", §6.1 & §6.3).
Item {
    id: shortcutsRoot

    required property var targetRoot
    required property var tabManager
    property var mediaController: null

    visible: false

    Shortcut {
        sequences: [StandardKey.Quit]
        context: Qt.ApplicationShortcut
        onActivated: shortcutsRoot.targetRoot.close()
    }

    // RAV-92: Qt Quick Controls' shortcut matcher checks QWindow::isActive(), which is true for
    // both main and its transientParent child PeekWindow simultaneously. Gate shared shortcuts on
    // the actual QGuiApplication::focusWindow() (peekWindowFocused) so neither window is ambiguous.
    Shortcut {
        sequences: ["Ctrl+L", "Alt+D"]
        enabled: !shortcutsRoot.targetRoot.peekWindowFocused
        onActivated: shortcutsRoot.targetRoot.focusUrlBarAndReveal()
    }

    Shortcut {
        sequence: "Ctrl+T"
        onActivated: shortcutsRoot.targetRoot.openNewTabAndFocusUrl()
    }

    Shortcut {
        sequence: "Ctrl+W"
        enabled: !shortcutsRoot.targetRoot.peekWindowFocused
        onActivated: {
            if (shortcutsRoot.tabManager.startPageState === "draft")
                shortcutsRoot.tabManager.cancelDraft()
            else if (shortcutsRoot.tabManager.activeTabId >= 0)
                shortcutsRoot.tabManager.requestCloseTab(shortcutsRoot.tabManager.activeTabId)
        }
    }

    // Reopen Closed Tab (RAV-35)
    Shortcut {
        sequence: "Ctrl+Shift+T"
        onActivated: shortcutsRoot.tabManager.reopenLastClosedTab()
    }

    Shortcut {
        sequence: "Alt+Left"
        enabled: !shortcutsRoot.targetRoot.peekWindowFocused
        onActivated: {
            if (shortcutsRoot.tabManager.activeTabId >= 0)
                shortcutsRoot.tabManager.goBack()
        }
    }

    Shortcut {
        sequence: "Alt+Right"
        enabled: !shortcutsRoot.targetRoot.peekWindowFocused
        onActivated: {
            if (shortcutsRoot.tabManager.activeTabId >= 0)
                shortcutsRoot.tabManager.goForward()
        }
    }

    Shortcut {
        sequences: ["Ctrl+R", StandardKey.Refresh, "F5"]
        enabled: !shortcutsRoot.targetRoot.peekWindowFocused
        onActivated: {
            if (shortcutsRoot.tabManager.activeTabId >= 0)
                shortcutsRoot.tabManager.reload()
        }
    }

    Shortcut {
        sequence: "Ctrl+Tab"
        onActivated: shortcutsRoot.tabManager.cycleNextTab()
    }

    Shortcut {
        sequences: ["Ctrl+Shift+Tab", "Ctrl+Backtab"]
        onActivated: shortcutsRoot.tabManager.cyclePreviousTab()
    }

    Shortcut {
        sequence: "Ctrl+G"
        onActivated: {
            if (shortcutsRoot.tabManager.activeTabId >= 0)
                shortcutsRoot.tabManager.addTabToNewGroup(shortcutsRoot.tabManager.activeTabId)
        }
    }

    Shortcut {
        sequence: "F2"
        enabled: shortcutsRoot.targetRoot.canRenameFocusedSidebarGroup()
        onActivated: shortcutsRoot.targetRoot.renameFocusedSidebarGroup()
    }

    Shortcut {
        sequence: RavelConfig.toggleSidebarKey
        enabled: !shortcutsRoot.targetRoot.isZeroChrome && !shortcutsRoot.targetRoot.isHtmlFullscreen
        onActivated: shortcutsRoot.targetRoot.setSidebarCollapsedAnimated(!shortcutsRoot.targetRoot.sidebarCollapsed)
    }

    // Fullscreen toggle (§1.3, RAV-24)
    Shortcut {
        sequence: "F11"
        onActivated: shortcutsRoot.targetRoot.toggleBrowserFullscreen()
    }

    // Picture-in-Picture toggle (RAV-30)
    Shortcut {
        sequence: "Ctrl+Shift+P"
        enabled: shortcutsRoot.mediaController !== null
        onActivated: shortcutsRoot.mediaController.togglePip()
    }

    // Little Arc floating Peek window (RAV-31)
    Shortcut {
        sequence: "Ctrl+Shift+L"
        enabled: RavelConfig.peekEnabled
        onActivated: shortcutsRoot.targetRoot.openPeekWindow("", true)
    }

    // 1-Click Fallback Browser Escape Hatch (RAV-6)
    Shortcut {
        sequence: "Ctrl+Shift+F"
        onActivated: shortcutsRoot.targetRoot.openActiveTabInFallback()
    }

    // Native Password & TOTP Autofill (RAV-9)
    // On Wayland/Qt US keyboards, Ctrl+Shift+\ arrives as Key_Bar (|) with Ctrl+Shift or Ctrl.
    Shortcut {
        sequences: ["Ctrl+Shift+\\", "Ctrl+Shift+|", "Ctrl+|"]
        context: Qt.WindowShortcut
        enabled: RavelConfig.credentialsEnabled
        onActivated: shortcutsRoot.targetRoot.triggerAutofill()
    }

    // Native Settings page toggle (RAV-33)
    Shortcut {
        sequence: "Ctrl+,"
        context: Qt.WindowShortcut
        enabled: !shortcutsRoot.targetRoot.mainWindowClosing && !shortcutsRoot.targetRoot.peekWindowFocused
        onActivated: shortcutsRoot.targetRoot.toggleSettings("")
    }

    // Find in Page (RAV-35)
    Shortcut {
        sequence: "Ctrl+F"
        onActivated: {
            if (shortcutsRoot.tabManager.activeTabId >= 0)
                shortcutsRoot.targetRoot.openFindBar()
        }
    }
    Shortcut {
        sequence: "F3"
        onActivated: shortcutsRoot.targetRoot.findNextInPage()
    }
    Shortcut {
        sequence: "Shift+F3"
        onActivated: shortcutsRoot.targetRoot.findPreviousInPage()
    }

    // Native Reader Mode toggle (RAV-45)
    Shortcut {
        sequence: "Ctrl+Alt+R"
        context: Qt.WindowShortcut
        enabled: !shortcutsRoot.targetRoot.mainWindowClosing
        onActivated: {
            if (shortcutsRoot.tabManager.activeTabId >= 0)
                shortcutsRoot.targetRoot.toggleReaderMode()
        }
    }

    // Per-Site Page Zoom (RAV-35, RAV-116)
    Shortcut {
        sequences: ["Ctrl+=", "Ctrl++"]
        context: Qt.WindowShortcut
        enabled: !shortcutsRoot.targetRoot.mainWindowClosing
        onActivated: {
            if (shortcutsRoot.tabManager.activeTabId >= 0)
                shortcutsRoot.targetRoot.zoomInActiveTab()
        }
    }
    Shortcut {
        sequence: "Ctrl+-"
        context: Qt.WindowShortcut
        enabled: !shortcutsRoot.targetRoot.mainWindowClosing
        onActivated: {
            if (shortcutsRoot.tabManager.activeTabId >= 0)
                shortcutsRoot.targetRoot.zoomOutActiveTab()
        }
    }
    Shortcut {
        sequence: "Ctrl+0"
        context: Qt.WindowShortcut
        enabled: !shortcutsRoot.targetRoot.mainWindowClosing
        onActivated: {
            if (shortcutsRoot.tabManager.activeTabId >= 0)
                shortcutsRoot.targetRoot.resetZoomActiveTab()
        }
    }

    // Quick Copy URL (RAV-35)
    Shortcut {
        sequence: "Ctrl+Shift+C"
        onActivated: shortcutsRoot.targetRoot.copyActiveUrlWithToast()
    }

    // Browsing History popover (RAV-35)
    Shortcut {
        sequence: "Ctrl+H"
        onActivated: shortcutsRoot.targetRoot.toggleHistoryPopover()
    }

    // Built-in Command Palette (RAV-8 — auto-disables when external OS launcher is active)
    Shortcut {
        sequence: RavelConfig.paletteShortcut
        enabled: PaletteProvider.builtinPaletteActive
        onActivated: shortcutsRoot.targetRoot.toggleCommandPalette()
    }

    // Multi-Pane Split View shortcuts (RAV-29 — never steal Ctrl+Shift+V!)
    Shortcut {
        sequence: "Ctrl+Alt+S"
        onActivated: {
            if (shortcutsRoot.tabManager.activeTabId >= 0)
                shortcutsRoot.tabManager.createSplitWithNewTab(shortcutsRoot.tabManager.activeTabId)
        }
    }
    Shortcut {
        sequence: "Ctrl+Alt+]"
        onActivated: shortcutsRoot.tabManager.focusNextSplitPane()
    }
    Shortcut {
        sequence: "Ctrl+Alt+["
        onActivated: shortcutsRoot.tabManager.focusPreviousSplitPane()
    }
    // RAV-264: move the page you are in. With Shift held most layouts send { and }.
    Shortcut {
        sequences: ["Ctrl+Alt+Shift+[", "Ctrl+Alt+Shift+{", "Ctrl+Alt+{"]
        onActivated: shortcutsRoot.tabManager.moveSplitPane(shortcutsRoot.tabManager.activeTabId, "left")
    }
    Shortcut {
        sequences: ["Ctrl+Alt+Shift+]", "Ctrl+Alt+Shift+}", "Ctrl+Alt+}"]
        onActivated: shortcutsRoot.tabManager.moveSplitPane(shortcutsRoot.tabManager.activeTabId, "right")
    }
    // RAV-309: and up or down, where pages stand above each other.
    Shortcut {
        sequence: "Ctrl+Alt+Shift+PgUp"
        onActivated: shortcutsRoot.tabManager.moveSplitPane(shortcutsRoot.tabManager.activeTabId, "up")
    }
    Shortcut {
        sequence: "Ctrl+Alt+Shift+PgDown"
        onActivated: shortcutsRoot.tabManager.moveSplitPane(shortcutsRoot.tabManager.activeTabId, "down")
    }

    // Passive observer to distinguish OS key auto-repeat from separate key presses so held
    // Ctrl+Alt+Left/Right throttles to ~120 ms per step while separate taps never drop (RAV-108 / 01a28fb4).
    WindowPointerTracker {
        id: keyRepeatTracker
        targetWindow: shortcutsRoot.targetRoot
        trackKeyRepeat: true
        enabled: true
    }

    // Runs on Qt Quick's animation driver (120 ms real time on desktop, 120 ms virtual time in the motion tests).
    PauseAnimation {
        id: spaceRepeatThrottle
        duration: 120
    }

    function _stepWorkspace(delta) {
        if (!shortcutsRoot.tabManager)
            return
        if (keyRepeatTracker.isLastKeyAutoRepeat() && spaceRepeatThrottle.running)
            return
        spaceRepeatThrottle.restart()
        if (delta > 0)
            shortcutsRoot.tabManager.nextWorkspace()
        else
            shortcutsRoot.tabManager.previousWorkspace()
    }

    // Workspace / Space switching shortcuts (§4.3)
    Shortcut {
        sequence: RavelConfig.workspacePrevKey
        onActivated: shortcutsRoot._stepWorkspace(-1)
    }
    Shortcut {
        sequence: RavelConfig.workspaceNextKey
        onActivated: shortcutsRoot._stepWorkspace(1)
    }
    Shortcut { sequence: "Alt+1"; onActivated: shortcutsRoot.tabManager.switchWorkspaceByIndex(0) }
    Shortcut { sequence: "Alt+2"; onActivated: shortcutsRoot.tabManager.switchWorkspaceByIndex(1) }
    Shortcut { sequence: "Alt+3"; onActivated: shortcutsRoot.tabManager.switchWorkspaceByIndex(2) }
    Shortcut { sequence: "Alt+4"; onActivated: shortcutsRoot.tabManager.switchWorkspaceByIndex(3) }
    Shortcut { sequence: "Alt+5"; onActivated: shortcutsRoot.tabManager.switchWorkspaceByIndex(4) }
    Shortcut { sequence: "Alt+6"; onActivated: shortcutsRoot.tabManager.switchWorkspaceByIndex(5) }
    Shortcut { sequence: "Alt+7"; onActivated: shortcutsRoot.tabManager.switchWorkspaceByIndex(6) }
    Shortcut { sequence: "Alt+8"; onActivated: shortcutsRoot.tabManager.switchWorkspaceByIndex(7) }
    Shortcut { sequence: "Alt+9"; onActivated: shortcutsRoot.tabManager.switchWorkspaceByIndex(8) }

    // Side-by-side Space Organizer toggle (RAV-47 §4.1)
    Shortcut {
        sequence: "Ctrl+Shift+O"
        context: Qt.WindowShortcut
        enabled: !shortcutsRoot.targetRoot.isZeroChrome && !shortcutsRoot.targetRoot.isHtmlFullscreen
        onActivated: shortcutsRoot.targetRoot.toggleOrganizer()
    }

    // Escape: cancel active drag, dismiss zero-chrome command bar, or dismiss floating peek
    Shortcut {
        sequence: "Escape"
        enabled: !shortcutsRoot.targetRoot.peekWindowFocused && shortcutsRoot.targetRoot.hasEscapeAction()
        onActivated: shortcutsRoot.targetRoot.handleEscapeAction()
    }
}
