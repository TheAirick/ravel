import QtQuick
import Ravel.Shell

Item {
    id: control

    property string glyph: ""
    property string secondaryGlyph: ""
    property string iconName: ""
    property string secondaryIconName: ""
    property int iconOpticalSize: 16
    property bool showSecondary: false
    property string tooltipText: ""
    property int glyphSize: Theme.favicon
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

        WonderIcon {
            id: primaryIcon
            anchors.centerIn: parent
            visible: control.useWonderIcon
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

        WonderIcon {
            id: secondaryIcon
            anchors.centerIn: parent
            visible: control.useWonderIcon && control.secondaryIconName.length > 0
            name: control.secondaryIconName
            opticalSize: control.iconOpticalSize
            color: control.resolvedIconColor
            opacity: control.secondaryIconName.length > 0 && control.showSecondary ? 1.0 : 0.0

            Behavior on opacity {
                OpacityAnimator {
                    duration: Motion.iconFadeIn
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
        }

        Text {
            id: primaryLabel
            anchors.centerIn: parent
            visible: !control.hasCustomIcon && !control.useWonderIcon && control.glyph.length > 0
            text: control.glyph
            color: control.resolvedIconColor
            font.family: Theme.fontFamily
            font.pixelSize: control.glyphSize
            font.hintingPreference: Font.PreferNoHinting
            opacity: control.secondaryGlyph.length > 0 && control.showSecondary ? 0.0 : 1.0

            Behavior on opacity {
                OpacityAnimator {
                    duration: Motion.ms(120)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
        }

        Text {
            id: secondaryLabel
            anchors.centerIn: parent
            visible: !control.hasCustomIcon && !control.useWonderIcon && control.secondaryGlyph.length > 0
            text: control.secondaryGlyph
            color: control.resolvedIconColor
            font.family: Theme.fontFamily
            font.pixelSize: control.glyphSize
            font.hintingPreference: Font.PreferNoHinting
            opacity: control.secondaryGlyph.length > 0 && control.showSecondary ? 1.0 : 0.0

            Behavior on opacity {
                OpacityAnimator {
                    duration: Motion.ms(120)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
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
