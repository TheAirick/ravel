#include <QCoreApplication>
#include <QFile>
#include <QJSEngine>
#include <QJSValue>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <iostream>

namespace {

int g_failed = 0;

void check(bool condition, char const* name, QString const& detail = {})
{
    if (condition) {
        std::cout << "PASS " << name << '\n';
        return;
    }
    ++g_failed;
    std::cerr << "FAIL " << name;
    if (!detail.isEmpty())
        std::cerr << " (" << detail.toStdString() << ')';
    std::cerr << '\n';
}

QString loadSettingsIndexSource()
{
    QString const path = QStringLiteral(RAVEL_SHELL_SOURCE_DIR)
        + QStringLiteral("/qml/components/SettingsIndex.js");
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    QString src = QString::fromUtf8(file.readAll());
    static QRegularExpression const pragmaRe(QStringLiteral(R"(^\.pragma\s+library\s*)"));
    src.remove(pragmaRe);
    return src;
}

QJSValue loadSettingsIndex(QJSEngine& engine, QString const& body)
{
    QString const src = loadSettingsIndexSource();
    if (src.isEmpty())
        return engine.evaluate(QStringLiteral("({ __error: 'failed to read SettingsIndex.js' })"));
    QString const script = QStringLiteral(R"JS(
(() => {
%1
const emptyCtx = { boostDomains: [], builtinActions: [], customActions: [], spaces: [], shortcutGroups: [] };
%2
})();
)JS")
                               .arg(src, body);
    return engine.evaluate(script);
}

void test_start_flat_indices()
{
    QJSEngine engine;
    QJSValue const res = loadSettingsIndex(engine, QStringLiteral(R"JS(
        const r = search("start", emptyCtx);
        const flatIds = r.flat.map(e => e.id);
        const groupInfo = r.groups.map(g => ({
            page: g.page,
            title: g.title,
            startIndex: g.startIndex,
            itemCount: g.items.length,
            itemFlatIndices: g.items.map(it => it.flatIndex),
            itemIds: g.items.map(it => it.id)
        }));
        const mutatedStatic = entries.some(e => Object.prototype.hasOwnProperty.call(e, "flatIndex")
            || Object.prototype.hasOwnProperty.call(e, "pageTitle"));
        return {
            total: r.total,
            flatIds: flatIds,
            groups: groupInfo,
            mutatedStatic: mutatedStatic
        };
    )JS"));
    if (res.isError()) {
        check(false, "start-flat-indices", res.toString());
        return;
    }

    int const total = res.property(QStringLiteral("total")).toInt();
    QJSValue const groups = res.property(QStringLiteral("groups"));
    int const groupCount = groups.property(QStringLiteral("length")).toInt();
    bool indicesOk = total == 6 && groupCount == 2;
    QStringList issues;
    if (total != 6 || groupCount != 2)
        issues.append(QStringLiteral("total=%1 groups=%2").arg(total).arg(groupCount));

    int expectedFlat = 0;
    for (int g = 0; g < groupCount; ++g) {
        QJSValue const grp = groups.property(g);
        QJSValue const startIndexVal = grp.property(QStringLiteral("startIndex"));
        if (!startIndexVal.isNumber() || startIndexVal.toInt() != expectedFlat) {
            indicesOk = false;
            issues.append(QStringLiteral("group[%1].startIndex=%2 expected=%3")
                              .arg(g)
                              .arg(startIndexVal.toString())
                              .arg(expectedFlat));
        }
        QJSValue const itemIndices = grp.property(QStringLiteral("itemFlatIndices"));
        int const itemCount = grp.property(QStringLiteral("itemCount")).toInt();
        for (int i = 0; i < itemCount; ++i) {
            QJSValue const idxVal = itemIndices.property(i);
            if (!idxVal.isNumber() || idxVal.toInt() != expectedFlat) {
                indicesOk = false;
                issues.append(QStringLiteral("group[%1].items[%2].flatIndex=%3 expected=%4")
                                  .arg(g)
                                  .arg(i)
                                  .arg(idxVal.toString())
                                  .arg(expectedFlat));
            }
            ++expectedFlat;
        }
    }
    bool const mutatedStatic = res.property(QStringLiteral("mutatedStatic")).toBool();
    if (mutatedStatic) {
        indicesOk = false;
        issues.append(QStringLiteral("static entries array was mutated"));
    }
    check(indicesOk, "start-flat-indices", issues.join(QStringLiteral("; ")));
}

void test_detail_no_internal_keys()
{
    QJSEngine engine;
    QJSValue const res = loadSettingsIndex(engine, QStringLiteral(R"JS(
        const leaks = [];
        const allKeys = entries.map(e => String(e.key || "")).filter(k => k.indexOf(".") >= 0);
        const queries = ["", "start", "close", "glass", "window.glass", "sleep", "privacy"];
        for (const e of entries) {
            for (const q of queries) {
                const d = detailFor(e, q);
                if (String(d.key || "").length > 0)
                    leaks.push(e.id + " query='" + q + "' key='" + d.key + "'");
                const combined = String(d.card || "") + " " + String(d.quote || "");
                for (const k of allKeys) {
                    if (combined.indexOf(k) >= 0)
                        leaks.push(e.id + " query='" + q + "' text leaked '" + k + "'");
                }
            }
        }
        for (const q of queries) {
            if (!q) continue;
            const r = search(q, emptyCtx);
            for (const e of r.flat) {
                const d = detailFor(e, q);
                if (String(d.key || "").length > 0)
                    leaks.push("search '" + q + "' -> " + e.id + " key='" + d.key + "'");
            }
        }
        return { leaks: leaks };
    )JS"));
    if (res.isError()) {
        check(false, "detail-no-internal-keys", res.toString());
        return;
    }
    QJSValue const leaks = res.property(QStringLiteral("leaks"));
    int const count = leaks.property(QStringLiteral("length")).toInt();
    QStringList sample;
    for (int i = 0; i < count && i < 6; ++i)
        sample.append(leaks.property(i).toString());
    check(count == 0, "detail-no-internal-keys",
          count > 0 ? QStringLiteral("%1 leak(s): %2").arg(count).arg(sample.join(QStringLiteral(", "))) : QString());
}

void test_internal_key_still_searchable()
{
    QJSEngine engine;
    QJSValue const res = loadSettingsIndex(engine, QStringLiteral(R"JS(
        const wg = search("window.glass", emptyCtx);
        const sp = search("tabs.start_page_layout", emptyCtx);
        const wgFirst = wg.flat.length > 0 ? wg.flat[0] : null;
        const spFirst = sp.flat.length > 0 ? sp.flat[0] : null;
        return {
            wgId: wgFirst ? wgFirst.id : "",
            wgKey: wgFirst ? String(detailFor(wgFirst, "window.glass").key || "") : "MISSING",
            spId: spFirst ? spFirst.id : "",
            spKey: spFirst ? String(detailFor(spFirst, "tabs.start_page_layout").key || "") : "MISSING"
        };
    )JS"));
    if (res.isError()) {
        check(false, "internal-key-still-searchable", res.toString());
        return;
    }
    QString const wgId = res.property(QStringLiteral("wgId")).toString();
    QString const wgKey = res.property(QStringLiteral("wgKey")).toString();
    QString const spId = res.property(QStringLiteral("spId")).toString();
    QString const spKey = res.property(QStringLiteral("spKey")).toString();
    bool const ok = wgId == QStringLiteral("window_glass")
        && wgKey.isEmpty()
        && spId == QStringLiteral("tabs_start_page_layout")
        && spKey.isEmpty();
    check(ok, "internal-key-still-searchable",
          QStringLiteral("wg=%1(key='%2') sp=%3(key='%4')").arg(wgId, wgKey, spId, spKey));
}

void test_plain_value_labels()
{
    QJSEngine engine;
    QJSValue const res = loadSettingsIndex(engine, QStringLiteral(R"JS(
        const baseCfg = {
            startPageLayout: "full",
            newTabPage: "start-page",
            startPageShortcutLabels: true,
            startPageShortcuts: "both",
            lifecycleFreezeAfter: "5m",
            lifecycleMemoryBudget: "auto",
            lifecycleAutoMemoryBudgetLabel: "2 GB",
            privacyBlockAdsAndTrackers: true,
            privacyHideCookiePopups: true,
            privacyUpdateListsDaily: false,
            themeGlassTintExplicit: false,
            themeGlassTint: "#161B26",
            themeAccent: "#7AA2F7"
        };
        const noLimitCfg = Object.assign({}, baseCfg, { lifecycleMemoryBudget: "off" });
        const customTintCfg = Object.assign({}, baseCfg, { themeGlassTintExplicit: true, themeGlassTint: "#161B26" });
        const val = (id, cfg) => valueText(entryById(id), cfg);
        return {
            startPageLayout: val("tabs_start_page_layout", baseCfg),
            newTabPage: val("tabs_new_tab_page", baseCfg),
            shortcutLabels: val("tabs_start_page_shortcut_labels", baseCfg),
            shortcutsShow: val("tabs_start_page_shortcuts", baseCfg),
            freezeAfter: val("lifecycle_freeze_after", baseCfg),
            memoryBudgetAuto: val("lifecycle_memory_budget", baseCfg),
            memoryBudgetOff: val("lifecycle_memory_budget", noLimitCfg),
            privacyAds: val("privacy_block_ads_and_trackers", baseCfg),
            privacyCookies: val("privacy_hide_cookie_popups", baseCfg),
            privacyDaily: val("privacy_update_lists_daily", baseCfg),
            glassTintDefault: val("theme_glass_tint", baseCfg),
            glassTintCustom: val("theme_glass_tint", customTintCfg),
            accentBlue: val("theme_accent", baseCfg)
        };
    )JS"));
    if (res.isError()) {
        check(false, "plain-value-labels", res.toString());
        return;
    }

    struct Expect {
        char const* prop;
        char const* want;
    };
    Expect const cases[] = {
        { "startPageLayout", "Search, shortcuts and recently closed" },
        { "newTabPage", "Start page" },
        { "shortcutLabels", "On" },
        { "shortcutsShow", "Both" },
        { "freezeAfter", "5 minutes" },
        { "memoryBudgetAuto", "Automatic (2 GB)" },
        { "memoryBudgetOff", "No limit" },
        { "privacyAds", "On" },
        { "privacyCookies", "On" },
        { "privacyDaily", "Off" },
        { "glassTintDefault", "None" },
        { "glassTintCustom", "Slate" },
        { "accentBlue", "Blue" },
    };
    QStringList diffs;
    for (auto const& c : cases) {
        QString const got = res.property(QString::fromLatin1(c.prop)).toString();
        QString const want = QString::fromLatin1(c.want);
        if (got != want)
            diffs.append(QStringLiteral("%1='%2' (want '%3')").arg(QString::fromLatin1(c.prop), got, want));
    }
    check(diffs.isEmpty(), "plain-value-labels", diffs.join(QStringLiteral("; ")));
}

void test_duration_and_sleep_labels()
{
    QJSEngine engine;
    QJSValue const res = loadSettingsIndex(engine, QStringLiteral(R"JS(
        const makeSleepCfg = (after) => ({
            lifecycleKindSleep: () => "unload",
            lifecycleKindUnloadAfter: () => after
        });
        return {
            d1s: durationLabel("1s"),
            d30s: durationLabel("30s"),
            d1m: durationLabel("1m"),
            d45m: durationLabel("45m"),
            d1h: durationLabel("1h"),
            d2h: durationLabel("2h"),
            d1d: durationLabel("1d"),
            d7d: durationLabel("7d"),
            sleep2h: valueText(entryById("lifecycle_today"), makeSleepCfg("2h")),
            sleep45m: valueText(entryById("lifecycle_essentials"), makeSleepCfg("45m")),
            archive24h: valueText(entryById("tabs_archive_after"), { archiveAfter: "24h" }),
            archiveNever: valueText(entryById("tabs_archive_after"), { archiveAfter: "never" })
        };
    )JS"));
    if (res.isError()) {
        check(false, "duration-and-sleep-labels", res.toString());
        return;
    }
    struct Expect { char const* prop; char const* want; };
    Expect const cases[] = {
        { "d1s", "1 second" },
        { "d30s", "30 seconds" },
        { "d1m", "1 minute" },
        { "d45m", "45 minutes" },
        { "d1h", "1 hour" },
        { "d2h", "2 hours" },
        { "d1d", "1 day" },
        { "d7d", "7 days" },
        { "sleep2h", "Unload after 2 hours" },
        { "sleep45m", "Unload after 45 minutes" },
        { "archive24h", "24 hours" },
        { "archiveNever", "Never" },
    };
    QStringList diffs;
    for (auto const& c : cases) {
        QString const got = res.property(QString::fromLatin1(c.prop)).toString();
        QString const want = QString::fromLatin1(c.want);
        if (got != want)
            diffs.append(QStringLiteral("%1='%2' (want '%3')").arg(QString::fromLatin1(c.prop), got, want));
    }
    check(diffs.isEmpty(), "duration-and-sleep-labels", diffs.join(QStringLiteral("; ")));
}

void test_fallback_browser_plain_name()
{
    QJSEngine engine;
    QJSValue const res = loadSettingsIndex(engine, QStringLiteral(R"JS(
        const launcher = {
            autoBrowserName: "Firefox",
            describeBrowserValue(v) {
                if (v === "org.mozilla.firefox.desktop") return { found: true, name: "Firefox" };
                if (v === "ardia-nightly.desktop") return { found: true, name: "Ardia Nightly" };
                return { found: false, name: "" };
            }
        };
        const fb = entryById("fallback_browser");
        return {
            autoVal: valueText(fb, { fallbackBrowser: "auto" }, launcher),
            firefox: valueText(fb, { fallbackBrowser: "org.mozilla.firefox.desktop" }, launcher),
            ardia: valueText(fb, { fallbackBrowser: "ardia-nightly.desktop" }, launcher),
            missing: valueText(fb, { fallbackBrowser: "missing.browser.desktop" }, launcher),
            noLauncherDesktop: valueText(fb, { fallbackBrowser: "org.mozilla.firefox.desktop" }, null),
            customCmd: valueText(fb, { fallbackBrowser: "/usr/bin/mybrowser" }, null)
        };
    )JS"));
    if (res.isError()) {
        check(false, "fallback-browser-plain-name", res.toString());
        return;
    }
    struct Expect { char const* prop; char const* want; };
    Expect const cases[] = {
        { "autoVal", "Auto (Firefox)" },
        { "firefox", "Firefox" },
        { "ardia", "Ardia Nightly" },
        { "missing", "Not found" },
        { "noLauncherDesktop", "Not found" },
        { "customCmd", "/usr/bin/mybrowser" },
    };
    QStringList diffs;
    for (auto const& c : cases) {
        QString const got = res.property(QString::fromLatin1(c.prop)).toString();
        QString const want = QString::fromLatin1(c.want);
        if (got != want)
            diffs.append(QStringLiteral("%1='%2' (want '%3')").arg(QString::fromLatin1(c.prop), got, want));
    }
    check(diffs.isEmpty(), "fallback-browser-plain-name", diffs.join(QStringLiteral("; ")));
}

void test_color_names_and_swatches()
{
    QJSEngine engine;
    QJSValue const res = loadSettingsIndex(engine, QStringLiteral(R"JS(
        const accent = entryById("theme_accent");
        const tint = entryById("theme_glass_tint");
        return {
            blueText: valueText(accent, { themeAccent: "#7AA2F7" }),
            blueSwatch: colorSwatch(accent, { themeAccent: "#7AA2F7" }),
            sysText: valueText(accent, { themeAccent: "system" }),
            sysSwatch: colorSwatch(accent, { themeAccent: "system" }),
            customText: valueText(accent, { themeAccent: "#123456" }),
            customSwatch: colorSwatch(accent, { themeAccent: "#123456" }),
            slateText: valueText(tint, { themeGlassTintExplicit: true, themeGlassTint: "#161B26" }),
            slateSwatch: colorSwatch(tint, { themeGlassTintExplicit: true, themeGlassTint: "#161B26" }),
            noneText: valueText(tint, { themeGlassTintExplicit: false, themeGlassTint: "#161B26" }),
            noneSwatch: colorSwatch(tint, { themeGlassTintExplicit: false, themeGlassTint: "#161B26" })
        };
    )JS"));
    if (res.isError()) {
        check(false, "color-names-and-swatches", res.toString());
        return;
    }
    struct Expect { char const* prop; char const* want; };
    Expect const cases[] = {
        { "blueText", "Blue" },
        { "blueSwatch", "#7AA2F7" },
        { "sysText", "System" },
        { "sysSwatch", "" },
        { "customText", "Custom" },
        { "customSwatch", "#123456" },
        { "slateText", "Slate" },
        { "slateSwatch", "#161B26" },
        { "noneText", "None" },
        { "noneSwatch", "" },
    };
    QStringList diffs;
    for (auto const& c : cases) {
        QString const got = res.property(QString::fromLatin1(c.prop)).toString();
        QString const want = QString::fromLatin1(c.want);
        if (got != want)
            diffs.append(QStringLiteral("%1='%2' (want '%3')").arg(QString::fromLatin1(c.prop), got, want));
    }
    check(diffs.isEmpty(), "color-names-and-swatches", diffs.join(QStringLiteral("; ")));
}

void test_hidden_child_hints()
{
    QJSEngine engine;
    QJSValue const res = loadSettingsIndex(engine, QStringLiteral(R"JS(
        const spaceTrust = { id: "space_trust_ws1", page: "automation", card: "Personal", title: "Access for Personal", desc: "", key: "automation.spaces.ws1.trust" };
        return {
            urlHidden: detailFor(entryById("tabs_new_tab_url"), "start", { newTabPage: "start-page" }).hint,
            urlShown: detailFor(entryById("tabs_new_tab_url"), "start", { newTabPage: "website" }).hint,
            spaceHidden: detailFor(spaceTrust, "access", { automationEnabled: false }).hint,
            spaceShown: detailFor(spaceTrust, "access", { automationEnabled: true }).hint
        };
    )JS"));
    if (res.isError()) {
        check(false, "hidden-child-hints", res.toString());
        return;
    }
    bool const ok = res.property(QStringLiteral("urlHidden")).toString() == QStringLiteral("Shown when New tabs open is A website")
        && res.property(QStringLiteral("urlShown")).toString().isEmpty()
        && res.property(QStringLiteral("spaceHidden")).toString() == QStringLiteral("Shown when Allow local scripts & assistants is on")
        && res.property(QStringLiteral("spaceShown")).toString().isEmpty();
    check(ok, "hidden-child-hints",
          QStringLiteral("urlHidden='%1' spaceHidden='%2'")
              .arg(res.property(QStringLiteral("urlHidden")).toString(),
                   res.property(QStringLiteral("spaceHidden")).toString()));
}

void test_every_entry_value_plain()
{
    QJSEngine engine;
    QJSValue const res = loadSettingsIndex(engine, QStringLiteral(R"JS(
        const cfg = {
            searchEngine: "duckduckgo",
            paletteProvider: "auto",
            paletteEnabled: true,
            paletteDisableBuiltinWhenExternal: false,
            peekEnabled: true,
            peekOpenExternalLinks: false,
            peekNewTabLinks: true,
            themeMode: "dark",
            themeAccent: "#7AA2F7",
            appIcon: "carbon",
            appIconDesktop: true,
            glassMode: "auto",
            glassOpacity: 0.78,
            themeGlassTintExplicit: true,
            themeGlassTint: "#161B26",
            chromeMode: "sidebar",
            sidebarSide: "left",
            density: "default",
            windowInset: 8,
            windowRadius: 12,
            windowControls: "auto",
            motionMode: "full",
            motionBounce: "subtle",
            essentialGlow: "favicon",
            newTabPage: "website",
            newTabUrl: "https://kagi.com",
            startPageLayout: "full",
            startPageShortcutLabels: true,
            startPageShortcuts: "both",
            linkOpenPosition: "below-active",
            inheritFolder: true,
            newTabPosition: "bottom",
            closeButtonBehavior: "unload-then-close",
            showCloseOnActive: false,
            tabHoverCards: true,
            archiveAfter: "24h",
            stackPopoverTrigger: "click",
            collapsedGroupShows: "active",
            lifecycleEnabled: true,
            lifecycleKindSleep: () => "unload",
            lifecycleKindUnloadAfter: () => "2h",
            lifecycleNotificationsDoze: true,
            lifecycleFreezeAfter: "5m",
            lifecycleMemoryBudget: "auto",
            lifecycleAutoMemoryBudgetLabel: "4 GB",
            lifecyclePsiDiscard: true,
            lifecycleExemptAudio: true,
            credentialsEnabled: true,
            credentialsProvider: "1password",
            credentialsInlinePopup: true,
            credentialsFillTotp: true,
            privacyBlockAdsAndTrackers: true,
            privacyHideCookiePopups: true,
            privacyUpdateListsDaily: false,
            boostsEnabled: true,
            boostsAllowJs: false,
            mediaAutoPip: true,
            mediaMiniPlayer: true,
            mediaMpris: true,
            mediaHideWhenWatching: true,
            mediaPlayingElsewhere: "follow",
            mediaPausedElsewhere: "stay",
            mediaKeepPaused: "1h",
            fallbackBrowser: "org.mozilla.firefox.desktop",
            fallbackAutoRedirect: false,
            vimEnabled: true,
            vimHintChars: "asdf",
            actionsEnabled: true,
            automationEnabled: false,
            automationSpaceEnabled: false
        };
        const launcher = {
            autoBrowserName: "Firefox",
            describeBrowserValue(v) {
                return v === "org.mozilla.firefox.desktop"
                    ? { found: true, name: "Firefox" }
                    : { found: false, name: "" };
            }
        };
        const sampleCtx = {
            boostDomains: [{ domain: "example.com" }],
            builtinActions: [{ id: "copy", label: "Copy link" }],
            customActions: [{ id: "open", label: "Open externally" }],
            spaces: [{ id: "ws-1", name: "Personal" }],
            shortcutGroups: []
        };
        const all = entries.concat(expandTemplates(sampleCtx));
        const bad = [];
        for (const e of all) {
            const v = String(valueText(e, cfg, launcher) || "");
            if (!v) continue;
            const allowDots = (e.id === "tabs_new_tab_url" || String(e.id).indexOf("boost_") === 0);
            if (!allowDots && /[a-z0-9]\.[a-z]/i.test(v))
                bad.push(e.id + " dotted='" + v + "'");
            if (/(^|\s)\d+[smhd]$/i.test(v))
                bad.push(e.id + " raw-duration='" + v + "'");
            if (/^#[0-9a-f]{3,8}$/i.test(v))
                bad.push(e.id + " hex='" + v + "'");
        }
        return { checked: all.length, bad: bad };
    )JS"));
    if (res.isError()) {
        check(false, "every-entry-value-plain", res.toString());
        return;
    }
    QJSValue const bad = res.property(QStringLiteral("bad"));
    int const count = bad.property(QStringLiteral("length")).toInt();
    QStringList sample;
    for (int i = 0; i < count && i < 8; ++i)
        sample.append(bad.property(i).toString());
    check(count == 0, "every-entry-value-plain",
          count > 0 ? QStringLiteral("%1 bad: %2").arg(count).arg(sample.join(QStringLiteral(", ")))
                    : QStringLiteral("%1 entries checked").arg(res.property(QStringLiteral("checked")).toInt()));
}

void test_peek_link_routing_search()
{
    QJSEngine engine;
    QJSValue const res = loadSettingsIndex(engine, QStringLiteral(R"JS(
        const byPinned = search("Essentials and Pinned", emptyCtx).flat.map(e => e.id);
        const byOther = search("other tabs", emptyCtx).flat.map(e => e.id);
        const byMiniRavel = search("Mini Ravel", emptyCtx).flat.map(e => e.id);
        const byKeyPinned = search("peek.pinned_links", emptyCtx).flat.map(e => e.id);
        const byKeyTab = search("peek.tab_links", emptyCtx).flat.map(e => e.id);
        const byNewTab = search("new-tab links", emptyCtx).flat.map(e => e.id);
        const byKeyNewTab = search("peek.new_tab_links", emptyCtx).flat.map(e => e.id);
        return {
            byPinned: byPinned.includes("peek_pinned_links"),
            byOther: byOther.includes("peek_tab_links"),
            byNewTab: byNewTab.includes("peek_new_tab_links"),
            byMiniRavel: byMiniRavel.includes("peek_new_tab_links") && byMiniRavel.includes("peek_pinned_links") && byMiniRavel.includes("peek_tab_links"),
            byKeyPinned: byKeyPinned.includes("peek_pinned_links"),
            byKeyTab: byKeyTab.includes("peek_tab_links"),
            byKeyNewTab: byKeyNewTab.includes("peek_new_tab_links"),
            newTabVal: valueText(entries.find(e => e.id === "peek_new_tab_links"), { peekNewTabLinks: true }),
            pinnedVal: valueText(entries.find(e => e.id === "peek_pinned_links"), { peekPinnedLinks: "peek" }),
            tabVal: valueText(entries.find(e => e.id === "peek_tab_links"), { peekTabLinks: "normal" })
        };
    )JS"));
    if (res.isError()) {
        check(false, "peek-link-routing-search", res.toString());
        return;
    }
    bool const ok = res.property(QStringLiteral("byPinned")).toBool()
        && res.property(QStringLiteral("byOther")).toBool()
        && res.property(QStringLiteral("byNewTab")).toBool()
        && res.property(QStringLiteral("byMiniRavel")).toBool()
        && res.property(QStringLiteral("byKeyPinned")).toBool()
        && res.property(QStringLiteral("byKeyTab")).toBool()
        && res.property(QStringLiteral("byKeyNewTab")).toBool()
        && res.property(QStringLiteral("newTabVal")).toString() == QStringLiteral("On")
        && res.property(QStringLiteral("pinnedVal")).toString() == QStringLiteral("Open in Mini Ravel")
        && res.property(QStringLiteral("tabVal")).toString() == QStringLiteral("Open normally");
    check(ok, "peek-link-routing-search", res.toVariant().toString());
}

void test_space_logins_search()
{
    QJSEngine engine;
    QJSValue const res = loadSettingsIndex(engine, QStringLiteral(R"JS(
        const ctx = {
            boostDomains: [],
            builtinActions: [],
            customActions: [],
            spaces: [
                { id: "default", name: "Personal" },
                { id: "automation", name: "Automation" }
            ],
            shortcutGroups: []
        };
        const byLogins = search("logins", ctx).flat.map(e => e.id);
        const bySandboxed = search("sandboxed", ctx).flat.map(e => e.id);
        const bySignedIn = search("signed in", ctx).flat.map(e => e.id);
        const byShare = search("share saved logins", ctx).flat.map(e => e.id);
        const entry = expandTemplates(ctx).find(e => e.id === "space_logins_automation");
        const domEntry = { id: "space_domains_default", page: "automation", card: "Personal", title: "Allowed websites", kind: "chips" };
        return {
            foundLogins: byLogins.includes("space_logins_default") && byLogins.includes("space_logins_automation"),
            foundSandboxed: bySandboxed.includes("space_logins_automation"),
            foundSignedIn: bySignedIn.includes("space_logins_automation"),
            foundShare: byShare.includes("space_logins_default"),
            valOff: valueText(entry, { spaceEffectiveLoginsMode: () => "off" }),
            valSandboxed: valueText(entry, { spaceEffectiveLoginsMode: () => "sandboxed" }),
            valOwn: valueText(entry, { spaceEffectiveLoginsMode: () => "own" }),
            foundSignOut: search("sign out agents", ctx).flat[0].id === "space_sign_out_automation"
                && !expandTemplates(ctx).some(e => e.id === "space_sign_out_default"),
            valShared: valueText(entry, { spaceEffectiveLoginsMode: () => "shared" }),
            hintAutoOff: hiddenHint(entry, { automationEnabled: false }),
            hintTrustOff: hiddenHint(entry, { automationEnabled: true, spaceAutomationTrust: () => "off" }),
            hintDomainsOff: hiddenHint(domEntry, {
                automationEnabled: true,
                spaceAutomationTrust: () => "read-only",
                spaceLoginsMode: () => "shared",
                spaceAutomationAllowAuth: () => false
            })
        };
    )JS"));
    if (res.isError()) {
        check(false, "space-logins-search", res.toString());
        return;
    }
    bool const ok = res.property(QStringLiteral("foundLogins")).toBool()
        && res.property(QStringLiteral("foundSandboxed")).toBool()
        && res.property(QStringLiteral("foundSignedIn")).toBool()
        && res.property(QStringLiteral("foundShare")).toBool()
        && res.property(QStringLiteral("valOff")).toString() == QStringLiteral("Off")
        && res.property(QStringLiteral("valSandboxed")).toString() == QStringLiteral("Private")
        && res.property(QStringLiteral("valOwn")).toString() == QStringLiteral("Its own, kept")
        && res.property(QStringLiteral("foundSignOut")).toBool()
        && res.property(QStringLiteral("valShared")).toString() == QStringLiteral("Share saved logins")
        && res.property(QStringLiteral("hintAutoOff")).toString() == QStringLiteral("Shown when Allow local scripts & assistants is on")
        && res.property(QStringLiteral("hintTrustOff")).toString() == QStringLiteral("Shown when Space access is on")
        && res.property(QStringLiteral("hintDomainsOff")).toString() == QStringLiteral("Shown when Logins is Share saved logins");
    check(ok, "space-logins-search", res.toVariant().toString());
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    test_start_flat_indices();
    test_detail_no_internal_keys();
    test_internal_key_still_searchable();
    test_plain_value_labels();
    test_duration_and_sleep_labels();
    test_fallback_browser_plain_name();
    test_color_names_and_swatches();
    test_hidden_child_hints();
    test_every_entry_value_plain();
    test_peek_link_routing_search();
    test_space_logins_search();
    if (g_failed > 0) {
        std::cerr << "ravel-settings-search-tests: FAILED (" << g_failed << ")\n";
        return 1;
    }
    std::cout << "ravel-settings-search-tests: OK\n";
    return 0;
}
