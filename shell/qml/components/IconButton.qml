import QtQuick
import Ravel.Shell

Item {
    id: control

    property string glyph: ""
    property string secondaryGlyph: ""
    property bool showSecondary: false
    property string tooltipText: ""
    property int glyphSize: Theme.favicon
    property int buttonRadius: Theme.radiusButton
    property color activeGlyphColor: Theme.iconPrimary
    property color hoverFillColor: Theme.fillButtonHover
    property color pressedFillColor: Theme.fillPressed
    property color hoverGlyphColor: activeGlyphColor

    signal clicked()

    implicitWidth: Theme.utilityBtn
    implicitHeight: Theme.utilityBtn
    width: implicitWidth
    height: implicitHeight

    readonly property bool hovered: mouseArea.containsMouse && control.enabled
    readonly property bool pressed: mouseArea.pressed && control.enabled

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

        Text {
            id: primaryLabel
            anchors.centerIn: parent
            text: control.glyph
            color: !control.enabled
                ? Theme.iconDisabled
                : (control.hovered ? control.hoverGlyphColor : control.activeGlyphColor)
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
            visible: control.secondaryGlyph.length > 0
            text: control.secondaryGlyph
            color: !control.enabled
                ? Theme.iconDisabled
                : (control.hovered ? control.hoverGlyphColor : control.activeGlyphColor)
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
