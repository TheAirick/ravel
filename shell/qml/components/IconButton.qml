import QtQuick
import Ravel.Shell

Item {
    id: control

    property string iconName: ""
    property string secondaryIconName: ""
    property int iconOpticalSize: 16
    property bool showSecondary: false
    property string tooltipText: ""
    property int buttonRadius: Theme.radiusButton
    property color activeGlyphColor: Theme.iconPrimary
    property color hoverFillColor: Theme.fillButtonHover
    property color pressedFillColor: Theme.fillPressed
    property color hoverGlyphColor: activeGlyphColor

    default property alias iconContent: customIconSlot.data

    signal clicked()

    implicitWidth: Theme.utilityBtn
    implicitHeight: Theme.utilityBtn
    width: implicitWidth
    height: implicitHeight

    readonly property bool hovered: mouseArea.containsMouse && control.enabled
    readonly property bool pressed: mouseArea.pressed && control.enabled
    readonly property color resolvedIconColor: !control.enabled
        ? Theme.iconDisabled
        : (control.hovered ? control.hoverGlyphColor : control.activeGlyphColor)
    readonly property bool hasCustomIcon: customIconSlot.children.length > 0
    readonly property bool useWonderIcon: !hasCustomIcon && control.iconName.length > 0

    Rectangle {
        id: bg
        anchors.fill: parent
        radius: control.buttonRadius
        color: control.pressed
            ? control.pressedFillColor
            : (control.hovered ? control.hoverFillColor : "transparent")
        scale: control.pressed ? 0.96 : 1.0

        Behavior on color {
            ColorAnimation {
                duration: control.hovered ? Motion.hoverIn : Motion.hoverOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        Behavior on scale {
            ScaleAnimator {
                duration: control.pressed ? Motion.pressDown : Motion.pressUp
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        Item {
            id: customIconSlot
            anchors.centerIn: parent
            width: control.iconOpticalSize
            height: control.iconOpticalSize
            visible: control.hasCustomIcon
        }

        Loader {
            id: primaryIconLoader
            anchors.centerIn: parent
            active: control.useWonderIcon
            sourceComponent: Component {
                WonderIcon {
                    name: control.iconName
                    opticalSize: control.iconOpticalSize
                    color: control.resolvedIconColor
                    opacity: control.secondaryIconName.length > 0 && control.showSecondary ? 0.0 : 1.0

                    Behavior on opacity {
                        OpacityAnimator {
                            duration: Motion.iconFadeOut
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.easeOutCurve
                        }
                    }
                }
            }
        }

        Loader {
            id: secondaryIconLoader
            anchors.centerIn: parent
            active: control.useWonderIcon && control.secondaryIconName.length > 0
            sourceComponent: Component {
                WonderIcon {
                    name: control.secondaryIconName
                    opticalSize: control.iconOpticalSize
                    color: control.resolvedIconColor
                    opacity: control.showSecondary ? 1.0 : 0.0

                    Behavior on opacity {
                        OpacityAnimator {
                            duration: Motion.iconFadeIn
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.easeOutCurve
                        }
                    }
                }
            }
        }
    }

    MouseArea {
        id: mouseArea
        anchors.fill: parent
        hoverEnabled: true
        enabled: control.enabled
        cursorShape: control.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: control.clicked()
    }
}
