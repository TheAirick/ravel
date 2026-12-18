.pragma library

// RAV-48 step 4 (docs/design/rav-48-sleep-levels.md §2.2–2.4): the Sleep submenu, shared by the tab,
// folder, Essentials, Today and stacked-tab menus and by Settings → Performance.
//
// Action ids: "sleep|<target>|<id>|<op>|<arg>" where target is "tab" | "group" | "kind", op is
// "default" | "level" | "unload" | "now" | "wake". The info maps come from TabLifecycleManager
// (tabSleepInfo / groupSleepInfo / kindSleepInfo).

var chipValues = ["15m", "30m", "1h", "2h", "4h"]
var levelRows = [
    { level: "always-awake", label: "Always awake", icon: "sun" },
    { level: "doze", label: "Doze", icon: "moon" },
    { level: "freeze", label: "Freeze", icon: "snowflake" }
]

function prefix(target, id) {
    return "sleep|" + target + "|" + String(id) + "|"
}

function headerFor(target, id) {
    if (target === "group")
        return "Tabs in this folder"
    if (target === "kind") {
        if (id === "essentials")
            return "All Essentials"
        if (id === "pinned")
            return "Pinned tabs & folders"
        return "Today tabs"
    }
    return "Sleep level"
}

// The submenu items for one target. `info` is the TabLifecycleManager map for it.
function buildItems(target, id, info) {
    var p = prefix(target, id)
    var items = []
    if (!info)
        return items
    var hasOverride = Boolean(info.hasOverride)
    var level = String(info.level || "")
    var unloadAfter = String(info.unloadAfter || "")
    var defaultHint = String(info.defaultShort || "") + " · " + String(info.defaultSourceLabel || "")

    items.push({ header: headerFor(target, id) })
    items.push({
        id: p + "default",
        label: "Use default",
        alignIcon: true,
        shortcut: defaultHint,
        checked: !hasOverride,
        checkGroup: "sleep",
        confirmClose: true
    })
    items.push({ separator: true })
    for (var i = 0; i < levelRows.length; ++i) {
        var lr = levelRows[i]
        items.push({
            id: p + "level|" + lr.level,
            label: lr.label,
            icon: lr.icon,
            checked: hasOverride && level === lr.level,
            inherited: !hasOverride && level === lr.level,
            checkGroup: "sleep",
            confirmClose: true
        })
    }

    // "Unload after" picks the highlighted chip: the one in use, else 15m.
    var isUnload = level === "unload"
    var pick = isUnload && unloadAfter.length > 0 ? unloadAfter : "15m"
    var unloadRowId = p + "row-unload"
    items.push({
        id: unloadRowId,
        actionId: p + "unload|" + pick,
        chipId: p + "unload|" + pick,
        label: "Unload after",
        icon: "power",
        checked: hasOverride && isUnload,
        inherited: !hasOverride && isUnload,
        checkGroup: "sleep",
        confirmClose: true
    })
    var chips = []
    var values = chipValues.slice()
    if (isUnload && unloadAfter.length > 0 && values.indexOf(unloadAfter) < 0)
        values.push(unloadAfter)
    for (var c = 0; c < values.length; ++c) {
        var v = values[c]
        chips.push({
            id: p + "unload|" + v,
            label: v,
            checked: hasOverride && isUnload && unloadAfter === v,
            inherited: !hasOverride && isUnload && unloadAfter === v
        })
    }
    chips.push({ id: p + "custom", label: "…", custom: true })
    items.push({ id: p + "chips", chips: chips, rowId: unloadRowId, checkGroup: "sleep", customAction: p + "unload|" })
    items.push({ separator: true })

    if (target === "tab") {
        if (Boolean(info.canWake)) {
            items.push({ id: p + "wake", label: "Wake now", icon: "sun" })
        } else {
            items.push({
                id: p + "now",
                label: "Sleep now",
                icon: "snowflake",
                enabled: Boolean(info.canSleepNow),
                shortcut: Boolean(info.canSleepNow) ? "" : String(info.sleepNowHint || "")
            })
        }
    } else if (target === "group") {
        var n = Number(info.hiddenCount || 0)
        items.push({
            id: p + "now",
            label: n === 1 ? "Sleep 1 tab now" : (n > 0 ? "Sleep " + n + " tabs now" : "Sleep hidden tabs now"),
            icon: "snowflake",
            enabled: n > 0,
            shortcut: n > 0 ? "" : "None hidden"
        })
        var own = Number(info.ownLevelCount || 0)
        if (own > 0)
            items.push({ caption: own === 1 ? "1 tab has its own level" : own + " tabs have their own level" })
    } else {
        var cap = String(info.notificationsCaption || "")
        if (cap.length > 0)
            items.push({ caption: cap })
        var hn = Number(info.hiddenCount || 0)
        var what = id === "essentials" ? "Essentials" : (id === "pinned" ? "pinned tabs" : "Today tabs")
        items.push({
            id: p + "now",
            label: "Sleep hidden " + what + " now",
            icon: "snowflake",
            enabled: hn > 0,
            shortcut: hn > 0 ? "" : "None hidden"
        })
    }
    return items
}

// The row that opens the submenu in a parent menu.
function parentRow(target, id, info, label, rowId) {
    return {
        id: rowId || ("sleep-menu-" + target),
        label: label || "Sleep",
        icon: label ? "" : "moon",
        detail: info ? String(info.short || "") : "",
        submenu: buildItems(target, id, info)
    }
}

// Applies a menu action. Returns true when the id was a Sleep action.
function handle(actionId, tabManager, lifecycle) {
    var a = String(actionId || "")
    if (a.indexOf("sleep|") !== 0)
        return false
    var parts = a.split("|")
    var target = parts[1]
    var id = parts[2]
    var op = parts[3]
    var arg = parts.length > 4 ? parts[4] : ""
    if (target === "tab") {
        var tid = Number(id)
        if (op === "default")
            tabManager.setTabSleepLevel(tid, "", "")
        else if (op === "level")
            tabManager.setTabSleepLevel(tid, arg, "")
        else if (op === "unload")
            tabManager.setTabSleepLevel(tid, "unload", arg)
        else if (op === "now")
            lifecycle.sleepTabNow(tid)
        else if (op === "wake")
            lifecycle.wakeTabNow(tid)
    } else if (target === "group") {
        if (op === "default")
            tabManager.setGroupSleepLevel(id, "", "")
        else if (op === "level")
            tabManager.setGroupSleepLevel(id, arg, "")
        else if (op === "unload")
            tabManager.setGroupSleepLevel(id, "unload", arg)
        else if (op === "now")
            lifecycle.sleepGroupNow(id)
    } else if (target === "kind") {
        if (op === "default")
            lifecycle.setKindSleepLevel(id, "", "")
        else if (op === "level")
            lifecycle.setKindSleepLevel(id, arg, "")
        else if (op === "unload")
            lifecycle.setKindSleepLevel(id, "unload", arg)
        else if (op === "now")
            lifecycle.sleepKindNow(id)
    }
    return true
}
