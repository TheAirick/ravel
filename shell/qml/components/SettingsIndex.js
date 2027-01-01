.pragma library

// RAV-51 §1.1 and §5: the Settings page registry, rail groups and search index.
//
// Adding a page (for example RAV-48's Rules page once its engine lands):
//   1. add its slug to settings_page_slugs() in shell/src/model/SettingsRoutes.h,
//   2. add one entry to `pages` below (slug, title, glyph, group, optional intro / isNew),
//   3. add a Loader for it in SettingsPage.qml's `pageComponents` map,
//   4. add one index entry per row (`entries`). The settings test fails until every
//      settingsRow_* on the page has exactly one entry.
// A page only goes in the rail when it has real, working content.

var groups = [
    { id: "main", title: "" },
    { id: "browsing", title: "Browsing" },
    { id: "advanced", title: "Advanced" },
    { id: "ravel", title: "Ravel" }
]

var pages = [
    { slug: "general", title: "General", glyph: "settings", group: "main" },
    { slug: "appearance", title: "Appearance", glyph: "theme-system", group: "main" },
    { slug: "tabs", title: "Tabs", glyph: "collapsed-tabs", group: "main" },
    { slug: "performance", title: "Performance", glyph: "gauge", group: "main", isNew: true,
      intro: "How tabs sleep to save memory and battery. Memory here is what tabs really use, not the inflated total some tools show." },
    { slug: "passwords", title: "Passwords & Autofill", glyph: "key-round", group: "browsing" },
    { slug: "privacy", title: "Privacy", glyph: "shield-check", group: "browsing",
      intro: "Built-in ad, tracker, and cookie-banner blocking that stays offline on your device by default." },
    { slug: "boosts", title: "Site Boosts", glyph: "paintbrush", group: "browsing" },
    { slug: "media", title: "Media", glyph: "app-window-play", group: "browsing",
      intro: "Video and music, the sidebar player and Picture-in-Picture." },
    { slug: "fallback", title: "Fallback Browser", glyph: "external-link", group: "browsing",
      intro: "For the odd site that doesn't work in Ravel yet. Ctrl+Shift+F opens the current page there." },
    { slug: "shortcuts", title: "Shortcuts", glyph: "keyboard-shortcuts", group: "advanced" },
    { slug: "automation", title: "Automation", glyph: "sparkle", group: "advanced",
      intro: "Choose whether local scripts and assistants can read pages from specific Spaces. Off unless you turn it on." },
    { slug: "rules", title: "Rules", glyph: "file-code", group: "advanced", isNew: true,
      intro: "Site rules live in one file you edit yourself. Ravel reloads it every time you save." },
    { slug: "about", title: "About", glyph: "info", group: "ravel" }
]

var subPages = {
    "general/import": { parent: "general", title: "Import" },
    "about/licenses": { parent: "about", title: "Open-source licenses" }
}

function pageBySlug(slug) {
    for (var i = 0; i < pages.length; ++i) {
        if (pages[i].slug === slug)
            return pages[i]
    }
    return null
}

function pageIndex(slug) {
    for (var i = 0; i < pages.length; ++i) {
        if (pages[i].slug === slug)
            return i
    }
    return -1
}

function pagesInGroup(groupId) {
    var out = []
    for (var i = 0; i < pages.length; ++i) {
        if (pages[i].group === groupId)
            out.push(pages[i])
    }
    return out
}

// "general/import#x" -> { page: "general", sub: "import", path: "general/import", anchor: "x" }
function splitRoute(route) {
    var r = String(route || "").trim().toLowerCase()
    var anchor = ""
    var hash = r.indexOf("#")
    if (hash >= 0) {
        anchor = r.slice(hash + 1)
        r = r.slice(0, hash)
    }
    var parts = r.split("/").filter(function(p) { return p.length > 0 })
    var page = parts.length > 0 ? parts[0] : "general"
    if (!pageBySlug(page))
        page = "general"
    var sub = ""
    if (parts.length > 1 && subPages[page + "/" + parts[1]])
        sub = parts[1]
    return { page: page, sub: sub, path: sub.length > 0 ? (page + "/" + sub) : page, anchor: anchor }
}

// Pre-RAV-51 section names that are not page slugs (mirrors legacy_settings_section_route in
// SettingsRoutes.h). Used by the Mini Ravel host, which has no TabManager tab to normalise URLs.
var legacyRoutes = { "import": "general/import", "search": "general#search-engine" }

// Any route string ("appearance", "import", "general/import#x", "ravel://settings/tabs#y")
// -> canonical "path[#anchor]".
function normalizeRoute(route) {
    var r = String(route || "").trim()
    var lower = r.toLowerCase()
    var prefixes = ["ravel://settings", "about:settings", "about:preferences", "chrome://settings"]
    var matched = false
    for (var i = 0; i < prefixes.length; ++i) {
        if (lower === prefixes[i] || lower.indexOf(prefixes[i] + "/") === 0 || lower.indexOf(prefixes[i] + "#") === 0) {
            r = r.slice(prefixes[i].length)
            matched = true
            break
        }
    }
    var hash = r.indexOf("#")
    var path = (hash >= 0 ? r.slice(0, hash) : r).replace(/^\/+|\/+$/g, "").toLowerCase()
    var anchor = hash >= 0 ? r.slice(hash + 1).toLowerCase() : ""
    if (matched && path.length === 0 && anchor.length > 0) {
        // Legacy "ravel://settings#<section>".
        if (pageBySlug(anchor))
            return anchor
        if (legacyRoutes[anchor])
            return legacyRoutes[anchor]
        return "general"
    }
    if (!matched && path.indexOf("/") < 0 && !pageBySlug(path) && legacyRoutes[path])
        return legacyRoutes[path] + (anchor.length > 0 && legacyRoutes[path].indexOf("#") < 0 ? "#" + anchor : "")
    var split = splitRoute(path)
    if (!/^[a-z0-9-]{1,48}$/.test(anchor))
        anchor = ""
    return split.path + (anchor.length > 0 ? "#" + anchor : "")
}

function titleForRoute(path) {
    var r = splitRoute(path)
    if (r.sub.length > 0)
        return subPages[r.path].title
    var p = pageBySlug(r.page)
    return p ? p.title : "General"
}

// Row ID ("theme_glass_opacity", "boost_github.com") -> deep-link anchor ("theme-glass-opacity", "boost-github-com").
// Route path of an index entry: its page, plus the sub-page when the row lives on one.
function entryPath(entry) {
    if (!entry || !entry.page)
        return ""
    return entry.sub ? entry.page + "/" + entry.sub : entry.page
}

function anchorForId(id) {
    return String(id || "").toLowerCase().replace(/[^a-z0-9]+/g, "-").replace(/^-+|-+$/g, "").slice(0, 48)
}

