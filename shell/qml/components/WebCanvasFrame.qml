import QtQuick
import Ravel.Shell

// Inset web canvas hosting the live multi-tab RavelWebViewItem stack (§1.1 & §1.6).
// Zero top toolbar above the web canvas.
Item {
    id: canvasFrame

    property var tabManager: null
    property int inset: Theme.canvasInset
    property int cornerRadius: Theme.canvasRadius
    property bool rimVisible: true
    property bool viewportLocked: false
    property bool resizeThrottleActive: false
    property bool sidebarPeeking: false
    property bool sidebarHasOpenOverlay: false

    // Dark opaque canvas backdrop
    Rectangle {
        anchors.fill: parent
        radius: canvasFrame.cornerRadius
        color: Theme.canvasBackdrop
    }

    // Live multi-tab stack: one RavelWebViewItem per open tab; only the active tab is visible.
    Item {
        id: viewStack
        anchors.fill: parent
        clip: true

        Repeater {
            model: canvasFrame.tabManager

            delegate: Item {
                id: tabSlot

                required property int tabId
                required property string initialUrl
                required property bool skipStartPage
                required property bool isActive
                required property bool isLoaded
                required property string workspaceProfileKey

                anchors.fill: parent
                visible: tabSlot.isActive

                RavelWebViewItem {
                    id: tabWebView
                    objectName: tabSlot.isActive ? "webView" : ("webView_" + tabSlot.tabId)
                    anchors.fill: parent
                    tabId: tabSlot.tabId
                    workspaceProfileKey: tabSlot.workspaceProfileKey
                    initialUrl: tabSlot.initialUrl
                    skipInitialStartPage: tabSlot.skipStartPage
                    deferredLoad: !tabSlot.isLoaded
                    visible: tabSlot.isActive
                    viewportLocked: canvasFrame.viewportLocked
                    resizeThrottleActive: canvasFrame.resizeThrottleActive
                    edgeFillColor: Theme.canvasBackdrop
                    cornerRadius: canvasFrame.cornerRadius
                    overlayCovered: (canvasFrame.sidebarPeeking || canvasFrame.sidebarHasOpenOverlay) && tabWebView.usesWaylandSubsurface

                    Component.onCompleted: {
                        if (canvasFrame.tabManager)
                            canvasFrame.tabManager.attachWebView(tabSlot.tabId, tabWebView)
                    }

                    Component.onDestruction: {
                        if (canvasFrame.tabManager)
                            canvasFrame.tabManager.detachWebView(tabSlot.tabId, tabWebView)
                    }
                }
            }
        }

        // Link hover preview pill (composites natively above the rounded web canvas in
        // qt-dmabuf and qsg-texture modes; only hidden in wayland-dmabuf fallback mode where
        // RavelWebViewItem renders the pill on a Wayland wl_shm overlay subsurface).
        Rectangle {
            id: hoverPreviewPill
            objectName: "hoverPreviewPill"
            anchors.left: parent.left
            anchors.bottom: parent.bottom
            anchors.margins: Theme.spaceSm
            height: Theme.rowHeight - Theme.spaceXs
            width: Math.min(hoverText.implicitWidth + Theme.spaceMd, parent.width - Theme.spaceMd)
            radius: Theme.radiusSm
            color: Theme.popover
            border.width: Theme.borderWidth
            border.color: Theme.popoverStroke
            visible: canvasFrame.tabManager !== null
                && canvasFrame.tabManager.activeHoveredUrl.length > 0
                && canvasFrame.tabManager.activePresentationMode !== "wayland-dmabuf"

            Text {
                id: hoverText
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.spaceSm
                anchors.rightMargin: Theme.spaceSm
                text: canvasFrame.tabManager ? canvasFrame.tabManager.activeHoveredUrl : ""
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideMiddle
            }
        }
    }

    // 1 px inner framing rim drawn above the web canvas; enabled: false so it never eats input (§1.1).
    Rectangle {
        anchors.fill: parent
        visible: canvasFrame.rimVisible
        color: "transparent"
        radius: canvasFrame.cornerRadius
        border.width: Theme.borderWidth
        border.color: Theme.canvasRim
        enabled: false
    }
}
