import QtQuick
import QtQuick.Controls
import Ravel.Shell

// The list of a web page's <select> (and the suggestions of an <input list>), drawn by Ravel.
// The engine asks for it through RavelWebViewItem.selectDropdown and keeps that select open, and
// every other select of the tab refused, until the view gets an answer: chooseSelectDropdownItem(id)
// for a choice (the page sets the value and fires input and change) or dismissSelectDropdown().
// Every way this popup closes sends exactly one answer.
//
// A select's list takes the keyboard (arrows, Home/End, Page Up/Down, Enter or Space to choose,
// Escape to close, typing a letter jumps to an option). An <input list>'s suggestions leave the
// keyboard with the page, which moves the highlight itself and sends the rows again.
Popup {
    id: popup

    // The RavelWebViewItem whose page asked; set by openFor().
    property Item view: null
    property var rows: []
    property string kind: "select"
    property string requestId: ""
    property int highlightedIndex: -1
    property Item backdropSourceItem: null
    property Item _resolvedBackdropSource: null
    // Where the select sits, in the overlay's coordinates (for tests and placement).
    property rect anchorRect: Qt.rect(0, 0, 0, 0)
    property bool placedAbove: false
    property bool _answered: false
    property string _typeAhead: ""
    // The widest row as measured for this request; a refresh of the same request keeps it.
    property real _measuredWidth: 0
    // For tests: how long showing or refreshing the last request took (ms), how many requests
    // arrived while the previous list was still fading out, and a longer fade-out (ms, -1: the
    // theme's) so a test can click during it.
    property int lastOpenMs: 0
    property int openedDuringExit: 0
    property int exitDurationOverride: -1

    readonly property bool isDataList: kind === "datalist"
    readonly property int rowCount: rows ? rows.length : 0
    readonly property int optionRowHeight: Theme.rowHeight
    readonly property int groupRowHeight: Math.max(20, Theme.rowHeight - 6)
    readonly property int separatorRowHeight: 9
    readonly property int maximumVisibleRows: 12
    readonly property int minimumCardWidth: 140
    readonly property int maximumCardWidth: 480
    readonly property int edgeMargin: 6
    // Rows measured for the card's width; a longer list is as wide as its first rows need.
    readonly property int measuredRowLimit: 500

    // The value the user chose, for tests: the id sent, or -1 for no choice.
    property int lastAnswer: -2

    popupType: Popup.Item
    modal: false
    focus: !isDataList
    padding: 4
    margins: edgeMargin
    clip: false
    // Escape is handled with the other keys below, so the page gets the keyboard back.
    closePolicy: Popup.CloseOnPressOutside
    z: 103

    Component.onDestruction: {
        popup.enter = null
        popup.exit = null
        popup._answer(-1)
    }

    // The view went away without being hidden first: its request went with it.
    onViewChanged: {
        if (!view && visible)
            closeQuietly()
    }

    function rowIsChoosable(index) {
        if (index < 0 || index >= rowCount)
            return false
        var row = rows[index]
        if (!row)
            return false
        if (row.type === "suggestion")
            return true
        return row.type === "option" && !Boolean(row.disabled)
    }

    function rowHeightAt(index) {
        var row = rows[index]
        if (!row)
            return optionRowHeight
        if (row.type === "separator")
            return separatorRowHeight
        if (row.type === "group")
            return groupRowHeight
        return optionRowHeight
    }

    function contentHeightFor(list) {
        var h = 0
        var shown = 0
        for (var i = 0; i < list.length && shown < maximumVisibleRows; ++i) {
            var row = list[i]
            h += row && row.type === "separator" ? separatorRowHeight
                : (row && row.type === "group" ? groupRowHeight : optionRowHeight)
            if (row && (row.type === "option" || row.type === "suggestion"))
                ++shown
        }
        return Math.max(optionRowHeight, h)
    }

    function selectedIndexIn(list) {
        for (var i = 0; i < list.length; ++i) {
            var row = list[i]
            if (row && ((row.type === "option" && Boolean(row.selected)) || (row.type === "suggestion" && Boolean(row.highlighted))))
                return i
        }
        return -1
    }

    function indexOfId(list, id) {
        for (var i = 0; i < list.length; ++i) {
            var row = list[i]
            if (row && (row.type === "option" || row.type === "suggestion") && Number(row.id) === id)
                return i
        }
        return -1
    }

    // Sends the one answer for the request this popup shows.
    function _answer(itemId) {
        if (_answered)
            return
        _answered = true
        lastAnswer = itemId
        var v = view
        if (!v || !v.selectDropdownOpen || String(v.selectDropdownRequestId) !== requestId)
            return
        if (itemId >= 0)
            v.chooseSelectDropdownItem(itemId)
        else
            v.dismissSelectDropdown()
    }

    // Closes without answering: the page closed the box itself, or a new request replaces this one.
    function closeQuietly() {
        _answered = true
        var prevExit = popup.exit
        popup.exit = null
        close()
        popup.exit = prevExit
    }

    // Escape (here or through the window's Escape shortcut): closes with no choice, and the page
    // gets the keyboard back.
    function dismissByKeyboard() {
        var v = view
        _answer(-1)
        close()
        if (v && !isDataList)
            v.forceActiveFocus()
    }

    function chooseIndex(index) {
        if (!rowIsChoosable(index))
            return false
        var id = Number(rows[index].id)
        var v = view
        _answer(id)
        close()
        if (v && !isDataList)
            v.forceActiveFocus()
        return true
    }

    function moveHighlight(step) {
        if (rowCount === 0)
            return
        var i = highlightedIndex
        var guard = 0
        do {
            i += step
            if (i < 0 || i >= rowCount)
                return
        } while (!rowIsChoosable(i) && ++guard < rowCount)
        if (rowIsChoosable(i))
            setHighlight(i)
    }

    function highlightEdge(fromEnd) {
        if (fromEnd) {
            for (var i = rowCount - 1; i >= 0; --i) {
                if (rowIsChoosable(i)) {
                    setHighlight(i)
                    return
                }
            }
        } else {
            for (var j = 0; j < rowCount; ++j) {
                if (rowIsChoosable(j)) {
                    setHighlight(j)
                    return
                }
            }
        }
    }

    function movePage(step) {
        for (var n = 0; n < maximumVisibleRows - 1; ++n) {
            var before = highlightedIndex
            moveHighlight(step)
            if (highlightedIndex === before)
                break
        }
    }

    function setHighlight(index) {
        highlightedIndex = index
        if (index >= 0)
            optionList.positionViewAtIndex(index, ListView.Contain)
    }

    // Typing a letter jumps to the next option whose label starts with what was typed in the last
    // second; typing the same letter again moves on to the next such option.
    function typeAhead(text) {
        if (!text || text.length === 0)
            return false
        var ch = text.toLowerCase()
        var repeat = _typeAhead.length > 0 && _typeAhead === ch.repeat(_typeAhead.length)
        _typeAhead = repeat ? ch : _typeAhead + ch
        typeAheadTimer.restart()
        var prefix = _typeAhead
        var start = (repeat || prefix.length === 1) ? highlightedIndex + 1 : Math.max(0, highlightedIndex)
        for (var n = 0; n < rowCount; ++n) {
            var i = (start + n) % rowCount
            if (!rowIsChoosable(i))
                continue
            var label = String(rows[i].label || "").trim().toLowerCase()
            if (label.indexOf(prefix) === 0) {
                setHighlight(i)
                return true
            }
        }
        return true
    }

    function place(viewItem, request) {
        var overlayParent = Overlay.overlay
        if (!overlayParent) {
            var cur = viewItem
            while (cur && cur.parent)
                cur = cur.parent
            overlayParent = cur
        }
        if (!overlayParent)
            return false
        popup.parent = overlayParent

        var fx = Number(request.x || 0)
        var fy = Number(request.y || 0)
        var fw = Math.max(1, Number(request.width || 0))
        var fh = Math.max(1, Number(request.height || 0))
        var topLeft = viewItem.mapToItem(overlayParent, fx, fy)
        anchorRect = Qt.rect(topLeft.x, topLeft.y, fw, fh)

        // The list stays over the page that asked for it: inside its web view (and the window),
        // never over the sidebar, a Peek window's bar or the other Split View pane.
        var margin = edgeMargin
        var viewTopLeft = viewItem.mapToItem(overlayParent, 0, 0)
        var left = Math.max(0, viewTopLeft.x) + margin
        var top = Math.max(0, viewTopLeft.y) + margin
        var right = Math.min(overlayParent.width, viewTopLeft.x + viewItem.width) - margin
        var bottom = Math.min(overlayParent.height, viewTopLeft.y + viewItem.height) - margin
        var minH = optionRowHeight + topPadding + bottomPadding
        var spaceBelow = bottom - (topLeft.y + fh + 2)
        var spaceAbove = topLeft.y - 2 - top
        var wanted = contentHeightFor(rows) + topPadding + bottomPadding
        var below = wanted <= spaceBelow || spaceBelow >= spaceAbove
        var maxH = Math.max(minH, below ? spaceBelow : spaceAbove)
        var cardH = Math.min(wanted, maxH, Math.max(minH, bottom - top))
        var cardW = Math.max(minimumCardWidth, Math.min(maximumCardWidth, Math.max(fw, _measuredWidth + leftPadding + rightPadding)))
        cardW = Math.min(cardW, Math.max(48, right - left))

        var y = below ? topLeft.y + fh + 2 : topLeft.y - cardH - 2
        var x = Math.max(left, Math.min(topLeft.x, right - cardW))
        y = Math.max(top, Math.min(y, bottom - cardH))

        placedAbove = !below
        popup.width = Math.round(cardW)
        popup.height = Math.round(cardH)
        popup.x = Math.round(x)
        popup.y = Math.round(y)
        return true
    }

    // Shows (or refreshes) the box the view's page asks for.
    function openFor(viewItem, request) {
        if (!viewItem || !request)
            return
        var list = request.items || []
        var newRequest = String(request.requestId || "")
        var refresh = visible && view === viewItem && requestId === newRequest
        if (!refresh && visible) {
            // The page asks again while the last list fades out (a click straight from one select
            // onto another: Ladybird opens on mousedown). That list was answered when it began to
            // close; open() below cuts its fade short and shows this one.
            if (_answered && !opened)
                ++openedDuringExit
            _answer(-1)
            closeQuietly()
        }

        var keepId = -1
        if (refresh && rowIsChoosable(highlightedIndex))
            keepId = Number(rows[highlightedIndex].id)

        view = viewItem
        requestId = newRequest
        kind = String(request.kind || "select")
        rows = list
        if (!refresh) {
            _answered = false
            lastAnswer = -2
            _typeAhead = ""
            var anchorWin = viewItem.Window ? viewItem.Window.window : null
            _resolvedBackdropSource = backdropSourceItem
                ? backdropSourceItem
                : (anchorWin && anchorWin.popoverBackdropSource ? anchorWin.popoverBackdropSource : null)
        }

        var idx = isDataList ? selectedIndexIn(list) : (keepId >= 0 ? indexOfId(list, keepId) : selectedIndexIn(list))
        if (idx < 0 && !isDataList) {
            for (var i = 0; i < list.length; ++i) {
                if (rowIsChoosable(i)) {
                    idx = i
                    break
                }
            }
        }
        highlightedIndex = idx
        if (!refresh)
            _measuredWidth = widestRowWidth()

        if (!place(viewItem, request)) {
            _answer(-1)
            return
        }
        // Always: while an exit transition runs Popup.visible is still true, and open() is what
        // turns it back into an enter. It does nothing to a popup that is simply open.
        open()
        if (idx >= 0)
            optionList.positionViewAtIndex(idx, ListView.Center)
        if (!isDataList)
            keyScope.forceActiveFocus()
    }

    // Called when the view's request changes: shows, refreshes or closes the popup.
    function syncFromView(viewItem) {
        if (!viewItem)
            return
        if (!viewItem.selectDropdownOpen) {
            // The page closed the box itself (or the view answered for us: wheel, resize, hide,
            // leaving the page). When this popup answered, it is already closing with its fade.
            if (visible && view === viewItem && !_answered)
                closeQuietly()
            return
        }
        var startedAt = Date.now()
        openFor(viewItem, viewItem.selectDropdown)
        lastOpenMs = Date.now() - startedAt
    }

    onAboutToHide: _answer(-1)

    TextMetrics {
        id: measure
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontBody - 1
    }

    // The widest row, so a narrow select still shows its options in full (up to the cap). Only the
    // first measuredRowLimit rows, and it stops once a row reaches the widest card there is; the
    // engine side already cut every label to a few hundred characters.
    function widestRowWidth() {
        var w = 0
        var widest = maximumCardWidth - leftPadding - rightPadding
        var n = Math.min(rowCount, measuredRowLimit)
        for (var i = 0; i < n && w < widest; ++i) {
            var row = rows[i]
            if (!row || row.type === "separator")
                continue
            measure.font.weight = row.type === "group" || Boolean(row.selected) ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
            measure.text = String(row.label || row.value || "")
            w = Math.max(w, measure.advanceWidth + (row.grouped ? 42 : 32) + 14)
        }
        measure.text = ""
        return w
    }

    Timer {
        id: typeAheadTimer
        interval: 1000
        onTriggered: popup._typeAhead = ""
    }

    property Transition _enterTransition: Transition {
        ParallelAnimation {
            OpacityAnimator {
                from: 0.0
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
            ScaleAnimator {
                from: 0.97
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }
    }

    // A NumberAnimation, not an Animator: Animators only advance when the window renders a frame,
    // so in a window that isn't drawing (offscreen, as the tests run) the fade ended at once and
    // its race with a new request (a click straight onto another select) went untested.
    property Transition _exitTransition: Transition {
        NumberAnimation {
            property: "opacity"
            from: 1.0
            to: 0.0
            duration: popup.exitDurationOverride >= 0 ? popup.exitDurationOverride : Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }
    }

    enter: Motion.scale > 0 ? _enterTransition : null
    exit: Motion.scale > 0 ? _exitTransition : null
    transformOrigin: placedAbove ? Item.Bottom : Item.Top

    background: Item {
        SoftShadow {
            objectName: "selectPopupSoftShadow"
            anchors.fill: parent
            radius: Theme.radiusControl
            blurSigma: 12.0
            spread: 26.0
            offsetY: 6.0
            active: popup.visible && popup.opacity > 0.01
        }
        FrostedBackdrop {
            objectName: "selectPopupFrostedBackdrop"
            anchors.fill: parent
            sourceItem: popup._resolvedBackdropSource
                ? popup._resolvedBackdropSource
                : (Window.window && Window.window.popoverBackdropSource ? Window.window.popoverBackdropSource : null)
            active: popup.visible && popup.opacity > 0.01
            sourceOffsetX: popup.x
            sourceOffsetY: popup.y
            radius: Theme.radiusControl
            borderWidth: Theme.borderWidth
        }
    }

    contentItem: FocusScope {
        id: keyScope
        objectName: "selectPopupKeys"
        focus: !popup.isDataList

        // Focus moving elsewhere in the window (Ctrl+L, the command palette) closes the box.
        onActiveFocusChanged: {
            if (!activeFocus && popup.visible && !popup.isDataList && Window.window && Window.window.active) {
                popup._answer(-1)
                popup.close()
            }
        }

        // Switching to another window closes it with no choice, as native lists do.
        Connections {
            target: keyScope.Window.window
            enabled: popup.visible
            function onActiveChanged() {
                if (keyScope.Window.window && !keyScope.Window.window.active && popup.visible) {
                    popup._answer(-1)
                    popup.close()
                }
            }
        }

        Keys.onPressed: function(event) {
            var mods = event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)
            switch (event.key) {
            case Qt.Key_Down:
                if (mods === Qt.AltModifier) {
                    popup.chooseIndex(popup.highlightedIndex) || popup.dismissByKeyboard()
                } else {
                    popup.moveHighlight(1)
                }
                event.accepted = true
                return
            case Qt.Key_Up:
                if (mods === Qt.AltModifier) {
                    popup.chooseIndex(popup.highlightedIndex) || popup.dismissByKeyboard()
                } else {
                    popup.moveHighlight(-1)
                }
                event.accepted = true
                return
            case Qt.Key_Home:
                popup.highlightEdge(false)
                event.accepted = true
                return
            case Qt.Key_End:
                popup.highlightEdge(true)
                event.accepted = true
                return
            case Qt.Key_PageDown:
                popup.movePage(1)
                event.accepted = true
                return
            case Qt.Key_PageUp:
                popup.movePage(-1)
                event.accepted = true
                return
            case Qt.Key_Return:
            case Qt.Key_Enter:
                if (!popup.chooseIndex(popup.highlightedIndex))
                    popup.dismissByKeyboard()
                event.accepted = true
                return
            case Qt.Key_Space:
                if (popup._typeAhead.length > 0)
                    popup.typeAhead(" ")
                else if (!popup.chooseIndex(popup.highlightedIndex))
                    popup.dismissByKeyboard()
                event.accepted = true
                return
            case Qt.Key_Escape:
            case Qt.Key_Tab:
            case Qt.Key_Backtab:
                popup.dismissByKeyboard()
                event.accepted = true
                return
            }
            if (mods === 0 && event.text.length > 0 && event.text.charCodeAt(0) >= 32) {
                popup.typeAhead(event.text)
                event.accepted = true
            }
        }

        ListView {
            id: optionList
            objectName: "selectPopupList"
            anchors.fill: parent
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: popup.rows
            interactive: contentHeight > height
            ScrollBar.vertical: ScrollBar {
                policy: optionList.contentHeight > optionList.height ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff
            }

            delegate: Item {
                id: rowItem
                required property var modelData
                required property int index
                readonly property string rowType: String(modelData.type || "")
                readonly property bool isOption: rowType === "option" || rowType === "suggestion"
                readonly property bool isChosen: rowType === "option" && Boolean(modelData.selected)
                readonly property bool isDisabled: rowType === "option" && Boolean(modelData.disabled)
                readonly property bool isHighlighted: popup.highlightedIndex === index
                objectName: "selectRow_" + index
                width: optionList.width
                height: popup.rowHeightAt(index)

                Rectangle {
                    visible: rowItem.rowType === "separator"
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    height: 1
                    color: Theme.inkA(0.10)
                }

                Text {
                    visible: rowItem.rowType === "group"
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    text: String(rowItem.modelData.label || "")
                    textFormat: Text.PlainText
                    maximumLineCount: 1
                    color: Theme.textTertiary
                    elide: Text.ElideRight
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                }

                Rectangle {
                    visible: rowItem.isOption
                    anchors.fill: parent
                    radius: Theme.radiusRow - 2
                    color: rowItem.isHighlighted && !rowItem.isDisabled ? Theme.fillButtonHover : "transparent"

                    Behavior on color {
                        enabled: !Motion.reducedMotion
                        ColorAnimation {
                            duration: rowItem.isHighlighted ? Motion.hoverIn : Motion.hoverOut
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.easeOutCurve
                        }
                    }

                    WonderIcon {
                        visible: rowItem.isChosen
                        x: rowItem.modelData.grouped ? 18 : 8
                        anchors.verticalCenter: parent.verticalCenter
                        name: "check"
                        opticalSize: 16
                        color: Theme.workspaceAccent
                    }

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        x: rowItem.modelData.grouped ? 42 : 32
                        width: Math.max(0, parent.width - x - 10)
                        text: {
                            var label = String(rowItem.modelData.label || "")
                            if (rowItem.rowType === "suggestion" && label.length === 0)
                                label = String(rowItem.modelData.value || "")
                            return label
                        }
                        textFormat: Text.PlainText
                        maximumLineCount: 1
                        color: rowItem.isDisabled ? Theme.textDisabled : Theme.textPrimary
                        elide: Text.ElideRight
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontBody - 1
                        font.weight: rowItem.isChosen ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: rowItem.isOption && !rowItem.isDisabled
                        cursorShape: Qt.ArrowCursor
                        onEntered: popup.highlightedIndex = rowItem.index
                        onClicked: popup.chooseIndex(rowItem.index)
                    }
                }
            }
        }

    }
}
