import QtQuick
import QtQuick.Window
import Ravel.Shell

// RAV-201: a screen for looking at the welcome ribbon by itself (ravel-shell --ribbon-test). Nobody
// reaches it from Ravel. The words and the browser are stand-ins, there to show the space they need.
Window {
    id: screen

    width: 1280
    height: 800
    minimumWidth: 640
    minimumHeight: 720
    title: "Welcome ribbon test"
    color: welcome.canvas

    property bool plain: false         // only the ribbon, for comparing pictures
    property bool startMoving: true
    property bool light: false
    property bool calm: false
    readonly property alias welcome: welcome
    readonly property alias ribbon: welcome.ribbon
    readonly property RibbonItem driver: welcome.ribbon.driver // Qt 6.8 allows no alias this deep

    readonly property color ink: light ? "#15171c" : "#f1f2f4"
    readonly property color soft: light ? "#a0000000" : "#a8ffffff"
    readonly property bool narrow: width < 1080

    Component.onCompleted: if (startMoving) welcome.enter()

    // ---- the browser waiting underneath ----
    Item {
        anchors.fill: parent
        visible: welcome.phase === "opening" || welcome.phase === "done"
        Rectangle {
            width: 308
            height: parent.height
            color: screen.light ? "#F3F2F5" : "#1E1D22"
            Column {
                x: 9
                y: 58
                spacing: 9
                Repeater {
                    model: 7
                    Rectangle { required property int index; width: 290; height: 28; radius: 8; color: screen.ink; opacity: index ? .05 : .11 }
                }
            }
        }
        Rectangle {
            x: 314
            y: 6
            width: parent.width - 320
            height: parent.height - 12
            radius: 10
            color: screen.light ? "#ffffff" : "#111318"
            border.width: 1
            border.color: screen.light ? "#14000000" : "#14ffffff"
            Image {
                id: home
                x: Math.round((parent.width - 64) / 2)
                y: Math.round(parent.height * .47 - 88)
                width: 64
                height: 64
                visible: welcome.phase === "done" // until then the travelling icon is on its way here
                source: welcome.ribbon.icon
                sourceSize: Qt.size(128, 128)
                mipmap: true
            }
            Rectangle {
                anchors.horizontalCenter: parent.horizontalCenter
                y: home.y + 88
                width: Math.min(560, parent.width - 48)
                height: 48
                radius: 12
                color: screen.ink
                opacity: .07
            }
        }
    }

    WelcomeRibbon {
        id: welcome
        anchors.fill: parent
        dark: !screen.light
        reducedMotion: screen.calm
        words: screen.narrow ? Qt.rect(Math.max(14, width / 2 - 270), height - 500, Math.min(width - 28, 540), 446)
                             : Qt.rect(Math.round(width / 2 - 234), Math.round(height / 2 - 235), 468, 470)
        home: Qt.rect(314 + home.x, 6 + home.y, 64, 64)
    }

    // ---- where the words go ----
    Item {
        x: welcome.words.x
        y: welcome.words.y
        width: welcome.words.width
        height: welcome.words.height
        visible: !screen.plain && welcome.phase === "steps"
        Column {
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width
            spacing: 14
            Text {
                width: parent.width
                text: ["Welcome to Ravel", "Make it yours", "Bring your bookmarks?", "Find anything with one shortcut", "Use AI with Ravel?"][Math.min(welcome.ribbon.step, 4)]
                color: screen.ink
                wrapMode: Text.WordWrap
                font.pixelSize: welcome.ribbon.step ? 34 : 56
                font.weight: Font.DemiBold
                font.letterSpacing: -1
            }
            Text {
                width: parent.width
                color: screen.soft
                wrapMode: Text.WordWrap
                font.pixelSize: 15
                text: "A stand-in for the words. Right or Enter: next. Left: back. S: skip setup. R: again.\nM: reduced motion. L: light or dark. Q: close."
            }
        }
        Row {
            anchors.bottom: parent.bottom
            spacing: 8
            Repeater {
                model: ["Back", "Next", "Skip setup"]
                Rectangle {
                    id: button
                    required property int index
                    required property string modelData
                    width: label.implicitWidth + 32
                    height: 34
                    radius: 8
                    color: index === 1 ? screen.ink : "transparent"
                    Text { id: label; anchors.centerIn: parent; text: button.modelData; color: button.index === 1 ? welcome.canvas : screen.soft; font.weight: Font.Medium }
                    TapHandler { onTapped: button.index === 0 ? screen.back() : button.index === 1 ? screen.next() : welcome.end(true) }
                }
            }
        }
    }

    Text {
        x: 12
        y: parent.height - 24
        visible: !screen.plain
        color: screen.soft
        font.pixelSize: 11
        text: ["waiting", "still", "moving", "drifting"][screen.driver.state] + " · "
            + ["finding out", "graphics card", "no graphics card: still pictures"][screen.driver.graphics] + " · "
            + ["everything on", "no drift or shadows", "simpler while moving", "still pictures"][screen.driver.detail]
    }

    function next() {
        if (welcome.phase !== "steps")
            welcome.finish();
        else if (welcome.ribbon.step >= 4)
            welcome.end(false);
        else
            welcome.goTo(welcome.ribbon.step + 1);
    }
    function back() {
        if (welcome.phase === "steps" && welcome.ribbon.step > 0)
            welcome.goTo(welcome.ribbon.step - 1);
    }

    Item {
        focus: true
        Keys.onPressed: event => {
            if (event.isAutoRepeat)
                return;
            switch (event.key) {
            case Qt.Key_Right: case Qt.Key_Return: case Qt.Key_Enter: case Qt.Key_Space: screen.next(); break;
            case Qt.Key_Left: screen.back(); break;
            case Qt.Key_S: welcome.end(true); break;
            case Qt.Key_R: welcome.enter(); break;
            case Qt.Key_M: screen.calm = !screen.calm; break;
            case Qt.Key_L: screen.light = !screen.light; break;
            case Qt.Key_Q: case Qt.Key_Escape: screen.close(); break;
            }
        }
    }
}
