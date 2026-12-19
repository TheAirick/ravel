import QtQuick
import Ravel.Shell

// Single gliding row highlight pill lifted from RAV-76's PopoverCard (RAV-86 §3.4).
// Works over a Column (bind `targetItem`), by explicit index (`targetIndex` + `rowHeight`),
// or directly as a `ListView.highlight`. Uses Theme glass row-state tokens with zero border.
Rectangle {
    id: hl

    property Item targetItem: null
    property int targetIndex: -1
    property real rowHeight: Theme.glassRowH
    property real rowGap: 0
    property real rowInsetY: 0
    property real insetX: 0
    property real targetWidth: -1
    // "card" uses Theme.glassRowRadius (4/6/8); "panel" uses Theme.glassRowRadiusPanel (6/8/10).
    property string size: "card"
    property real cornerRadius: size === "panel" ? Theme.glassRowRadiusPanel : Theme.glassRowRadius
    property bool current: false
    property bool highlighted: true
    property bool glideEnabled: true
    property int glideDuration: Motion.glassHighlightGlide

    readonly property bool isGlassHighlight: true
    readonly property Item _listCurrentItem: ListView.view ? ListView.view.currentItem : null
    readonly property bool active: (targetItem !== null || targetIndex >= 0 || _listCurrentItem !== null) && (highlighted || current)
    readonly property var _targetIdentity: targetItem !== null
        ? targetItem
        : (targetIndex >= 0 ? targetIndex : _listCurrentItem)

    property bool _glideArmed: false
    property var _lastTargetIdentity: null

    function resetGlide() {
        _glideArmed = false
        _lastTargetIdentity = null
    }

    on_TargetIdentityChanged: {
        if (_targetIdentity === null || _targetIdentity === undefined) {
            _glideArmed = false
            _lastTargetIdentity = null
            return
        }
        if (_lastTargetIdentity !== null && _lastTargetIdentity !== undefined && _lastTargetIdentity !== _targetIdentity)
            _glideArmed = true
        _lastTargetIdentity = _targetIdentity
    }

    z: -1
    enabled: false
    x: targetItem
        ? (targetItem.x + insetX)
        : (targetIndex >= 0
            ? insetX
            : (_listCurrentItem ? (_listCurrentItem.x + insetX) : insetX))
    y: targetItem
        ? targetItem.y
        : (targetIndex >= 0
            ? (targetIndex * (rowHeight + rowGap) + rowInsetY)
            : (_listCurrentItem ? _listCurrentItem.y : 0))
    width: targetWidth >= 0
        ? targetWidth
        : (targetItem
            ? (parent ? Math.max(0, parent.width - 2 * insetX) : targetItem.width)
            : (targetIndex >= 0
                ? (parent ? Math.max(0, parent.width - 2 * insetX) : 0)
                : (ListView.view ? Math.max(0, ListView.view.width - 2 * insetX) : 0)))
    height: targetItem
        ? targetItem.height
        : (targetIndex >= 0
            ? rowHeight
            : (_listCurrentItem ? _listCurrentItem.height : rowHeight))
    radius: cornerRadius
    color: (highlighted && current)
        ? Theme.glassCurrentHover
        : (current ? Theme.glassCurrent : Theme.glassHover)
    border.width: 0
    opacity: active ? 1.0 : 0.0
    visible: opacity > 0.001

    Behavior on y {
        enabled: !Motion.reducedMotion && hl.glideEnabled && hl._glideArmed
        NumberAnimation {
            duration: hl.glideDuration
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    Behavior on height {
        enabled: !Motion.reducedMotion && hl.glideEnabled && hl._glideArmed
        NumberAnimation {
            duration: hl.glideDuration
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    Behavior on opacity {
        enabled: Motion.fadesAllowed
        NumberAnimation {
            duration: hl.active ? Motion.glassHighlightFadeIn : Motion.glassHighlightFadeOut
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    Behavior on color {
        enabled: Motion.fadesAllowed
        ColorAnimation {
            duration: Motion.glassHighlightFadeIn
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }
}
