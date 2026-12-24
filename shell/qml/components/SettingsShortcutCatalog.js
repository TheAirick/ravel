.pragma library

// Single source of truth for Ravel's Shortcuts catalog (Spec §2.6 E & §4.4 step 12).
// Verified by tests against every Shortcut in CoreShortcuts.qml and PeekWindow.qml.

function shortcutGroups(config) {
    var toggleSidebar = config ? String(config.toggleSidebarKey || "Ctrl+Shift+S") : "Ctrl+Shift+S"
    var wsPrev = config ? String(config.workspacePrevKey || "Ctrl+Alt+Left") : "Ctrl+Alt+Left"
    var wsNext = config ? String(config.workspaceNextKey || "Ctrl+Alt+Right") : "Ctrl+Alt+Right"
    var paletteKey = config ? String(config.paletteShortcut || "Ctrl+K") : "Ctrl+K"
    var paletteBuiltinOn = config ? Boolean(config.builtinPaletteActive) : true
    var peekOn = config ? Boolean(config.peekEnabled) : true
    var credentialsOn = config ? Boolean(config.credentialsEnabled) : true
    var vimOn = config ? Boolean(config.vimEnabled) : true

    return [
        {
            title: "Navigation",
            items: [
                {
                    label: "Command Palette",
                    sequences: [paletteKey],
                    covered: [paletteKey, "RavelConfig.paletteShortcut"],
                    custom: true,
                    off: !paletteBuiltinOn
                },
                {
                    label: "Open link hints",
                    sequences: ["f"],
                    covered: ["f"],
                    off: !vimOn
                },
                {
                    label: "Open link hints in background tab",
                    sequences: ["Shift+F"],
                    covered: ["Shift+F"],
                    off: !vimOn
                },
                {
                    label: "Focus address bar",
                    sequences: ["Ctrl+L", "Alt+D"],
                    covered: ["Ctrl+L", "Alt+D"]
                },
                {
                    label: "Find in page",
                    sequences: ["Ctrl+F"],
                    covered: ["Ctrl+F"]
                },
                {
                    label: "Find next match",
                    sequences: ["F3"],
                    covered: ["F3"]
                },
                {
                    label: "Find previous match",
                    sequences: ["Shift+F3"],
                    covered: ["Shift+F3"]
                },
                {
                    label: "Reader Mode",
                    sequences: ["Ctrl+Alt+R"],
                    covered: ["Ctrl+Alt+R"]
                },
                {
                    label: "Zoom in",
                    sequences: ["Ctrl+="],
                    covered: ["Ctrl+=", "Ctrl++"]
                },
                {
                    label: "Zoom out",
                    sequences: ["Ctrl+-"],
                    covered: ["Ctrl+-"]
                },
                {
                    label: "Reset zoom",
                    sequences: ["Ctrl+0"],
                    covered: ["Ctrl+0"]
                },
                {
                    label: "Copy current URL",
                    sequences: ["Ctrl+Shift+C"],
                    covered: ["Ctrl+Shift+C"]
                },
                {
                    label: "History",
                    sequences: ["Ctrl+H"],
                    covered: ["Ctrl+H"]
                },
                {
                    label: "Back",
                    sequences: ["Alt+Left"],
                    covered: ["Alt+Left"]
                },
                {
                    label: "Forward",
                    sequences: ["Alt+Right"],
                    covered: ["Alt+Right"]
                },
                {
                    label: "Reload",
                    sequences: ["Ctrl+R", "F5"],
                    covered: ["Ctrl+R", "StandardKey.Refresh", "F5"]
                },
                {
                    label: "Full screen",
                    sequences: ["F11"],
                    covered: ["F11"]
                },
                {
                    label: "Settings",
                    sequences: ["Ctrl+,"],
                    covered: ["Ctrl+,"]
                },
                {
                    label: "Close menus or Mini Ravel",
                    sequences: ["Escape"],
                    covered: ["Escape"]
                }
            ]
        },
        {
            title: "Tabs & Split View",
            items: [
                {
                    label: "New tab",
                    sequences: ["Ctrl+T"],
                    covered: ["Ctrl+T"]
                },
                {
                    label: "Close tab",
                    sequences: ["Ctrl+W"],
                    covered: ["Ctrl+W"]
                },
                {
                    label: "Reopen closed tab",
                    sequences: ["Ctrl+Shift+T"],
                    covered: ["Ctrl+Shift+T"]
                },
                {
                    label: "Next tab",
                    sequences: ["Ctrl+Tab"],
                    covered: ["Ctrl+Tab"]
                },
                {
                    label: "Previous tab",
                    sequences: ["Ctrl+Shift+Tab"],
                    covered: ["Ctrl+Shift+Tab", "Ctrl+Backtab"]
                },
                {
                    label: "New folder from tab",
                    sequences: ["Ctrl+G"],
                    covered: ["Ctrl+G"]
                },
                {
                    label: "Rename folder",
                    sequences: ["F2"],
                    covered: ["F2"]
                },
                {
                    label: "Show or hide sidebar",
                    sequences: [toggleSidebar],
                    covered: [toggleSidebar, "RavelConfig.toggleSidebarKey"],
                    custom: true
                },
                {
                    label: "Add a tab in Split View",
                    sequences: ["Ctrl+Alt+S"],
                    covered: ["Ctrl+Alt+S"]
                },
                {
                    label: "Next page in Split View",
                    sequences: ["Ctrl+Alt+]"],
                    covered: ["Ctrl+Alt+]"]
                },
                {
                    label: "Previous page in Split View",
                    sequences: ["Ctrl+Alt+["],
                    covered: ["Ctrl+Alt+["]
                },
                {
                    label: "Move page left in Split View",
                    sequences: ["Ctrl+Alt+Shift+["],
                    covered: ["Ctrl+Alt+Shift+[", "Ctrl+Alt+Shift+{", "Ctrl+Alt+{"]
                },
                {
                    label: "Move page right in Split View",
                    sequences: ["Ctrl+Alt+Shift+]"],
                    covered: ["Ctrl+Alt+Shift+]", "Ctrl+Alt+Shift+}", "Ctrl+Alt+}"]
                },
                {
                    label: "Move page up in Split View",
                    sequences: ["Ctrl+Alt+Shift+PgUp"],
                    covered: ["Ctrl+Alt+Shift+PgUp"]
                },
                {
                    label: "Move page down in Split View",
                    sequences: ["Ctrl+Alt+Shift+PgDown"],
                    covered: ["Ctrl+Alt+Shift+PgDown"]
                }
            ]
        },
        {
            title: "Spaces",
            items: [
                {
                    label: "Previous Space",
                    sequences: [wsPrev],
                    covered: [wsPrev, "RavelConfig.workspacePrevKey"],
                    custom: true
                },
                {
                    label: "Next Space",
                    sequences: [wsNext],
                    covered: [wsNext, "RavelConfig.workspaceNextKey"],
                    custom: true
                },
                {
                    label: "Go to Space 1\u20139",
                    sequences: ["Alt+1\u20269"],
                    covered: [
                        "Alt+1", "Alt+2", "Alt+3", "Alt+4", "Alt+5",
                        "Alt+6", "Alt+7", "Alt+8", "Alt+9"
                    ]
                },
                {
                    label: "Organize Spaces",
                    sequences: ["Ctrl+Shift+O"],
                    covered: ["Ctrl+Shift+O"]
                }
            ]
        },
        {
            title: "Media & Mini Ravel",
            items: [
                {
                    label: "Picture-in-Picture",
                    sequences: ["Ctrl+Shift+P"],
                    covered: ["Ctrl+Shift+P"]
                },
                {
                    label: "Open Mini Ravel",
                    sequences: ["Ctrl+Shift+L"],
                    covered: ["Ctrl+Shift+L"],
                    off: !peekOn
                },
                {
                    label: "Move Mini Ravel page into a Space",
                    sequences: ["Ctrl+O"],
                    covered: ["Ctrl+O"]
                }
            ]
        },
        {
            title: "Fallback",
            items: [
                {
                    label: "Open page in fallback browser",
                    sequences: ["Ctrl+Shift+F"],
                    covered: ["Ctrl+Shift+F"]
                },
                {
                    label: "Autofill Login",
                    sequences: ["Ctrl+Shift+\\"],
                    covered: ["Ctrl+Shift+\\", "Ctrl+Shift+|", "Ctrl+|"],
                    off: !credentialsOn
                }
            ]
        }
    ]
}

function allCoveredSequences(config) {
    var groups = shortcutGroups(config)
    var out = []
    for (var i = 0; i < groups.length; ++i) {
        var items = groups[i].items
        for (var j = 0; j < items.length; ++j) {
            var cov = items[j].covered || items[j].sequences || []
            for (var k = 0; k < cov.length; ++k) {
                if (out.indexOf(cov[k]) < 0)
                    out.push(cov[k])
            }
        }
    }
    return out
}