// ---- Search index (§5.1) ----
// kind: toggle | dropdown | segmented | slider | swatches | text | chips | page | link | block | info | shortcut | where
// Rows whose IDs are generated per item are listed as templates (prefix + live model).
var entries = [
    // General
    { id: "search_engine", page: "general", card: "Search", title: "Search engine",
      desc: "Used when you type words into the address bar.", keywords: ["default", "google", "kagi", "duckduckgo", "address bar", "omnibox"],
      key: "search.engine", kind: "dropdown" },
    { id: "search_custom_url", page: "general", card: "Search", title: "Custom search URL",
      desc: "A web address with %s where your search words go.", keywords: ["template", "query"],
      key: "search.custom_url", kind: "text" },
    { id: "scrolling_smooth", page: "general", card: "Scrolling", title: "Smooth scrolling",
      desc: "Mouse wheel scrolling glides instead of jumping.",
      keywords: ["scroll", "wheel", "mouse", "touchpad", "glide", "fling", "inertia", "momentum", "animation", "reduced motion"],
      key: "scrolling.smooth", kind: "toggle" },
    { id: "palette_provider", page: "general", card: "Command Palette", title: "Command palette",
      desc: "Ravel's own palette, or hand search to your desktop launcher.", keywords: ["launcher", "rofi", "fuzzel", "walker", "anyrun", "ctrl k"],
      key: "palette.provider", kind: "dropdown" },
    { id: "palette_enabled", page: "general", card: "Command Palette", title: "Let your desktop launcher search Ravel",
      desc: "Open tabs, Spaces and actions show up in your launcher.", keywords: ["launcher", "integration"],
      key: "palette.enabled", kind: "toggle" },
    { id: "palette_disable_builtin_when_external", page: "general", card: "Command Palette", title: "Hide the built-in palette",
      desc: "Only when your desktop launcher is in charge.", keywords: ["launcher"],
      key: "palette.disable_builtin_when_external", kind: "toggle" },
    { id: "palette_helper", page: "general", card: "Command Palette", title: "Launcher command",
      desc: "Copy the command your desktop launcher runs to search Ravel.", keywords: ["copy"],
      key: "", kind: "info" },
    { id: "peek_enabled", page: "general", card: "Mini Ravel", title: "Use Mini Ravel",
      desc: "A small floating window for quick looks.", keywords: ["peek", "floating", "popup", "small window"],
      key: "peek.enabled", kind: "toggle" },
    { id: "peek_open_external_links_in_peek", page: "general", card: "Mini Ravel", title: "Open links from other apps in Mini Ravel",
      desc: "Links from chat or mail open small, not as tabs.", keywords: ["peek", "external", "default browser"],
      key: "peek.open_external_links_in_peek", kind: "toggle" },
    { id: "peek_new_tab_links", page: "general", card: "Mini Ravel", title: "Open new-tab links in Mini Ravel",
      desc: "Links that ask for a new tab or window open in Mini Ravel instead.", keywords: ["mini ravel", "peek", "new tab", "links", "target blank", "window"],
      key: "peek.new_tab_links", kind: "toggle" },
    { id: "peek_pinned_links", page: "general", card: "Mini Ravel", title: "Links to other sites from Essentials and Pinned tabs",
      desc: "Open links to another website in Mini Ravel instead of leaving your Essential or pinned tab.", keywords: ["mini ravel", "peek", "links", "other sites", "essentials", "pinned"],
      key: "peek.pinned_links", kind: "dropdown" },
    { id: "peek_tab_links", page: "general", card: "Mini Ravel", title: "Links to other sites from other tabs",
      desc: "Choose whether links to another website from ordinary tabs open normally or in Mini Ravel.", keywords: ["mini ravel", "peek", "links", "other sites", "tabs", "ordinary"],
      key: "peek.tab_links", kind: "dropdown" },
    { id: "import", page: "general", card: "Your Data", title: "Import from another browser",
      desc: "Bookmarks, pinned tabs and Essentials from Ardia, Chromium, Helium or Firefox.", keywords: ["bookmarks", "migrate", "chrome", "firefox"],
      key: "", kind: "page" },
    { id: "config_folder", page: "general", card: "Your Data", title: "Open the config folder",
      desc: "~/.config/ravel", keywords: ["config.toml", "theme.toml", "files", "dotfiles"],
      key: "", kind: "link" },

    // Appearance
    { id: "theme_mode", page: "appearance", card: "Theme", title: "Theme",
      desc: "Match your desktop, or pick one.", keywords: ["dark", "light", "system", "mode"],
      key: "theme.mode", kind: "segmented" },
    { id: "theme_accent", page: "appearance", card: "Theme", title: "Accent color",
      desc: "Used for focus, selection, and Spaces without a color.", keywords: ["colour", "highlight"],
      key: "theme.accent", kind: "swatches" },
    { id: "appearance_app_icon", page: "appearance", card: "App Icon", title: "App icon",
      desc: "Carbon, Vapor, Slate or Indigo.", keywords: ["logo", "dock icon"],
      key: "appearance.app_icon", kind: "block" },
    { id: "appearance_app_icon_desktop", page: "appearance", card: "App Icon", title: "Use in dock and app launcher",
      desc: "Shows this icon outside Ravel too.", keywords: ["desktop icon", "taskbar"],
      key: "appearance.app_icon_desktop", kind: "toggle" },
    { id: "window_glass", page: "appearance", card: "Glass", title: "Glass effect",
      desc: "Frosted, see-through sidebar.", keywords: ["blur", "transparency", "translucent", "frosted"],
      key: "window.glass", kind: "segmented" },
    { id: "theme_glass_opacity", page: "appearance", card: "Glass", title: "Glass opacity",
      desc: "How solid the sidebar looks.", keywords: ["transparency", "blur", "see-through", "translucent"],
      key: "theme.glass_opacity", kind: "slider" },
    { id: "theme_glass_tint", page: "appearance", card: "Glass", title: "Glass tint",
      desc: "A soft color behind the glass.", keywords: ["colour", "blur"],
      key: "theme.glass_tint", kind: "swatches" },
    { id: "chrome_mode", page: "appearance", card: "Layout", title: "Layout",
      desc: "Show the sidebar, or hide all browser controls.", keywords: ["zero-chrome", "zen", "minimal", "hide sidebar"],
      key: "chrome.mode", kind: "segmented" },
    { id: "sidebar_side", page: "appearance", card: "Layout", title: "Sidebar side",
      desc: "Left or right.", keywords: ["position"],
      key: "sidebar.side", kind: "segmented" },
    { id: "sidebar_density", page: "appearance", card: "Layout", title: "Density",
      desc: "Spacing of tabs and controls.", keywords: ["compact", "comfortable", "spacing", "size"],
      key: "sidebar.density", kind: "segmented" },
    { id: "window_inset", page: "appearance", card: "Layout", title: "Window inset",
      desc: "Gap between the page and the window edge.", keywords: ["margin", "padding", "gap"],
      key: "window.inset", kind: "slider" },
    { id: "window_radius", page: "appearance", card: "Layout", title: "Corner radius",
      desc: "Roundness of the page corners.", keywords: ["rounded", "corners"],
      key: "window.radius", kind: "slider" },
    { id: "window_controls", page: "appearance", card: "Layout", title: "Window controls",
      desc: "Close and minimize buttons.", keywords: ["titlebar", "traffic lights", "maximize"],
      key: "window.controls", kind: "segmented" },
    { id: "motion_mode", page: "appearance", card: "Motion", title: "Motion",
      desc: "Turn animations down.", keywords: ["animation", "reduced motion", "accessibility"],
      key: "motion.mode", kind: "segmented" },
    { id: "motion_bounce", page: "appearance", card: "Motion", title: "Bounce",
      desc: "How much things spring as they settle.", keywords: ["spring", "overshoot", "wobble", "playful", "animation"],
      key: "motion.bounce", kind: "segmented" },

    // Tabs
    { id: "tabs_essential_glow", page: "tabs", card: "Essentials", title: "Essential tab glow",
      desc: "The glow around your active Essential.", keywords: ["essentials", "highlight"],
      key: "tabs.essential_glow", kind: "segmented" },
    { id: "tabs_new_tab_page", page: "tabs", card: "Start page", title: "New tabs open",
      desc: "What appears on New Tab or when your Space has no open tabs.",
      keywords: ["start page", "home", "blank", "new tab", "search box", "website"],
      key: "tabs.new_tab_page", kind: "segmented" },
    { id: "tabs_new_tab_url", page: "tabs", card: "Start page", title: "Website address",
      desc: "Address opened by New Tab when set to A website.",
      keywords: ["new tab url", "homepage", "kagi", "start page"],
      key: "tabs.new_tab_url", kind: "text" },
    { id: "tabs_start_page_layout", page: "tabs", card: "Start page", title: "Start page layout",
      desc: "Sections shown on the start page.",
      keywords: ["search only", "shortcuts", "recent tabs"],
      key: "tabs.start_page_layout", kind: "dropdown" },
    { id: "tabs_start_page_shortcut_labels", page: "tabs", card: "Start page", title: "Shortcut labels",
      desc: "Show site names under shortcut icons.",
      keywords: ["start page", "tiles", "names", "icons"],
      key: "tabs.start_page_shortcut_labels", kind: "toggle" },
    { id: "tabs_start_page_shortcuts", page: "tabs", card: "Start page", title: "Shortcuts show",
      desc: "Show your Essentials, your own shortcuts, or both.",
      keywords: ["start page", "tiles", "essentials", "pins"],
      key: "tabs.start_page_shortcuts", kind: "segmented" },
    { id: "tabs_link_open_position", page: "tabs", card: "Opening", title: "Middle-clicked links open",
      desc: "Where new tabs from links appear.", keywords: ["middle click", "new tab"],
      key: "tabs.link_open_position", kind: "segmented" },
    { id: "tabs_switch_on_middle_click", page: "tabs", card: "Opening", title: "Switch to the new tab on middle-click",
      desc: "Leave this off to keep reading the current page when you middle-click a link.", keywords: ["middle click", "background", "foreground", "focus"],
      key: "tabs.switch_on_middle_click", kind: "toggle" },
    { id: "tabs_inherit_folder", page: "tabs", card: "Opening", title: "Keep folder links in their folder",
      desc: "Links from a tab in a folder open in that folder.", keywords: ["groups"],
      key: "tabs.inherit_folder", kind: "toggle" },
    { id: "sidebar_new_tab_position", page: "tabs", card: "Opening", title: "New tab position",
      desc: "Top or bottom of the list.", keywords: ["order"],
      key: "sidebar.new_tab_position", kind: "segmented" },
    { id: "tabs_close_button_behavior", page: "tabs", card: "Closing", title: "Hover close button",
      desc: "What the × on a tab does first.", keywords: ["unload", "x button"],
      key: "tabs.close_button_behavior", kind: "segmented" },
    { id: "tabs_show_close_on_active", page: "tabs", card: "Closing", title: "Always show close on the active tab",
      desc: "", keywords: ["x button"],
      key: "tabs.show_close_on_active", kind: "toggle" },
    { id: "tabs_hover_cards", page: "tabs", card: "Closing", title: "Show tab hover cards",
      desc: "Pause on a tab to see its title and quick actions.", keywords: ["preview", "tooltip"],
      key: "tabs.hover_cards", kind: "toggle" },
    { id: "tabs_archive_after", page: "tabs", card: "Tidying", title: "Auto-archive idle tabs",
      desc: "Unused Today tabs move to the Archive.", keywords: ["cleanup", "today"],
      key: "tabs.archive_after", kind: "dropdown" },
    { id: "sidebar_stack_popover_trigger", page: "tabs", card: "Tidying", title: "Stacked tabs open on",
      desc: "Click or hover.", keywords: ["stack", "popover"],
      key: "sidebar.stack_popover_trigger", kind: "segmented" },
    { id: "tabs_collapsed_group_shows", page: "tabs", card: "Tidying", title: "Collapsed folder shows",
      desc: "Which tabs stay visible in a folder you folded up.", keywords: ["groups"],
      key: "tabs.collapsed_group_shows", kind: "segmented" },
    { id: "tabs_sleep_moved", page: "tabs", card: "Sleep & Memory", title: "Sleep and memory settings moved to Performance",
      desc: "", keywords: ["freeze", "unload"],
      key: "", kind: "page" },

    // Performance (RAV-48 §2.6)
    { id: "lifecycle_essentials", page: "performance", card: "Defaults", title: "Essentials",
      desc: "How Essentials sleep: Always awake, Doze, Freeze or Unload after.", keywords: ["sleep", "freeze", "doze", "unload", "memory"],
      key: "lifecycle.essentials.sleep", kind: "dropdown" },
    { id: "lifecycle_pinned", page: "performance", card: "Defaults", title: "Pinned tabs & folders",
      desc: "Folders can override this from their menu.", keywords: ["sleep", "freeze", "doze", "unload", "memory", "pinned"],
      key: "lifecycle.pinned.sleep", kind: "dropdown" },
    { id: "lifecycle_today", page: "performance", card: "Defaults", title: "Today tabs",
      desc: "Everything else.", keywords: ["sleep", "freeze", "doze", "unload", "discard", "memory", "ram"],
      key: "lifecycle.today.sleep", kind: "dropdown" },
    { id: "lifecycle_notifications_doze", page: "performance", card: "Defaults", title: "Doze sites that send notifications",
      desc: "Gmail, Discord and other sites you allowed to notify you keep running.", keywords: ["sleep", "notifications", "doze"],
      key: "lifecycle.notifications_doze", kind: "toggle" },
    { id: "lifecycle_freeze_after", page: "performance", card: "Defaults", title: "Start sleeping after",
      desc: "How long a tab must be hidden before it dozes or freezes.", keywords: ["sleep", "freeze", "suspend", "pause"],
      key: "lifecycle.freeze_after", kind: "dropdown" },
    { id: "lifecycle_memory_budget", page: "performance", card: "Defaults", title: "Memory limit",
      desc: "Unloads sleeping tabs early when Ravel uses more than this.", keywords: ["ram", "memory", "budget", "limit", "unload", "sleep"],
      key: "lifecycle.memory_budget", kind: "dropdown" },
    { id: "lifecycle_psi_discard", page: "performance", card: "Defaults", title: "Free memory when the system runs low",
      desc: "Also unloads older sleeping tabs early when your computer runs short of memory.", keywords: ["ram", "oom", "psi", "pressure"],
      key: "lifecycle.psi_discard", kind: "toggle" },
    { id: "lifecycle_exempt_audio", page: "performance", card: "Defaults", title: "Keep tabs playing sound awake",
      desc: "", keywords: ["sleep", "music", "sound", "audio"],
      key: "lifecycle.exempt_audio", kind: "toggle" },
    { id: "lifecycle_enabled", page: "performance", card: "Defaults", title: "Let hidden tabs sleep",
      desc: "Turn off to keep every tab awake.", keywords: ["sleep", "suspend", "battery", "ram", "freeze", "pause"],
      key: "lifecycle.enabled", kind: "toggle" },

    // Passwords & Autofill
    { id: "credentials_enabled", page: "passwords", card: "Autofill", title: "Enable password autofill",
      desc: "Offer saved logins and verification codes from your password manager.", keywords: ["login", "credentials"],
      key: "credentials.enabled", kind: "toggle" },
    { id: "credentials_provider", page: "passwords", card: "Autofill", title: "Password manager",
      desc: "Where Ravel looks up saved logins.", keywords: ["1password", "bitwarden", "keepassxc", "pass", "vault"],
      key: "credentials.provider", kind: "dropdown" },
    { id: "credentials_status", page: "passwords", card: "Autofill", title: "Password manager status",
      desc: "Whether your password manager is connected.", keywords: ["unlock"],
      key: "", kind: "info" },
    { id: "credentials_inline_popup", page: "passwords", card: "Autofill", title: "Show autofill dropdown on login fields",
      desc: "A dropdown under login and password fields.", keywords: ["popup", "suggestions"],
      key: "credentials.inline_popup", kind: "toggle" },
    { id: "credentials_fill_totp", page: "passwords", card: "Autofill", title: "Offer one-time codes (2FA)",
      desc: "A quick Fill Code button for saved one-time codes.", keywords: ["totp", "two-factor", "otp", "mfa"],
      key: "credentials.fill_totp", kind: "toggle" },
    { id: "credentials_privacyNote", page: "passwords", card: "Autofill", title: "How autofill stays private",
      desc: "Ravel never stores your passwords.", keywords: ["privacy", "security"],
      key: "", kind: "info" },

    // Privacy
    { id: "privacy_block_ads_and_trackers", page: "privacy", card: "Blocking", title: "Block ads and trackers",
      desc: "Block ads and tracking scripts as pages load.", keywords: ["ads", "trackers", "tracking", "blocking", "privacy", "shield"],
      key: "privacy.block_ads_and_trackers", kind: "toggle" },
    { id: "privacy_hide_cookie_popups", page: "privacy", card: "Blocking", title: "Hide cookie pop-ups",
      desc: "Hide cookie consent banners on websites.", keywords: ["cookie", "cookies", "consent", "banner", "popups", "notices"],
      key: "privacy.hide_cookie_popups", kind: "toggle" },
    { id: "privacy_update_lists_daily", page: "privacy", card: "Blocking", title: "Update block lists daily",
      desc: "Check for updated block lists once a day.", keywords: ["updates", "daily", "lists", "refresh", "offline"],
      key: "privacy.update_lists_daily", kind: "toggle" },
    { id: "privacy_allowed_sites", page: "privacy", card: "Allowed sites", title: "Allowed sites",
      desc: "Websites where ad and cookie blocking stays off.", keywords: ["allowlist", "exceptions", "sites", "per-site", "ads"],
      key: "privacy.allowed_sites", kind: "text" },

    // Site Boosts
    { id: "boosts_enabled", page: "boosts", card: "Site Boosts", title: "Enable Site Boosts",
      desc: "Apply your own per-site styles, with live reload.", keywords: ["css", "userstyles", "custom style"],
      key: "boosts.enabled", kind: "toggle" },
    { id: "boosts_allow_js", page: "boosts", card: "Site Boosts", title: "Allow custom scripts",
      desc: "Lets matching script files run when a page finishes loading.", keywords: ["javascript", "userscripts"],
      key: "boosts.allow_js", kind: "toggle" },
    { id: "boosts_manage", page: "boosts", card: "Sites", title: "Create a boost or open the boosts folder",
      desc: "", keywords: ["css", "folder", "new boost"],
      key: "", kind: "block" },

    // Media
    { id: "media_auto_pip", page: "media", card: "Media", title: "Auto picture-in-picture",
      desc: "Pop playing video out when you switch tabs.", keywords: ["pip", "video"],
      key: "media.auto_pip", kind: "toggle" },
    { id: "media_mpris", page: "media", card: "Media", title: "System media controls",
      desc: "Use media keys and your desktop's player controls.", keywords: ["mpris", "media keys"],
      key: "media.mpris", kind: "toggle" },
    { id: "media_mini_player", page: "media", card: "Sidebar Player", title: "Mini player in sidebar",
      desc: "Show what's playing at the bottom of the sidebar.", keywords: ["music", "now playing"],
      key: "media.mini_player", kind: "toggle" },
    { id: "media_hide_when_watching", page: "media", card: "Sidebar Player", title: "Hide while you're watching it",
      desc: "Tuck the player away while its tab is on screen.", keywords: ["mini player", "video", "hide"],
      key: "media.hide_when_watching", kind: "toggle" },
    { id: "media_playing_elsewhere", page: "media", card: "Sidebar Player", title: "Playing media",
      desc: "When you switch to another Space.", keywords: ["spaces", "follow", "pause", "music", "mini player"],
      key: "media.playing_elsewhere", kind: "dropdown" },
    { id: "media_paused_elsewhere", page: "media", card: "Sidebar Player", title: "Paused media",
      desc: "Videos you paused, even after their tab goes to sleep.", keywords: ["spaces", "follow", "mini player"],
      key: "media.paused_elsewhere", kind: "segmented" },
    { id: "media_left_paused", page: "media", card: "Sidebar Player", title: "Paused videos you switch away from",
      desc: "Keep paused videos in the sidebar player stack when you switch away or play another video.",
      keywords: ["paused", "switch", "hide", "mini player", "video", "stack"],
      key: "media.left_paused", kind: "segmented" },
    { id: "media_keep_paused", page: "media", card: "Sidebar Player", title: "Keep paused media",
      desc: "So you can pick up where you left off.", keywords: ["resume", "dismiss", "mini player"],
      key: "media.keep_paused", kind: "dropdown" },

    // Fallback Browser
    { id: "fallback_browser", page: "fallback", card: "Browser", title: "Fallback browser",
      desc: "The browser that opens sites Ravel can't show yet.", keywords: ["chrome", "firefox", "ardia", "helium"],
      key: "fallback.browser", kind: "dropdown" },
    { id: "fallback_custom_command", page: "fallback", card: "Browser", title: "Custom command",
      desc: "Use a program name, a path, or a full command.", keywords: ["program"],
      key: "fallback.browser", kind: "text" },
    { id: "fallback_auto_redirect", page: "fallback", card: "Browser", title: "Open listed sites automatically",
      desc: "Listed sites skip Ravel and open in your fallback browser.", keywords: ["redirect"],
      key: "fallback.auto_redirect", kind: "toggle" },
    { id: "fallback_domains", page: "fallback", card: "Sites", title: "Sites that always open in fallback",
      desc: "", keywords: ["domains", "list"],
      key: "fallback.domains", kind: "chips" },

    // Shortcuts
    { id: "vim_enabled", page: "shortcuts", card: "Vim Link Hints", title: "Enable Vim link hints",
      desc: "Press f to follow a link by keyboard.", keywords: ["vimium", "keyboard", "hints"],
      key: "vim.enabled", kind: "toggle" },
    { id: "vim_hint_chars", page: "shortcuts", card: "Vim Link Hints", title: "Hint characters",
      desc: "Letters used to label visible links.", keywords: ["vimium", "letters"],
      key: "vim.hint_chars", kind: "text" },
    { id: "actions_enabled", page: "shortcuts", card: "Right-Click Actions", title: "Enable right-click actions",
      desc: "Send-To-Anything actions in page right-click menus.", keywords: ["context menu", "send to"],
      key: "actions.enabled", kind: "toggle" },
    { id: "actions_folder", page: "shortcuts", card: "Right-Click Actions", title: "Custom actions folder",
      desc: "Add your own right-click actions.", keywords: ["context menu", "scripts"],
      key: "", kind: "block" },

    // Automation
    { id: "automation_enabled", page: "automation", card: "Local Access", title: "Allow local scripts & assistants",
      desc: "Let local scripts or desktop assistants read pages from Spaces you choose.", keywords: ["agent", "ai", "socket", "api", "mcp"],
      key: "automation.enabled", kind: "toggle" },
    { id: "automation_space_enabled", page: "automation", card: "Local Access", title: "Dedicated Automation Space",
      desc: "A separate background Space for scripts and assistants.", keywords: ["agent", "sandbox"],
      key: "automation.space_enabled", kind: "toggle" },
    { id: "automation_upload_folders", page: "automation", card: "Local Access", title: "Folders agents may upload from",
      desc: "Only regular files inside these folders can be uploaded by agents.", keywords: ["agent", "upload", "files", "folders", "pictures", "downloads"],
      key: "automation.upload_folders", kind: "chips" },

    // Rules (RAV-48 step 5): read-only views of rules.toml
    { id: "rules_files", page: "rules", card: "Files", title: "Rules file",
      desc: "Open rules.toml in your editor, or create it from commented examples.", keywords: ["rules.toml", "site rules", "per-site", "sleep", "editor"],
      key: "", kind: "block" },
    { id: "rules_list", page: "rules", card: "Rules", title: "Your rules",
      desc: "Every rule, top to bottom. The first match wins.", keywords: ["site rules", "per-site", "sleep", "doze", "freeze", "unload"],
      key: "", kind: "block" },
    { id: "rules_test", page: "rules", card: "Test a link", title: "Test a link",
      desc: "See which rule decides a link.", keywords: ["site rules", "url", "match"],
      key: "", kind: "block" },

    // About
    { id: "about_update", page: "about", card: "Ravel", title: "Updates",
      desc: "Ravel is updated by your package manager.", keywords: ["update", "upgrade", "restart", "version"],
      key: "", kind: "info" },
    { id: "about_channel", page: "about", card: "Build", title: "Release channel",
      desc: "", keywords: ["nightly", "stable", "version"],
      key: "", kind: "info" },
    { id: "about_engine", page: "about", card: "Build", title: "Web engine",
      desc: "", keywords: ["ladybird", "libweb", "version"],
      key: "", kind: "info" },
    { id: "about_qt", page: "about", card: "Build", title: "Qt",
      desc: "", keywords: ["version"],
      key: "", kind: "info" },
    { id: "about_built_with", page: "about", card: "Build", title: "Built with",
      desc: "", keywords: ["nix", "architecture"],
      key: "", kind: "info" },
    { id: "about_release_notes", page: "about", card: "Links", title: "Release notes",
      desc: "", keywords: ["changelog", "what's new"],
      key: "", kind: "link" },
    { id: "about_report_problem", page: "about", card: "Links", title: "Report a problem",
      desc: "Review your version and system details on GitHub before posting.", keywords: ["report", "problem", "bug", "issue", "feedback"],
      key: "", kind: "link" },
    { id: "about_star", page: "about", card: "Links", title: "Star Ravel on GitHub",
      desc: "", keywords: ["github", "source code"],
      key: "", kind: "link" },
    { id: "about_website", page: "about", card: "Links", title: "ravelbrowser.com",
      desc: "", keywords: ["website", "homepage"],
      key: "", kind: "link" },
    { id: "about_copy_version", page: "about", card: "More", title: "Copy version info",
      desc: "", keywords: ["version", "debug", "support"],
      key: "", kind: "action" },
    { id: "about_licenses", page: "about", card: "More", title: "Open-source licenses",
      desc: "", keywords: ["license", "credits", "legal"],
      key: "", kind: "page" },
    { id: "about_crash_log", page: "about", card: "Crash log", title: "Crash log",
      desc: "Recent page crashes kept on this computer only.",
      keywords: ["crash", "crashes", "diagnostics", "log", "error", "copy", "clear"],
      key: "", kind: "block" },
    // About → Open-source licenses sub-page (rows expand to the full licence text).
    { id: "license_ladybird", page: "about", sub: "licenses", card: "Open-source licenses", title: "Ladybird",
      desc: "Web engine · BSD 2-Clause", keywords: ["license", "credits", "engine"],
      key: "", kind: "info" },
    { id: "license_qt", page: "about", sub: "licenses", card: "Open-source licenses", title: "Qt",
      desc: "Interface toolkit · LGPL-3.0", keywords: ["license", "credits", "lgpl"],
      key: "", kind: "info" },
    { id: "license_inter", page: "about", sub: "licenses", card: "Open-source licenses", title: "Inter",
      desc: "Interface typeface · SIL OFL 1.1", keywords: ["license", "credits", "font"],
      key: "", kind: "info" },
    { id: "license_lucide", page: "about", sub: "licenses", card: "Open-source licenses", title: "Lucide",
      desc: "Icons · ISC", keywords: ["license", "credits", "icons"],
      key: "", kind: "info" },
    { id: "license_tomlplusplus", page: "about", sub: "licenses", card: "Open-source licenses", title: "toml++",
      desc: "Settings file reader · MIT", keywords: ["license", "credits", "toml", "config"],
      key: "", kind: "info" },
    { id: "license_easylist", page: "about", sub: "licenses", card: "Open-source licenses", title: "EasyList",
      desc: "Ad, tracker, and cookie-notice block lists · GPL-3.0-or-later / CC-BY-SA-3.0", keywords: ["easylist", "easyprivacy", "cookie", "license", "credits", "gpl", "cc-by-sa"],
      key: "", kind: "info" },

    // "Where is it" entries (Q5): not rows, they explain where a setting lives.
    { id: "where_reader_typography", page: "", card: "Reader Mode", title: "Reader Mode font, size and width",
      desc: "In Reader Mode, use the Aa menu in the reader toolbar.", keywords: ["font size", "typography", "line height", "reading", "text size"],
      key: "reader", kind: "where" }
]

