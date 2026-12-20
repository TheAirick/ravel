import QtQuick
import QtQuick.Controls
import Ravel.Shell

// Shared Popup.Item base for floating frosted-glass surfaces (RAV-86).
// Provides standard glassIn/glassOut transitions with anchor-origin scaling, automatic
// backdrop source and offset tracking (including the nested sub-menu hostPopupItem case),
// shared overlay z-layer constants, and a single GlassBackground.
Popup {
    id: glassPopup

    // Shared in-window z-layer constants (matches today's overlay stack).
    readonly property int zMenu: 100
    readonly property int zAutofill: 102
    readonly property int zSelect: 103
    readonly property int zSubmenu: 105
    readonly property int zPopover: 110
    readonly property int zPopout: 112
    readonly property int zDropdown: 140
    readonly property int zToast: 200
    readonly property int zPanel: 220
    readonly property int zModal: 240
    readonly property int zTooltip: 2000000

    property string glassSize: "card"
    property string glassShadowTier: ""
    property bool glassSolid: false
    property string glassVariant: "default"
    property bool glassShowShadow: true
    property bool glassActive: true
    property real glassBackgroundOpacity: 1.0
    property int exitDurationOverride: -1
    // Negative means "follow glassSize tier radius".
    property real glassRadius: -1
    property color glassRimColor: glassVariant === "media" ? Theme.glassMediaRim : Theme.glassRim
    property bool includeToolTipHost: true
    property bool useGlassTransitions: true
    property real glassTranslateX: 0.0

    property Item backdropSourceItem: null
    property Item hostPopupItem: null
    property Item _resolvedBackdropSource: null
    property real backdropOffsetX: 0
    property real backdropOffsetY: 0
    property bool _useExplicitBackdropOffset: false

    property point anchorOriginLocal: Qt.point(width * 0.5, height * 0.5)
    property bool _openIntent: false
    property bool _cancellingExit: false
    property bool wantsFocus: false
    readonly property bool isOpen: _openIntent
    readonly property alias glassBackground: popupGlassBg

    signal popupAboutToShow()
    signal popupOpened()

    // Popup is not derived from Item, so only read Window.window through parent/contentItem.
    readonly property var _hostWindow: (parent && parent.Window && parent.Window.window)
        ? parent.Window.window
        : ((contentItem && contentItem.Window && contentItem.Window.window)
            ? contentItem.Window.window
            : null)

    readonly property Item effectiveBackdropSource: backdropSourceItem
        ? backdropSourceItem
        : (_resolvedBackdropSource
            ? _resolvedBackdropSource
            : (_hostWindow && _hostWindow.popoverBackdropSource ? _hostWindow.popoverBackdropSource : null))

    popupType: Popup.Item
    modal: false
    focus: wantsFocus && !_cancellingExit
    padding: glassSize === "panel" ? Theme.glassPadPanel : Theme.glassPad
    margins: 6
    clip: false
    z: zMenu

    function resolveBackdropFrom(anchorItem) {
        if (!anchorItem) {
            _resolvedBackdropSource = null
            return null
        }
        var anchorWin = anchorItem.Window ? anchorItem.Window.window : null
        _resolvedBackdropSource = backdropSourceItem
            ? backdropSourceItem
            : (anchorWin && anchorWin.popoverBackdropSource ? anchorWin.popoverBackdropSource : null)
        return _resolvedBackdropSource
    }

    function syncBackdropOffset() {
        var ref = effectiveBackdropSource
        if (!ref && _hostWindow)
            ref = _hostWindow.contentItem
        if (hostPopupItem && ref) {
            var hostPos = hostPopupItem.mapToItem(ref, 0, 0)
            backdropOffsetX = Math.round(hostPos.x + glassPopup.x)
            backdropOffsetY = Math.round(hostPos.y + glassPopup.y)
            _useExplicitBackdropOffset = true
        } else if (parent && ref && parent !== ref) {
            var mapped = parent.mapToItem(ref, glassPopup.x, glassPopup.y)
            backdropOffsetX = Math.round(mapped.x)
            backdropOffsetY = Math.round(mapped.y)
            _useExplicitBackdropOffset = true
        } else {
            backdropOffsetX = glassPopup.x
            backdropOffsetY = glassPopup.y
            _useExplicitBackdropOffset = false
        }
    }

    // Tracks the anchor point so glassIn/glassOut scale from the edge or corner the popup opened from.
    function updateAnchorOrigin(anchorX, anchorY, clampedX, clampedY) {
        var w = Math.max(0, glassPopup.width)
        var h = Math.max(0, glassPopup.height)
        var relX = Math.max(0, Math.min(w, anchorX - clampedX))
        var relY = Math.max(0, Math.min(h, anchorY - clampedY))
        anchorOriginLocal = Qt.point(relX, relY)
        var normX = w > 0 ? (relX / w) : 0.5
        var normY = h > 0 ? (relY / h) : 0.5
        var col = normX < 0.33 ? 0 : (normX > 0.67 ? 2 : 1)
        var row = normY < 0.33 ? 0 : (normY > 0.67 ? 2 : 1)
        var origins = [
            Item.TopLeft, Item.Top, Item.TopRight,
            Item.Left, Item.Center, Item.Right,
            Item.BottomLeft, Item.Bottom, Item.BottomRight
        ]
        transformOrigin = origins[row * 3 + col]
    }

    function closeImmediately() {
        _openIntent = false
        var prevExit = exit
        exit = null
        close()
        if (visible) {
            // Qt Quick's QQuickPopup::close() is a no-op while an exit transition is already
            // running, leaving visible=true and delaying onClosed until the fade finishes.
            // Re-entering and closing with null transitions cancels the exit synchronously.
            var prevEnter = enter
            _cancellingExit = true
            enter = null
            open()
            close()
            _cancellingExit = false
            enter = prevEnter
        }
        exit = prevExit
        opacity = 1.0
        scale = 1.0
    }

    property Transition _glassEnterTransition: Transition {
        ParallelAnimation {
            NumberAnimation {
                id: glassEnterOpAnim
                property: "opacity"
                from: 0.0
                to: 1.0
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.glassInCurve
            }
            NumberAnimation {
                id: glassEnterScaleAnim
                property: "scale"
                from: Motion.glassFromScale
                to: 1.0
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.glassInCurve
            }
        }
    }

    property Transition _glassReducedEnterTransition: Transition {
        NumberAnimation {
            id: glassReducedEnterOpAnim
            property: "opacity"
            from: 0.0
            to: 1.0
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.glassInCurve
        }
    }

    property Transition _glassExitTransition: Transition {
        ParallelAnimation {
            onStarted: glassPopup._openIntent = false
            NumberAnimation {
                id: glassExitOpAnim
                property: "opacity"
                from: 1.0
                to: 0.0
                duration: glassPopup.exitDurationOverride >= 0 ? glassPopup.exitDurationOverride : Motion.glassOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.glassOutCurve
            }
            NumberAnimation {
                id: glassExitScaleAnim
                property: "scale"
                from: 1.0
                to: Motion.glassLeaveScale
                duration: glassPopup.exitDurationOverride >= 0 ? glassPopup.exitDurationOverride : Motion.glassOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.glassOutCurve
            }
        }
    }

    property Transition _glassReducedExitTransition: Transition {
        NumberAnimation {
            id: glassReducedExitOpAnim
            onStarted: glassPopup._openIntent = false
            property: "opacity"
            from: 1.0
            to: 0.0
            duration: glassPopup.exitDurationOverride >= 0 ? glassPopup.exitDurationOverride : Motion.fade(90)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.glassOutCurve
        }
    }

    function syncGlassTransitions() {
        if (!useGlassTransitions || visible)
            return
        if (!Motion.fadesAllowed) {
            enter = null
            exit = null
        } else if (Motion.reducedMotion) {
            glassReducedEnterOpAnim.duration = Motion.fade(Motion.reducedFade)
            enter = _glassReducedEnterTransition
            exit = _glassReducedExitTransition
        } else {
            glassEnterOpAnim.duration = Motion.glassIn
            glassEnterScaleAnim.duration = Motion.glassIn
            enter = _glassEnterTransition
            exit = _glassExitTransition
        }
    }

    onAboutToShow: {
        if (_cancellingExit)
            return
        _openIntent = true
        syncBackdropOffset()
        popupAboutToShow()
    }

    onOpened: {
        if (_cancellingExit)
            return
        popupOpened()
    }

    onAboutToHide: {
        if (!_cancellingExit)
            _openIntent = false
    }

    onClosed: {
        _openIntent = false
        syncGlassTransitions()
    }

    onXChanged: syncBackdropOffset()
    onYChanged: syncBackdropOffset()
    onHostPopupItemChanged: syncBackdropOffset()
    onParentChanged: syncBackdropOffset()
    onBackdropSourceItemChanged: syncBackdropOffset()
    onUseGlassTransitionsChanged: syncGlassTransitions()

    Component.onCompleted: syncGlassTransitions()

    Component.onDestruction: {
        enter = null
        exit = null
        if (visible)
            close()
    }

    Connections {
        target: Motion
        function onModeChanged() {
            if (!glassPopup.visible) {
                glassPopup.syncGlassTransitions()
            } else if (!glassPopup._openIntent) {
                glassPopup.closeImmediately()
                glassPopup.syncGlassTransitions()
            }
        }
    }

    Connections {
        target: glassPopup.visible ? glassPopup.hostPopupItem : null
        ignoreUnknownSignals: true
        function onXChanged() { glassPopup.syncBackdropOffset() }
        function onYChanged() { glassPopup.syncBackdropOffset() }
    }

    Connections {
        target: glassPopup.visible ? glassPopup.parent : null
        ignoreUnknownSignals: true
        function onXChanged() { glassPopup.syncBackdropOffset() }
        function onYChanged() { glassPopup.syncBackdropOffset() }
    }

    background: Item {
        opacity: glassPopup.glassBackgroundOpacity
        transform: Translate { x: glassPopup.glassTranslateX }
        Loader {
            active: glassPopup.includeToolTipHost
            sourceComponent: Component {
                RavelToolTipHost {}
            }
        }

        GlassBackground {
            id: popupGlassBg
            objectName: "glassPopupBackground"
            anchors.fill: parent
            size: glassPopup.glassSize
            shadowTier: glassPopup.glassShadowTier
            solid: glassPopup.glassSolid
            variant: glassPopup.glassVariant
            active: glassPopup.visible && glassPopup.opacity > 0.01 && glassPopup.glassActive
            showShadow: glassPopup.glassShowShadow
            radius: glassPopup.glassRadius >= 0
                ? glassPopup.glassRadius
                : (glassPopup.glassSize === "panel"
                    ? Theme.glassRadiusPanel
                    : (glassPopup.glassSize === "tip" ? Theme.glassRadiusTip : Theme.glassRadius))
            rimColor: glassPopup.glassRimColor
            sourceItem: glassPopup.effectiveBackdropSource
            sourceOffsetX: glassPopup._useExplicitBackdropOffset ? glassPopup.backdropOffsetX : glassPopup.x
            sourceOffsetY: glassPopup._useExplicitBackdropOffset ? glassPopup.backdropOffsetY : glassPopup.y
        }
    }
}
