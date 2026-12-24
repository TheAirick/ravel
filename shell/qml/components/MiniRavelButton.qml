import QtQuick
import QtQuick.Controls
import Ravel.Shell

// How many Mini Ravels are open; a click opens their list (RAV-305). In the sidebar's bottom strip and
// in a Mini Ravel's top bar.
Rectangle {
    id: button

    property var miniRavels: null
    property bool inMiniRavel: false
    property int currentId: -1 // the Mini Ravel it is in, if that one is in the list
    readonly property int count: miniRavels ? miniRavels.count : 0
    readonly property alias list: listPopup
    readonly property bool hovered: mouse.containsMouse

    height: Theme.utilityBtn
    radius: Theme.radiusButton
    color: mouse.pressed ? Theme.fillPressed
        : ((mouse.containsMouse || listPopup.isOpen) ? Theme.fillButtonHover : "transparent")

    activeFocusOnTab: visible
    border.width: activeFocus ? 1 : 0
    border.color: Theme.workspaceAccent
    Keys.onReturnPressed: toggle()
    Keys.onEnterPressed: toggle()
    Keys.onSpacePressed: toggle()
    Keys.onDownPressed: listPopup.openAt(button, true)
    Accessible.role: Accessible.Button
    Accessible.name: qsTr("Mini Ravel, %1 open").arg(count)
    Accessible.onPressAction: button.toggle()

    function toggle() {
        if (listPopup.isOpen)
            listPopup.close()
        else
            listPopup.openAt(button, true)
    }

    Row {
        anchors.centerIn: parent
        spacing: 3

        WonderIcon {
            name: IconSet.miniRavel
            opticalSize: 13
            color: (mouse.containsMouse || listPopup.isOpen) ? Theme.iconPrimary : Theme.iconSecondary
            anchors.verticalCenter: parent.verticalCenter
        }

        Text {
            objectName: "miniRavelCount"
            text: button.count
            color: (mouse.containsMouse || listPopup.isOpen) ? Theme.textPrimary : Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: 11
            font.weight: Theme.fontWeightSemiBold
            font.features: ({ "tnum": 1 })
            font.hintingPreference: Font.PreferNoHinting
            anchors.verticalCenter: parent.verticalCenter
        }
    }

    ToolTip.visible: mouse.containsMouse && !listPopup.isOpen
    ToolTip.delay: 450
    ToolTip.text: qsTr("Mini Ravel") + " \u00B7 " + qsTr("%1 open").arg(count)

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        // The popup closes on a press outside it, so remember what the press found.
        property bool wasOpen: false
        onPressed: wasOpen = listPopup.isOpen
        onClicked: {
            if (wasOpen)
                listPopup.close()
            else
                listPopup.openAt(button)
        }
    }

    MiniRavelList {
        id: listPopup
        objectName: "miniRavelList"
        miniRavels: button.miniRavels
        inMiniRavel: button.inMiniRavel
        currentId: button.currentId
    }
}