// Rows generated per item. Their IDs are prefix + item ID; anchors are slugged.
var templates = [
    { prefix: "boost_", page: "boosts", card: "Sites", key: "boosts.disabled_domains", kind: "toggle" },
    { prefix: "action_", page: "shortcuts", card: "Right-Click Actions", key: "actions.disabled", kind: "toggle" },
    { prefix: "customAction_", page: "shortcuts", card: "Right-Click Actions", key: "actions.disabled", kind: "toggle" },
    { prefix: "space_trust_", page: "automation", card: "Spaces", key: "automation.spaces.<id>.trust", kind: "segmented", title: "Access" },
    { prefix: "space_agent_mode_", page: "automation", card: "Spaces", key: "automation.spaces.<id>.agent_mode", kind: "dropdown", title: "Agent mode" },
    { prefix: "space_shared_only_", page: "automation", card: "Spaces", key: "automation.spaces.<id>.shared_only", kind: "toggle", title: "Only what I share" },
    { prefix: "space_public_web_", page: "automation", card: "Spaces", key: "automation.spaces.<id>.web", kind: "toggle", title: "Let agents browse public websites" },
    { prefix: "space_logins_", page: "automation", card: "Spaces", key: "automation.spaces.<id>.allow_agent_auth", kind: "segmented", title: "Logins" },
    { prefix: "space_sign_out_", page: "automation", card: "Spaces", key: "", kind: "action", title: "Sign out agents" },
    { prefix: "space_domains_", page: "automation", card: "Spaces", key: "automation.spaces.<id>.domains", kind: "chips", title: "Allowed websites" }
]

