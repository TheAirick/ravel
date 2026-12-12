pragma Singleton
import QtQuick

QtObject {
    // Color tokens (Tier-1 dotfiles/theme sync hooks in Phase 1)
    readonly property color background: "#111318"
    readonly property color surface: "#171A21"
    readonly property color surfaceElevated: "#1E222B"
    readonly property color surfaceHover: "#262C38"
    readonly property color border: "#2A303C"
    readonly property color textPrimary: "#ECEFF4"
    readonly property color textSecondary: "#9AA5B4"
    readonly property color textDisabled: "#5C6675"
    readonly property color accent: "#7AA2F7"

    // Spacing scale
    readonly property int spaceXs: 4
    readonly property int spaceSm: 8
    readonly property int spaceMd: 16
    readonly property int spaceLg: 24
    readonly property int spaceXl: 32

    // Radii
    readonly property int radiusSm: 6
    readonly property int radiusMd: 10
    readonly property int radiusLg: 14

    // Typography
    readonly property int fontSizeSm: 12
    readonly property int fontSizeMd: 14
    readonly property int fontSizeLg: 16

    // Layout geometry
    readonly property int windowDefaultWidth: 1280
    readonly property int windowDefaultHeight: 800
    readonly property int windowMinWidth: 720
    readonly property int windowMinHeight: 480
    readonly property int topBarHeight: 46
    readonly property int rowHeight: 32
    readonly property int urlBarHeight: 30
    readonly property int navButtonSize: 30
    readonly property int loadingBarHeight: 2
    readonly property int borderWidth: 1
}
