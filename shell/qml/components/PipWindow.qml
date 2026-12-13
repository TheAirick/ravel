import QtQuick
import QtQuick.Layouts
import QtQuick.Shapes
import Ravel.Shell

// Frameless floating Picture-in-Picture window on Wayland (RAV-30).
// Hosts the live RavelWebViewItem cleanly (zero cross-context GL sharing hazards because
// each QQuickWindow imports the Linux dma-buf into its own EGL/GL context), remembers
// user-dragged size & position via PipGeometryStore, and presents a hover-only glass overlay.
Window {
    id: pipWin
    objectName: "pipWindow"

    property var mediaController: null
    property var geometryStore: null
    property var mainWindow: null
    property bool mainWindowClosing: false

    readonly property Item videoHost: pipVideoHost
    readonly property bool isPlaying: mediaController !== null && mediaController.pipIsPlaying
    readonly property bool isMuted: mediaController !== null && mediaController.pipIsMuted
    readonly property bool isLiveStream: mediaController !== null && mediaController.pipIsLiveStream
    readonly property bool canSeek: mediaController !== null && mediaController.pipCanSeek
    readonly property bool autoPipEnabled: mediaController !== null && mediaController.autoPipEnabled
    readonly property bool controlsVisible: pipHover.hovered || forceControlsVisibleForTesting

    property bool forceControlsVisibleForTesting: false
    property bool _geometryInitialized: false
    property bool _userInteracted: false

    title: qsTr("Ravel \u2014 Picture-in-Picture")
    flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint
    color: "transparent"
    visible: mediaController !== null && mediaController.pipActive

    minimumWidth: 260
    minimumHeight: 146
    maximumWidth: 960
    maximumHeight: 540
    width: geometryStore ? geometryStore.width : 420
    height: geometryStore ? geometryStore.height : 236

    function applyInitialGeometry() {
        var targetW = geometryStore ? geometryStore.width : 420
        var targetH = geometryStore ? geometryStore.height : 236
        pipWin.width = targetW
        pipWin.height = targetH
        if (geometryStore && geometryStore.userPositioned) {
            pipWin.x = geometryStore.x
            pipWin.y = geometryStore.y
        } else if (mainWindow) {
            pipWin.x = Math.round(mainWindow.x + Math.max(24, mainWindow.width - targetW - 24))
            pipWin.y = Math.round(mainWindow.y + Math.max(24, mainWindow.height - targetH - 24))
        }
        _geometryInitialized = true
    }

    Timer {
        id: geometrySaveDebounce
        interval: 220
        repeat: false
        onTriggered: {
            if (pipWin.visible && pipWin._geometryInitialized && pipWin.geometryStore) {
                pipWin.geometryStore.recordGeometry(
                    pipWin.x,
                    pipWin.y,
                    pipWin.width,
                    pipWin.height,
                    pipWin._userInteracted)
            }
        }
    }

    onVisibleChanged: {
        if (visible) {
            _geometryInitialized = false
            _userInteracted = false
            applyInitialGeometry()
        } else {
            geometrySaveDebounce.stop()
        }
    }

    onXChanged: {
        if (visible && _geometryInitialized) {
            _userInteracted = true
            geometrySaveDebounce.restart()
        }
    }

    onYChanged: {
        if (visible && _geometryInitialized) {
            _userInteracted = true
            geometrySaveDebounce.restart()
        }
    }

    onWidthChanged: {
        if (visible && _geometryInitialized)
            geometrySaveDebounce.restart()
    }

    onHeightChanged: {
        if (visible && _geometryInitialized)
            geometrySaveDebounce.restart()
    }

    onClosing: function(close) {
        // Only intercept WM-initiated close of the floating PiP window while PiP is actively open
        // and the main browser window is still open/visible. When the main window is closing/hidden
        // or PiP is inactive, accept close so Qt 6 exits cleanly with zero lingering processes.
        if (!pipWin.mainWindowClosing
                && pipWin.mainWindow
                && pipWin.mainWindow.visible
                && pipWin.mediaController
                && pipWin.mediaController.pipActive) {
            close.accepted = false
            pipWin.mediaController.dismissPipManually()
            return
        }
        close.accepted = true
    }

    Rectangle {
        id: pipFrame
        objectName: "pipWindowFrame"
        anchors.fill: parent
        radius: 12
        color: "#0A0B0E"
        clip: true

        HoverHandler {
            id: pipHover
        }

        // Live RavelWebViewItem host (reparented here while in PiP, returned cleanly on exit)
        Item {
            id: pipVideoHost
            objectName: "pipVideoHost"
            anchors.fill: parent
            z: 1
        }

        // Surface drag-to-move & double-click back-to-tab layer (sits below overlay buttons)
        MouseArea {
            id: surfaceMoveMouse
            objectName: "pipSurfaceMoveArea"
            anchors.fill: parent
            anchors.margins: 8
            z: 6
            acceptedButtons: Qt.LeftButton
            cursorShape: Qt.OpenHandCursor
            onPressed: {
                pipWin._userInteracted = true
                pipWin.startSystemMove()
            }
            onDoubleClicked: {
                if (pipWin.mediaController)
                    pipWin.mediaController.returnToPipTab()
            }
        }

        // ---- Hover-Revealed Top Glass Scrim (Back to Tab · Auto-PiP · Close x) ----
        Rectangle {
            id: topScrim
            objectName: "pipTopOverlay"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            height: 44
            z: 12
            opacity: pipWin.controlsVisible ? 1.0 : 0.0
            visible: opacity > 0.005
            gradient: Gradient {
                GradientStop { position: 0.0; color: Qt.rgba(0, 0, 0, 0.72) }
                GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0.0) }
            }

            Behavior on opacity {
                OpacityAnimator {
                    duration: Motion.ms(160)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                anchors.topMargin: 6
                anchors.bottomMargin: 8
                spacing: 6

                // Back to Tab button
                Rectangle {
                    id: backToTabBtn
                    objectName: "pipBackToTabButton"
                    Layout.preferredHeight: 26
                    Layout.preferredWidth: backToTabLabel.implicitWidth + 18
                    radius: 7
                    color: backMouse.pressed
                        ? Qt.rgba(1, 1, 1, 0.24)
                        : (backMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.18) : Qt.rgba(0.08, 0.09, 0.12, 0.72))
                    border.width: 1
                    border.color: Qt.rgba(1, 1, 1, 0.16)

                    Text {
                        id: backToTabLabel
                        anchors.centerIn: parent
                        text: qsTr("\u2190 Back to Tab")
                        color: "#F5F7FA"
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: backMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (pipWin.mediaController)
                                pipWin.mediaController.returnToPipTab()
                        }
                    }
                }

                Item { Layout.fillWidth: true }

                // Auto-PiP quick toggle pill
                Rectangle {
                    id: autoPipToggleBtn
                    objectName: "pipAutoPipToggle"
                    Layout.preferredHeight: 26
                    Layout.preferredWidth: autoPipLabel.implicitWidth + 16
                    radius: 7
                    color: pipWin.autoPipEnabled
                        ? Theme.withA(Theme.workspaceAccent, autoPipToggleMouse.containsMouse ? 0.38 : 0.28)
                        : (autoPipToggleMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.18) : Qt.rgba(0.08, 0.09, 0.12, 0.72))
                    border.width: 1
                    border.color: pipWin.autoPipEnabled
                        ? Theme.withA(Theme.workspaceAccent, 0.65)
                        : Qt.rgba(1, 1, 1, 0.16)

                    Text {
                        id: autoPipLabel
                        anchors.centerIn: parent
                        text: qsTr("Auto-PiP")
                        color: pipWin.autoPipEnabled ? "#FFFFFF" : Qt.rgba(1, 1, 1, 0.72)
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: autoPipToggleMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (pipWin.mediaController)
                                pipWin.mediaController.autoPipEnabled = !pipWin.mediaController.autoPipEnabled
                        }
                    }
                }

                // Close PiP button (x)
                Rectangle {
                    id: closePipBtn
                    objectName: "pipCloseButton"
                    Layout.preferredWidth: 26
                    Layout.preferredHeight: 26
                    radius: 7
                    color: closePipMouse.pressed
                        ? Qt.rgba(0.95, 0.35, 0.35, 0.45)
                        : (closePipMouse.containsMouse ? Qt.rgba(0.95, 0.35, 0.35, 0.30) : Qt.rgba(0.08, 0.09, 0.12, 0.72))
                    border.width: 1
                    border.color: Qt.rgba(1, 1, 1, 0.16)

                    Text {
                        anchors.centerIn: parent
                        text: "\u00D7"
                        color: "#F5F7FA"
                        font.family: Theme.fontFamily
                        font.pixelSize: 14
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: closePipMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (pipWin.mediaController)
                                pipWin.mediaController.dismissPipManually()
                        }
                    }
                }
            }
        }

        // ---- Hover-Revealed Bottom Glass Scrim (-15s · Play/Pause · +15s · Mute) ----
        Rectangle {
            id: bottomScrim
            objectName: "pipBottomOverlay"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 52
            z: 12
            opacity: pipWin.controlsVisible ? 1.0 : 0.0
            visible: opacity > 0.005
            gradient: Gradient {
                GradientStop { position: 0.0; color: Qt.rgba(0, 0, 0, 0.0) }
                GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0.78) }
            }

            Behavior on opacity {
                OpacityAnimator {
                    duration: Motion.ms(160)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            Item {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                anchors.bottomMargin: 8
                height: 32

                // Centered transport pills: -15s · Play/Pause · +15s
                Row {
                    anchors.centerIn: parent
                    spacing: 10

                    Rectangle {
                        objectName: "pipSeekBackButton"
                        width: 30
                        height: 28
                        radius: 8
                        opacity: pipWin.canSeek && !pipWin.isLiveStream ? 1.0 : 0.38
                        color: pipSeekBackMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.22) : Qt.rgba(0.08, 0.09, 0.12, 0.70)
                        border.width: 1
                        border.color: Qt.rgba(1, 1, 1, 0.14)

                        Text {
                            anchors.centerIn: parent
                            text: "-15"
                            color: "#F5F7FA"
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                            font.weight: Theme.fontWeightSemiBold
                            font.features: ({ "tnum": 1 })
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: pipSeekBackMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: pipWin.canSeek && !pipWin.isLiveStream
                            cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                            onClicked: {
                                if (pipWin.mediaController)
                                    pipWin.mediaController.pipSeekBy(-15.0)
                            }
                        }
                    }

                    Rectangle {
                        objectName: "pipPlayPauseButton"
                        width: 34
                        height: 34
                        radius: 17
                        anchors.verticalCenter: parent.verticalCenter
                        color: pipPlayMouse.pressed
                            ? Qt.rgba(1, 1, 1, 0.34)
                            : (pipPlayMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.26) : Qt.rgba(1, 1, 1, 0.18))
                        border.width: 1
                        border.color: Qt.rgba(1, 1, 1, 0.22)

                        Shape {
                            anchors.centerIn: parent
                            width: 14
                            height: 14
                            visible: !pipWin.isPlaying
                            ShapePath {
                                strokeWidth: 0
                                strokeColor: "transparent"
                                fillColor: "#FFFFFF"
                                startX: 3.6; startY: 2.0
                                PathLine { x: 12.2; y: 7.0 }
                                PathLine { x: 3.6; y: 12.0 }
                                PathLine { x: 3.6; y: 2.0 }
                            }
                        }

                        Row {
                            anchors.centerIn: parent
                            spacing: 3
                            visible: pipWin.isPlaying
                            Rectangle { width: 3; height: 12; radius: 1; color: "#FFFFFF" }
                            Rectangle { width: 3; height: 12; radius: 1; color: "#FFFFFF" }
                        }

                        MouseArea {
                            id: pipPlayMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                if (pipWin.mediaController)
                                    pipWin.mediaController.pipTogglePlayPause()
                            }
                        }
                    }

                    Rectangle {
                        objectName: "pipSeekForwardButton"
                        width: 30
                        height: 28
                        radius: 8
                        opacity: pipWin.canSeek && !pipWin.isLiveStream ? 1.0 : 0.38
                        color: pipSeekFwdMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.22) : Qt.rgba(0.08, 0.09, 0.12, 0.70)
                        border.width: 1
                        border.color: Qt.rgba(1, 1, 1, 0.14)

                        Text {
                            anchors.centerIn: parent
                            text: "+15"
                            color: "#F5F7FA"
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                            font.weight: Theme.fontWeightSemiBold
                            font.features: ({ "tnum": 1 })
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: pipSeekFwdMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: pipWin.canSeek && !pipWin.isLiveStream
                            cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                            onClicked: {
                                if (pipWin.mediaController)
                                    pipWin.mediaController.pipSeekBy(15.0)
                            }
                        }
                    }
                }

                // Trailing Mute toggle
                Rectangle {
                    objectName: "pipMuteButton"
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    width: 28
                    height: 28
                    radius: 8
                    color: pipMuteMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.22) : Qt.rgba(0.08, 0.09, 0.12, 0.70)
                    border.width: 1
                    border.color: Qt.rgba(1, 1, 1, 0.14)

                    Shape {
                        anchors.centerIn: parent
                        width: 14
                        height: 14
                        ShapePath {
                            strokeWidth: 1.3
                            strokeColor: pipWin.isMuted ? Qt.rgba(1, 1, 1, 0.55) : "#F5F7FA"
                            fillColor: pipWin.isMuted ? "transparent" : "#F5F7FA"
                            joinStyle: ShapePath.RoundJoin
                            startX: 2.0; startY: 5.2
                            PathLine { x: 4.5; y: 5.2 }
                            PathLine { x: 7.6; y: 2.8 }
                            PathLine { x: 7.6; y: 11.2 }
                            PathLine { x: 4.5; y: 8.8 }
                            PathLine { x: 2.0; y: 8.8 }
                            PathLine { x: 2.0; y: 5.2 }
                        }
                        ShapePath {
                            strokeWidth: 1.3
                            strokeColor: pipWin.isMuted ? "#F26D6D" : "#F5F7FA"
                            fillColor: "transparent"
                            capStyle: ShapePath.RoundCap
                            startX: pipWin.isMuted ? 9.5 : 9.8
                            startY: pipWin.isMuted ? 5.0 : 4.8
                            PathLine {
                                x: pipWin.isMuted ? 12.6 : 11.5
                                y: pipWin.isMuted ? 9.0 : 7.0
                            }
                        }
                        ShapePath {
                            strokeWidth: 1.3
                            strokeColor: pipWin.isMuted ? "#F26D6D" : "#F5F7FA"
                            fillColor: "transparent"
                            capStyle: ShapePath.RoundCap
                            startX: pipWin.isMuted ? 12.6 : 11.5
                            startY: pipWin.isMuted ? 5.0 : 7.0
                            PathLine {
                                x: pipWin.isMuted ? 9.5 : 9.8
                                y: pipWin.isMuted ? 9.0 : 9.2
                            }
                        }
                    }

                    MouseArea {
                        id: pipMuteMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (pipWin.mediaController)
                                pipWin.mediaController.pipToggleMute()
                        }
                    }
                }
            }
        }

        // Subtle glass framing rim drawn over the video (non-interactive)
        Rectangle {
            anchors.fill: parent
            z: 20
            radius: 12
            color: "transparent"
            border.width: 1
            border.color: Qt.rgba(1, 1, 1, 0.18)
            enabled: false
        }

        // ---- Frameless Wayland edge & corner resize handles ----
        MouseArea {
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            anchors.leftMargin: 12; anchors.rightMargin: 12; height: 6; z: 30
            cursorShape: Qt.SizeVerCursor
            onPressed: { pipWin._userInteracted = true; pipWin.startSystemResize(Qt.TopEdge) }
        }
        MouseArea {
            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
            anchors.leftMargin: 12; anchors.rightMargin: 12; height: 6; z: 30
            cursorShape: Qt.SizeVerCursor
            onPressed: { pipWin._userInteracted = true; pipWin.startSystemResize(Qt.BottomEdge) }
        }
        MouseArea {
            anchors.top: parent.top; anchors.bottom: parent.bottom; anchors.left: parent.left
            anchors.topMargin: 12; anchors.bottomMargin: 12; width: 6; z: 30
            cursorShape: Qt.SizeHorCursor
            onPressed: { pipWin._userInteracted = true; pipWin.startSystemResize(Qt.LeftEdge) }
        }
        MouseArea {
            anchors.top: parent.top; anchors.bottom: parent.bottom; anchors.right: parent.right
            anchors.topMargin: 12; anchors.bottomMargin: 12; width: 6; z: 30
            cursorShape: Qt.SizeHorCursor
            onPressed: { pipWin._userInteracted = true; pipWin.startSystemResize(Qt.RightEdge) }
        }
        MouseArea {
            anchors.left: parent.left; anchors.top: parent.top; width: 14; height: 14; z: 31
            cursorShape: Qt.SizeFDiagCursor
            onPressed: { pipWin._userInteracted = true; pipWin.startSystemResize(Qt.TopEdge | Qt.LeftEdge) }
        }
        MouseArea {
            anchors.right: parent.right; anchors.top: parent.top; width: 14; height: 14; z: 31
            cursorShape: Qt.SizeBDiagCursor
            onPressed: { pipWin._userInteracted = true; pipWin.startSystemResize(Qt.TopEdge | Qt.RightEdge) }
        }
        MouseArea {
            anchors.left: parent.left; anchors.bottom: parent.bottom; width: 14; height: 14; z: 31
            cursorShape: Qt.SizeBDiagCursor
            onPressed: { pipWin._userInteracted = true; pipWin.startSystemResize(Qt.BottomEdge | Qt.LeftEdge) }
        }
        MouseArea {
            anchors.right: parent.right; anchors.bottom: parent.bottom; width: 14; height: 14; z: 31
            cursorShape: Qt.SizeFDiagCursor
            onPressed: { pipWin._userInteracted = true; pipWin.startSystemResize(Qt.BottomEdge | Qt.RightEdge) }
        }
    }
}
