import QtQuick
import Ravel.Shell
import "WelcomeTracks.js" as Tracks

// RAV-201: the welcome ribbon, ready to use. Give it the box the words need, tell it which step to go
// to, and it keeps clear of the words, moves like a train, rests, and ends as the Ravel icon.
// Nothing is drawn while it rests, while its window is out of sight, or with reduced motion (one still
// picture per step instead).
Item {
    id: root

    required property rect words            // the free space it must stay out of
    property bool dark: true
    property bool reducedMotion: false
    property url icon: "qrc:/qt/qml/Ravel/Shell/icons/ravel.svg"

    readonly property alias driver: driver
    readonly property int step: driver.step
    readonly property bool stillsOnly: driver.stillsOnly
    readonly property rect mark: Tracks.markRect(width, height) // where the icon lands

    signal landed()

    function enter() { driver.enter(); }
    function goTo(step: int, quick: bool) { driver.goTo(step, quick); }
    function showAt(step: int) { driver.showAt(step); }
    function settle() { driver.settle(); }

    // Every ribbon colour lives here. Dark to bright, taken from the locked icon's own greys.
    readonly property var look: dark
        ? { greys: ["#24272E", "#4C4F57", "#7C8088", "#A3A7AF", "#C2C5CB", "#D9DBE0", "#ECEEF0", "#FAFAFB"], shadow: "#000000", strength: .60, dim: 1 }
        : { greys: ["#22252C", "#363941", "#4F535C", "#6A6E77", "#868A94", "#9CA1AA", "#B1B5BD", "#C8CBD1"], shadow: "#1A1C22", strength: .34, dim: .80 }
    readonly property var space: Tracks.area(width, height, words)

    RibbonItem {
        id: driver
        anchors.fill: parent
        figures: root.width > 0 && root.height > 0 ? Tracks.figures(root.space) : []
        halfWidth: Tracks.halfWidth(root.width)
        gap: Tracks.gap(root.width)
        endingSoft: Tracks.endingSoft(root.space)
        mark: root.mark
        icon: root.icon
        greys: root.look.greys
        shadowColor: root.look.shadow
        shadowStrength: root.look.strength
        markDim: root.look.dim
        reducedMotion: root.reducedMotion
        onLanded: root.landed()
    }

    // Only once the first frame has shown that there is a graphics card, so the window never waits.
    Loader {
        anchors.fill: parent
        active: driver.graphics === RibbonItem.Card && driver.state !== RibbonItem.Waiting
        sourceComponent: Item {
            RibbonLayer {
                anchors.fill: parent
                ribbon: driver
                part: RibbonLayer.Shadow
                visible: driver.shadows > 0
                opacity: root.look.strength * driver.shadows
                layer.enabled: visible
                layer.smooth: true
                layer.textureSize: Qt.size(Math.max(1, Math.round(width / 2.5)), Math.max(1, Math.round(height / 2.5)))
            }
            Loader {
                id: heights
                active: driver.shadows > 0
                sourceComponent: ShaderEffectSource {
                    width: root.width
                    height: root.height
                    visible: false
                    smooth: false
                    textureSize: Qt.size(Math.max(1, Math.round(width)), Math.max(1, Math.round(height)))
                    sourceItem: RibbonLayer {
                        width: root.width
                        height: root.height
                        ribbon: driver
                        part: RibbonLayer.Heights
                    }
                }
            }
            RibbonLayer {
                anchors.fill: parent
                ribbon: driver
                part: RibbonLayer.Satin
                heights: heights.item
            }
        }
    }
}
