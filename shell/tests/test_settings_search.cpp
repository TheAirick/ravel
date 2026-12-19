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
            themeGlassTint: "#161B26"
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
            glassTintCustom: val("theme_glass_tint", customTintCfg)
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
        { "glassTintCustom", "#161B26" },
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

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    test_start_flat_indices();
    test_detail_no_internal_keys();
    test_internal_key_still_searchable();
    test_plain_value_labels();
    if (g_failed > 0) {
        std::cerr << "ravel-settings-search-tests: FAILED (" << g_failed << ")\n";
        return 1;
    }
    std::cout << "ravel-settings-search-tests: OK\n";
    return 0;
}
