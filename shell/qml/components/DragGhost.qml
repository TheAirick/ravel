import QtQuick
import Ravel.Shell

// Visual floating proxy following the pointer during sidebar drag-and-drop (§3.6, RAV-29).
// Renders at α0.92, lifted to scale 1.02 (RAV-53 item 12), with silky analytic Gaussian drop shadow (zero FBO).
// Smoothly morphs into a compact 32x32 favicon chip when hovering a drag-to-split target (Image #7).
Item {
    id: ghost

    property bool active: false
    property string title: ""
    property string faviconSource: ""
    property bool tileMode: false
    property bool chipMode: false
    property bool folderMode: false
    property color folderColor: "transparent"
    property int folderTabCount: 0
    property color badgeAccent: "transparent"
    property bool showLockBadge: false
    property bool blockedVisual: false
    // RAV-309: what letting go here makes, "Split" or "Stack"; empty when it only moves the tab.
    property string dropLabel: ""
    property real pointerX: 0
    property real pointerY: 0
    property bool _absorbing: false

    readonly property bool hasBadgeAccent: badgeAccent !== undefined && badgeAccent.a > 0.01
    readonly property bool hasFolderColor: folderColor !== undefined && folderColor.a > 0.01 && !Qt.colorEqual(folderColor, "#000000")
    readonly property int targetWidth: chipMode ? 32 : (tileMode && !folderMode ? 94 : 210)
    readonly property int targetHeight: chipMode ? 32 : (tileMode && !folderMode ? Theme.tileH : Theme.rowH)
    readonly property int targetRadius: chipMode ? 8 : (tileMode && !folderMode ? Theme.radiusControl : Theme.radiusRow)

    function playAbsorbTo(localX, localY) {
        if (Motion.scale === 0.0) {
            _absorbing = false
            return
        }
        _absorbing = true
        absorbX.from = ghost.x
        absorbX.to = Math.round(localX - ghost.width * 0.5)
        absorbY.from = ghost.y
        absorbY.to = Math.round(localY - ghost.height * 0.5)
        absorbAnim.restart()
    }

    // RAV-53 item 12: lifting a row scales the ghost from 1.0 to dragLiftScale (1.02) and brings
    // its shadow in over dragLift (120 ms emil). Reduced and Off: lifted at once.
    property real liftK: 1.0
    onActiveChanged: {
        if (active) {
            absorbAnim.stop()
            _absorbing = false
            opacity = blockedVisual ? 0.55 : 0.92
            if (Motion.reducedMotion) {
                liftAnim.stop()
                liftK = 1.0
            } else {
                liftK = 0.0
                liftAnim.restart()
            }
        }
    }
    NumberAnimation {
        id: liftAnim
        target: ghost
        property: "liftK"
        from: 0.0
        to: 1.0
        duration: Motion.dragLift
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.emilEaseOut
    }

    onBlockedVisualChanged: {
        if (active && !_absorbing)
            opacity = blockedVisual ? 0.55 : 0.92
    }

    visible: active || _absorbing
    width: targetWidth
    height: targetHeight
    z: 200
    opacity: blockedVisual ? 0.55 : 0.92
    enabled: false

    Binding {
        target: ghost
        property: "scale"
        value: 1.0 + (Motion.dragLiftScale - 1.0) * ghost.liftK
        when: !ghost._absorbing
    }

    Binding {
        target: ghost
        property: "x"
        value: Math.round(ghost.pointerX - ghost.width * 0.5)
        when: !ghost._absorbing
    }
    Binding {
        target: ghost
        property: "y"
        value: Math.round(ghost.pointerY - ghost.height * 0.5)
        when: !ghost._absorbing
    }

    ParallelAnimation {
        id: absorbAnim
        NumberAnimation {
            id: absorbX
            target: ghost
            property: "x"
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }
        NumberAnimation {
            id: absorbY
            target: ghost
            property: "y"
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }
        NumberAnimation {
            target: ghost
            property: "scale"
            from: 1.02
            to: 0.35
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }
        NumberAnimation {
            target: ghost
            property: "opacity"
            from: 0.92
            to: 0.0
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }
        onFinished: {
            ghost._absorbing = false
            ghost.opacity = 0.92
        }
    }

    Behavior on width {
        enabled: ghost.active && Motion.scale > 0.0
        NumberAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    Behavior on height {
        enabled: ghost.active && Motion.scale > 0.0
        NumberAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    SoftShadow {
        objectName: "dragGhostSoftShadow"
        anchors.fill: parent
        radius: ghost.targetRadius
        blurSigma: ghost.chipMode ? 8.0 : 10.0
        spread: ghost.chipMode ? 18.0 : 24.0
        offsetY: ghost.chipMode ? 4.0 : 6.0
        active: ghost.active
        opacity: ghost.liftK
    }

    Rectangle {
        id: ghostPill
        objectName: "dragGhostPill"
        anchors.fill: parent
        radius: ghost.targetRadius
        color: Theme.popover
        border.width: Theme.borderWidth
        border.color: ghost.chipMode ? Theme.inkA(0.22) : Theme.strokeStrong

        Behavior on radius {
            enabled: ghost.active && Motion.scale > 0.0
            NumberAnimation {
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        Behavior on border.color {
            enabled: ghost.active && Motion.scale > 0.0
            ColorAnimation {
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        Item {
            id: ghostFaviconBox
            objectName: "dragGhostFavicon"
            visible: !ghost.folderMode
            x: (ghost.chipMode || ghost.tileMode)
                ? Math.round((parent.width - width) * 0.5)
                : Theme.rowPadL
            anchors.verticalCenter: parent.verticalCenter
            width: ghost.chipMode ? 18 : Theme.favicon
            height: ghost.chipMode ? 18 : Theme.favicon

            Behavior on width {
                enabled: ghost.active && Motion.scale > 0.0
                NumberAnimation {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            Behavior on height {
                enabled: ghost.active && Motion.scale > 0.0
                NumberAnimation {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            Image {
                id: ghostImg
                anchors.fill: parent
                source: ghost.faviconSource
                asynchronous: true
                cache: false
                smooth: true
                sourceSize: Qt.size(36, 36)
                fillMode: Image.PreserveAspectFit
                visible: status === Image.Ready
            }

            Rectangle {
                anchors.fill: parent
                radius: 4
                color: Theme.fillMuted
                visible: ghostImg.status !== Image.Ready

                Text {
                    anchors.centerIn: parent
                    text: ghost.title.length > 0 ? ghost.title.charAt(0).toUpperCase() : "R"
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall - 1
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                }
            }
        }

        AnimatedFolderIcon {
            objectName: "dragGhostFolderIcon"
            visible: ghost.folderMode
            x: Theme.rowPadL - 1
            anchors.verticalCenter: parent.verticalCenter
            opticalSize: 18
            open: false
            color: ghost.hasFolderColor ? ghost.folderColor : Theme.iconPrimary
        }

        FadeText {
            id: ghostTitle
            objectName: "dragGhostTitle"
            visible: (!ghost.tileMode && !ghost.chipMode) || ghost.folderMode
            x: Theme.rowPadL + Theme.favicon + Theme.iconTextGap
            width: Math.max(0, parent.width - x - Theme.rowPadL
                - (ghostCountCaption.visible ? (ghostCountCaption.implicitWidth + 6) : 0)
                - (ghostTrailingBadge.visible ? 18 : 0))
            height: parent.height
            text: ghost.title.length > 0 ? ghost.title : (ghost.folderMode ? qsTr("Folder") : qsTr("Tab"))
            color: Theme.textPrimary
            fontPixelSize: Theme.fontBody
            fontWeight: ghost.folderMode ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
        }

        Text {
            id: ghostCountCaption
            objectName: "dragGhostFolderCount"
            visible: ghost.folderMode
            anchors.right: ghostTrailingBadge.visible ? ghostTrailingBadge.left : parent.right
            anchors.rightMargin: ghostTrailingBadge.visible ? 6 : Theme.rowPadL
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("%n tabs", "", ghost.folderTabCount)
            textFormat: Text.PlainText
            color: Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.hintingPreference: Font.PreferNoHinting
        }

        Item {
            id: ghostTrailingBadge
            visible: !ghost.chipMode && (ghost.showLockBadge || ghost.hasBadgeAccent)
            width: 14
            height: 14
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter

            WonderIcon {
                objectName: "dragGhostLockIcon"
                visible: ghost.showLockBadge
                anchors.centerIn: parent
                name: "lock"
                opticalSize: 12
                color: Theme.settingsWarningTone
            }

            Rectangle {
                objectName: "dragGhostAccentDot"
                visible: !ghost.showLockBadge && ghost.hasBadgeAccent
                anchors.centerIn: parent
                width: 6
                height: 6
                radius: 3
                color: ghost.badgeAccent
            }
        }
    }

    Rectangle {
        id: dropPill
        objectName: "dragGhostLabel"
        property string shownText: ""
        Binding on shownText {
            when: ghost.dropLabel.length > 0
            value: ghost.dropLabel
            restoreMode: Binding.RestoreNone
        }
        // Under the tab, or above it at the bottom of the window, and never past the window's sides.
        readonly property point corner: ghost.active && ghost.parent ? ghost.parent.mapToItem(null, ghost.x, ghost.y) : Qt.point(0, 0)
        readonly property real centred: Math.round((parent.width - width) * 0.5)
        x: ghost.Window.width > 0 && ghost.active
            ? Math.max(4 - corner.x, Math.min(ghost.Window.width - corner.x - width - 4, centred)) : centred
        y: ghost.Window.height > 0 && corner.y + parent.height + 6 + height > ghost.Window.height ? -height - 6 : parent.height + 6
        width: dropText.implicitWidth + 16
        height: 22
        radius: Theme.radiusControl
        color: Theme.popover
        border.width: Theme.borderWidth
        border.color: Theme.strokeStrong
        opacity: ghost.active && ghost.dropLabel.length > 0 ? 1.0 : 0.0
        visible: opacity > 0.001

        Behavior on opacity {
            NumberAnimation {
                duration: Motion.fade(Motion.fast)
                easing.type: Easing.OutCubic
            }
        }

        Text {
            id: dropText
            objectName: "dragGhostLabelText"
            anchors.centerIn: parent
            text: dropPill.shownText
            textFormat: Text.PlainText
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
        }
    }
}