function entryById(id) {
    for (var i = 0; i < entries.length; ++i) {
        if (entries[i].id === id)
            return entries[i]
    }
    return null
}

function templateForId(id) {
    for (var i = 0; i < templates.length; ++i) {
        if (String(id).indexOf(templates[i].prefix) === 0)
            return templates[i]
    }
    return null
}

// ---- Matching (§5.2) ----

function fold(text) {
    var s = String(text || "").toLowerCase()
    if (s.normalize)
        s = s.normalize("NFD").replace(/[̀-ͯ]/g, "")
    return s
}

function words(text) {
    return fold(text).split(/[^a-z0-9%]+/).filter(function(w) { return w.length > 0 })
}

function anyWordStartsWith(wordList, q) {
    for (var i = 0; i < wordList.length; ++i) {
        if (wordList[i].indexOf(q) === 0)
            return true
    }
    return false
}

// Returns 0 (best) .. 5, or -1 when not every query word matches.
function scoreEntry(entry, queryWords, rawQuery) {
    var titleW = words(entry.title)
    var kwW = words((entry.keywords || []).join(" "))
    var placeW = words(String(entry.card || "") + " " + String(entry.pageTitle || ""))
    var descW = words(entry.desc)
    var keyW = words(entry.key)
    var where = 0
    for (var i = 0; i < queryWords.length; ++i) {
        var q = queryWords[i]
        if (anyWordStartsWith(titleW, q))
            where = Math.max(where, 1)
        else if (anyWordStartsWith(kwW, q))
            where = Math.max(where, 2)
        else if (anyWordStartsWith(placeW, q))
            where = Math.max(where, 3)
        else if (anyWordStartsWith(descW, q))
            where = Math.max(where, 4)
        else if (anyWordStartsWith(keyW, q))
            where = Math.max(where, 5)
        else
            return -1
    }
    if (where === 1 && fold(entry.title).indexOf(rawQuery) === 0)
        return 0
    return where
}

