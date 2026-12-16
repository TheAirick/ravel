import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// RAV-56: calm per-pane notice for a page whose renderer crashed, was ended for its memory use,
// or stopped answering. A soft scrim hides the stale last frame (lighter for a hang, since the
// page may still come back) and a small frosted card offers Reload (and Wait for a hang).
Item {
    id: problemRoot

    property Item webView: null
    property real cornerRadius: Theme.radiusControl
    property bool interactive: true

    readonly property bool crashed: Boolean(webView && webView.crashed)
    readonly property bool forMemory: Boolean(webView && webView.crashedForMemory)
    readonly property bool hung: Boolean(webView && webView.unresponsive && !crashed)
    readonly property bool showing: crashed || hung
    readonly property string kind: crashed ? (forMemory ? "memory" : "crash") : (hung ? "hang" : "")

    readonly property string titleText: kind === "memory"
        ? qsTr("This page used too much memory")
        : (kind === "crash" ? qsTr("This page crashed") : qsTr("This page isn’t responding"))
    readonly property string bodyText: kind === "memory"
        ? qsTr("Ravel stopped it to keep everything else running. Reload to try again.")
        : (kind === "crash"
            ? qsTr("Something went wrong while showing it. Reload to bring it back.")
            : qsTr("It may be busy. Wait a little longer, or reload it. Other tabs from this site may need a reload too."))

    visible: showing || fadeAnim.running
    opacity: showing ? 1.0 : 0.0
    z: 6

    Behavior on opacity {
        enabled: Motion.scale > 0
        NumberAnimation {
            id: fadeAnim
            duration: problemRoot.showing ? Motion.quick : Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: problemRoot.showing ? Motion.easeOutCurve : Motion.easeInCurve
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
        anchors.centerIn: parent
        width: Math.min(320, Math.max(220, problemRoot.width - 48))
        height: contentCol.implicitHeight + 28
        scale: problemRoot.showing ? 1.0 : 0.97

        Behavior on scale {
            enabled: Motion.scale > 0
            NumberAnimation {
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        SoftShadow {
            anchors.fill: parent
            radius: Theme.radiusControl
            blurSigma: 14.0
            spread: 28.0
            offsetY: 8.0
            active: problemRoot.visible
        }

        // Frost the page under the card. Not the window's popoverBackdropSource: that layer
        // contains this card, and sampling your own ancestor recurses on the GPU path. The web
        // view is a sibling of this card in the pane, so it is a safe source; the offsets map the
        // card into its coordinates.
        FrostedBackdrop {
            objectName: "pageProblemFrost"
            anchors.fill: parent
            sourceItem: (problemRoot.webView && problemRoot.webView.visible) ? problemRoot.webView : null
            active: problemRoot.visible
            sourceOffsetX: problemRoot.webView ? problemRoot.mapToItem(problemRoot.webView, card.x, card.y).x : 0
            sourceOffsetY: problemRoot.webView ? problemRoot.mapToItem(problemRoot.webView, card.x, card.y).y : 0
            radius: Theme.radiusControl
            borderWidth: Theme.borderWidth
        }

        ColumnLayout {
            id: contentCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 14
            spacing: 8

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

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4
                spacing: 6

                Item { Layout.fillWidth: true }

                Rectangle {
                    id: waitBtn
                    objectName: "pageProblemWaitButton"
                    visible: problemRoot.kind === "hang"
                    activeFocusOnTab: true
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

                Rectangle {
                    id: reloadBtn
                    objectName: "pageProblemReloadButton"
                    activeFocusOnTab: true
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
        }
    }
}
