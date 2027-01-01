pragma Singleton
import QtQuick

// Shared semantic icon map: defines one Lucide glyph per meaning so swapping an icon here
// updates the palette, menus, hover cards, sidebar, and popovers together (RAV-136, RAV-146).
QtObject {
    id: iconSet

    property var _overrides: ({})

    function _pick(meaning, fallback) {
        return (_overrides && _overrides[meaning] !== undefined && String(_overrides[meaning]).length > 0)
            ? String(_overrides[meaning])
            : fallback
    }

    readonly property string pinned: _pick("pinned", "pin")
    readonly property string unpinned: _pick("unpinned", "pin-off")
    readonly property string essential: _pick("essential", "star")
    readonly property string history: _pick("history", "history")
    readonly property string archived: _pick("archived", "archive")
    readonly property string asleep: _pick("asleep", "moon") // reserved (asleep palette rows are dimmed only)
    readonly property string frozen: _pick("frozen", "snowflake")
    readonly property string awake: _pick("awake", "sun")
    readonly property string unload: _pick("unload", "power")
    readonly property string settings: _pick("settings", "settings")
    readonly property string split: _pick("split", "split-view")
    readonly property string stack: _pick("stack", "layers")
    readonly property string miniRavel: _pick("mini-ravel", "picture-in-picture-2")
    readonly property string fallback: _pick("fallback", "external-link")
    readonly property string download: _pick("download", "download")
    readonly property string search: _pick("search", "search")
    readonly property string action: _pick("action", "lightning-bolt")
    readonly property string navigate: _pick("navigate", "corner-down-left")
    readonly property string webPage: _pick("web-page", "globe")
    readonly property string reader: _pick("reader", "book-open")
    readonly property string privacy: _pick("privacy", "shield-check")
    readonly property string boost: _pick("boost", "paintbrush")
    readonly property string passwords: _pick("passwords", "key-round")
    readonly property string sandboxed: _pick("sandboxed", "lock")
    readonly property string backgroundReads: _pick("background-reads", "eye")
    readonly property string interactive: _pick("interactive", "sliders-horizontal")
    readonly property string sendTo: _pick("send-to", "send")
    readonly property string assistant: _pick("assistant", "sparkle")
    readonly property string play: _pick("play", "play")
    readonly property string pause: _pick("pause", "pause")
    readonly property string close: _pick("close", "close")
    readonly property string reply: _pick("reply", "message-square")
    readonly property string folder: _pick("folder", "folder")
    readonly property string layoutGrid: _pick("layout-grid", "layout-grid")
    readonly property string check: _pick("check", "check")
    readonly property string sound: _pick("sound", "sound")
    readonly property string soundMuted: _pick("sound-muted", "sound-muted")
    readonly property string zoom: _pick("zoom", "zoom-in")
    readonly property string leftForYou: _pick("LeftForYou", "inbox")
    readonly property string clear: _pick("clear", "circle-x")
    readonly property string expand: _pick("expand", "chevron-down")
    readonly property string addTab: _pick("add-tab", "plus")
    readonly property string takeOut: _pick("take-out", "arrow-down-from-line")
    readonly property string moveLeft: _pick("move-left", "arrow-left")
    readonly property string moveRight: _pick("move-right", "arrow-right")
    readonly property string moveUp: _pick("move-up", "arrow-up")
    readonly property string moveDown: _pick("move-down", "arrow-down")

    readonly property var map: ({
        "pinned": pinned,
        "unpinned": unpinned,
        "essential": essential,
        "history": history,
        "archived": archived,
        "asleep": asleep,
        "frozen": frozen,
        "awake": awake,
        "unload": unload,
        "settings": settings,
        "split": split,
        "stack": stack,
        "mini-ravel": miniRavel,
        "fallback": fallback,
        "download": download,
        "search": search,
        "action": action,
        "navigate": navigate,
        "web-page": webPage,
        "reader": reader,
        "privacy": privacy,
        "boost": boost,
        "passwords": passwords,
        "sandboxed": sandboxed,
        "background-reads": backgroundReads,
        "interactive": interactive,
        "send-to": sendTo,
        "assistant": assistant,
        "play": play,
        "pause": pause,
        "close": close,
        "reply": reply,
        "folder": folder,
        "layout-grid": layoutGrid,
        "check": check,
        "sound": sound,
        "sound-muted": soundMuted,
        "zoom": zoom,
        "LeftForYou": leftForYou,
        "clear": clear,
        "expand": expand,
        "add-tab": addTab,
        "take-out": takeOut,
        "move-left": moveLeft,
        "move-right": moveRight,
        "move-up": moveUp,
        "move-down": moveDown
    })

    function resolve(meaningOrGlyph) {
        var k = String(meaningOrGlyph || "")
        if (k.length === 0)
            return ""
        return map.hasOwnProperty(k) ? map[k] : k
    }

    // #if RAVEL_BUILD_TESTS
    function setOverrideForTesting(meaning, glyph) {
        var next = Object.assign({}, _overrides || {})
        next[String(meaning)] = String(glyph)
        _overrides = next
    }
    // #endif

    // #if RAVEL_BUILD_TESTS
    function clearOverridesForTesting() {
        _overrides = ({})
    }
    // #endif
}