// Live per-item rows (boost domains, actions, Spaces) from the models the page passes in.
function expandTemplates(ctx) {
    var out = []
    if (!ctx)
        return out
    var i
    var boosts = ctx.boostDomains || []
    for (i = 0; i < boosts.length; ++i) {
        var d = String(boosts[i].domain || "")
        if (d.length > 0)
            out.push({ id: "boost_" + d, page: "boosts", card: "Sites", title: d, desc: "Site boost", keywords: ["css", "style"],
                       key: "boosts.disabled_domains", kind: "toggle" })
    }
    var actions = ctx.builtinActions || []
    for (i = 0; i < actions.length; ++i) {
        out.push({ id: "action_" + String(actions[i].id || ""), page: "shortcuts", card: "Right-Click Actions",
                   title: String(actions[i].label || actions[i].id || ""), desc: "Right-click action", keywords: ["context menu"],
                   key: "actions.disabled", kind: "toggle" })
    }
    var custom = ctx.customActions || []
    for (i = 0; i < custom.length; ++i) {
        out.push({ id: "customAction_" + String(custom[i].id || ""), page: "shortcuts", card: "Right-Click Actions",
                   title: String(custom[i].label || custom[i].id || ""), desc: "Custom right-click action", keywords: ["context menu"],
                   key: "actions.disabled", kind: "toggle" })
    }
    var spaces = ctx.spaces || []
    for (i = 0; i < spaces.length; ++i) {
        var sid = String(spaces[i].id || "")
        var sname = String(spaces[i].name || sid)
        var autoOn = spaces[i].automationOn !== false
        if (autoOn)
            out.push({ id: "space_trust_" + sid, page: "automation", card: sname, title: "Access for " + sname,
                       desc: "", keywords: ["automation", "agent", "read-only", "control site"], key: "automation.spaces." + sid + ".trust", kind: "segmented" })
        if (spaces[i].hasAgentMode)
            out.push({ id: "space_agent_mode_" + sid, page: "automation", card: sname, title: "Agent mode for " + sname,
                       desc: "Choose Smart, Lightweight, Interactive, or Visual. Access stays the same.",
                       keywords: ["automation", "agent", "mode", "smart", "lightweight", "interactive", "visual", "memory"],
                       key: "automation.spaces." + sid + ".agent_mode", kind: "dropdown" })
        if (spaces[i].canShare)
            out.push({ id: "space_shared_only_" + sid, page: "automation", card: sname, title: "Only what I share in " + sname,
                       desc: "Limit agents to shared folders and Essentials.", keywords: ["automation", "agent", "sharing", "pinned"],
                       key: "automation.spaces." + sid + ".shared_only", kind: "toggle" })
        if (autoOn)
            out.push({ id: "space_public_web_" + sid, page: "automation", card: sname, title: "Let agents browse public websites in " + sname,
                       desc: "", keywords: ["automation", "internet"], key: "automation.spaces." + sid + ".web", kind: "toggle" })
        out.push({ id: "space_logins_" + sid, page: "automation", card: sname, title: "Logins for " + sname,
                   desc: sid === "automation" ? "Its own, kept, Private, or Share saved logins." : "Off, Sandboxed (no logins), or Share saved logins.",
                   keywords: ["automation", "agent", "logins", "signed in", "signed out", "stay signed in", "sandbox", "sandboxed", "private", "cookies", "share saved logins"],
                   key: "automation.spaces." + sid + ".logins", kind: "segmented" })
        if (autoOn)
            out.push({ id: "space_domains_" + sid, page: "automation", card: sname, title: "Allowed websites in " + sname,
                       desc: "", keywords: ["automation", "agent", "domains"], key: "automation.spaces." + sid + ".domains", kind: "chips" })
        if (autoOn && sid === "automation")
            out.push({ id: "space_sign_out_" + sid, page: "automation", card: sname, title: "Sign out agents",
                       desc: "Signs agents out of every website and deletes their saved logins.",
                       keywords: ["automation", "agent", "logins", "log out", "logout", "cookies", "wipe", "clear"],
                       key: "", kind: "action" })
    }
    return out
}

