import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Info / warning / danger banner at the top of Settings content (§2.5 & §2.7).
Rectangle {
    id: banner

    property string variant: "info" // "info" | "warning" | "danger"
    property string text: ""
    property string actionLabel: ""
    property string secondaryActionLabel: ""

    signal actionClicked()
    signal secondaryActionClicked()

    readonly property color accentTone: variant === "danger"
        ? Theme.danger
        : (variant === "warning" ? Theme.settingsWarningTone : Theme.workspaceAccent)

    // The words on the button. What is behind them stands out least on a card, with the pointer on the button.
    readonly property color wordTone: variant === "warning" ? Theme.settingsWarningText
        : Theme.readable(accentTone, Theme.over(Theme.withA(accentTone, 0.24),
            Theme.over(color, Theme.over(Theme.settingsCardFill, Theme.settingsPageBg))))

    implicitHeight: Math.max(38, bannerRow.implicitHeight + 18)
    height: implicitHeight
    radius: 10
    color: variant === "danger"
        ? Theme.settingsDangerFill
        : (variant === "warning" ? Theme.settingsWarningFill : Theme.settingsInfoFill)
    border.width: 1
    border.color: variant === "danger"
        ? Theme.settingsDangerStroke
        : (variant === "warning" ? Theme.settingsWarningStroke : Theme.settingsInfoStroke)

    RowLayout {
        id: bannerRow
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        anchors.leftMargin: 12
        anchors.rightMargin: 10
        spacing: 10

        Rectangle {
            width: 7
            height: 7
            radius: 3.5
            color: banner.accentTone
            Layout.alignment: Qt.AlignVCenter
        }

        Text {
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignVCenter
            text: banner.text
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
            wrapMode: Text.WordWrap
            textFormat: Text.PlainText
        }

        Rectangle {
            objectName: "settingsBannerPrimaryButton"
            visible: banner.actionLabel.length > 0
            Layout.preferredWidth: primaryBtnTxt.implicitWidth + 16
            Layout.preferredHeight: 24
            Layout.alignment: Qt.AlignVCenter
            radius: 6
            color: primaryMouse.containsMouse
                ? Theme.withA(banner.accentTone, 0.24)
                : Theme.withA(banner.accentTone, 0.14)

            Text {
                id: primaryBtnTxt
                anchors.centerIn: parent
                text: banner.actionLabel
                color: banner.wordTone
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }

            MouseArea {
                id: primaryMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: banner.actionClicked()
            }
        }

        Rectangle {
            objectName: "settingsBannerSecondaryButton"
            visible: banner.secondaryActionLabel.length > 0
            Layout.preferredWidth: secondaryBtnTxt.implicitWidth + 16
            Layout.preferredHeight: 24
            Layout.alignment: Qt.AlignVCenter
            radius: 6
            color: secondaryMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted

            Text {
                id: secondaryBtnTxt
                anchors.centerIn: parent
                text: banner.secondaryActionLabel
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
            }

            MouseArea {
                id: secondaryMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: banner.secondaryActionClicked()
            }
        }
    }
}
