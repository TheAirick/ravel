import QtQuick
import Ravel.Shell

// Shared side-by-side multi-favicon row for unloaded Stacks and Split tiles (RAV-43 §3.9).
// Defaults match EssentialTile pixel-for-pixel; FolderTile passes tighter pitch clamps & divider=true for splits.
Item {
    id: root

    property var favicons: []
    property int memberCount: 2
    property bool divider: false
    property var activeStates: []
    property int pitchMin2: 24
    property int pitchMax2: 33
    property int pitchMin3: 20
    property int pitchMax3: 26

    readonly property int slotCount: memberCount <= 2 ? 2 : 3
    readonly property real pitch: memberCount <= 2
        ? Math.max(pitchMin2, Math.min(pitchMax2, width * 0.36))
        : Math.max(pitchMin3, Math.min(pitchMax3, width * 0.28))
    readonly property real span: (slotCount - 1) * pitch
    readonly property real startCenterX: (width - span) * 0.5

    Repeater {
        model: root.slotCount

        delegate: Item {
            id: favSlot
            required property int index
            readonly property bool isOverflowChip: !root.divider && root.memberCount >= 4 && index === 2
            readonly property string favSrc: (!isOverflowChip && root.favicons && index < root.favicons.length)
                ? String(root.favicons[index] || "")
                : ""
            readonly property real slotOpacity: {
                if (!root.divider || !root.activeStates || index >= root.activeStates.length)
                    return 1.0
                return Boolean(root.activeStates[index]) ? 1.0 : 0.72
            }

            x: Math.round(root.startCenterX + index * root.pitch - width * 0.5)
            y: Math.round((root.height - height) * 0.5)
            width: isOverflowChip ? 20 : Theme.favicon
            height: Theme.favicon
            opacity: slotOpacity

            Image {
                id: memberFavImg
                anchors.fill: parent
                visible: !favSlot.isOverflowChip && status === Image.Ready
                source: favSlot.favSrc
                asynchronous: true
                cache: false
                smooth: true
                sourceSize: Qt.size(32, 32)
                fillMode: Image.PreserveAspectFit
            }

            Rectangle {
                anchors.fill: parent
                radius: 4
                color: Theme.inkA(0.14)
                visible: !favSlot.isOverflowChip && memberFavImg.status !== Image.Ready

                Text {
                    anchors.centerIn: parent
                    text: String(favSlot.index + 1)
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: 9
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                }
            }

            Text {
                visible: favSlot.isOverflowChip
                anchors.centerIn: parent
                text: "+" + (root.memberCount - 2)
                color: Theme.inkA(0.60)
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }
        }
    }

    // 1x12 px hairline dividers between split panes (RAV-43 §3.3)
    Repeater {
        model: root.divider ? Math.max(0, root.slotCount - 1) : 0

        delegate: Rectangle {
            required property int index
            x: Math.round(root.startCenterX + (index + 0.5) * root.pitch)
            y: Math.round((root.height - height) * 0.5)
            width: 1
            height: 12
            color: Theme.inkA(0.18)
        }
    }
}