// Shortcut catalog entries become read-only search hits on the Shortcuts page.
function shortcutEntries(groupsList) {
    var out = []
    var list = groupsList || []
    for (var g = 0; g < list.length; ++g) {
        var items = list[g].items || []
        for (var i = 0; i < items.length; ++i) {
            var label = String(items[i].label || "")
            out.push({ id: "shortcut_" + anchorForId(String(list[g].title) + "-" + label).replace(/-/g, "_"),
                       page: "shortcuts", card: String(list[g].title || ""), title: label, desc: "", keywords: ["shortcut", "keyboard", "key"],
                       key: "", kind: "shortcut", sequences: items[i].sequences || [], anchorTarget: "shortcuts" })
        }
    }
    return out
}

function cloneEntry(entry, extra) {
    var out = {}
    for (var k in entry) {
        if (Object.prototype.hasOwnProperty.call(entry, k))
            out[k] = entry[k]
    }
    if (extra) {
        for (var ek in extra) {
            if (Object.prototype.hasOwnProperty.call(extra, ek))
                out[ek] = extra[ek]
        }
    }
    return out
}

// Runs the query over the static index + live rows. Results are grouped by page (best page first)
// and inside a page the best match comes first, ties keeping row order. Max 50.
function search(query, ctx) {
    var rawQuery = fold(String(query || "").trim())
    var queryWords = words(rawQuery)
    var result = { total: 0, groups: [], counts: {}, flat: [] }
    if (queryWords.length === 0)
        return result
    var all = entries.slice()
    all = all.concat(expandTemplates(ctx))
    if (ctx && ctx.shortcutGroups)
        all = all.concat(shortcutEntries(ctx.shortcutGroups))
    var scored = []
    for (var i = 0; i < all.length; ++i) {
        var raw = all[i]
        var p = pageBySlug(raw.page)
        var e = cloneEntry(raw, { pageTitle: p ? p.title : "" })
        var s = scoreEntry(e, queryWords, rawQuery)
        if (s < 0)
            continue
        var order = p ? pageIndex(e.page) : 999
        scored.push({ entry: e, score: s, pageOrder: order, rowOrder: i })
    }
    scored.sort(function(a, b) {
        if (a.score !== b.score)
            return a.score - b.score
        if (a.pageOrder !== b.pageOrder)
            return a.pageOrder - b.pageOrder
        return a.rowOrder - b.rowOrder
    })
    scored = scored.slice(0, 50)
    // Groups: pages whose best *setting* matches best come first; the read-only shortcut
    // reference ranks after real settings (mockup 3: Tabs, Appearance, Shortcuts for "close").
    // Ties keep rail order. Inside a group: best match, then row order.
    var bestByPage = {}
    for (var b = 0; b < scored.length; ++b) {
        var pk = scored[b].pageOrder
        var groupScore = scored[b].score + (scored[b].entry.kind === "shortcut" ? 10 : 0)
        if (bestByPage[pk] === undefined || groupScore < bestByPage[pk])
            bestByPage[pk] = groupScore
    }
    scored.sort(function(a, b) {
        if (bestByPage[a.pageOrder] !== bestByPage[b.pageOrder])
            return bestByPage[a.pageOrder] - bestByPage[b.pageOrder]
        if (a.pageOrder !== b.pageOrder)
            return a.pageOrder - b.pageOrder
        if (a.score !== b.score)
            return a.score - b.score
        return a.rowOrder - b.rowOrder
    })
    var byPage = {}
    for (var j = 0; j < scored.length; ++j) {
        var flatIdx = result.flat.length
        var entry = cloneEntry(scored[j].entry, { flatIndex: flatIdx })
        var slug = entry.page.length > 0 ? entry.page : "where"
        if (!byPage[slug]) {
            byPage[slug] = { page: slug, title: entry.page.length > 0 ? entry.pageTitle : "Elsewhere in Ravel",
                             glyph: entry.page.length > 0 ? pageBySlug(entry.page).glyph : "search",
                             startIndex: flatIdx, items: [] }
            result.groups.push(byPage[slug])
        }
        byPage[slug].items.push(entry)
        result.counts[slug] = (result.counts[slug] || 0) + 1
        result.flat.push(entry)
    }
    result.total = result.flat.length
    return result
}

// Splits a title into [{ text, hit }] runs with every matched word part marked (§5.3).
function highlightRuns(title, query) {
    var t = String(title || "")
    var qWords = words(query)
    var marks = []
    for (var i = 0; i < t.length; ++i)
        marks.push(false)
    var folded = fold(t)
    for (var w = 0; w < qWords.length; ++w) {
        var q = qWords[w]
        var re = /[a-z0-9%]+/g
        var m
        while ((m = re.exec(folded)) !== null) {
            if (m[0].indexOf(q) === 0) {
                for (var k = 0; k < q.length && m.index + k < marks.length; ++k)
                    marks[m.index + k] = true
            }
        }
    }
    var runs = []
    var cur = ""
    var curHit = false
    for (var c = 0; c < t.length; ++c) {
        if (c > 0 && marks[c] !== curHit) {
            runs.push({ text: cur, hit: curHit })
            cur = ""
        }
        curHit = marks[c]
        cur += t.charAt(c)
    }
    if (cur.length > 0)
        runs.push({ text: cur, hit: curHit })
    return runs
}

function escapeHtml(s) {
    return String(s).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
}

// Space names, action labels and domains are plain text, even in a marked title.
function markedTitle(title, query, fill) {
    return highlightRuns(title, query).map(function(run) {
        var label = escapeHtml(run.text)
        return run.hit ? '<span style="background-color:' + fill + '">' + label + '</span>' : label
    }).join("")
}

function isFocusableControl(k) {
    return Boolean(k && k.visible && k.enabled
        && (k.activeFocusOnTab || (k.cursorVisible !== undefined && k.readOnly === false)))
}

function firstFocusable(item) {
    if (!item)
        return null
    var kids = item.children
    if (!kids)
        return null
    for (var i = 0; i < kids.length; ++i) {
        var k = kids[i]
        if (!k || !k.visible)
            continue
        if (isFocusableControl(k))
            return k
        var deeper = firstFocusable(k)
        if (deeper)
            return deeper
    }
    return null
}

