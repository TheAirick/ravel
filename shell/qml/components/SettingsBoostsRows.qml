import QtQuick
import Ravel.Shell

SettingsRows {
    id: boostsRoot

    readonly property var boostDomains: BoostsManager.discoveredDomains || []

    function formatBoostKinds(entry) {
        if (!entry)
            return ""
        var hasCss = Boolean(entry.hasCss)
        var hasJs = Boolean(entry.hasJs)
        if (hasCss && hasJs)
            return qsTr("Style \u00B7 Script")
        if (hasCss)
            return qsTr("Style")
        if (hasJs)
            return qsTr("Script")
        return ""
    }

    function componentFor(entry) {
        if (entry.id.startsWith("boost_"))
            return row_boost_
        return this["row_" + entry.id] || null
    }

    readonly property Component row_boosts_enabled: SettingsRow {
        objectName: "settingsRow_boosts_enabled"
        title: qsTr("Enable Site Boosts")
        subtitle: qsTr("Apply your custom per-site styles automatically with live reload.")
        stacked: boostsRoot.stacked
        showDivider: false
        clickableRow: true
        rowEnabled: boostsRoot.controlsEnabled
        onRowClicked: RavelConfig.setBoostsEnabled(!RavelConfig.boostsEnabled)

        SettingsToggle {
            objectName: "settingsControl_boosts_enabled"
            enabled: boostsRoot.controlsEnabled
            currentValue: RavelConfig.boostsEnabled
            onActivated: function(val) {
                RavelConfig.setBoostsEnabled(Boolean(val))
            }
        }
    }

    readonly property Component row_boosts_allow_js: SettingsRow {
        id: scriptsRow
        property int reviewedRevision: -1
        property var reviewedDomains: []
        readonly property bool confirming: reviewedRevision === BoostsManager.scriptRevision && !RavelConfig.boostsAllowJs
        function changeScripts() {
            if (RavelConfig.boostsAllowJs) {
                reviewedRevision = -1
                RavelConfig.setBoostsAllowJs(false)
            } else if (!confirming) {
                reviewedDomains = BoostsManager.scriptDomains()
                reviewedRevision = BoostsManager.scriptRevision
            } else if (BoostsManager.confirmScripts(reviewedDomains, reviewedRevision)) {
                reviewedRevision = -1
                RavelConfig.setBoostsAllowJs(true)
            }
        }
        objectName: "settingsRow_boosts_allow_js"
        showHelpInSearch: true
        title: confirming ? qsTr("Confirm custom scripts") : qsTr("Allow custom scripts")
        subtitle: confirming
            ? qsTr("These scripts can read and change pages. Click again to allow %1 scripts. %2").arg(reviewedDomains.length).arg(reviewedDomains.join(", "))
            : qsTr("Off by default for safety. Lets matching script files run when a page finishes loading.")
        stacked: boostsRoot.stacked
        showDivider: true
        clickableRow: true
        rowEnabled: boostsRoot.controlsEnabled && RavelConfig.boostsEnabled
        onRowClicked: scriptsRow.changeScripts()

        SettingsToggle {
            objectName: "settingsControl_boosts_allow_js"
            enabled: boostsRoot.controlsEnabled && RavelConfig.boostsEnabled
            currentValue: RavelConfig.boostsAllowJs
            onActivated: function(val) {
                scriptsRow.changeScripts()
            }
        }
    }

    readonly property Component row_boost_: SettingsRow {
        id: boostDomainRow
        required property var modelData
        readonly property var source: boostsRoot.inSearch
            ? (boostsRoot.boostDomains.find(item => String(item.domain) === modelData.id.slice(6)) || ({}))
            : modelData
        objectName: "settingsRow_boost_" + String(source.domain || "")
        title: String(source.domain || "")
        subtitle: boostsRoot.formatBoostKinds(source)
        required property int index
        stacked: boostsRoot.stacked
        showDivider: index > 0
        clickableRow: true
        rowEnabled: Boolean(source.domain) && boostsRoot.controlsEnabled && RavelConfig.boostsEnabled
        onRowClicked: BoostsManager.setDomainEnabled(String(source.domain || ""), !Boolean(source.enabled))

        SettingsToggle {
            objectName: "settingsControl_boost_" + String(boostDomainRow.source.domain || "")
            enabled: boostsRoot.controlsEnabled && RavelConfig.boostsEnabled
            currentValue: Boolean(boostDomainRow.source.enabled)
            onActivated: function(val) {
                BoostsManager.setDomainEnabled(String(boostDomainRow.source.domain || ""), Boolean(val))
            }
        }
    }
}
