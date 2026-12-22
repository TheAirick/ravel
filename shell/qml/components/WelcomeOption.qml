import QtQuick
import QtQuick.Templates as T
import Ravel.Shell

// RAV-182: one of several choices, of which one is taken. Its siblings are the other choices: Tab stops
// once at the group, and the arrow keys move and choose, as in any group of radio buttons.
T.AbstractButton {
    id: option

    property bool chosen: false
    property bool tabStop: chosen
    property real ringRadius: 8
    property real ringGap: 2
    readonly property bool welcomeOption: true

    signal picked()  // by click, Space or the arrow keys
    signal advance() // Enter goes on to the next step

    function move(by) {
        var all = []
        for (var i = 0; i < parent.children.length; ++i) {
            var c = parent.children[i]
            if (c.welcomeOption && c.visible && c.enabled)
                all.push(c)
        }
        var next = all[(all.indexOf(option) + by + all.length) % all.length]
        next.forceActiveFocus(Qt.TabFocusReason)
        next.picked()
    }

    focusPolicy: tabStop ? Qt.StrongFocus : Qt.ClickFocus
    onClicked: picked()
    HoverHandler { cursorShape: Qt.PointingHandCursor }
    Keys.onRightPressed: move(1)
    Keys.onDownPressed: move(1)
    Keys.onLeftPressed: move(-1)
    Keys.onUpPressed: move(-1)
    Keys.onReturnPressed: event => { if (!event.isAutoRepeat) advance() }
    Keys.onEnterPressed: event => { if (!event.isAutoRepeat) advance() }
    Accessible.role: Accessible.RadioButton
    Accessible.name: text
    Accessible.checkable: true
    Accessible.checked: chosen
    Accessible.onPressAction: click()

    background: Rectangle {
        radius: option.ringRadius
        color: Theme.inkA(option.chosen ? .15 : option.hovered ? .10 : .06)
        border.width: option.chosen ? 1.5 : 1
        border.color: Theme.inkA(option.chosen ? .62 : .10)
        Behavior on color { ColorAnimation { duration: Motion.fade(120) } }
    }
    Rectangle {
        visible: option.visualFocus
        z: 1
        anchors.fill: option.background
        anchors.margins: -option.ringGap - 2
        radius: option.ringRadius + option.ringGap + 2
        color: "transparent"
        border.width: 2
        border.color: Theme.inkA(.8)
    }
}
