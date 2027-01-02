import QtQuick
import QtQuick.Layouts
import QtQuick.Controls
import Ravel.Shell

// RAV-56: calm per-pane notice for a page whose renderer crashed, was ended for its memory use,
// or stopped answering, and (RAV-599) for one the limits on assistants kept from opening. A soft
// scrim hides the stale last frame (lighter for a hang, since the page may still come back) and a
// small frosted card offers Reload (and Wait for a hang).
Item {
    id: problemRoot

    property var tabManager: null
    property Item webView: null
    property real cornerRadius: Theme.radiusControl
    property bool interactive: true
    readonly property alias glassBackground: problemGlassBg

    readonly property bool crashed: Boolean(webView && webView.crashed)
    readonly property bool forMemory: Boolean(webView && webView.crashedForMemory)
    readonly property bool hung: Boolean(webView && webView.unresponsive && !crashed)
    readonly property bool refused: Boolean(webView && webView.openRefused && !crashed && !hung)
    readonly property bool showing: crashed || hung || refused
    readonly property string kind: crashed ? (forMemory ? "memory" : "crash") : (hung ? "hang" : (refused ? "refused" : ""))
    property bool copiedFeedback: false

    onShowingChanged: {
        if (!showing) {
            copiedFeedback = false
            copiedFeedbackTimer.stop()
        }
    }

    Timer {
        id: copiedFeedbackTimer
        interval: 1800
        onTriggered: problemRoot.copiedFeedback = false
    }

    readonly property string titleText: kind === "memory"
        ? qsTr("This page used too much memory")
        : (kind === "crash" ? qsTr("This page crashed")
            : (kind === "refused" ? qsTr("This page didn’t open") : qsTr("This page isn’t responding")))
    readonly property string bodyText: kind === "memory"
        ? qsTr("Ravel stopped it to keep everything else running. Reload to try again.")
        : (kind === "crash"
            ? qsTr("Something went wrong while showing it. Reload to bring it back.")
            : kind === "refused"
            ? qsTr("An assistant opened this tab, and Ravel limits where assistants can go. Reload to open it yourself.")
            : qsTr("It may be busy. Wait a little longer, or reload it. Other tabs from this site may need a reload too."))

    visible: showing || fadeAnim.running
    opacity: showing ? 1.0 : 0.0
    z: 6

    Behavior on opacity {
        enabled: Motion.fadesAllowed
        NumberAnimation {
            id: fadeAnim
            duration: problemRoot.showing ? Motion.glassFadeIn : Motion.glassFadeOut
            easing.type: Easing.BezierSpline
            easing.bezierCurve: problemRoot.showing ? Motion.glassInCurve : Motion.glassOutCurve
        }
    }

    // Swallow pointer input meant for the dead page.
    MouseArea {
        anchors.fill: parent
        enabled: problemRoot.showing
        acceptedButtons: Qt.AllButtons
        hoverEnabled: true
        onWheel: function(wheel) { wheel.accepted = true }
    }

    Rectangle {
        objectName: "pageProblemScrim"
        anchors.fill: parent
        radius: problemRoot.cornerRadius
        color: Theme.withA(Theme.canvasBackdrop, problemRoot.hung ? 0.62 : 0.94)
    }

    Item {
        id: card
        objectName: "pageProblemCard"
        readonly property string kind: problemRoot.kind
        readonly property alias glassBackground: problemGlassBg
        anchors.centerIn: parent
        width: Math.min(320, Math.max(0, problemRoot.width - Theme.popoutGap * 2))
        height: Math.min(problemRoot.height, contentCol.implicitHeight + Theme.settingsRowPadX * 2)
        scale: problemRoot.showing ? 1.0 : Motion.glassFromScale

        Behavior on scale {
            enabled: !Motion.reducedMotion && Motion.scale > 0
            NumberAnimation {
                duration: Motion.glassIn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.glassInCurve
            }
        }

        // Frost the page under the card. Not the window's popoverBackdropSource: that layer
        // contains this card, and sampling your own ancestor recurses on the GPU path. The web
        // view is a sibling of this card in the pane, so it is a safe source; the offsets map the
        // card into its coordinates.
        GlassBackground {
            id: problemGlassBg
            objectName: "pageProblemGlassBackground"
            anchors.fill: parent
            size: "card"
            autoBackdropSource: false
            sourceItem: (problemRoot.webView && problemRoot.webView.visible) ? problemRoot.webView : null
            active: problemRoot.visible
            sourceOffsetX: problemRoot.webView ? problemRoot.mapToItem(problemRoot.webView, card.x, card.y).x : 0
            sourceOffsetY: problemRoot.webView ? problemRoot.mapToItem(problemRoot.webView, card.x, card.y).y : 0
        }

        Flickable {
            id: viewport
            anchors.fill: parent
            anchors.margins: Theme.settingsRowPadX
            contentWidth: width
            contentHeight: contentCol.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            clip: true

            function showAction(button) {
                const top = button.mapToItem(contentItem, 0, 0).y
                contentY = Math.max(0, Math.min(top, Math.max(contentY, top + button.height - height)))
            }

            ColumnLayout {
                id: contentCol
                width: viewport.width
                spacing: Theme.popoutGap

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    WonderIcon {
                        name: problemRoot.kind === "memory" ? "gauge" : (problemRoot.kind === "hang" ? "hourglass" : "warning")
                        opticalSize: 16
                        color: Theme.textSecondary
                        Layout.alignment: Qt.AlignVCenter
                    }

                    Text {
                        objectName: "pageProblemTitle"
                        Layout.fillWidth: true
                        text: problemRoot.titleText
                        textFormat: Text.PlainText
                        color: Theme.textPrimary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontBody
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }
                }

                Text {
                    Layout.fillWidth: true
                    text: problemRoot.bodyText
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                    lineHeight: 1.32
                }

                GridLayout {
                    id: actions
                    Layout.fillWidth: true
                    Layout.topMargin: Theme.rowGap
                    columns: viewport.width >= copyDetailsBtn.Layout.preferredWidth + reloadBtn.Layout.preferredWidth + columnSpacing * 2 ? 3 : 1
                    columnSpacing: Theme.stackGap
                    rowSpacing: Theme.stackGap

                    Rectangle {
                        id: copyDetailsBtn
                        objectName: "pageProblemCopyDetailsButton"
                        visible: problemRoot.crashed
                        activeFocusOnTab: true
                        onActiveFocusChanged: if (activeFocus) viewport.showAction(this)
                        Layout.preferredWidth: copyDetailsRow.implicitWidth + 16
                        Layout.preferredHeight: 26
                        radius: Theme.radiusButton
                        color: copyDetailsMouse.pressed
                            ? Theme.fillPressed
                            : (copyDetailsMouse.containsMouse ? Theme.fillButtonHover : Theme.fillHover)
                        border.width: activeFocus ? 1.5 : 1
                        border.color: activeFocus ? Theme.focusRing : Theme.stroke

                        function trigger() {
                            if (problemRoot.interactive && problemRoot.webView && problemRoot.webView.copyCrashDetails()) {
                                problemRoot.copiedFeedback = true
                                copiedFeedbackTimer.restart()
                            }
                        }

                        Keys.onReturnPressed: trigger()
                        Keys.onEnterPressed: trigger()

                        Row {
                            id: copyDetailsRow
                            anchors.centerIn: parent
                            spacing: 5

                            AnimatedCopyIcon {
                                copied: problemRoot.copiedFeedback
                                opticalSize: 13
                                color: Theme.textSecondary
                                copiedColor: Theme.workspaceAccent
                                hovered: copyDetailsMouse.containsMouse
                                pressed: copyDetailsMouse.pressed
                                anchors.verticalCenter: parent.verticalCenter
                            }

                            Text {
                                id: copyDetailsLabel
                                text: problemRoot.copiedFeedback ? qsTr("Copied") : qsTr("Copy details")
                                textFormat: Text.PlainText
                                color: Theme.textSecondary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall + 1
                                font.weight: Theme.fontWeightMedium
                                font.hintingPreference: Font.PreferNoHinting
                                anchors.verticalCenter: parent.verticalCenter
                            }
                        }

                        MouseArea {
                            id: copyDetailsMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: copyDetailsBtn.trigger()
                        }
                    }

                    Rectangle {
                        id: waitBtn
                        objectName: "pageProblemWaitButton"
                        visible: problemRoot.kind === "hang"
                        activeFocusOnTab: true
                        onActiveFocusChanged: if (activeFocus) viewport.showAction(this)
                        Layout.preferredWidth: waitLabel.implicitWidth + 18
                        Layout.preferredHeight: 26
                        radius: Theme.radiusButton
                        color: waitMouse.pressed
                            ? Theme.fillPressed
                            : (waitMouse.containsMouse ? Theme.fillButtonHover : Theme.fillHover)
                        border.width: activeFocus ? 1.5 : 1
                        border.color: activeFocus ? Theme.focusRing : Theme.stroke

                        function trigger() {
                            if (problemRoot.interactive && problemRoot.webView)
                                problemRoot.webView.waitForUnresponsivePage()
                        }

                        Keys.onReturnPressed: trigger()
                        Keys.onEnterPressed: trigger()

                        Text {
                            id: waitLabel
                            anchors.centerIn: parent
                            text: qsTr("Wait")
                            textFormat: Text.PlainText
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: waitMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: waitBtn.trigger()
                        }
                    }

                    Item { visible: actions.columns > 1; Layout.fillWidth: true }

                    Rectangle {
                        id: reloadBtn
                        objectName: "pageProblemReloadButton"
                        activeFocusOnTab: true
                        onActiveFocusChanged: if (activeFocus) viewport.showAction(this)
                        Layout.preferredWidth: reloadRow.implicitWidth + 20
                        Layout.preferredHeight: 26
                        radius: Theme.radiusButton
                        color: reloadMouse.pressed
                            ? Theme.withA(Theme.workspaceAccent, 0.30)
                            : (reloadMouse.containsMouse ? Theme.withA(Theme.workspaceAccent, 0.24) : Theme.withA(Theme.workspaceAccent, 0.16))
                        border.width: activeFocus ? 1.5 : 1
                        border.color: activeFocus ? Theme.focusRing : Theme.withA(Theme.workspaceAccent, 0.45)

                        function trigger() {
                            if (problemRoot.interactive && problemRoot.webView)
                                problemRoot.webView.reloadAfterProblem()
                        }

                        Keys.onReturnPressed: trigger()
                        Keys.onEnterPressed: trigger()

                        Row {
                            id: reloadRow
                            anchors.centerIn: parent
                            spacing: 5

                            WonderIcon {
                                name: "refresh"
                                opticalSize: 13
                                color: Theme.textPrimary
                                anchors.verticalCenter: parent.verticalCenter
                            }

                            Text {
                                text: qsTr("Reload")
                                textFormat: Text.PlainText
                                color: Theme.textPrimary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall + 1
                                font.weight: Theme.fontWeightSemiBold
                                font.hintingPreference: Font.PreferNoHinting
                                anchors.verticalCenter: parent.verticalCenter
                            }
                        }

                        MouseArea {
                            id: reloadMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: reloadBtn.trigger()
                        }
                    }
                }

                WelcomeButton {
                    objectName: "pageProblemReportButton"
                    Layout.fillWidth: true
                    visible: problemRoot.crashed
                    enabled: problemRoot.interactive && problemRoot.showing
                    text: qsTr("Report a problem")
                    Accessible.description: ToolTip.text
                    ToolTip.text: qsTr("Review a short summary on GitHub before posting.")
                    ToolTip.delay: Motion.tabHoverOpenDelay
                    ToolTip.visible: hovered && visible
                    onActiveFocusChanged: if (activeFocus) viewport.showAction(this)
                    onClicked: {
                        if (problemRoot.tabManager && problemRoot.crashed)
                            problemRoot.tabManager.openProblemReport(BuildInfo.reportProblemUrl(problemRoot.webView.crashLogId(), true))
                    }
                }
            }
        }
    }
}
