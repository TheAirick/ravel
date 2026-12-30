import QtQuick
import Ravel.Shell

// RAV-108: Pixel-identical, read-only tab row for SpacePagerPage transitions.
// Draws the exact same geometry, typography, favicon/letter fallback, active pill insets,
// stack cluster, audio badge, and active close glyph as TabRow.qml, without interactive
// MouseAreas, HoverHandlers, PressSprings, animations, or eager Shapes.
Item {
    id: row

    property int tabId: -1
    property string title: ""
    property string faviconSource: ""
    property int depth: 0
    property bool isActive: false
    property bool forceActive: false
    property bool useForcedActive: false
    property bool isLoaded: true
    property bool canUnload: true
    property bool isLoading: false
    property bool agentActive: false
    property bool agentPaused: false
    property bool leftForUser: false
    property bool isAudible: false
    property bool isMuted: false
    property bool isPinned: false
    property bool isPeek: false
    property bool isDraft: false
    property bool isStack: false
    property int stackCount: 0
    property var stackFavicons: []
    property real archiveSoonFraction: 0.0
    property bool pooled: false

    readonly property int pillLeftInset: depth > 0 ? Math.round(14 + (depth - 1) * Theme.indentStep) : 0
    readonly property int pillRightInset: depth > 0 ? 6 : 0
    readonly property real pillX: pillLeftInset
    readonly property real pillWidth: Math.max(0, width - pillLeftInset - pillRightInset)
    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property bool effectiveActive: row.useForcedActive ? row.forceActive : (row.isActive || row.forceActive)
    readonly property bool showClose: RavelConfig.showCloseOnActive && row.effectiveActive
    readonly property bool unloadActionActive: !row.isStack && row.isLoaded && row.canUnload
        && RavelConfig.closeButtonBehavior === "unload-then-close"
    readonly property bool showStackChip: row.isStack && row.stackCount > 1
    readonly property bool showAudio: !row.isStack && (row.isAudible || row.isMuted)
    readonly property bool showLeftForYou: RavelConfig.automationEnabled && !row.isStack && row.leftForUser
    readonly property bool archiveSoon: !row.isPinned && !row.effectiveActive && row.archiveSoonFraction > 0.0
    readonly property int faviconX: depth > 0
        ? Math.round(pillLeftInset + Theme.rowPadL)
        : Math.round(Theme.rowPadL)
    readonly property int stackClusterWidth: {
        if (!isStack)
            return Theme.favicon
        var count = Math.min(3, Math.max(2, stackFavicons ? stackFavicons.length : 2))
        return Theme.favicon + (count - 1) * 10
    }
    readonly property real trailingInset: {
        var reserve = 0
        if (showClose || showStackChip)
            reserve += Theme.closeBtnSize + 4
        if (showAudio)
            reserve += Theme.closeBtnSize + 4
        if (showLeftForYou)
            reserve += Theme.closeBtnSize + 4
        return reserve
    }

    height: isPeek ? Math.max(24, Theme.rowH - 3) : Theme.rowH
    visible: !pooled
    opacity: pooled ? 0.0 : 1.0

    ListView.onPooled: row.pooled = true
    ListView.onReused: row.pooled = false

    // Single favicon (16x16 logical, 32x32 HiDPI sourceSize, letter fallback when not ready)
    Item {
        visible: !row.isStack
        CaptureBadge {
            tabId: row.tabId
            anchors.bottom: parent.bottom
            anchors.right: parent.right
        }
        x: row.faviconX
        width: Theme.favicon
        height: Theme.favicon
        anchors.verticalCenter: parent.verticalCenter
        opacity: row.isDraft ? 0.55 : (!row.isLoaded ? 0.55 : (row.archiveSoon ? 0.60 : 1.0))

        Image {
            id: faviconImage
            anchors.fill: parent
            source: row.faviconSource
            asynchronous: true
            cache: false
            smooth: true
            sourceSize: Qt.size(32, 32)
            fillMode: Image.PreserveAspectFit
            visible: status === Image.Ready
        }

        Rectangle {
            anchors.fill: parent
            radius: Theme.radiusClose - 1
            color: Theme.fillMuted
            visible: faviconImage.status !== Image.Ready

            Text {
                anchors.centerIn: parent
                textFormat: Text.PlainText
                text: row.isLoading
                    ? "\u2022"
                    : (row.title.length > 0 ? row.title.charAt(0).toUpperCase() : "R")
                color: row.isLoaded ? Theme.textSecondary : Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall - 1
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }
        }

        Loader {
            active: RavelConfig.automationEnabled && row.agentActive
            width: 6
            height: 6
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.rightMargin: -2
            anchors.topMargin: -2
            sourceComponent: Rectangle {
                radius: 3
                color: Qt.tint(Theme.workspaceAccent, "#3838BDF8")
                opacity: row.agentPaused ? 0.50 : 0.95
            }
        }
    }

    // Stacked Pinned favicon cluster (lazy-loaded only for stack rows)
    Loader {
        active: row.isStack
        x: row.faviconX
        width: row.stackClusterWidth
        height: Theme.favicon + 3
        anchors.verticalCenter: parent.verticalCenter
        sourceComponent: Item {
            Repeater {
                model: Math.min(3, Math.max(2, row.stackFavicons ? row.stackFavicons.length : 2))

                delegate: Rectangle {
                    id: clusterChip
                    required property int index
                    readonly property string src: (row.stackFavicons && index < row.stackFavicons.length)
                        ? String(row.stackFavicons[index] || "")
                        : ""

                    x: index * 10
                    anchors.verticalCenter: parent.verticalCenter
                    width: Theme.favicon + 2
                    height: Theme.favicon + 2
                    radius: 5
                    color: row.effectiveActive ? Theme.tabActiveFill : Theme.glass
                    border.width: 1.5
                    border.color: row.effectiveActive ? Theme.tabActiveBorder : Theme.glass
                    z: index

                    Image {
                        id: cImg
                        anchors.fill: parent
                        anchors.margins: 1
                        source: clusterChip.src
                        asynchronous: true
                        cache: false
                        smooth: true
                        sourceSize: Qt.size(32, 32)
                        fillMode: Image.PreserveAspectFit
                        visible: status === Image.Ready
                    }

                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: 1
                        radius: 3
                        color: Theme.fillMuted
                        visible: cImg.status !== Image.Ready

                        Text {
                            anchors.centerIn: parent
                            text: String(clusterChip.index + 1)
                            color: Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }
                }
            }
        }
    }

    // Peek-child "/" prefix (lazy-loaded only for peek rows)
    Loader {
        id: peekSlashLoader
        active: row.isPeek
        x: row.faviconX + row.stackClusterWidth + 8
        anchors.verticalCenter: parent.verticalCenter
        sourceComponent: Text {
            text: "/"
            color: Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontBody
            font.weight: Theme.fontWeightRegular
            font.hintingPreference: Font.PreferNoHinting
        }
    }

    // Single-line title matching FadeText.qml geometry and right-edge fade / clip
    Item {
        id: titleHost
        readonly property real availableWidth: Math.max(0, width - row.trailingInset)
        readonly property bool overflowing: width > 1 && titleLabel.implicitWidth > availableWidth + 0.5
        readonly property bool useShaderFade: overflowing && !row.isSoftwareRenderer

        x: row.isPeek
            ? Math.round(peekSlashLoader.x + (peekSlashLoader.item ? peekSlashLoader.item.implicitWidth : 5) + 5)
            : Math.round(row.faviconX + row.stackClusterWidth + Theme.iconTextGap)
        width: Math.max(0, row.width - x - Theme.rowPadL - row.pillRightInset)
        height: parent.height

        Item {
            x: 0
            y: 0
            width: row.isSoftwareRenderer ? titleHost.availableWidth : titleHost.width
            height: titleHost.height
            clip: row.isSoftwareRenderer && titleHost.overflowing

            layer.enabled: titleHost.useShaderFade
            layer.smooth: true
            layer.effect: titleFadeEffect

            Text {
                id: titleLabel
                x: 0
                anchors.verticalCenter: parent.verticalCenter
                text: row.title.length > 0 ? row.title : qsTr("New Tab")
                color: row.isDraft
                    ? Theme.inkA(0.60)
                    : (row.effectiveActive
                        ? (row.isLoaded ? Theme.textActive : Theme.textSecondary)
                        : (!row.isLoaded
                            ? Theme.inkA(Theme.dark ? 0.50 : 0.48)
                            : (row.archiveSoon
                                ? Theme.inkA(0.55)
                                : (row.isPinned ? Theme.textPrimary : Theme.textRow))))
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideNone
                wrapMode: Text.NoWrap
                textFormat: Text.PlainText
            }
        }
    }

    Component {
        id: titleFadeEffect
        ShaderEffect {
            property real fadeEnd: titleHost.width > 0.5
                ? Math.max(0.0, Math.min(1.0, (titleHost.width - row.trailingInset) / titleHost.width))
                : 1.0
            property real fadeStart: titleHost.width > 0.5
                ? Math.max(0.0, Math.min(fadeEnd, (titleHost.width - row.trailingInset - Theme.fadeW) / titleHost.width))
                : 1.0
            fragmentShader: "qrc:/ravel/shaders/fade_right.frag.qsb"
        }
    }

    // Stacked Pinned count chip (lazy-loaded only for stack rows)
    Loader {
        active: row.showStackChip
        anchors.right: parent.right
        anchors.rightMargin: row.pillRightInset + 8
        anchors.verticalCenter: parent.verticalCenter
        sourceComponent: Text {
            text: String(row.stackCount)
            color: Theme.inkA(0.45)
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.weight: Theme.fontWeightSemiBold
            font.hintingPreference: Font.PreferNoHinting
        }
    }

    // "Left for you" marker (RAV-146): read-only mirror of TabRow marker, hidden when automation is off.
    Loader {
        active: row.showLeftForYou
        width: Theme.closeBtnSize - 2
        height: Theme.closeBtnSize - 2
        anchors.right: parent.right
        anchors.rightMargin: row.pillRightInset + Theme.closeBtnInset
            + (row.showClose ? (Theme.closeBtnSize + 2) : 0)
            + (row.showAudio ? (Theme.closeBtnSize + 2) : 0)
        anchors.verticalCenter: parent.verticalCenter
        sourceComponent: Rectangle {
            radius: Theme.menuChipRadius
            color: Theme.popoutTileFill
            border.width: Theme.borderWidth
            border.color: Theme.popoutTileStroke

            WonderIcon {
                anchors.centerIn: parent
                name: IconSet.leftForYou
                opticalSize: 12
                animateColor: false
                color: Theme.iconSecondary
            }
        }
    }

    // Audio / mute indicator (lazy-loaded only for audible/muted rows)
    Loader {
        active: row.showAudio
        width: Theme.closeBtnSize
        height: Theme.closeBtnSize
        anchors.right: parent.right
        anchors.rightMargin: row.pillRightInset + (row.showClose ? (Theme.closeBtnInset + Theme.closeBtnSize + 2) : Theme.closeBtnInset)
        anchors.verticalCenter: parent.verticalCenter
        sourceComponent: Item {
            WonderIcon {
                anchors.centerIn: parent
                name: "sound"
                part: "body"
                opticalSize: 16
                animateColor: false
                color: Theme.inkA(0.58)
            }
            WonderIcon {
                anchors.centerIn: parent
                name: "sound"
                part: row.isMuted ? "cross" : "waves"
                opticalSize: 16
                animateColor: false
                color: row.isMuted ? Theme.inkA(0.65) : Theme.inkA(0.58)
            }
        }
    }

    // Active close button (lazy-loaded only when showCloseOnActive && isActive)
    Loader {
        active: row.showClose && !row.showStackChip
        width: Theme.closeBtnSize
        height: Theme.closeBtnSize
        anchors.right: parent.right
        anchors.rightMargin: row.pillRightInset + Theme.closeBtnInset
        anchors.verticalCenter: parent.verticalCenter
        sourceComponent: Item {
            WonderIcon {
                objectName: "pagerCloseGlyph"
                anchors.centerIn: parent
                name: row.unloadActionActive ? "minus" : "close"
                opticalSize: 16
                animateColor: false
                color: Theme.inkA(0.72)
            }
        }
    }
}
