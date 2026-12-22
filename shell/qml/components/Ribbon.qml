import QtQuick
import Ravel.Shell

// RAV-182, RAV-201: the ribbon of the welcome's ending. It sweeps through the window once and lands on
// `mark` as the Ravel icon. Nothing is drawn before run() or after stop().
RibbonItem {
    id: driver

    property bool dark: Theme.dark

    // Every ribbon colour lives here. Dark to bright, taken from the locked icon's own greys.
    readonly property var look: dark
        ? { greys: ["#24272E", "#4C4F57", "#7C8088", "#A3A7AF", "#C2C5CB", "#D9DBE0", "#ECEEF0", "#FAFAFB"], shadow: "#000000", strength: .60, dim: 1 }
        : { greys: ["#22252C", "#363941", "#4F535C", "#6A6E77", "#868A94", "#9CA1AA", "#B1B5BD", "#C8CBD1"], shadow: "#1A1C22", strength: .34, dim: .80 }

    icon: "qrc:/qt/qml/Ravel/Shell/icons/ravel.svg"
    greys: look.greys
    shadowColor: look.shadow
    markDim: look.dim

    // Only once the first frame has shown that there is a graphics card. Ready before the run, so its
    // first frames don't wait for the card's programs.
    Loader {
        anchors.fill: parent
        active: driver.graphics === RibbonItem.Card && driver.ready
        sourceComponent: Item {
            RibbonLayer {
                anchors.fill: parent
                ribbon: driver
                part: RibbonLayer.Shadow
                opacity: driver.look.strength
                layer.enabled: true
                layer.smooth: true
                layer.textureSize: Qt.size(Math.max(1, Math.round(width / 2.5)), Math.max(1, Math.round(height / 2.5)))
            }
            ShaderEffectSource {
                id: heights
                width: driver.width
                height: driver.height
                visible: false
                smooth: false
                textureSize: Qt.size(Math.max(1, Math.round(width)), Math.max(1, Math.round(height)))
                sourceItem: RibbonLayer {
                    width: driver.width
                    height: driver.height
                    ribbon: driver
                    part: RibbonLayer.Heights
                }
            }
            RibbonLayer {
                anchors.fill: parent
                ribbon: driver
                part: RibbonLayer.Satin
                heights: heights
            }
        }
    }
}