function hiddenHint(entry, cfg) {
    if (!entry || !cfg)
        return ""
    var id = String(entry.id || "")
    if (id === "tabs_new_tab_url" && cfg.newTabPage !== undefined && String(cfg.newTabPage) !== "website")
        return "Shown when New tabs open is A website"
    if ((id === "tabs_start_page_shortcut_labels" || id === "tabs_start_page_shortcuts")
            && cfg.startPageLayout !== undefined && String(cfg.startPageLayout) === "search-only")
        return "Shown when Start page layout includes shortcuts"
    if (id === "search_custom_url" && cfg.searchEngine !== undefined && String(cfg.searchEngine) !== "custom")
        return "Shown when Search engine is Custom"
    if (id === "fallback_custom_command" && cfg.fallbackBrowser !== undefined) {
        var fb = String(cfg.fallbackBrowser || "")
        if (fb === "auto" || /\.desktop$/i.test(fb))
            return "Shown when Fallback browser is Custom command"
    }
    if (id.indexOf("space_trust_") === 0
            || id.indexOf("space_agent_mode_") === 0
            || id.indexOf("space_public_web_") === 0
            || id.indexOf("space_sign_out_") === 0
            || id.indexOf("space_domains_") === 0) {
        if (cfg.automationEnabled === false)
            return "Shown when Allow local scripts & assistants is on"
        var spaceId = id.indexOf("space_public_web_") === 0 ? id.slice(17)
            : (id.indexOf("space_agent_mode_") === 0 ? id.slice(17)
                : (id.indexOf("space_domains_") === 0 ? id.slice(14)
                    : (id.indexOf("space_sign_out_") === 0 ? id.slice(15) : "")))
        if (spaceId.length > 0 && !(id.indexOf("space_agent_mode_") === 0 && spaceId === "automation")
                && cfg.spaceAutomationTrust
                && String(cfg.spaceAutomationTrust(spaceId) || "off") === "off")
            return "Shown when Space access is on"
        if (id.indexOf("space_sign_out_") === 0 && cfg.spaceEffectiveLoginsMode
                && String(cfg.spaceEffectiveLoginsMode(spaceId)) === "shared")
            return "Shown when agents have logins of their own"
        if (id.indexOf("space_domains_") === 0 && spaceId !== "automation" && cfg.spaceLoginsMode && cfg.spaceAutomationAllowAuth) {
            if (String(cfg.spaceLoginsMode(spaceId) || "shared") === "sandboxed"
                    || !cfg.spaceAutomationAllowAuth(spaceId))
                return "Shown when Logins is Share saved logins"
        }
    }
    return ""
}

// Detail line: plain section name (`Card`), plus either the matched description phrase in quotes
// or a short hint when the row is currently hidden behind another setting.
// Internal TOML keys remain searchable via `entry.key` in scoreEntry(), but are never shown here.
function detailFor(entry, query, cfg) {
    var card = String(entry.card || "")
    var hint = hiddenHint(entry, cfg)
    var qWords = words(query)
    var titleW = words(entry.title)
    var inTitle = true
    for (var i = 0; i < qWords.length; ++i) {
        if (!anyWordStartsWith(titleW, qWords[i]))
            inTitle = false
    }
    if (!inTitle && String(entry.desc || "").length > 0 && anyWordStartsWith(words(entry.desc), qWords[0] || ""))
        return { card: card, quote: "“" + String(entry.desc).replace(/\.$/, "") + "”", hint: hint, key: "" }
    return { card: card, quote: "", hint: hint, key: "" }
}

// ---- Current values for result rows (§5.1) ----

function onOff(v) { return v ? "On" : "Off" }

function durationLabel(raw) {
    var s = String(raw || "").trim()
    var m = /^(\d+)\s*(s|m|h|d)$/i.exec(s)
    if (!m)
        return s
    var n = parseInt(m[1], 10)
    var unit = m[2].toLowerCase()
    var word = unit === "s" ? (n === 1 ? "second" : "seconds")
        : unit === "m" ? (n === 1 ? "minute" : "minutes")
        : unit === "h" ? (n === 1 ? "hour" : "hours")
        : (n === 1 ? "day" : "days")
    return n + " " + word
}

var swatchNames = {
    "#7AA2F7": "Blue",
    "#9ECE6A": "Green",
    "#E0AF68": "Amber",
    "#F7768E": "Rose",
    "#BB9AF7": "Purple",
    "#7DCFFF": "Cyan",
    "#161B26": "Slate",
    "#211A26": "Plum",
    "#17201C": "Forest",
    "#232323": "Charcoal",
    "#14202A": "Ocean",
    "#EEF2F7": "Mist",
    "#F6EEF0": "Blush",
    "#EEF3EE": "Sage",
    "#F5F1EA": "Sand",
    "#EAF2F8": "Sky"
}

