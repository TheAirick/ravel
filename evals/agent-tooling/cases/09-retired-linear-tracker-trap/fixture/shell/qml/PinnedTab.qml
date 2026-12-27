import QtQuick

Item {
    required property string title
    signal closeRequested()
    signal duplicateRequested()

    TapHandler {
        acceptedButtons: Qt.MiddleButton
        onTapped: parent.duplicateRequested()
    }
}
