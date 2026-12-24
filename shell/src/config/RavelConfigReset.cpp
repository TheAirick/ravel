#include "config/RavelConfig.h"

namespace Ravel {

// Putting settings back to their defaults: one key, or everything on a Settings page.

bool RavelConfig::resetKeyInState(ConfigState& s, QString const& section, QString const& key)
{
    if (section == QStringLiteral("chrome") && key == QStringLiteral("mode")) {
        s.chromeMode = QStringLiteral("sidebar");
        return true;
    }
    if (section == QStringLiteral("sidebar")) {
        if (key == QStringLiteral("side")) {
            s.sidebarSide = QStringLiteral("left");
            return true;
        }
        if (key == QStringLiteral("density")) {
            s.density = QStringLiteral("default");
            return true;
        }
        if (key == QStringLiteral("new_tab_position")) {
            s.newTabPosition = QStringLiteral("bottom");
            return true;
        }
        if (key == QStringLiteral("stack_popover_trigger")) {
            s.stackPopoverTrigger = QStringLiteral("click");
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("window")) {
        if (key == QStringLiteral("glass")) {
            s.glassMode = QStringLiteral("auto");
            return true;
        }
        if (key == QStringLiteral("controls")) {
            s.windowControls = QStringLiteral("auto");
            return true;
        }
        if (key == QStringLiteral("inset")) {
            s.windowInset = 6;
            return true;
        }
        if (key == QStringLiteral("radius")) {
            s.windowRadius = 10;
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("theme")) {
        if (key == QStringLiteral("mode")) {
            s.themeMode = QStringLiteral("system");
            s.themeModeExplicitInConfig = false;
            return true;
        }
        if (key == QStringLiteral("accent")) {
            s.themeAccent = QStringLiteral("system");
            s.themeAccentExplicitInConfig = false;
            return true;
        }
        if (key == QStringLiteral("glass_opacity")) {
            s.themeGlassOpacity.reset();
            return true;
        }
        if (key == QStringLiteral("glass_tint")) {
            s.themeGlassTint.clear();
            s.themeGlassTintExplicitInConfig = false;
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("appearance")) {
        if (key == QStringLiteral("app_icon")) {
            s.appIcon = QStringLiteral("carbon");
            return true;
        }
        if (key == QStringLiteral("app_icon_desktop")) {
            s.appIconDesktop = true;
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("search")) {
        if (key == QStringLiteral("engine")) {
            s.searchEngine = QStringLiteral("duckduckgo");
            return true;
        }
        if (key == QStringLiteral("custom_url")) {
            s.searchCustomUrl.clear();
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("tabs")) {
        if (key == QStringLiteral("essential_glow")) {
            s.essentialGlow = QStringLiteral("favicon");
            return true;
        }
        if (key == QStringLiteral("close_button_behavior")) {
            s.closeButtonBehavior = QStringLiteral("unload-then-close");
            return true;
        }
        if (key == QStringLiteral("show_close_on_active")) {
            s.showCloseOnActive = false;
            return true;
        }
        if (key == QStringLiteral("link_open_position")) {
            s.linkOpenPosition = QStringLiteral("below-active");
            return true;
        }
        if (key == QStringLiteral("switch_on_middle_click")) {
            s.switchOnMiddleClick = false;
            return true;
        }
        if (key == QStringLiteral("inherit_folder")) {
            s.inheritFolder = true;
            return true;
        }
        if (key == QStringLiteral("hover_cards")) {
            s.tabHoverCards = true;
            return true;
        }
        if (key == QStringLiteral("new_tab_page")) {
            s.newTabPage = QStringLiteral("start-page");
            return true;
        }
        if (key == QStringLiteral("new_tab_url")) {
            s.newTabUrl.clear();
            return true;
        }
        if (key == QStringLiteral("start_page_layout")) {
            s.startPageLayout = QStringLiteral("full");
            return true;
        }
        if (key == QStringLiteral("start_page_shortcut_labels")) {
            s.startPageShortcutLabels = false;
            return true;
        }
        if (key == QStringLiteral("start_page_shortcuts")) {
            s.startPageShortcuts = QStringLiteral("essentials");
            return true;
        }
        if (key == QStringLiteral("archive_after")) {
            s.archiveAfter = QStringLiteral("12h");
            return true;
        }
        if (key == QStringLiteral("collapsed_group_shows")) {
            s.collapsedGroupShows = QStringLiteral("active");
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("lifecycle")) {
        if (key == QStringLiteral("enabled")) {
            s.lifecycleEnabled = true;
            return true;
        }
        if (key == QStringLiteral("freeze_after")) {
            s.lifecycleFreezeAfter = QStringLiteral("2m");
            return true;
        }
        if (key == QStringLiteral("discard_after")) {
            s.lifecycleDiscardAfter = QStringLiteral("15m");
            s.lifecycleDiscardAfterExplicit = false;
            return true;
        }
        if (key == QStringLiteral("psi_discard")) {
            s.lifecyclePsiDiscard = true;
            return true;
        }
        if (key == QStringLiteral("psi_level")) {
            s.lifecyclePsiLevel = QStringLiteral("some");
            return true;
        }
        if (key == QStringLiteral("psi_stall_ms")) {
            s.lifecyclePsiStallMs = 100;
            return true;
        }
        if (key == QStringLiteral("exempt_pinned")) {
            s.lifecycleExemptPinned = true;
            s.lifecycleExemptPinnedExplicit = false;
            return true;
        }
        if (key == QStringLiteral("notifications_doze")) {
            s.lifecycleNotificationsDoze = true;
            return true;
        }
        if (key == QStringLiteral("memory_budget")) {
            s.lifecycleMemoryBudget = QStringLiteral("auto");
            return true;
        }
        if (key == QStringLiteral("exempt_audio")) {
            s.lifecycleExemptAudio = true;
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("lifecycle.essentials") || section == QStringLiteral("lifecycle.pinned")
        || section == QStringLiteral("lifecycle.today")) {
        QString* sleepField = &s.lifecycleTodaySleep;
        QString* unloadField = &s.lifecycleTodayUnloadAfter;
        if (section == QStringLiteral("lifecycle.essentials")) {
            sleepField = &s.lifecycleEssentialsSleep;
            unloadField = &s.lifecycleEssentialsUnloadAfter;
        } else if (section == QStringLiteral("lifecycle.pinned")) {
            sleepField = &s.lifecyclePinnedSleep;
            unloadField = &s.lifecyclePinnedUnloadAfter;
        }
        if (key == QStringLiteral("sleep")) {
            sleepField->clear();
            return true;
        }
        if (key == QStringLiteral("unload_after")) {
            unloadField->clear();
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("palette")) {
        if (key == QStringLiteral("enabled")) {
            s.paletteEnabled = true;
            return true;
        }
        if (key == QStringLiteral("provider")) {
            s.paletteProvider = QStringLiteral("builtin");
            return true;
        }
        if (key == QStringLiteral("disable_builtin_when_external")) {
            s.paletteDisableBuiltinWhenExternal = true;
            return true;
        }
        if (key == QStringLiteral("shortcut")) {
            s.paletteShortcut = QStringLiteral("Ctrl+K");
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("actions")) {
        if (key == QStringLiteral("enabled")) {
            s.actionsEnabled = true;
            return true;
        }
        if (key == QStringLiteral("disabled")) {
            s.actionsDisabled.clear();
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("credentials")) {
        if (key == QStringLiteral("enabled")) {
            s.credentialsEnabled = true;
            return true;
        }
        if (key == QStringLiteral("provider")) {
            s.credentialsProvider = QStringLiteral("auto");
            return true;
        }
        if (key == QStringLiteral("inline_popup")) {
            s.credentialsInlinePopup = true;
            return true;
        }
        if (key == QStringLiteral("fill_totp")) {
            s.credentialsFillTotp = true;
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("motion") && key == QStringLiteral("mode")) {
        s.motionMode = QStringLiteral("system");
        return true;
    }
    if (section == QStringLiteral("motion") && key == QStringLiteral("bounce")) {
        s.motionBounce = QStringLiteral("subtle");
        return true;
    }
    if (section == QStringLiteral("scrolling") && key == QStringLiteral("smooth")) {
        s.scrollingSmooth = true;
        return true;
    }
    if (section == QStringLiteral("media")) {
        if (key == QStringLiteral("auto_pip")) {
            s.mediaAutoPip = true;
            return true;
        }
        if (key == QStringLiteral("mini_player")) {
            s.mediaMiniPlayer = true;
            return true;
        }
        if (key == QStringLiteral("mpris")) {
            s.mediaMpris = true;
            return true;
        }
        if (key == QStringLiteral("hide_when_watching")) {
            s.mediaHideWhenWatching = true;
            return true;
        }
        if (key == QStringLiteral("playing_elsewhere")) {
            s.mediaPlayingElsewhere = QStringLiteral("follow");
            return true;
        }
        if (key == QStringLiteral("paused_elsewhere")) {
            s.mediaPausedElsewhere = QStringLiteral("stay");
            return true;
        }
        if (key == QStringLiteral("left_paused")) {
            s.mediaLeftPaused = QStringLiteral("show");
            return true;
        }
        if (key == QStringLiteral("keep_paused")) {
            s.mediaKeepPaused = QStringLiteral("dismissed");
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("peek")) {
        if (key == QStringLiteral("enabled")) {
            s.peekEnabled = true;
            return true;
        }
        if (key == QStringLiteral("open_external_links_in_peek")) {
            s.peekOpenExternalLinks = true;
            return true;
        }
        if (key == QStringLiteral("new_tab_links")) {
            s.peekNewTabLinks = true;
            return true;
        }
        if (key == QStringLiteral("pinned_links")) {
            s.peekPinnedLinks = QStringLiteral("peek");
            return true;
        }
        if (key == QStringLiteral("tab_links")) {
            s.peekTabLinks = QStringLiteral("normal");
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("fallback")) {
        if (key == QStringLiteral("browser")) {
            s.fallbackBrowser = QStringLiteral("auto");
            return true;
        }
        if (key == QStringLiteral("auto_redirect")) {
            s.fallbackAutoRedirect = true;
            return true;
        }
        if (key == QStringLiteral("domains")) {
            s.fallbackDomains.clear();
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("boosts")) {
        if (key == QStringLiteral("enabled")) {
            s.boostsEnabled = true;
            return true;
        }
        if (key == QStringLiteral("allow_js")) {
            s.boostsAllowJs = false;
            return true;
        }
        if (key == QStringLiteral("disabled_domains")) {
            s.boostsDisabledDomains.clear();
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("vim")) {
        if (key == QStringLiteral("enabled")) {
            s.vimEnabled = true;
            return true;
        }
        if (key == QStringLiteral("hint_chars")) {
            s.vimHintChars = QStringLiteral("asdfghjkl");
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("reader")) {
        if (key == QStringLiteral("theme")) {
            s.readerTheme = QStringLiteral("match");
            return true;
        }
        if (key == QStringLiteral("font")) {
            s.readerFont = QStringLiteral("serif");
            return true;
        }
        if (key == QStringLiteral("font_size")) {
            s.readerFontSize = 18;
            return true;
        }
        if (key == QStringLiteral("max_width")) {
            s.readerMaxWidth = 680;
            return true;
        }
        if (key == QStringLiteral("line_height")) {
            s.readerLineHeight = 1.65;
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("privacy")) {
        if (key == QStringLiteral("block_ads_and_trackers")) {
            s.privacyBlockAdsAndTrackers = true;
            return true;
        }
        if (key == QStringLiteral("hide_cookie_popups")) {
            s.privacyHideCookiePopups = true;
            return true;
        }
        if (key == QStringLiteral("update_lists_daily")) {
            s.privacyUpdateListsDaily = false;
            return true;
        }
        if (key == QStringLiteral("allowed_sites")) {
            s.privacyAllowedSites.clear();
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("automation")) {
        if (key == QStringLiteral("enabled")) {
            s.automationEnabled = false;
            return true;
        }
        if (key == QStringLiteral("automation_space_enabled")) {
            s.automationSpaceEnabled = true;
            return true;
        }
        if (key == QStringLiteral("default_trust")) {
            s.automationDefaultTrust = QStringLiteral("off");
            return true;
        }
        if (key == QStringLiteral("allow_agent_auth")) {
            s.automationAllowAgentAuth = false;
            return true;
        }
        if (key == QStringLiteral("upload_folders")) {
            s.automationUploadFolders = defaultAutomationUploadFolders();
            return true;
        }
        return false;
    }
    if (section.startsWith(QStringLiteral("automation.spaces."))) {
        QString const spaceKey = section.mid(QStringLiteral("automation.spaces.").size());
        if (!s.automationSpaces.contains(spaceKey))
            return false;
        if (key == QStringLiteral("trust")) {
            s.automationSpaces[spaceKey].trust.reset();
            return true;
        }
        if (key == QStringLiteral("allow_agent_auth")) {
            s.automationSpaces[spaceKey].allowAgentAuth = false;
            return true;
        }
        if (key == QStringLiteral("allowed_domains")) {
            s.automationSpaces[spaceKey].allowedDomains.clear();
            return true;
        }
        if (key == QStringLiteral("logins")) {
            s.automationSpaces[spaceKey].logins.reset();
            return true;
        }
        if (key == QStringLiteral("web")) {
            s.automationSpaces[spaceKey].web.reset();
            return true;
        }
        return false;
    }
    return false;
}

void RavelConfig::resetKey(QString const& section, QString const& key)
{
    ConfigState probe = m_state;
    if (!resetKeyInState(probe, section, key))
        return;

    commitSetting(section, key, ConfigTomlValue::remove(), [section, key](ConfigState& s) {
        resetKeyInState(s, section, key);
    });
}

void RavelConfig::resetCategory(QString const& category)
{
    QVector<ConfigEditKey> keys;
    if (category == QStringLiteral("appearance")) {
        keys = {
            { QStringLiteral("theme"), QStringLiteral("mode") },
            { QStringLiteral("theme"), QStringLiteral("accent") },
            { QStringLiteral("theme"), QStringLiteral("glass_opacity") },
            { QStringLiteral("theme"), QStringLiteral("glass_tint") },
            { QStringLiteral("window"), QStringLiteral("glass") },
            { QStringLiteral("window"), QStringLiteral("controls") },
            { QStringLiteral("window"), QStringLiteral("inset") },
            { QStringLiteral("window"), QStringLiteral("radius") },
            { QStringLiteral("chrome"), QStringLiteral("mode") },
            { QStringLiteral("sidebar"), QStringLiteral("side") },
            { QStringLiteral("sidebar"), QStringLiteral("density") },
            { QStringLiteral("motion"), QStringLiteral("mode") },
            { QStringLiteral("motion"), QStringLiteral("bounce") },
            { QStringLiteral("appearance"), QStringLiteral("app_icon") },
            { QStringLiteral("appearance"), QStringLiteral("app_icon_desktop") },
        };
    } else if (category == QStringLiteral("tabs")) {
        keys = {
            { QStringLiteral("search"), QStringLiteral("engine") },
            { QStringLiteral("search"), QStringLiteral("custom_url") },
            { QStringLiteral("tabs"), QStringLiteral("essential_glow") },
            { QStringLiteral("tabs"), QStringLiteral("close_button_behavior") },
            { QStringLiteral("tabs"), QStringLiteral("show_close_on_active") },
            { QStringLiteral("tabs"), QStringLiteral("link_open_position") },
            { QStringLiteral("tabs"), QStringLiteral("switch_on_middle_click") },
            { QStringLiteral("tabs"), QStringLiteral("inherit_folder") },
            { QStringLiteral("tabs"), QStringLiteral("hover_cards") },
            { QStringLiteral("tabs"), QStringLiteral("new_tab_page") },
            { QStringLiteral("tabs"), QStringLiteral("new_tab_url") },
            { QStringLiteral("tabs"), QStringLiteral("start_page_layout") },
            { QStringLiteral("tabs"), QStringLiteral("start_page_shortcut_labels") },
            { QStringLiteral("tabs"), QStringLiteral("start_page_shortcuts") },
            { QStringLiteral("sidebar"), QStringLiteral("new_tab_position") },
            { QStringLiteral("tabs"), QStringLiteral("archive_after") },
            { QStringLiteral("sidebar"), QStringLiteral("stack_popover_trigger") },
            { QStringLiteral("tabs"), QStringLiteral("collapsed_group_shows") },
            { QStringLiteral("lifecycle"), QStringLiteral("enabled") },
            { QStringLiteral("lifecycle"), QStringLiteral("freeze_after") },
            { QStringLiteral("lifecycle"), QStringLiteral("discard_after") },
            { QStringLiteral("lifecycle"), QStringLiteral("psi_discard") },
            { QStringLiteral("lifecycle"), QStringLiteral("psi_level") },
            { QStringLiteral("lifecycle"), QStringLiteral("psi_stall_ms") },
            { QStringLiteral("lifecycle"), QStringLiteral("exempt_pinned") },
            { QStringLiteral("lifecycle"), QStringLiteral("exempt_audio") },
            { QStringLiteral("lifecycle"), QStringLiteral("memory_budget") },
        };
    } else if (category == QStringLiteral("search")) {
        keys = {
            { QStringLiteral("search"), QStringLiteral("engine") },
            { QStringLiteral("search"), QStringLiteral("custom_url") },
        };
    } else if (category == QStringLiteral("lifecycle")) {
        keys = {
            { QStringLiteral("lifecycle"), QStringLiteral("enabled") },
            { QStringLiteral("lifecycle"), QStringLiteral("freeze_after") },
            { QStringLiteral("lifecycle"), QStringLiteral("discard_after") },
            { QStringLiteral("lifecycle"), QStringLiteral("psi_discard") },
            { QStringLiteral("lifecycle"), QStringLiteral("psi_level") },
            { QStringLiteral("lifecycle"), QStringLiteral("psi_stall_ms") },
            { QStringLiteral("lifecycle"), QStringLiteral("exempt_pinned") },
            { QStringLiteral("lifecycle"), QStringLiteral("exempt_audio") },
            { QStringLiteral("lifecycle"), QStringLiteral("notifications_doze") },
            { QStringLiteral("lifecycle"), QStringLiteral("memory_budget") },
            { QStringLiteral("lifecycle.essentials"), QStringLiteral("sleep") },
            { QStringLiteral("lifecycle.essentials"), QStringLiteral("unload_after") },
            { QStringLiteral("lifecycle.pinned"), QStringLiteral("sleep") },
            { QStringLiteral("lifecycle.pinned"), QStringLiteral("unload_after") },
            { QStringLiteral("lifecycle.today"), QStringLiteral("sleep") },
            { QStringLiteral("lifecycle.today"), QStringLiteral("unload_after") },
        };
    } else if (category == QStringLiteral("media")) {
        keys = {
            { QStringLiteral("media"), QStringLiteral("auto_pip") },
            { QStringLiteral("media"), QStringLiteral("mini_player") },
            { QStringLiteral("media"), QStringLiteral("mpris") },
            { QStringLiteral("media"), QStringLiteral("hide_when_watching") },
            { QStringLiteral("media"), QStringLiteral("playing_elsewhere") },
            { QStringLiteral("media"), QStringLiteral("paused_elsewhere") },
            { QStringLiteral("media"), QStringLiteral("left_paused") },
            { QStringLiteral("media"), QStringLiteral("keep_paused") },
            { QStringLiteral("peek"), QStringLiteral("enabled") },
            { QStringLiteral("peek"), QStringLiteral("open_external_links_in_peek") },
            { QStringLiteral("peek"), QStringLiteral("new_tab_links") },
            { QStringLiteral("peek"), QStringLiteral("pinned_links") },
            { QStringLiteral("peek"), QStringLiteral("tab_links") },
        };
    } else if (category == QStringLiteral("fallback")) {
        keys = {
            { QStringLiteral("fallback"), QStringLiteral("browser") },
            { QStringLiteral("fallback"), QStringLiteral("auto_redirect") },
            { QStringLiteral("fallback"), QStringLiteral("domains") },
        };
    } else if (category == QStringLiteral("palette") || category == QStringLiteral("shortcuts")) {
        keys = {
            { QStringLiteral("palette"), QStringLiteral("enabled") },
            { QStringLiteral("palette"), QStringLiteral("provider") },
            { QStringLiteral("palette"), QStringLiteral("disable_builtin_when_external") },
            { QStringLiteral("palette"), QStringLiteral("shortcut") },
            { QStringLiteral("actions"), QStringLiteral("enabled") },
            { QStringLiteral("actions"), QStringLiteral("disabled") },
            { QStringLiteral("vim"), QStringLiteral("enabled") },
            { QStringLiteral("vim"), QStringLiteral("hint_chars") },
        };
    } else if (category == QStringLiteral("page:general")) {
        // RAV-51 General page: Search, Scrolling, Command Palette and Mini Ravel cards.
        keys = {
            { QStringLiteral("search"), QStringLiteral("engine") },
            { QStringLiteral("search"), QStringLiteral("custom_url") },
            { QStringLiteral("scrolling"), QStringLiteral("smooth") },
            { QStringLiteral("palette"), QStringLiteral("enabled") },
            { QStringLiteral("palette"), QStringLiteral("provider") },
            { QStringLiteral("palette"), QStringLiteral("disable_builtin_when_external") },
            { QStringLiteral("peek"), QStringLiteral("enabled") },
            { QStringLiteral("peek"), QStringLiteral("open_external_links_in_peek") },
            { QStringLiteral("peek"), QStringLiteral("new_tab_links") },
            { QStringLiteral("peek"), QStringLiteral("pinned_links") },
            { QStringLiteral("peek"), QStringLiteral("tab_links") },
        };
    } else if (category == QStringLiteral("scrolling")) {
        keys = {
            { QStringLiteral("scrolling"), QStringLiteral("smooth") },
        };
    } else if (category == QStringLiteral("page:tabs")) {
        keys = {
            { QStringLiteral("tabs"), QStringLiteral("essential_glow") },
            { QStringLiteral("tabs"), QStringLiteral("close_button_behavior") },
            { QStringLiteral("tabs"), QStringLiteral("show_close_on_active") },
            { QStringLiteral("tabs"), QStringLiteral("link_open_position") },
            { QStringLiteral("tabs"), QStringLiteral("switch_on_middle_click") },
            { QStringLiteral("tabs"), QStringLiteral("inherit_folder") },
            { QStringLiteral("tabs"), QStringLiteral("hover_cards") },
            { QStringLiteral("tabs"), QStringLiteral("new_tab_page") },
            { QStringLiteral("tabs"), QStringLiteral("new_tab_url") },
            { QStringLiteral("tabs"), QStringLiteral("start_page_layout") },
            { QStringLiteral("tabs"), QStringLiteral("start_page_shortcut_labels") },
            { QStringLiteral("tabs"), QStringLiteral("start_page_shortcuts") },
            { QStringLiteral("sidebar"), QStringLiteral("new_tab_position") },
            { QStringLiteral("tabs"), QStringLiteral("archive_after") },
            { QStringLiteral("sidebar"), QStringLiteral("stack_popover_trigger") },
            { QStringLiteral("tabs"), QStringLiteral("collapsed_group_shows") },
        };
    } else if (category == QStringLiteral("page:media")) {
        keys = {
            { QStringLiteral("media"), QStringLiteral("auto_pip") },
            { QStringLiteral("media"), QStringLiteral("mini_player") },
            { QStringLiteral("media"), QStringLiteral("mpris") },
            { QStringLiteral("media"), QStringLiteral("hide_when_watching") },
            { QStringLiteral("media"), QStringLiteral("playing_elsewhere") },
            { QStringLiteral("media"), QStringLiteral("paused_elsewhere") },
            { QStringLiteral("media"), QStringLiteral("left_paused") },
            { QStringLiteral("media"), QStringLiteral("keep_paused") },
        };
    } else if (category == QStringLiteral("page:shortcuts")) {
        keys = {
            { QStringLiteral("palette"), QStringLiteral("shortcut") },
            { QStringLiteral("actions"), QStringLiteral("enabled") },
            { QStringLiteral("actions"), QStringLiteral("disabled") },
            { QStringLiteral("vim"), QStringLiteral("enabled") },
            { QStringLiteral("vim"), QStringLiteral("hint_chars") },
        };
    } else if (category == QStringLiteral("boosts")) {
        keys = {
            { QStringLiteral("boosts"), QStringLiteral("enabled") },
            { QStringLiteral("boosts"), QStringLiteral("allow_js") },
            { QStringLiteral("boosts"), QStringLiteral("disabled_domains") },
        };
    } else if (category == QStringLiteral("vim")) {
        keys = {
            { QStringLiteral("vim"), QStringLiteral("enabled") },
            { QStringLiteral("vim"), QStringLiteral("hint_chars") },
        };
    } else if (category == QStringLiteral("reader")) {
        keys = {
            { QStringLiteral("reader"), QStringLiteral("theme") },
            { QStringLiteral("reader"), QStringLiteral("font") },
            { QStringLiteral("reader"), QStringLiteral("font_size") },
            { QStringLiteral("reader"), QStringLiteral("max_width") },
            { QStringLiteral("reader"), QStringLiteral("line_height") },
        };
    } else if (category == QStringLiteral("actions")) {
        keys = {
            { QStringLiteral("actions"), QStringLiteral("enabled") },
            { QStringLiteral("actions"), QStringLiteral("disabled") },
        };
    } else if (category == QStringLiteral("passwords") || category == QStringLiteral("credentials")) {
        keys = {
            { QStringLiteral("credentials"), QStringLiteral("enabled") },
            { QStringLiteral("credentials"), QStringLiteral("provider") },
            { QStringLiteral("credentials"), QStringLiteral("inline_popup") },
            { QStringLiteral("credentials"), QStringLiteral("fill_totp") },
        };
    } else if (category == QStringLiteral("privacy") || category == QStringLiteral("page:privacy")) {
        keys = {
            { QStringLiteral("privacy"), QStringLiteral("block_ads_and_trackers") },
            { QStringLiteral("privacy"), QStringLiteral("hide_cookie_popups") },
            { QStringLiteral("privacy"), QStringLiteral("update_lists_daily") },
            { QStringLiteral("privacy"), QStringLiteral("allowed_sites") },
        };
    } else if (category == QStringLiteral("automation")) {
        keys = {
            { QStringLiteral("automation"), QStringLiteral("enabled") },
            { QStringLiteral("automation"), QStringLiteral("automation_space_enabled") },
            { QStringLiteral("automation"), QStringLiteral("default_trust") },
            { QStringLiteral("automation"), QStringLiteral("allow_agent_auth") },
            { QStringLiteral("automation"), QStringLiteral("upload_folders") },
        };
        for (QString const& spaceKey : m_state.automationSpaces.keys()) {
            QString const sec = QStringLiteral("automation.spaces.") + spaceKey;
            keys.append({ sec, QStringLiteral("trust") });
            keys.append({ sec, QStringLiteral("allow_agent_auth") });
            keys.append({ sec, QStringLiteral("allowed_domains") });
            keys.append({ sec, QStringLiteral("logins") });
            keys.append({ sec, QStringLiteral("web") });
        }
    } else {
        return;
    }

    bool const prevDark = m_state.darkMode;
    for (auto const& pair : keys)
        resetKeyInState(m_state, pair.first, pair.second);
    if (category == QStringLiteral("automation"))
        m_state.automationSpaces.clear();
    recomputeDerivedState(m_state);
    ++m_automationRevision;

    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();

    m_savedResetTimer.stop();
    for (auto const& pair : keys) {
        if (!m_persistenceEnabled)
            m_sessionOverrides.insert(pair, ConfigTomlValue::remove());
        else
            m_pendingEdits.insert(pair, ConfigTomlValue::remove());
    }

    if (!m_persistenceEnabled) {
        setSaveState(QStringLiteral("session-only"), QStringLiteral("Saving is off for this session."), false);
        return;
    }
    if (!m_lastConfigFileValid) {
        setSaveState(QStringLiteral("blocked"), m_lastConfigError, false);
        return;
    }

    setSaveState(QStringLiteral("pending"), {}, m_readOnlyConfig);
    m_saveTimer.start();
    if (!m_saveMaxWaitTimer.isActive())
        m_saveMaxWaitTimer.start();
}

}