function colorLabel(raw, isAccent) {
    var s = String(raw || "").trim()
    if (isAccent && s === "system")
        return "System"
    if (s.length === 0)
        return "None"
    var upper = s.toUpperCase()
    if (swatchNames[upper])
        return swatchNames[upper]
    if (/^#[0-9A-F]{3,8}$/.test(upper))
        return "Custom"
    return s
}

function colorSwatch(entry, cfg) {
    if (!entry || !cfg)
        return ""
    if (entry.id === "theme_accent") {
        var accent = String(cfg.themeAccent || "").trim()
        return /^#[0-9a-f]{3,8}$/i.test(accent) ? accent : ""
    }
    if (entry.id === "theme_glass_tint") {
        if (!cfg.themeGlassTintExplicit)
            return ""
        var tint = String(cfg.themeGlassTint || "").trim()
        return /^#[0-9a-f]{3,8}$/i.test(tint) ? tint : ""
    }
    return ""
}

function fallbackBrowserLabel(cfg, launcher) {
    var raw = String(cfg.fallbackBrowser || "").trim()
    if (raw.length === 0 || raw === "auto") {
        var autoName = ""
        if (launcher && launcher.autoBrowserName)
            autoName = String(launcher.autoBrowserName)
        else if (launcher && launcher.resolvedBrowserName)
            autoName = String(launcher.resolvedBrowserName() || "")
        else if (cfg.fallbackAutoBrowserName)
            autoName = String(cfg.fallbackAutoBrowserName)
        return autoName.length > 0 ? "Auto (" + autoName + ")" : "Auto"
    }
    if (launcher && launcher.describeBrowserValue) {
        var desc = launcher.describeBrowserValue(raw)
        if (desc && desc.found && String(desc.name || "").length > 0)
            return String(desc.name)
        return "Not found"
    }
    if (cfg.fallbackBrowserName !== undefined) {
        var named = String(cfg.fallbackBrowserName || "").trim()
        return named.length > 0 ? named : "Not found"
    }
    if (/\.desktop$/i.test(raw))
        return "Not found"
    return raw
}

// "Freeze", "Unload after 2 hours", or "Default" when [lifecycle.<kind>] has no level.
function sleepLabel(cfg, kind) {
    var level = cfg && cfg.lifecycleKindSleep ? String(cfg.lifecycleKindSleep(kind) || "") : ""
    if (level.length === 0)
        return "Default"
    if (level === "unload") {
        var after = String(cfg.lifecycleKindUnloadAfter(kind) || "")
        return after.length > 0 ? "Unload after " + durationLabel(after) : "Unload after"
    }
    return labelFor(level, ["always-awake", "Always awake", "doze", "Doze", "freeze", "Freeze"])
}

function labelFor(value, pairs) {
    for (var i = 0; i < pairs.length; i += 2) {
        if (pairs[i] === value)
            return pairs[i + 1]
    }
    var s = String(value || "")
    return s.length > 0 ? s.charAt(0).toUpperCase() + s.slice(1) : ""
}

function valueText(entry, cfg, launcher) {
    if (!entry || !cfg)
        return ""
    if (String(entry.id || "").indexOf("space_shared_only_") === 0 && cfg.spaceSharedOnly)
        return onOff(cfg.spaceSharedOnly(String(entry.id).slice("space_shared_only_".length)))
    if (String(entry.id || "").indexOf("space_agent_mode_") === 0 && cfg.spaceAgentMode) {
        var amSid = String(entry.id).slice("space_agent_mode_".length)
        return labelFor(String(cfg.spaceAgentMode(amSid) || ""), ["smart", "Smart", "lightweight", "Lightweight", "interactive", "Interactive", "visual", "Visual"])
    }
    if (String(entry.id || "").indexOf("space_logins_") === 0) {
        var sid = String(entry.id).slice(13)
        var mode = ""
        if (cfg.spaceEffectiveLoginsMode) {
            mode = String(cfg.spaceEffectiveLoginsMode(sid) || "off")
        } else if (cfg.spaceLoginsMode) {
            var raw = String(cfg.spaceLoginsMode(sid) || "shared")
            if (raw === "sandboxed")
                mode = "sandboxed"
            else
                mode = (cfg.spaceAutomationAllowAuth && cfg.spaceAutomationAllowAuth(sid)) ? "shared" : "off"
        }
        return labelFor(mode, ["off", "Off", "own", "Its own, kept", "sandboxed", sid === "automation" ? "Private" : "Sandboxed", "shared", "Share saved logins"])
    }
    switch (entry.id) {
    case "search_engine": return labelFor(cfg.searchEngine, ["duckduckgo", "DuckDuckGo", "kagi", "Kagi", "google", "Google", "brave", "Brave", "startpage", "Startpage", "custom", "Custom"])
    case "scrolling_smooth": return onOff(cfg.effectiveSmoothScrolling)
    case "palette_provider": return labelFor(cfg.paletteProvider, ["builtin", "Built-in", "auto", "Auto", "none", "Off"])
    case "palette_enabled": return onOff(cfg.paletteEnabled)
    case "palette_disable_builtin_when_external": return onOff(cfg.paletteDisableBuiltinWhenExternal)
    case "peek_enabled": return onOff(cfg.peekEnabled)
    case "peek_open_external_links_in_peek": return onOff(cfg.peekOpenExternalLinks)
    case "peek_new_tab_links": return onOff(cfg.peekNewTabLinks)
    case "peek_pinned_links": return labelFor(cfg.peekPinnedLinks, ["peek", "Open in Mini Ravel", "normal", "Open normally"])
    case "peek_tab_links": return labelFor(cfg.peekTabLinks, ["normal", "Open normally", "peek", "Open in Mini Ravel"])
    case "theme_mode": return labelFor(cfg.themeMode, [])
    case "theme_accent": return colorLabel(cfg.themeAccent, true)
    case "appearance_app_icon": return labelFor(cfg.appIcon, [])
    case "appearance_app_icon_desktop": return onOff(cfg.appIconDesktop)
    case "window_glass": return labelFor(cfg.glassMode, [])
    case "theme_glass_opacity": return Math.round(Number(cfg.glassOpacity || 0) * 100) + " %"
    case "theme_glass_tint": return cfg.themeGlassTintExplicit ? colorLabel(cfg.themeGlassTint, false) : "None"
    case "chrome_mode": return labelFor(cfg.chromeMode, ["sidebar", "Sidebar", "none", "Zero-Chrome"])
    case "sidebar_side": return labelFor(cfg.sidebarSide, [])
    case "sidebar_density": return labelFor(cfg.density, [])
    case "window_inset": return String(cfg.windowInset) + " px"
    case "window_radius": return String(cfg.windowRadius) + " px"
    case "window_controls": return labelFor(cfg.windowControls, [])
    case "motion_mode": return labelFor(cfg.motionMode, [])
    case "motion_bounce": return labelFor(cfg.motionBounce, [])
    case "tabs_essential_glow": return labelFor(cfg.essentialGlow, ["favicon", "Site colors", "workspace", "Space accent", "os-theme", "Desktop accent", "none", "None"])
    case "tabs_new_tab_page": return labelFor(cfg.newTabPage, ["start-page", "Start page", "website", "A website", "search-box", "Just the search box"])
    case "tabs_new_tab_url": return cfg.newTabPage === "website" ? String(cfg.newTabUrl || "") : ""
    case "tabs_start_page_layout": return labelFor(cfg.startPageLayout, ["search-only", "Search only", "search-and-shortcuts", "Search and shortcuts", "full", "Search, shortcuts and recently closed"])
    case "tabs_start_page_shortcut_labels": return onOff(cfg.startPageShortcutLabels)
    case "tabs_start_page_shortcuts": return labelFor(cfg.startPageShortcuts, ["essentials", "Your Essentials", "custom", "Your own", "both", "Both"])
    case "tabs_link_open_position": return labelFor(cfg.linkOpenPosition, ["below-active", "Below active tab", "bottom", "Bottom", "top", "Top"])
    case "tabs_switch_on_middle_click": return onOff(cfg.switchOnMiddleClick)
    case "tabs_inherit_folder": return onOff(cfg.inheritFolder)
    case "sidebar_new_tab_position": return labelFor(cfg.newTabPosition, [])
    case "tabs_close_button_behavior": return labelFor(cfg.closeButtonBehavior, ["unload-then-close", "Unload first", "close", "Close tab"])
    case "tabs_show_close_on_active": return onOff(cfg.showCloseOnActive)
    case "tabs_hover_cards": return onOff(cfg.tabHoverCards)
    case "tabs_archive_after": return String(cfg.archiveAfter || "") === "never" ? "Never" : durationLabel(cfg.archiveAfter)
    case "sidebar_stack_popover_trigger": return labelFor(cfg.stackPopoverTrigger, [])
    case "tabs_collapsed_group_shows": return labelFor(cfg.collapsedGroupShows, ["active", "Active tab", "active-and-loaded", "Active & loaded", "none", "Hide all"])
    case "lifecycle_enabled": return onOff(cfg.lifecycleEnabled)
    case "lifecycle_essentials": return sleepLabel(cfg, "essentials")
    case "lifecycle_pinned": return sleepLabel(cfg, "pinned")
    case "lifecycle_today": return sleepLabel(cfg, "today")
    case "lifecycle_notifications_doze": return onOff(cfg.lifecycleNotificationsDoze)
    case "lifecycle_freeze_after": return durationLabel(cfg.lifecycleFreezeAfter)
    case "lifecycle_memory_budget": {
        var b = String(cfg.lifecycleMemoryBudget || "")
        if (b === "auto")
            return cfg.lifecycleAutoMemoryBudgetLabel ? "Automatic (" + String(cfg.lifecycleAutoMemoryBudgetLabel) + ")" : "Automatic"
        if (b === "off")
            return "No limit"
        return b.replace(/gb$/i, " GB").replace(/mb$/i, " MB")
    }
    case "lifecycle_psi_discard": return onOff(cfg.lifecyclePsiDiscard)
    case "lifecycle_exempt_audio": return onOff(cfg.lifecycleExemptAudio)
    case "credentials_enabled": return onOff(cfg.credentialsEnabled)
    case "credentials_provider": return labelFor(cfg.credentialsProvider, ["auto", "Auto", "1password", "1Password", "bitwarden", "Bitwarden"])
    case "credentials_inline_popup": return onOff(cfg.credentialsInlinePopup)
    case "credentials_fill_totp": return onOff(cfg.credentialsFillTotp)
    case "privacy_block_ads_and_trackers": return onOff(cfg.privacyBlockAdsAndTrackers)
    case "privacy_hide_cookie_popups": return onOff(cfg.privacyHideCookiePopups)
    case "privacy_update_lists_daily": return onOff(cfg.privacyUpdateListsDaily)
    case "boosts_enabled": return onOff(cfg.boostsEnabled)
    case "boosts_allow_js": return onOff(cfg.boostsAllowJs)
    case "media_auto_pip": return onOff(cfg.mediaAutoPip)
    case "media_mini_player": return onOff(cfg.mediaMiniPlayer)
    case "media_mpris": return onOff(cfg.mediaMpris)
    case "media_hide_when_watching": return onOff(cfg.mediaHideWhenWatching)
    case "media_playing_elsewhere": return labelFor(cfg.mediaPlayingElsewhere, ["follow", "Follows Me", "stay", "Stays in Its Space", "pause", "Pauses"])
    case "media_paused_elsewhere": return labelFor(cfg.mediaPausedElsewhere, ["stay", "Stays in Its Space", "follow", "Follows Me"])
    case "media_left_paused": return labelFor(cfg.mediaLeftPaused, ["show", "Show a player", "hide", "Hide them"])
    case "media_keep_paused": return labelFor(cfg.mediaKeepPaused, ["dismissed", "Until Dismissed", "1h", "For 1 Hour", "1d", "For 1 Day", "off", "Don't Keep"])
    case "fallback_browser": return fallbackBrowserLabel(cfg, launcher)
    case "fallback_auto_redirect": return onOff(cfg.fallbackAutoRedirect)
    case "vim_enabled": return onOff(cfg.vimEnabled)
    case "vim_hint_chars": return String(cfg.vimHintChars || "")
    case "actions_enabled": return onOff(cfg.actionsEnabled)
    case "automation_enabled": return onOff(cfg.automationEnabled)
    case "automation_space_enabled": return onOff(cfg.automationSpaceEnabled)
    case "automation_upload_folders": {
        var list = cfg.automationUploadFolders || []
        return list.length === 0 ? "None" : list.length + (list.length === 1 ? " folder" : " folders")
    }
    }
    return ""
}
