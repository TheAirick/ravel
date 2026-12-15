import QtQuick
import QtQuick.Controls
import Ravel.Shell

// RAV-51 §3.1: Settings header. 52 px, pinned above the content; its contents line up with the
// centred content column. Nav capsule · title (or breadcrumb, or search results title) · save
// status pill · Open in Mini Ravel (unchanged, tab host only).
Item {
    id: headerRoot

    property var tabManager: null
    property string hostMode: "tab"
    property real contentX: 0
    property real contentWidth: width
    property string title: ""
    property string parentTitle: ""      // non-empty on sub-pages: "General › Import"
    property string resultsTitle: ""     // non-empty while searching
    property bool canGoBack: false
    property bool canGoForward: false
    property string backTitle: ""
    property string forwardTitle: ""
    property bool scrolled: false
    property bool showNav: true

    signal backClicked()
    signal forwardClicked()
    signal parentClicked()
    signal moveToPeekRequested()

    readonly property string displayTitle: resultsTitle.length > 0 ? resultsTitle : title

    height: Theme.settingsHeaderH

    onDisplayTitleChanged: {
        if (Motion.scale > 0) {
            titleFade.stop()
            titleRow.opacity = 0.0
            titleFade.start()
        } else {
            titleRow.opacity = 1.0
        }
    }

    NumberAnimation {
        id: titleFade
        target: titleRow
        property: "opacity"
        from: 0.0
        to: 1.0
        duration: Motion.quick
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.emilEaseOut
    }

    // Scrolled state: solid page fill + bottom hairline (no live blur, RAV-4 §5.3 rule 3).
    Rectangle {
        objectName: "settingsHeaderBackdrop"
        anchors.fill: parent
        color: Theme.settingsPageBg
        opacity: headerRoot.scrolled ? 1.0 : 0.0
        Behavior on opacity { NumberAnimation { duration: Motion.fast } }

        Rectangle {
            objectName: "settingsHeaderHairline"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 1
            color: Theme.inkA(0.06)
        }
    }

    component NavButton: Item {
        id: navBtn
        property string glyph: "chevron-left"
        property string tip: ""
        property bool active: true
        signal activated()

        width: 32
        height: 28
        activeFocusOnTab: active

        Keys.onReturnPressed: if (active) activated()
        Keys.onSpacePressed: if (active) activated()

        Rectangle {
            anchors.fill: parent
            radius: height / 2
            color: navMouse.pressed && navBtn.active ? Theme.inkA(0.10)
                : (navMouse.containsMouse && navBtn.active ? Theme.inkA(0.07) : "transparent")
            border.width: navBtn.activeFocus ? 2 : 0
            border.color: Theme.focusRing
            Behavior on color { ColorAnimation { duration: navMouse.containsMouse ? Motion.hoverInMs : Motion.hoverOutMs } }
        }

        WonderIcon {
            anchors.centerIn: parent
            name: navBtn.glyph
            opticalSize: 16
            color: navBtn.active ? Theme.iconPrimary : Theme.inkA(0.26)
            scale: navMouse.pressed && navBtn.active ? Motion.pressScaleIcon : 1.0
            Behavior on scale { NumberAnimation { duration: navMouse.pressed ? Motion.pressDown : Motion.pressUp } }
        }

        ToolTip.visible: navMouse.containsMouse && navBtn.active && navBtn.tip.length > 0
        ToolTip.delay: 600
        ToolTip.text: navBtn.tip

        MouseArea {
            id: navMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: navBtn.active ? Qt.PointingHandCursor : Qt.ArrowCursor
            onClicked: if (navBtn.active) navBtn.activated()
        }
    }

    Item {
        id: inner
        x: headerRoot.contentX
        width: headerRoot.contentWidth
        height: parent.height

        // ---- Nav capsule ----
        Rectangle {
            id: navCapsule
            objectName: "settingsHeaderNav"
            visible: headerRoot.showNav
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            width: visible ? 64 : 0
            height: 28
            radius: 14
            color: Theme.inkA(0.06)
            border.width: 1
            border.color: Theme.settingsEdge

            Row {
                anchors.centerIn: parent
                spacing: 0

                NavButton {
                    objectName: "settingsHeaderBack"
                    width: 32
                    glyph: "chevron-left"
                    active: headerRoot.canGoBack
                    tip: headerRoot.backTitle.length > 0 ? qsTr("Back to %1").arg(headerRoot.backTitle) : qsTr("Back")
                    onActivated: headerRoot.backClicked()
                }

                NavButton {
                    objectName: "settingsHeaderForward"
                    width: 32
                    glyph: "chevron-right"
                    active: headerRoot.canGoForward
                    tip: headerRoot.forwardTitle.length > 0 ? qsTr("Forward to %1").arg(headerRoot.forwardTitle) : qsTr("Forward")
                    onActivated: headerRoot.forwardClicked()
                }
            }
        }

        // ---- Title / breadcrumb / results title ----
        Row {
            id: titleRow
            anchors.left: navCapsule.right
            anchors.leftMargin: navCapsule.visible ? 10 : 0
            anchors.right: trailingRow.left
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            spacing: 0
            clip: true

            Text {
                id: parentCrumb
                objectName: "settingsHeaderParent"
                visible: headerRoot.parentTitle.length > 0 && headerRoot.resultsTitle.length === 0
                anchors.verticalCenter: parent.verticalCenter
                text: headerRoot.parentTitle + " › "
                color: crumbMouse.containsMouse ? Theme.textSecondary : Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.settingsTitleSize
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting

                MouseArea {
                    id: crumbMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: headerRoot.parentClicked()
                }
            }

            Text {
                id: titleText
                objectName: "settingsHeaderTitle"
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, titleRow.width - (parentCrumb.visible ? parentCrumb.width : 0))
                text: headerRoot.displayTitle
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.settingsTitleSize
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideRight
            }
        }

        // ---- Save status + Open in Mini Ravel (moved in unchanged) ----
        Row {
            id: trailingRow
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8

            SettingsSaveStatus {
                id: saveStatusPill
                objectName: "settingsSaveStatus"
                anchors.verticalCenter: parent.verticalCenter
                tabManager: headerRoot.tabManager
            }

            Rectangle {
                id: openInPeekBtn
                objectName: "settingsOpenInPeekButton"
                visible: headerRoot.hostMode === "tab" && RavelConfig.peekEnabled
                anchors.verticalCenter: parent.verticalCenter
                width: 26
                height: 24
                radius: 6
                color: peekBtnMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted
                border.width: 1
                border.color: openInPeekBtn.activeFocus ? Theme.focusRing : Theme.stroke
                activeFocusOnTab: visible

                Keys.onSpacePressed: headerRoot.moveToPeekRequested()
                Keys.onReturnPressed: headerRoot.moveToPeekRequested()

                WonderIcon {
                    anchors.centerIn: parent
                    name: "external-link"
                    opticalSize: 16
                    color: peekBtnMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                }

                ToolTip.visible: peekBtnMouse.containsMouse
                ToolTip.delay: 400
                ToolTip.text: qsTr("Open in Mini Ravel")

                MouseArea {
                    id: peekBtnMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: headerRoot.moveToPeekRequested()
                }
            }
        }
    }
}
