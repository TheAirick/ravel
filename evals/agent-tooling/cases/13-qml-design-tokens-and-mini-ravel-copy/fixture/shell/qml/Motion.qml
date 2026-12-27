pragma Singleton
import QtQuick

QtObject {
    property bool reducedMotion: false
    readonly property int quick: reducedMotion ? 0 : 140
}
