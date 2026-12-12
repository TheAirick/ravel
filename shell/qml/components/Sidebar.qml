import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Mac-Ardia sidebar chrome (§1.1, §1.4, §2.1–2.4, §2.7, §2.9).
Item {
    id: sidebar

    property var tabManager: null
    property var targetWindow: null
    property bool collapsed: false
    property string side: RavelConfig.sidebarSide
    property string newTabPosition: RavelConfig.newTabPosition
    property int maxAllowedWidth: Theme.sidebarMaxWidth

    signal toggleCollapsed()
    signal resizeWidthRequested(int newWidth)
    signal resetWidthRequested()
    signal newTabRequested()
    signal focusWebViewRequested()

    function focusUrlBar() {
        urlPill.focusAndSelect()
    }

    readonly property bool isRightSide: side === "right"
    readonly property bool listOverflows: sidebar.tabManager !== null
        && tabListContainer.height > 0
        && (sidebar.tabManager.count * (Theme.rowH + Theme.rowGap) + Theme.rowH) > tabListContainer.height

    // Glass surface fill + workspace tint (§1.2)
    Rectangle {
        anchors.fill: parent
        color: Theme.glass

        Rectangle {
            anchors.fill: parent
            color: Theme.workspaceTint
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: Theme.sidebarPadX
        anchors.rightMargin: Theme.sidebarPadX
        anchors.topMargin: Theme.sidebarPadTop
        anchors.bottomMargin: Theme.sidebarPadBottom
        spacing: Theme.stackGap

        TopUtilityRow {
            id: utilityRow
            Layout.fillWidth: true
            canGoBack: sidebar.tabManager ? sidebar.tabManager.activeCanGoBack : false
            canGoForward: sidebar.tabManager ? sidebar.tabManager.activeCanGoForward : false
            isLoading: sidebar.tabManager ? sidebar.tabManager.activeIsLoading : false
            sidebarCollapsed: sidebar.collapsed
            targetWindow: sidebar.targetWindow
            onToggleSidebar: sidebar.toggleCollapsed()
            onBack: {
                if (sidebar.tabManager)
                    sidebar.tabManager.goBack()
            }
            onForward: {
                if (sidebar.tabManager)
                    sidebar.tabManager.goForward()
            }
            onReload: {
                if (sidebar.tabManager)
                    sidebar.tabManager.reload()
            }
            onStop: {
                if (sidebar.tabManager)
                    sidebar.tabManager.stop()
            }
        }

        UrlPill {
            id: urlPill
            objectName: "urlPill"
            Layout.fillWidth: true
            url: sidebar.tabManager ? sidebar.tabManager.activeUrl : ""
            isLoading: sidebar.tabManager ? sidebar.tabManager.activeIsLoading : false
            loadProgress: sidebar.tabManager ? sidebar.tabManager.activeLoadProgress : 0.0
            onNavigate: function(rawUrl) {
                if (sidebar.tabManager)
                    sidebar.tabManager.navigateActive(rawUrl)
            }
            onCancelEdit: sidebar.focusWebViewRequested()
        }

        // Optional "+ New Tab" row at the TOP when sidebar.new_tab_position == "top"
        Rectangle {
            id: topNewTabRow
            objectName: "newTabRowTop"
            visible: sidebar.newTabPosition === "top"
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.rowH
            radius: Theme.radiusRow
            color: topNewTabMouse.containsMouse ? Theme.fillHover : "transparent"

            Behavior on color {
                ColorAnimation {
                    duration: topNewTabMouse.containsMouse ? Motion.hoverIn : Motion.hoverOut
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            Text {
                x: Theme.rowPadL
                width: Theme.favicon
                anchors.verticalCenter: parent.verticalCenter
                horizontalAlignment: Text.AlignHCenter
                text: "+"
                color: topNewTabMouse.containsMouse ? Theme.inkA(0.80) : Theme.inkA(0.55)
                font.family: Theme.fontFamily
                font.pixelSize: Theme.newTabGlyphSize + 2
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
            }

            Text {
                x: Theme.rowPadL + Theme.favicon + Theme.iconTextGap
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("New Tab")
                color: topNewTabMouse.containsMouse ? Theme.inkA(0.80) : Theme.inkA(0.50)
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
            }

            MouseArea {
                id: topNewTabMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: sidebar.newTabRequested()
            }
        }

        // Subtle dashed separator between URL/controls and Today tabs (§2.8)
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.dividerBlockH

            Canvas {
                id: dividerCanvas
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.rowPadL
                anchors.rightMargin: Theme.rowPadL
                anchors.verticalCenter: parent.verticalCenter
                height: Theme.borderWidth
                onPaint: {
                    var ctx = getContext("2d")
                    ctx.clearRect(0, 0, width, height)
                    ctx.fillStyle = Theme.inkA(0.16)
                    var dash = 2
                    var gap = 3
                    for (var px = 0; px < width; px += dash + gap)
                        ctx.fillRect(px, 0, Math.min(dash, width - px), height)
                }
                onWidthChanged: requestPaint()
                Connections {
                    target: Theme
                    function onDarkChanged() { dividerCanvas.requestPaint() }
                }
            }
        }

        // Scrollable multi-tab list (only clipping container in the sidebar, per §5.3)
        Item {
            id: tabListContainer
            Layout.fillWidth: true
            Layout.fillHeight: true

            ListView {
                id: tabList
                objectName: "tabList"
                anchors.fill: parent
                anchors.bottomMargin: stickyBottomNewTabRow.visible ? (Theme.rowH + Theme.rowGap) : 0
                model: sidebar.tabManager
                spacing: Theme.rowGap
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                cacheBuffer: 400

                // Double-click empty list space below the last tab opens a new tab (§2.9)
                MouseArea {
                    anchors.fill: parent
                    z: -1
                    onDoubleClicked: sidebar.newTabRequested()
                }

                delegate: Rectangle {
                    id: tabRow

                    required property int index
                    required property int tabId
                    required property string title
                    required property string url
                    required property string faviconSource
                    required property bool isActive
                    required property bool isLoading

                    readonly property bool rowHovered: rowMouse.containsMouse || closeMouse.containsMouse
                    readonly property bool showClose: tabRow.isActive || tabRow.rowHovered

                    width: tabList.width
                    height: Theme.rowH
                    radius: Theme.radiusRow
                    color: tabRow.isActive
                        ? Theme.elevated
                        : (tabRow.rowHovered ? Theme.fillHover : "transparent")
                    border.width: tabRow.isActive ? Theme.borderWidth : 0
                    border.color: tabRow.isActive ? Theme.elevatedStroke : "transparent"

                    Behavior on color {
                        ColorAnimation {
                            duration: tabRow.rowHovered ? Motion.hoverIn : Motion.hoverOut
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.easeOutCurve
                        }
                    }

                    MouseArea {
                        id: rowMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton | Qt.MiddleButton
                        cursorShape: Qt.PointingHandCursor
                        onClicked: function(mouse) {
                            if (!sidebar.tabManager)
                                return
                            if (mouse.button === Qt.MiddleButton)
                                sidebar.tabManager.closeTab(tabRow.tabId)
                            else
                                sidebar.tabManager.activateTab(tabRow.tabId)
                        }
                    }

                    // Favicon (16×16 logical, 32×32 HiDPI sourceSize, per §2.7 & §5.3)
                    Item {
                        id: faviconSlot
                        x: Theme.rowPadL
                        width: Theme.favicon
                        height: Theme.favicon
                        anchors.verticalCenter: parent.verticalCenter

                        Image {
                            id: faviconImage
                            anchors.fill: parent
                            source: tabRow.faviconSource
                            asynchronous: true
                            cache: true
                            smooth: true
                            sourceSize: Qt.size(32, 32)
                            fillMode: Image.PreserveAspectFit
                            visible: status === Image.Ready
                        }

                        // Subtle fallback emblem when a page has not provided a favicon yet
                        Rectangle {
                            anchors.fill: parent
                            radius: Theme.radiusClose - 1
                            color: Theme.fillMuted
                            visible: faviconImage.status !== Image.Ready

                            Text {
                                anchors.centerIn: parent
                                text: tabRow.isLoading ? "\u2022" : (tabRow.title.length > 0 ? tabRow.title.charAt(0).toUpperCase() : "R")
                                color: Theme.textSecondary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall - 1
                                font.weight: Theme.fontWeightSemiBold
                                font.hintingPreference: Font.PreferNoHinting
                            }
                        }
                    }

                    // Tab title (13 px / 500, PreferNoHinting)
                    Text {
                        id: titleLabel
                        x: Theme.rowPadL + Theme.favicon + Theme.iconTextGap
                        width: Math.max(0, tabRow.width - x - (tabRow.showClose ? (Theme.closeBtnSize + Theme.closeBtnInset + Theme.iconTextGap) : Theme.rowPadL))
                        anchors.verticalCenter: parent.verticalCenter
                        text: tabRow.title.length > 0 ? tabRow.title : qsTr("New Tab")
                        color: tabRow.isActive ? Theme.textActive : Theme.textRow
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontBody
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }

                    // Close button (20×20, radius 5, inset 6 from right, per §2.7)
                    Rectangle {
                        id: closeBtn
                        width: Theme.closeBtnSize
                        height: Theme.closeBtnSize
                        radius: Theme.radiusClose
                        anchors.right: parent.right
                        anchors.rightMargin: Theme.closeBtnInset
                        anchors.verticalCenter: parent.verticalCenter
                        color: closeMouse.containsMouse ? Theme.inkA(0.10) : "transparent"
                        opacity: tabRow.showClose ? 1.0 : 0.0
                        visible: opacity > 0.001

                        Behavior on opacity {
                            OpacityAnimator {
                                duration: tabRow.showClose ? Motion.hoverIn : Motion.hoverOut
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }

                        Text {
                            anchors.centerIn: parent
                            text: "\u00D7"
                            color: closeMouse.containsMouse ? Theme.inkA(0.90) : Theme.inkA(0.55)
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.closeGlyphSize + 2
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: closeMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                if (sidebar.tabManager)
                                    sidebar.tabManager.closeTab(tabRow.tabId)
                            }
                        }
                    }
                }

                // Inline bottom "+ New Tab" row when list does not overflow (Mac Ardia §2.9)
                footer: Item {
                    width: tabList.width
                    height: (sidebar.newTabPosition === "bottom" && !sidebar.listOverflows) ? (Theme.rowH + Theme.rowGap) : 0
                    visible: height > 0

                    Rectangle {
                        objectName: "newTabRowInline"
                        y: Theme.rowGap
                        width: parent.width
                        height: Theme.rowH
                        radius: Theme.radiusRow
                        color: inlineNewTabMouse.containsMouse ? Theme.fillHover : "transparent"

                        Behavior on color {
                            ColorAnimation {
                                duration: inlineNewTabMouse.containsMouse ? Motion.hoverIn : Motion.hoverOut
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }

                        Text {
                            x: Theme.rowPadL
                            width: Theme.favicon
                            anchors.verticalCenter: parent.verticalCenter
                            horizontalAlignment: Text.AlignHCenter
                            text: "+"
                            color: inlineNewTabMouse.containsMouse ? Theme.inkA(0.80) : Theme.inkA(0.55)
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.newTabGlyphSize + 2
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        Text {
                            x: Theme.rowPadL + Theme.favicon + Theme.iconTextGap
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("New Tab")
                            color: inlineNewTabMouse.containsMouse ? Theme.inkA(0.80) : Theme.inkA(0.50)
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontBody
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: inlineNewTabMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: sidebar.newTabRequested()
                        }
                    }
                }
            }

            // Sticky footer "+ New Tab" row when list overflows (§2.9)
            Rectangle {
                id: stickyBottomNewTabRow
                objectName: "newTabRowSticky"
                visible: sidebar.newTabPosition === "bottom" && sidebar.listOverflows
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: Theme.rowH
                radius: Theme.radiusRow
                color: stickyNewTabMouse.containsMouse ? Theme.fillHover : "transparent"

                Behavior on color {
                    ColorAnimation {
                        duration: stickyNewTabMouse.containsMouse ? Motion.hoverIn : Motion.hoverOut
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.easeOutCurve
                    }
                }

                Text {
                    x: Theme.rowPadL
                    width: Theme.favicon
                    anchors.verticalCenter: parent.verticalCenter
                    horizontalAlignment: Text.AlignHCenter
                    text: "+"
                    color: stickyNewTabMouse.containsMouse ? Theme.inkA(0.80) : Theme.inkA(0.55)
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.newTabGlyphSize + 2
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }

                Text {
                    x: Theme.rowPadL + Theme.favicon + Theme.iconTextGap
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("New Tab")
                    color: stickyNewTabMouse.containsMouse ? Theme.inkA(0.80) : Theme.inkA(0.50)
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }

                MouseArea {
                    id: stickyNewTabMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: sidebar.newTabRequested()
                }
            }
        }
    }

    // Sidebar resize handle on the canvas-facing edge (§1.4)
    Item {
        id: resizeZone
        width: Theme.resizeHandleWidth
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        x: sidebar.isRightSide ? -(width / 2) : (sidebar.width - width / 2)
        z: 10

        Rectangle {
            anchors.centerIn: parent
            width: Theme.resizeGripWidth
            height: Theme.resizeGripHeight
            radius: 1
            color: Theme.resizeGrip
            opacity: resizeMouse.pressed ? 1.0 : 0.0

            Behavior on opacity {
                OpacityAnimator {
                    duration: Motion.fast
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
        }

        MouseArea {
            id: resizeMouse
            anchors.fill: parent
            cursorShape: Qt.SplitHCursor
            property real startGlobalX: 0
            property int startWidth: Theme.sidebarDefaultWidth

            onPressed: function(mouse) {
                startGlobalX = mapToGlobal(mouse.x, mouse.y).x
                startWidth = Math.round(sidebar.width)
            }

            onPositionChanged: function(mouse) {
                if (!pressed)
                    return
                var currentGlobalX = mapToGlobal(mouse.x, mouse.y).x
                var delta = sidebar.isRightSide ? (startGlobalX - currentGlobalX) : (currentGlobalX - startGlobalX)
                var proposed = Math.round(startWidth + delta)
                var clamped = Math.max(Theme.sidebarMinWidth, Math.min(sidebar.maxAllowedWidth, proposed))
                sidebar.resizeWidthRequested(clamped)
            }

            onReleased: function(mouse) {
                var currentGlobalX = mapToGlobal(mouse.x, mouse.y).x
                var delta = sidebar.isRightSide ? (startGlobalX - currentGlobalX) : (currentGlobalX - startGlobalX)
                if (startWidth + delta < Theme.sidebarCollapseSnap)
                    sidebar.toggleCollapsed()
            }

            onDoubleClicked: sidebar.resetWidthRequested()
        }
    }
}
