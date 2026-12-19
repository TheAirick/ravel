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
    readonly property real targetY: _springTargetY
    readonly property real targetHeight: _springTargetH
    readonly property bool gliding: glideAnim.running

    readonly property Item _resolvedItem: targetItem !== null ? targetItem : _listCurrentItem
    readonly property bool _hasValidTarget: active && (
        (_resolvedItem !== null && _resolvedItem.height > 0)
        || (targetItem === null && targetIndex >= 0))
    readonly property real _desiredX: _resolvedItem !== null
        ? (_resolvedItem.x + insetX)
        : (targetIndex >= 0 ? insetX : hl.x)
    readonly property real _desiredY: targetItem !== null
        ? (targetItem.height > 0 ? targetItem.y : _springTargetY)
        : (targetIndex >= 0
            ? (targetIndex * (rowHeight + rowGap) + rowInsetY)
            : ((_listCurrentItem !== null && _listCurrentItem.height > 0) ? _listCurrentItem.y : _springTargetY))
    readonly property real _desiredWidth: targetWidth >= 0
        ? targetWidth
        : (targetItem !== null
            ? (parent ? Math.max(0, parent.width - 2 * insetX) : targetItem.width)
            : (targetIndex >= 0
                ? (parent ? Math.max(0, parent.width - 2 * insetX) : hl.width)
                : (ListView.view ? Math.max(0, ListView.view.width - 2 * insetX) : hl.width)))
    readonly property real _desiredHeight: targetItem !== null
        ? (targetItem.height > 0 ? targetItem.height : _springTargetH)
        : (targetIndex >= 0
            ? rowHeight
            : ((_listCurrentItem !== null && _listCurrentItem.height > 0) ? _listCurrentItem.height : _springTargetH))

    property bool _hasPosition: false
    property var _lastTargetIdentity: null
    property real _springStartY: 0
    property real _springTargetY: 0
    property real _springVelY: 0
    property real _springStartH: Theme.glassRowH
    property real _springTargetH: Theme.glassRowH
    property real _springVelH: 0
    property int _springDurMs: Motion.glassHighlightGlide
    property real _springProgress: 0

    function _springOmega(durMs) {
        // Critically damped spring shape: 1.35 * response = durMs (matches Motion.criticalCurve).
        return (2.0 * Math.PI * 1.35) / Math.max(0.01, durMs / 1000.0)
    }

    function _evalSpringPos(start, target, v0, w, tSec) {
        var d0 = start - target
        return target + (d0 + (v0 + w * d0) * tSec) * Math.exp(-w * tSec)
    }

    function _evalSpringVel(start, target, v0, w, tSec) {
        var d0 = start - target
        return (v0 - w * (v0 + w * d0) * tSec) * Math.exp(-w * tSec)
    }

    function _clampMonotonicVel(curVel, dist, w) {
        if (Math.abs(dist) < 0.001 || curVel * dist <= 0)
            return 0.0
        var sign = dist > 0 ? 1.0 : -1.0
        return sign * Math.min(Math.abs(curVel), w * Math.abs(dist))
    }

    function _syncTarget() {
        // Never reset geometry to 0 when the target clears; fade out in place instead.
        if (!_hasValidTarget)
            return
        var newX = _desiredX
        var newY = _desiredY
        var newW = _desiredWidth
        var newH = _desiredHeight
        hl.x = newX
        hl.width = newW

        var idChanged = _lastTargetIdentity !== _targetIdentity
        var targetMoved = Math.abs(newY - _springTargetY) >= 0.25
            || Math.abs(newH - _springTargetH) >= 0.25

        if (!_hasPosition) {
            glideAnim.stop()
            _springStartY = newY
            _springTargetY = newY
            _springVelY = 0
            _springStartH = newH
            _springTargetH = newH
            _springVelH = 0
            _springProgress = 0
            hl.y = newY
            hl.height = newH
            _hasPosition = true
            _lastTargetIdentity = _targetIdentity
            return
        }

        if (!targetMoved && !idChanged)
            return

        var dur = Math.max(0, hl.glideDuration)
        var canGlide = hl.opacity > 0.01 && !Motion.reducedMotion && hl.glideEnabled && dur > 0
            && (idChanged || glideAnim.running)
        if (!canGlide || !targetMoved) {
            if (!glideAnim.running || !canGlide) {
                glideAnim.stop()
                _springStartY = newY
                _springTargetY = newY
                _springVelY = 0
                _springStartH = newH
                _springTargetH = newH
                _springVelH = 0
                _springProgress = 0
                hl.y = newY
                hl.height = newH
            }
            _lastTargetIdentity = _targetIdentity
            return
        }

        var curY = hl.y
        var curH = hl.height
        var curVY = 0.0
        var curVH = 0.0
        if (glideAnim.running) {
            var prevW = _springOmega(_springDurMs)
            var prevT = Math.max(0.0, (_springProgress * _springDurMs) / 1000.0)
            curY = _evalSpringPos(_springStartY, _springTargetY, _springVelY, prevW, prevT)
            curVY = _evalSpringVel(_springStartY, _springTargetY, _springVelY, prevW, prevT)
            curH = _evalSpringPos(_springStartH, _springTargetH, _springVelH, prevW, prevT)
            curVH = _evalSpringVel(_springStartH, _springTargetH, _springVelH, prevW, prevT)
            glideAnim.stop()
        }

        var nextW = _springOmega(dur)
        _springDurMs = dur
        _springStartY = curY
        _springTargetY = newY
        _springVelY = _clampMonotonicVel(curVY, newY - curY, nextW)
        _springStartH = curH
        _springTargetH = newH
        _springVelH = _clampMonotonicVel(curVH, newH - curH, nextW)
        _springProgress = 0
        hl.y = curY
        hl.height = curH
        _lastTargetIdentity = _targetIdentity
        glideAnim.restart()
    }

    function resetGlide() {
        glideAnim.stop()
        _hasPosition = false
        _lastTargetIdentity = null
        _springVelY = 0
        _springVelH = 0
        _springProgress = 0
    }

    on_SpringProgressChanged: {
        if (!glideAnim.running || !_hasPosition)
            return
        var w = _springOmega(_springDurMs)
        var tSec = Math.max(0.0, (_springProgress * _springDurMs) / 1000.0)
        hl.y = _evalSpringPos(_springStartY, _springTargetY, _springVelY, w, tSec)
        hl.height = _evalSpringPos(_springStartH, _springTargetH, _springVelH, w, tSec)
    }

    on_TargetIdentityChanged: _syncTarget()
    on_DesiredXChanged: _syncTarget()
    on_DesiredYChanged: _syncTarget()
    on_DesiredWidthChanged: _syncTarget()
    on_DesiredHeightChanged: _syncTarget()
    on_HasValidTargetChanged: _syncTarget()
    onActiveChanged: _syncTarget()
    Component.onCompleted: _syncTarget()

    Connections {
        target: Motion
        function onModeChanged() {
            if (Motion.reducedMotion && glideAnim.running) {
                glideAnim.stop()
                hl.y = hl._springTargetY
                hl.height = hl._springTargetH
                hl._springVelY = 0
                hl._springVelH = 0
            }
        }
    }

    NumberAnimation {
        id: glideAnim
        target: hl
        property: "_springProgress"
        from: 0.0
        to: 1.0
        duration: hl._springDurMs
        easing.type: Easing.Linear
        onFinished: {
            if (!glideAnim.running && hl._springProgress >= 0.999 && hl._hasPosition) {
                hl.y = hl._springTargetY
                hl.height = hl._springTargetH
                hl._springVelY = 0
                hl._springVelH = 0
            }
        }
    }

    z: -1
    enabled: false
    radius: cornerRadius
    color: (highlighted && current)
        ? Theme.glassCurrentHover
        : (current ? Theme.glassCurrent : Theme.glassHover)
    border.width: 0
    opacity: active ? 1.0 : 0.0
    visible: opacity > 0.001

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
