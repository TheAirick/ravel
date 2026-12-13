import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes
import Ravel.Shell

// Responsive category navigation (§2.2 & §2.3):
// - "wide"   (>= 820): 208 px labelled rail + 1 px right divider
// - "medium" (600-819): 56 px icon rail with hover tooltips + 1 px right divider
// - "narrow" (< 600): horizontal flickable pill bar (height 32)
Item {
    id: railRoot

    property string layoutMode: "wide" // "wide" | "medium" | "narrow"
    property string currentSection: "appearance"
    property var categories: [
        { id: "appearance", label: qsTr("Appearance & Glass"), shortLabel: qsTr("Appearance") },
        { id: "tabs",       label: qsTr("Tabs & Folders"),     shortLabel: qsTr("Tabs") },
        { id: "media",      label: qsTr("Media & Mini Ravel"), shortLabel: qsTr("Media") },
        { id: "fallback",   label: qsTr("Fallback Browser"),   shortLabel: qsTr("Fallback") },
        { id: "shortcuts",  label: qsTr("Shortcuts"),          shortLabel: qsTr("Shortcuts") }
    ]

    signal sectionSelected(string sectionId)

    readonly property bool isHorizontal: layoutMode === "narrow"

    implicitWidth: layoutMode === "wide" ? 208 : (layoutMode === "medium" ? 56 : 0)
    implicitHeight: isHorizontal ? 36 : 0

    // Inline vector category glyph (16x16, stroke 1.5, RoundCap)
    component CategoryGlyph: Item {
        id: glyph
        property string kind: "appearance"
        property color color: Theme.iconMuted
        width: 16
        height: 16

        // Half-filled circle for Appearance
        Shape {
            visible: glyph.kind === "appearance"
            anchors.fill: parent
            ShapePath {
                strokeWidth: 1.5
                strokeColor: glyph.color
                fillColor: "transparent"
                PathAngleArc { centerX: 8; centerY: 8; radiusX: 5.8; radiusY: 5.8; startAngle: 0; sweepAngle: 360 }
            }
            ShapePath {
                strokeWidth: 0
                strokeColor: "transparent"
                fillColor: glyph.color
                startX: 8; startY: 2.4
                PathAngleArc { centerX: 8; centerY: 8; radiusX: 5.6; radiusY: 5.6; startAngle: -90; sweepAngle: 180 }
                PathLine { x: 8; y: 2.4 }
            }
        }

        // Stacked lines for Tabs
        Shape {
            visible: glyph.kind === "tabs"
            anchors.fill: parent
            ShapePath {
                strokeWidth: 1.5; strokeColor: glyph.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
                startX: 2.5; startY: 4.0; PathLine { x: 13.5; y: 4.0 }
            }
            ShapePath {
                strokeWidth: 1.5; strokeColor: glyph.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
                startX: 2.5; startY: 8.0; PathLine { x: 13.5; y: 8.0 }
            }
            ShapePath {
                strokeWidth: 1.5; strokeColor: glyph.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
                startX: 2.5; startY: 12.0; PathLine { x: 10.0; y: 12.0 }
            }
        }

        // Play triangle for Media
        Shape {
            visible: glyph.kind === "media"
            anchors.fill: parent
            ShapePath {
                strokeWidth: 1.5; strokeColor: glyph.color; fillColor: "transparent"
                joinStyle: ShapePath.RoundJoin; capStyle: ShapePath.RoundCap
                startX: 5.0; startY: 3.4
                PathLine { x: 12.6; y: 8.0 }
                PathLine { x: 5.0; y: 12.6 }
                PathLine { x: 5.0; y: 3.4 }
            }
        }

        // External arrow for Fallback
        Shape {
            visible: glyph.kind === "fallback"
            anchors.fill: parent
            ShapePath {
                strokeWidth: 1.5; strokeColor: glyph.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
                startX: 4.0; startY: 12.0; PathLine { x: 12.0; y: 4.0 }
            }
            ShapePath {
                strokeWidth: 1.5; strokeColor: glyph.color; fillColor: "transparent"
                joinStyle: ShapePath.RoundJoin; capStyle: ShapePath.RoundCap
                startX: 6.5; startY: 4.0
                PathLine { x: 12.0; y: 4.0 }
                PathLine { x: 12.0; y: 9.5 }
            }
        }

        // Command-like key frame for Shortcuts
        Shape {
            visible: glyph.kind === "shortcuts"
            anchors.fill: parent
            ShapePath {
                strokeWidth: 1.5; strokeColor: glyph.color; fillColor: "transparent"
                joinStyle: ShapePath.RoundJoin
                startX: 3.2; startY: 3.2
                PathLine { x: 12.8; y: 3.2 }
                PathLine { x: 12.8; y: 12.8 }
                PathLine { x: 3.2; y: 12.8 }
                PathLine { x: 3.2; y: 3.2 }
            }
            ShapePath {
                strokeWidth: 1.5; strokeColor: glyph.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
                startX: 6.0; startY: 8.0; PathLine { x: 10.0; y: 8.0 }
            }
        }
    }

    // Wide & Medium vertical rail
    Item {
        visible: !railRoot.isHorizontal
        anchors.fill: parent

        Column {
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.topMargin: Theme.settingsPagePadTop - 6
            anchors.leftMargin: railRoot.layoutMode === "wide" ? 12 : 8
            anchors.rightMargin: railRoot.layoutMode === "wide" ? 12 : 8
            spacing: 4

            Repeater {
                model: railRoot.categories

                delegate: Rectangle {
                    id: railBtn
                    objectName: "settingsRailItem_" + modelData.id
                    required property var modelData
                    readonly property bool selected: railRoot.currentSection === modelData.id

                    width: parent.width
                    height: Theme.settingsRailItemH
                    radius: Theme.radiusRow
                    color: selected
                        ? Theme.settingsRailSelFill
                        : (railMouse.containsMouse ? Theme.settingsRailHover : "transparent")
                    border.width: railBtn.activeFocus ? 2 : 0
                    border.color: Theme.focusRing
                    activeFocusOnTab: true

                    Keys.onSpacePressed: railRoot.sectionSelected(railBtn.modelData.id)
                    Keys.onReturnPressed: railRoot.sectionSelected(railBtn.modelData.id)

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: railRoot.layoutMode === "wide" ? 10 : 0
                        anchors.rightMargin: railRoot.layoutMode === "wide" ? 10 : 0
                        spacing: 9

                        CategoryGlyph {
                            Layout.alignment: railRoot.layoutMode === "wide" ? Qt.AlignVCenter : Qt.AlignCenter
                            kind: railBtn.modelData.id
                            color: railBtn.selected
                                ? Theme.workspaceAccent
                                : (railMouse.containsMouse ? Theme.iconPrimary : Theme.iconMuted)
                        }

                        Text {
                            visible: railRoot.layoutMode === "wide"
                            Layout.fillWidth: true
                            Layout.alignment: Qt.AlignVCenter
                            text: railBtn.modelData.shortLabel
                            color: railBtn.selected ? Theme.textActive : Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontBody
                            font.weight: railBtn.selected ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                        }
                    }

                    ToolTip.visible: railRoot.layoutMode === "medium" && railMouse.containsMouse
                    ToolTip.delay: 350
                    ToolTip.text: railBtn.modelData.label

                    MouseArea {
                        id: railMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: railRoot.sectionSelected(railBtn.modelData.id)
                    }
                }
            }
        }

        // 1 px right divider
        Rectangle {
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.right: parent.right
            width: 1
            color: Theme.inkA(0.06)
        }
    }

    // Narrow (< 600 px) horizontal flickable pill bar
    Flickable {
        id: pillFlick
        objectName: "settingsNarrowPillBar"
        visible: railRoot.isHorizontal
        anchors.fill: parent
        contentWidth: pillRow.implicitWidth + 4
        contentHeight: height
        flickableDirection: Flickable.HorizontalFlick
        boundsBehavior: Flickable.StopAtBounds
        clip: true

        Row {
            id: pillRow
            anchors.verticalCenter: parent.verticalCenter
            spacing: 6

            Repeater {
                model: railRoot.categories

                delegate: Rectangle {
                    id: pillBtn
                    objectName: "settingsPillItem_" + modelData.id
                    required property var modelData
                    readonly property bool selected: railRoot.currentSection === modelData.id

                    implicitWidth: pillInner.implicitWidth + 18
                    width: implicitWidth
                    height: 30
                    radius: 15
                    color: selected
                        ? Theme.settingsRailSelFill
                        : (pillMouse.containsMouse ? Theme.fillHover : Theme.fillMuted)
                    border.width: pillBtn.activeFocus ? 2 : (selected ? 1 : 0)
                    border.color: pillBtn.activeFocus ? Theme.focusRing : Theme.withA(Theme.workspaceAccent, 0.30)
                    activeFocusOnTab: true

                    Keys.onSpacePressed: railRoot.sectionSelected(pillBtn.modelData.id)
                    Keys.onReturnPressed: railRoot.sectionSelected(pillBtn.modelData.id)

                    Row {
                        id: pillInner
                        anchors.centerIn: parent
                        spacing: 6

                        CategoryGlyph {
                            anchors.verticalCenter: parent.verticalCenter
                            kind: pillBtn.modelData.id
                            color: pillBtn.selected ? Theme.workspaceAccent : Theme.iconMuted
                        }

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: pillBtn.modelData.shortLabel
                            color: pillBtn.selected ? Theme.textActive : Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.weight: pillBtn.selected ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }

                    MouseArea {
                        id: pillMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: railRoot.sectionSelected(pillBtn.modelData.id)
                    }
                }
            }
        }
    }
}
