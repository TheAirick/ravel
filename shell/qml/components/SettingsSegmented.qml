import QtQuick
import Ravel.Shell

// Segmented control with animated sliding thumb & automatic dropdown fallback when narrow (§2.3 & §2.5).
Item {
    id: segRoot

    property var model: [] // [{value, label}]
    property var currentValue: ""
    property string placeholderText: qsTr("Select\u2026")
    property real availableWidth: (parent && parent.availableWidth !== undefined)
        ? parent.availableWidth
        : (parent ? parent.width : 320)
    property Item clampContainer: null
    property bool forceDropdown: false

    signal activated(var value)

    function activate(val) {
        activated(val)
    }

    // RAV-53 §4.1: one pop on the selected thumb after it slides (1 -> 1.04 -> 1 on Motion.popCurve),
    // so picking a Bounce level shows that level right away. Nothing under Reduced/Off or Bounce None.
    function pop() {
        thumbPop.stop()
        thumb.scale = 1.0
        if (Motion.reducedMotion || !Motion.bounceOvershoots)
            return
        thumbPop.start()
    }

    readonly property int selectedIndex: {
        if (!model)
            return -1
        for (var i = 0; i < model.length; ++i) {
            if (String(model[i].value) === String(currentValue))
                return i
        }
        return -1
    }

    // Measure natural horizontal width needed by all segments
    readonly property real naturalWidth: Math.max(40, measureRow.implicitWidth + 4)
    readonly property bool degradedToDropdown: forceDropdown
        || (availableWidth > 0 && naturalWidth > availableWidth)

    implicitWidth: degradedToDropdown
        ? Math.min(availableWidth > 0 ? availableWidth : 220, fallbackDropdown.implicitWidth)
        : naturalWidth
    implicitHeight: degradedToDropdown ? Theme.settingsDropdownH : Theme.settingsSegH
    width: availableWidth > 0 ? Math.min(availableWidth, implicitWidth) : implicitWidth
    height: implicitHeight

    // Hidden measurement row so naturalWidth is always known even while degraded
    Row {
        id: measureRow
        visible: false
        spacing: 2
        Repeater {
            model: segRoot.model
            delegate: Text {
                required property var modelData
                leftPadding: 11
                rightPadding: 11
                text: String(modelData.label || "")
                textFormat: Text.PlainText
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightMedium
            }
        }
    }

    // Segmented track (shown when space allows)
    Rectangle {
        id: track
        visible: !segRoot.degradedToDropdown
        anchors.fill: parent
        radius: Theme.settingsControlRadius
        color: Theme.inkA(0.055)
        border.width: 1
        border.color: Theme.settingsControlRim
        activeFocusOnTab: segRoot.enabled && visible

        // Focus ring (2 px, offset 2)
        Rectangle {
            visible: track.activeFocus
            anchors.fill: parent
            anchors.margins: -3
            radius: Theme.settingsControlRadius + 3
            color: "transparent"
            border.width: 2
            border.color: Theme.focusRing
        }

        Keys.onLeftPressed: {
            if (!segRoot.model || segRoot.model.length === 0)
                return
            var prev = Math.max(0, segRoot.selectedIndex - 1)
            segRoot.activated(segRoot.model[prev].value)
        }
        Keys.onRightPressed: {
            if (!segRoot.model || segRoot.model.length === 0)
                return
            var next = Math.min(segRoot.model.length - 1, segRoot.selectedIndex + 1)
            segRoot.activated(segRoot.model[next].value)
        }

        // Animated active thumb
        Rectangle {
            id: thumb
            visible: segRoot.selectedIndex >= 0 && segRepeater.count > segRoot.selectedIndex
            readonly property Item targetSeg: (segRoot.selectedIndex >= 0 && segRoot.selectedIndex < segRepeater.count)
                ? segRepeater.itemAt(segRoot.selectedIndex)
                : null
            x: targetSeg ? (segRow.x + targetSeg.x) : 2
            y: 2
            width: targetSeg ? targetSeg.width : 0
            height: Math.max(0, track.height - 4)
            radius: 5
            color: Theme.inkA(0.14)

            // 0 1 2 black α0.30 drop under the selected segment.
            Rectangle {
                z: -1
                x: 0
                y: 1
                width: parent.width
                height: parent.height
                radius: parent.radius
                color: Qt.rgba(0, 0, 0, Theme.dark ? 0.30 : 0.12)
                opacity: 0.6
            }

            Behavior on x {
                NumberAnimation {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
            }
            Behavior on width {
                NumberAnimation {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
            }

            SequentialAnimation {
                id: thumbPop
                objectName: "settingsSegmentedThumbPop"
                PauseAnimation { duration: Motion.quick }
                ScaleAnimator {
                    target: thumb
                    from: 1.0
                    to: 1.04
                    duration: Motion.fast
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
                ScaleAnimator {
                    target: thumb
                    from: 1.04
                    to: 1.0
                    duration: Motion.iconPop
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.popCurve
                }
            }
        }

        Row {
            id: segRow
            x: 2
            y: 2
            height: track.height - 4
            spacing: 2

            Repeater {
                id: segRepeater
                model: segRoot.model

                delegate: Rectangle {
                    id: segBtn
                    required property var modelData
                    required property int index
                    readonly property bool isSelected: index === segRoot.selectedIndex

                    width: segLabel.implicitWidth + 22
                    height: segRow.height
                    radius: 5
                    color: (!isSelected && segMouse.containsMouse) ? Theme.fillHover : "transparent"

                    Text {
                        id: segLabel
                        anchors.centerIn: parent
                        text: String(segBtn.modelData.label || "")
                        textFormat: Text.PlainText
                        color: segBtn.isSelected ? Theme.textPrimary : Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: segMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: segRoot.enabled
                        cursorShape: Qt.PointingHandCursor
                        onClicked: segRoot.activated(segBtn.modelData.value)
                    }
                }
            }
        }
    }

    // Automatic dropdown degradation when narrow / split pane (§2.3)
    SettingsDropdown {
        id: fallbackDropdown
        visible: segRoot.degradedToDropdown
        anchors.fill: parent
        enabled: segRoot.enabled
        model: segRoot.model
        currentValue: segRoot.currentValue
        placeholderText: segRoot.placeholderText
        clampContainer: segRoot.clampContainer
        minButtonWidth: Math.min(160, Math.max(100, segRoot.availableWidth))
        maxButtonWidth: Math.max(120, segRoot.availableWidth)
        onActivated: function(v) {
            segRoot.activated(v)
        }
    }
}
