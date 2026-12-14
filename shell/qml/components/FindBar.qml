import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Sleek floating frosted Find-in-Page capsule anchored top-right inside the active web pane (RAV-35).
Item {
    id: findBar

    property var tabManager: null
    property Item backdropSourceItem: null
    property bool open: false
    property string query: ""
    property int matchIndex: tabManager ? tabManager.activeFindMatchIndex : -1
    property int matchCount: tabManager ? tabManager.activeFindMatchCount : 0
    property int trackedTabId: -1

    readonly property bool hasQuery: query.length > 0
    readonly property bool noMatches: hasQuery && matchCount === 0
    readonly property string matchCounterText: {
        if (!hasQuery)
            return ""
        if (matchCount <= 0)
            return qsTr("No matches")
        var displayIdx = Math.max(1, Math.min(matchCount, matchIndex + 1))
        return displayIdx + " / " + matchCount
    }

    signal closed()

    function openFind() {
        trackedTabId = tabManager ? tabManager.activeTabId : -1
        open = true
        if (findInput.text !== query)
            findInput.text = query
        if (query.length > 0 && tabManager)
            tabManager.findInActivePage(query, false)
        Qt.callLater(function() {
            if (findBar.open) {
                findInput.forceActiveFocus()
                findInput.selectAll()
            }
        })
    }

    function closeFindForTab(targetTabId, restoreFocus) {
        if (!open)
            return
        open = false
        if (tabManager) {
            if (targetTabId >= 0)
                tabManager.endFindInTab(targetTabId)
            else
                tabManager.endFindInActivePage()
        }
        if (restoreFocus !== false && tabManager)
            tabManager.focusActiveWebView()
        closed()
    }

    function closeFind(restoreFocus) {
        closeFindForTab(trackedTabId, restoreFocus)
    }

    function findNext() {
        if (!open || !tabManager || query.length === 0)
            return
        tabManager.findNextInActivePage()
    }

    function findPrevious() {
        if (!open || !tabManager || query.length === 0)
            return
        tabManager.findPreviousInActivePage()
    }

    function setQueryText(nextQuery) {
        var str = String(nextQuery || "")
        if (findInput.text !== str)
            findInput.text = str
        if (query !== str) {
            query = str
            if (tabManager) {
                if (str.length > 0)
                    tabManager.findInActivePage(str, false)
                else
                    tabManager.endFindInActivePage()
            }
        }
    }

    Connections {
        target: findBar.tabManager
        function onActiveTabChanged() {
            if (!findBar.open)
                return
            var nextId = findBar.tabManager ? findBar.tabManager.activeTabId : -1
            if (nextId !== findBar.trackedTabId) {
                var oldTabId = findBar.trackedTabId
                findBar.trackedTabId = nextId
                findBar.closeFindForTab(oldTabId, false)
            }
        }
    }

    width: Math.min(340, parent ? Math.max(240, parent.width - 24) : 340)
    height: 38
    visible: open || fadeAnim.running
    opacity: open ? 1.0 : 0.0
    scale: open ? 1.0 : 0.97
    transformOrigin: Item.TopRight
    z: 65

    Behavior on opacity {
        NumberAnimation {
            id: fadeAnim
            duration: findBar.open ? Motion.quick : Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: findBar.open ? Motion.easeOutCurve : Motion.easeInCurve
        }
    }

    Behavior on scale {
        enabled: !Motion.reducedMotion
        NumberAnimation {
            duration: findBar.open ? Motion.quick : Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: findBar.open ? Motion.easeOutCurve : Motion.easeInCurve
        }
    }

    SoftShadow {
        objectName: "findBarSoftShadow"
        anchors.fill: parent
        radius: Theme.radiusControl + 2
        blurSigma: 12.0
        spread: 26.0
        offsetY: 6.0
        active: findBar.visible && findBar.opacity > 0.01
    }

    FrostedBackdrop {
        id: findBackdrop
        objectName: "findBarFrostedBackdrop"
        anchors.fill: parent
        sourceItem: findBar.backdropSourceItem
        active: findBar.visible && findBar.opacity > 0.01
        sourceOffsetX: findBar.x
        sourceOffsetY: findBar.y
        radius: Theme.radiusControl + 2
        borderWidth: Theme.borderWidth
    }

    Rectangle {
        anchors.fill: parent
        radius: Theme.radiusControl + 2
        color: Qt.rgba(Theme.popover.r, Theme.popover.g, Theme.popover.b, Theme.darkMode ? 0.82 : 0.90)
        border.width: Theme.borderWidth
        border.color: findInput.activeFocus ? Theme.focusRing : Theme.popoverStroke
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 10
        anchors.rightMargin: 6
        spacing: 5

        WonderIcon {
            name: "search"
            opticalSize: 18
            color: Theme.iconSecondary
            Layout.alignment: Qt.AlignVCenter
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            Text {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                visible: findInput.text.length === 0
                text: qsTr("Find in page\u2026")
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightRegular
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideRight
            }

            TextInput {
                id: findInput
                objectName: "findBarInput"
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                color: Theme.textPrimary
                selectionColor: Theme.withA(Theme.workspaceAccent, 0.35)
                selectedTextColor: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightRegular
                font.hintingPreference: Font.PreferNoHinting
                clip: true

                onTextChanged: {
                    if (findBar.query !== text) {
                        findBar.query = text
                        if (findBar.open && findBar.tabManager) {
                            if (text.length > 0)
                                findBar.tabManager.findInActivePage(text, false)
                            else
                                findBar.tabManager.endFindInActivePage()
                        }
                    }
                }

                Keys.onEscapePressed: function(event) {
                    findBar.closeFind(true)
                    event.accepted = true
                }

                Keys.onPressed: function(event) {
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_F3) {
                        if (event.modifiers & Qt.ShiftModifier)
                            findBar.findPrevious()
                        else
                            findBar.findNext()
                        event.accepted = true
                    }
                }
            }
        }

        // Tabular-numeral match counter
        Text {
            id: matchCounterLabel
            objectName: "findBarMatchCount"
            visible: findBar.hasQuery
            text: findBar.matchCounterText
            color: findBar.noMatches ? Theme.danger : Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.weight: Theme.fontWeightMedium
            font.features: ({ "tnum": 1 })
            font.hintingPreference: Font.PreferNoHinting
            Layout.alignment: Qt.AlignVCenter
            Layout.leftMargin: 2
            Layout.rightMargin: 2
        }

        // Hairline separator
        Rectangle {
            Layout.preferredWidth: 1
            Layout.preferredHeight: 16
            Layout.alignment: Qt.AlignVCenter
            color: Theme.stroke
        }

        // Previous match
        Rectangle {
            id: prevBtn
            objectName: "findBarPrevButton"
            Layout.preferredWidth: 24
            Layout.preferredHeight: 24
            Layout.alignment: Qt.AlignVCenter
            radius: Theme.radiusClose + 1
            color: (prevMouse.containsMouse && findBar.matchCount > 0) ? Theme.fillButtonHover : "transparent"

            WonderIcon {
                anchors.centerIn: parent
                name: "chevron-down"
                opticalSize: 16
                rotation: 180
                color: findBar.matchCount > 0
                    ? (prevMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary)
                    : Theme.textDisabled
            }

            MouseArea {
                id: prevMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: findBar.matchCount > 0
                cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                onClicked: findBar.findPrevious()
            }
        }

        // Next match
        Rectangle {
            id: nextBtn
            objectName: "findBarNextButton"
            Layout.preferredWidth: 24
            Layout.preferredHeight: 24
            Layout.alignment: Qt.AlignVCenter
            radius: Theme.radiusClose + 1
            color: (nextMouse.containsMouse && findBar.matchCount > 0) ? Theme.fillButtonHover : "transparent"

            WonderIcon {
                anchors.centerIn: parent
                name: "chevron-down"
                opticalSize: 16
                color: findBar.matchCount > 0
                    ? (nextMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary)
                    : Theme.textDisabled
            }

            MouseArea {
                id: nextMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: findBar.matchCount > 0
                cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                onClicked: findBar.findNext()
            }
        }

        // Close button
        Rectangle {
            id: closeBtn
            objectName: "findBarCloseButton"
            Layout.preferredWidth: 24
            Layout.preferredHeight: 24
            Layout.alignment: Qt.AlignVCenter
            radius: Theme.radiusClose + 1
            color: closeMouse.containsMouse ? Theme.fillButtonHover : "transparent"

            WonderIcon {
                anchors.centerIn: parent
                name: "close"
                opticalSize: 16
                color: closeMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
            }

            MouseArea {
                id: closeMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: findBar.closeFind(true)
            }
        }
    }
}
