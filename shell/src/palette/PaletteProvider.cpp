#include "palette/PaletteProvider.h"
#include <QElapsedTimer>

#include "config/FallbackLauncher.h"
#include "config/RavelConfig.h"
#include "lifecycle/TabLifecycleManager.h"
#include "model/HistoryStore.h"
#include "model/TabManager.h"
#include "model/TextMatch.h"
#include "model/UrlDisplayParts.h"

#include <QJsonArray>
#include <QJSEngine>

#include <algorithm>

namespace Ravel {

namespace {

struct ActionSpec {
    char const* slug;
    char const* title;
    char const* subtitle;
    char const* defaultShortcut;
};

constexpr ActionSpec kAllowedActions[] = {
    { "new-tab", "New Tab", "Open a fresh tab", "Ctrl+T" },
    { "settings", "Open Settings", "Appearance, tabs, shortcuts, and launcher", "Ctrl+," },
    { "toggle-sidebar", "Toggle Sidebar", "Show or hide the tab sidebar", "" },
    { "toggle-theme", "Switch Theme (Light / Dark / System)", "Cycle Ravel's color scheme", "" },
    { "split-new-tab", "Split View: Add a Tab", "Put a new tab beside the page you are in", "Ctrl+Alt+S" },
    { "open-peek", "Open Mini Ravel", "Open the floating quick-browse window", "Ctrl+Shift+L" },
    { "mini-ravels-as-tabs", "Open all Mini Ravel windows as tabs", "", "" },
    { "close-mini-ravels", "Close all Mini Ravel windows", "", "" },
    { "open-fallback", "Open Current Page in Fallback Browser", "Hand off the active page to your fallback browser", "Ctrl+Shift+F" },
    { "site-controls", "Site Controls", "Open tools and per-site settings for this page", "" },
    { "reader-mode", "Reader Mode", "Read this page in a clean, distraction-free view", "Ctrl+Alt+R" },
    { "new-space", "New Space", "Create a fresh Space for tabs", "" },
    { "organize-spaces", "Organize Spaces", "Find tabs and move them between Spaces", "Ctrl+Shift+O" },
    { "move-tab-to-space", "Move tab to Space…", "Move the current tab to another Space", "" },
    { "open-archive", "Open Archive", "Browse and restore archived tabs", "" },
    { "pause-idle-tabs", "Sleep Hidden Tabs Now", "Put hidden tabs to sleep, each by its own level", "" },
};

// The two actions on all open Mini Ravels: there while one is open, and never for a launcher outside Ravel.
bool isMiniRavelsAction(QString const& slug)
{
    return slug == QStringLiteral("mini-ravels-as-tabs") || slug == QStringLiteral("close-mini-ravels");
}

// RAV-264: what the hover card of a split offers, for the page you are in, in the same words. Listed
// only while they would do something. Closing the split is never offered to, or taken from, palette.sock.
constexpr ActionSpec kSplitActions[] = {
    { "split-swap", "Swap Sides", "Swap the two pages of this split", "" }, // "Swap Places" when stacked
    { "split-move-left", "Move Left", "Move this page to the left in the split", "Ctrl+Alt+Shift+[" },
    { "split-move-right", "Move Right", "Move this page to the right in the split", "Ctrl+Alt+Shift+]" },
    { "split-move-up", "Move Up", "Move this page up in the split", "Ctrl+Alt+Shift+PgUp" },
    { "split-move-down", "Move Down", "Move this page down in the split", "Ctrl+Alt+Shift+PgDown" },
    { "split-even", "Even Widths", "Give the pages of this split the same size", "" }, // see splitActionTitle
    { "split-out", "Take Out", "Take this tab out of the split", "" },
    { "split-pin", "Pin Split", "Pin these tabs together", "" },
    { "split-unpin", "Unpin Split", "Unpin the tabs of this split", "" },
    { "split-close", "Close Split", "Close every tab of this split", "" },
};

bool splitActionApplies(QVariantMap const& split, QString const& slug, bool forSocket)
{
    if (split.isEmpty())
        return false;
    int const count = split.value(QStringLiteral("count")).toInt();
    bool const pinned = split.value(QStringLiteral("pinned")).toBool();
    if (slug == QLatin1String("split-swap"))
        return count == 2;
    if (slug.startsWith(QLatin1String("split-move-")))
        return count > 2 && split.value(slug.mid(11)).toBool();
    if (slug == QLatin1String("split-even"))
        return split.value(QStringLiteral("uneven")).toBool();
    if (slug == QLatin1String("split-pin"))
        return !pinned;
    if (slug == QLatin1String("split-unpin"))
        return pinned;
    if (slug == QLatin1String("split-close"))
        return !forSocket;
    return slug == QLatin1String("split-out");
}

// The same words as on the hover card, which follow the shape of the split.
QString splitActionTitle(ActionSpec const& spec, QVariantMap const& split)
{
    QString const shape = split.value(QStringLiteral("shape")).toString();
    if (shape != QLatin1String("row") && qstrcmp(spec.slug, "split-swap") == 0)
        return QStringLiteral("Swap Places");
    if (shape != QLatin1String("row") && qstrcmp(spec.slug, "split-even") == 0)
        return shape == QLatin1String("stack") ? QStringLiteral("Even Heights") : QStringLiteral("Even Sizes");
    return QString::fromLatin1(spec.title);
}

bool hasControlChars(QString const& s)
{
    for (QChar const ch : s) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f)
            return true;
    }
    return false;
}

bool parseStrictPositiveInt(QString const& text, int& out)
{
    if (text.isEmpty() || text.size() > 10)
        return false;
    for (QChar const ch : text) {
        if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
            return false;
    }
    bool ok = false;
    int const value = text.toInt(&ok);
    if (!ok || value <= 0)
        return false;
    out = value;
    return true;
}

QVariantMap makeExecResult(bool ok, QString const& itemId, QString const& action, QString const& message)
{
    return {
        { QStringLiteral("ok"), ok },
        { QStringLiteral("itemId"), itemId },
        { QStringLiteral("action"), action },
        { QStringLiteral("message"), message },
    };
}

}

QVariantMap PaletteItemResult::toVariantMap() const
{
    return {
        { QStringLiteral("id"), id },
        { QStringLiteral("kind"), kind },
        { QStringLiteral("title"), title },
        { QStringLiteral("subtitle"), subtitle },
        { QStringLiteral("workspace"), workspace },
        { QStringLiteral("workspaceAccent"), workspaceAccent },
        { QStringLiteral("favicon"), favicon },
        { QStringLiteral("shortcut"), shortcut },
        { QStringLiteral("badges"), badges },
        { QStringLiteral("score"), score },
        { QStringLiteral("keptLoaded"), keptLoaded },
        { QStringLiteral("unloadedReason"), unloadedReason },
        { QStringLiteral("isActive"), isActive },
        { QStringLiteral("isPinned"), isPinned },
        { QStringLiteral("isEssential"), isEssential },
        { QStringLiteral("isAsleep"), isAsleep },
    };
}

QJsonObject PaletteItemResult::toJsonObject() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), id);
    obj.insert(QStringLiteral("kind"), kind);
    obj.insert(QStringLiteral("title"), title);
    obj.insert(QStringLiteral("subtitle"), subtitle);
    obj.insert(QStringLiteral("workspace"), workspace);
    obj.insert(QStringLiteral("workspace_accent"), workspaceAccent);
    obj.insert(QStringLiteral("favicon"), favicon);
    obj.insert(QStringLiteral("shortcut"), shortcut);
    QJsonArray badgeArr;
    for (QString const& b : badges)
        badgeArr.append(b);
    obj.insert(QStringLiteral("badges"), badgeArr);
    obj.insert(QStringLiteral("score"), score);
    if (!keptLoaded.isEmpty())
        obj.insert(QStringLiteral("kept_loaded"), keptLoaded);
    if (!unloadedReason.isEmpty())
        obj.insert(QStringLiteral("unloaded_reason"), unloadedReason);
    return obj;
}

PaletteProvider::PaletteProvider(bool standaloneForTesting, QObject* parent)
    : QObject(parent)
{
    if (!standaloneForTesting) {
        m_configConn = connect(RavelConfig::instance(), &RavelConfig::configChanged, this, &PaletteProvider::stateChanged);
        refreshLaunchers();
    }
}

PaletteProvider* PaletteProvider::instance()
{
    static PaletteProvider* s_instance = new PaletteProvider(/*standaloneForTesting=*/false);
    return s_instance;
}

PaletteProvider* PaletteProvider::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

void PaletteProvider::bind(
    TabManager* tabManager,
    RavelConfig* config,
    TabLifecycleManager* lifecycleManager,
    FallbackLauncher* fallbackLauncher,
    WorkspacesModel* /*workspacesModel*/, // Retained for the QML bind signature.
    HistoryStore* historyStore)
{
    m_tabManager = tabManager;
    m_lifecycleManager = lifecycleManager;
    m_fallbackLauncher = fallbackLauncher;
    m_historyStore = historyStore;

    if (m_configConn)
        disconnect(m_configConn);
    m_configOverride = config;
    if (RavelConfig* cfg = effectiveConfig())
        m_configConn = connect(cfg, &RavelConfig::configChanged, this, &PaletteProvider::stateChanged);

    syncTopLauncherToConfig();
    emit stateChanged();
}

RavelConfig* PaletteProvider::effectiveConfig() const
{
    return m_configOverride ? m_configOverride.data() : RavelConfig::instance();
}

HistoryStore* PaletteProvider::effectiveHistoryStore() const
{
    return m_historyStore ? m_historyStore.data() : HistoryStore::instance();
}

void PaletteProvider::syncTopLauncherToConfig()
{
    if (RavelConfig* cfg = effectiveConfig())
        cfg->setTopDetectedPaletteLauncher(topDetectedLauncherId());
}

QVariantList PaletteProvider::detectedLaunchers() const
{
    QVariantList out;
    out.reserve(m_detectedLaunchers.size());
    for (DetectedLauncher const& l : m_detectedLaunchers)
        out.append(l.toVariantMap());
    return out;
}

QString PaletteProvider::topDetectedLauncherId() const
{
    return m_detectedLaunchers.isEmpty() ? QString() : m_detectedLaunchers.first().id;
}

QString PaletteProvider::topDetectedLauncherName() const
{
    return m_detectedLaunchers.isEmpty() ? QString() : m_detectedLaunchers.first().name;
}

QString PaletteProvider::effectivePaletteProvider() const
{
    RavelConfig* cfg = effectiveConfig();
    return cfg ? cfg->effectivePaletteProvider() : QStringLiteral("builtin");
}

bool PaletteProvider::builtinPaletteActive() const
{
    RavelConfig* cfg = effectiveConfig();
    return cfg ? cfg->builtinPaletteActive() : true;
}

QString PaletteProvider::activeLauncherCommand() const
{
    QString const eff = effectivePaletteProvider();
    if (!RavelConfig::isExternalPaletteProvider(eff))
        return {};
    return LauncherDiscovery::commandSnippetForId(eff);
}

void PaletteProvider::refreshLaunchers()
{
    QVector<DetectedLauncher> const next = m_hasTestSearchDirs
        ? LauncherDiscovery::discover(m_testPathDirs)
        : LauncherDiscovery::discover();
    bool const changed = (next != m_detectedLaunchers);
    m_detectedLaunchers = next;
    syncTopLauncherToConfig();
    if (changed)
        emit launchersChanged();
    emit stateChanged();
}

QString PaletteProvider::displayNameForProvider(QString const& providerId) const
{
    return LauncherDiscovery::displayNameForId(providerId);
}

void PaletteProvider::setLauncherSearchDirsForTesting(QStringList const& pathDirs, QStringList const& dataDirs)
{
    Q_UNUSED(dataDirs);
    m_hasTestSearchDirs = true;
    m_testPathDirs = pathDirs;
    refreshLaunchers();
}

void PaletteProvider::setHistoryStoreForTesting(HistoryStore* store)
{
    m_historyStore = store;
}

void PaletteProvider::clearTestingOverrides()
{
    m_hasTestSearchDirs = false;
    m_testPathDirs.clear();
    refreshLaunchers();
}

bool PaletteProvider::isValidKindFilter(QString const& kind)
{
    QString const lower = kind.trimmed().toLower();
    return lower.isEmpty()
        || lower == QStringLiteral("all")
        || lower == QStringLiteral("tab")
        || lower == QStringLiteral("tabs")
        || lower == QStringLiteral("space")
        || lower == QStringLiteral("spaces")
        || lower == QStringLiteral("archive")
        || lower == QStringLiteral("archived")
        || lower == QStringLiteral("action")
        || lower == QStringLiteral("actions");
}

QString PaletteProvider::normalizeKindFilter(QString const& kind)
{
    QString const lower = kind.trimmed().toLower();
    if (lower.isEmpty() || lower == QStringLiteral("all"))
        return QStringLiteral("all");
    if (lower == QStringLiteral("tab") || lower == QStringLiteral("tabs"))
        return QStringLiteral("tab");
    if (lower == QStringLiteral("history"))
        return QStringLiteral("history");
    if (lower == QStringLiteral("space") || lower == QStringLiteral("spaces"))
        return QStringLiteral("space");
    if (lower == QStringLiteral("archive") || lower == QStringLiteral("archived"))
        return QStringLiteral("archive");
    if (lower == QStringLiteral("action") || lower == QStringLiteral("actions"))
        return QStringLiteral("action");
    return {};
}

bool PaletteProvider::isAllowedActionSlug(QString const& slug)
{
    for (ActionSpec const& spec : kAllowedActions) {
        if (slug == QLatin1StringView(spec.slug))
            return true;
    }
    for (ActionSpec const& spec : kSplitActions) {
        if (slug == QLatin1StringView(spec.slug))
            return true;
    }
    return false;
}

int PaletteProvider::scoreFuzzyMatch(QString const& queryLower, QString const& candidate)
{
    return score_text_match(queryLower, candidate);
}

QVector<PaletteItemResult> PaletteProvider::searchItems(
    QString const& query,
    QString const& kind,
    int limit,
    bool forSocket) const
{
    QString const normalizedKind = normalizeKindFilter(kind);
    if (normalizedKind.isEmpty())
        return {};

    int const clampedLimit = std::clamp(limit <= 0 ? kDefaultSearchLimit : limit, 1, kMaxSearchLimit);
    TypedMatcher const typed(query, RavelConfig::judgeTypedText(query).url);
    bool const emptyQuery = typed.isEmpty();

    struct SortEntry {
        PaletteItemResult item;
        int tieGroup { 1 }; // 0 = tab, 1 = history/action/archive, 2 = space
        int spaceOrder { -1 };
        qint64 tabLastUsedMs { 0 };
        int tabOrder { -1 };
    };
    QVector<SortEntry> entries;
    auto pushResult = [&](PaletteItemResult&& item, int tieGroup = 1, int spaceOrder = -1, qint64 tabLastUsedMs = 0, int tabOrder = -1) {
        entries.append(SortEntry { std::move(item), tieGroup, spaceOrder, tabLastUsedMs, tabOrder });
    };
    RavelConfig const* cfg = effectiveConfig();

    auto scoreItem = [&](QString const& title, QString const& subtitle, QString const& workspace, int baseEmptyScore, int mruBoost, QString const& address = QString()) -> int {
        if (emptyQuery)
            return baseEmptyScore + mruBoost;

        int const titleScore = std::max(typed.scoreText(title), typed.scoreAddress(address));
        int const subScore = typed.scoreText(subtitle);
        int const wsScore = typed.scoreText(workspace);
        int const bestSecondary = std::max(
            subScore > 0 ? (subScore * 80) / 100 : 0,
            wsScore > 0 ? (wsScore * 55) / 100 : 0);
        int const best = std::max(titleScore, bestSecondary);
        if (best <= 0)
            return 0;
        return best + std::min(50, mruBoost);
    };

    // 1. Open Tabs across all Spaces
    if (m_tabManager && (normalizedKind == QStringLiteral("all") || normalizedKind == QStringLiteral("tab"))) {
        auto const& tabs = m_tabManager->tabs();
        QString const activeWsId = m_tabManager->activeWorkspaceId();
        int const activeTabId = m_tabManager->activeTabId();

        // Build MRU ranking map for non-empty fuzzy tie-boost using only tabs actually used.
        QVector<qint64> stamps;
        if (!emptyQuery) {
            stamps.reserve(tabs.size());
            for (TabEntry const& t : tabs) {
                if (t.lastUsedMs > 0 && (!forSocket || !isWorkspaceHiddenFromSocket(t.workspaceId)))
                    stamps.append(t.lastUsedMs);
            }
            std::sort(stamps.begin(), stamps.end());
        }

        int tabOrder = 0;
        for (TabEntry const& tab : tabs) {
            int const order = tabOrder++;
            if (forSocket && isWorkspaceHiddenFromSocket(tab.workspaceId))
                continue;
            if (tab.miniRavelLink) // listed below
                continue;
            WorkspaceEntry const* ws = m_tabManager->workspaceById(tab.workspaceId);
            QString const wsName = ws ? ws->name : QStringLiteral("Default");
            QString const wsAccent = (ws && ws->accent.isValid()) ? ws->accent.name() : QStringLiteral("#7AA2F7");

            QString cleanSubtitle;
            if (!tab.internalPage.isEmpty()) {
                cleanSubtitle = tab.url;
            } else {
                cleanSubtitle = TabManager::displayHostForUrl(tab.url);
                if (cleanSubtitle.isEmpty())
                    cleanSubtitle = tab.url;
            }

            QString title = strip_url_display_controls(tab.title).trimmed();
            if (title.isEmpty() || (title == QStringLiteral("New Tab") && !cleanSubtitle.isEmpty()))
                title = !cleanSubtitle.isEmpty() ? cleanSubtitle : QStringLiteral("New Tab");

            QStringList badges;
            bool const isActiveTab = (tab.id == activeTabId && tab.workspaceId == activeWsId);
            if (isActiveTab)
                badges.append(QStringLiteral("Active"));
            if (tab.isEssential)
                badges.append(QStringLiteral("Essential"));
            else if (tab.isPinned)
                badges.append(QStringLiteral("Pinned"));
            if (tab.lifecycleState == LifecycleState::Frozen)
                badges.append(QStringLiteral("Frozen"));
            if (!tab.isLoaded || tab.lifecycleState == LifecycleState::Discarded)
                badges.append(QStringLiteral("Unloaded"));
            bool const isAsleep = (tab.lifecycleState == LifecycleState::Frozen)
                || !tab.isLoaded
                || (tab.lifecycleState == LifecycleState::Discarded);

            int score = 0;
            if (emptyQuery) {
                // RAV-135: strictly newest-used first across all Spaces (no active-Space bonus,
                // no bucket quantization); never-used tabs sit below used tabs in sidebar order.
                score = (tab.lastUsedMs > 0) ? 720 : 700;
            } else {
                int mruBoost = 0;
                if (tab.lastUsedMs > 0 && !stamps.isEmpty()) {
                    auto it = std::lower_bound(stamps.begin(), stamps.end(), tab.lastUsedMs);
                    int const rank = static_cast<int>(it - stamps.begin());
                    mruBoost = (stamps.size() > 1) ? ((rank * 40) / static_cast<int>(stamps.size() - 1)) : 40;
                }
                score = scoreItem(title, cleanSubtitle, wsName, 700, mruBoost, tab.url);
            }
            if (score <= 0)
                continue;

            pushResult(PaletteItemResult {
                .id = QStringLiteral("tab:%1").arg(tab.id),
                .kind = QStringLiteral("tab"),
                .title = title,
                .subtitle = cleanSubtitle,
                .workspace = wsName,
                .workspaceAccent = wsAccent,
                .favicon = tab.faviconSource,
                .shortcut = QString(),
                .badges = badges,
                .score = score,
                .keptLoaded = m_lifecycleManager ? m_lifecycleManager->keptLoadedReason(tab.id) : QString(),
                .unloadedReason = m_lifecycleManager ? m_lifecycleManager->unloadedReason(tab.id) : QString(),
                .isActive = isActiveTab,
                .isPinned = tab.isPinned,
                .isEssential = tab.isEssential,
                .isAsleep = isAsleep,
            }, /*tieGroup=*/0, /*spaceOrder=*/-1, tab.lastUsedMs, order);
        }
    }

    // The open Mini Ravels, found by "mini" too.
    if (m_tabManager && !forSocket && normalizedKind == QStringLiteral("all")) {
        for (QVariant const& v : m_tabManager->miniRavels()) {
            QVariantMap const m = v.toMap();
            QString const title = m.value(QStringLiteral("title")).toString();
            QString const space = m.value(QStringLiteral("spaceName")).toString();
            QString const subtitle = QStringLiteral("%1 \u00B7 Mini Ravel \u00B7 Enter brings it here").arg(m.value(QStringLiteral("site")).toString());
            int const score = scoreItem(title, subtitle, space, 720, 0, m.value(QStringLiteral("url")).toString());
            if (score <= 0)
                continue;
            QColor const accent = m.value(QStringLiteral("spaceAccent")).value<QColor>();
            pushResult(PaletteItemResult {
                .id = QStringLiteral("mini:%1").arg(m.value(QStringLiteral("id")).toInt()),
                .kind = QStringLiteral("mini"),
                .title = title,
                .subtitle = subtitle,
                .workspace = space,
                .workspaceAccent = accent.isValid() ? accent.name() : QStringLiteral("#7AA2F7"),
                .favicon = m.value(QStringLiteral("faviconSource")).toString(),
                .shortcut = QString(),
                .badges = {},
                .score = score,
                .isAsleep = m.value(QStringLiteral("asleep")).toBool(),
            });
        }
    }

    // 1b. Recent Browsing History (ranked right below open tabs)
    if (HistoryStore const* history = effectiveHistoryStore();
        history && (normalizedKind == QStringLiteral("all") || normalizedKind == QStringLiteral("history"))) {
        auto const& entries = history->entries();
        int const scanLimit = emptyQuery ? std::min<int>(static_cast<int>(entries.size()), 12) : static_cast<int>(entries.size());
        for (int i = 0; i < scanLimit; ++i) {
            HistoryEntry const& entry = entries.at(i);
            if (forSocket && !entry.workspaceId.isEmpty() && isWorkspaceHiddenFromSocket(entry.workspaceId))
                continue;
            QString subtitle = HistoryStore::displayHostForUrl(entry.url);
            if (subtitle.isEmpty())
                subtitle = entry.url;
            QString title = strip_url_display_controls(entry.title).trimmed();
            if (title.isEmpty())
                title = subtitle;

            QString wsName;
            QString wsAccent;
            if (m_tabManager && !entry.workspaceId.isEmpty()) {
                if (WorkspaceEntry const* ws = m_tabManager->workspaceById(entry.workspaceId)) {
                    wsName = ws->name;
                    wsAccent = ws->accent.isValid() ? ws->accent.name() : QStringLiteral("#7AA2F7");
                }
            }

            int const recencyBoost = std::max(0, 24 - i);
            int score = scoreItem(title, subtitle, wsName, 620, recencyBoost, entry.url);
            if (score <= 0)
                continue;
            if (!emptyQuery)
                score = std::max(1, score - 25);

            QString const stableId = !entry.stableId.isEmpty()
                ? entry.stableId
                : HistoryStore::stableIdForUrl(entry.url);
            if (stableId.isEmpty())
                continue;
            QString const fav = !entry.faviconSource.isEmpty()
                ? entry.faviconSource
                : history->faviconForUrl(entry.url);

            pushResult(PaletteItemResult {
                .id = QStringLiteral("history:%1").arg(stableId),
                .kind = QStringLiteral("history"),
                .title = title,
                .subtitle = subtitle,
                .workspace = wsName,
                .workspaceAccent = wsAccent,
                .favicon = fav,
                .shortcut = QString(),
                .badges = { QStringLiteral("History") },
                .score = score,
            });
        }
    }

    // 2. Spaces (Workspaces)
    if (m_tabManager && (normalizedKind == QStringLiteral("all") || normalizedKind == QStringLiteral("space"))) {
        QString const activeWsId = m_tabManager->activeWorkspaceId();
        bool const autoSpaceVisible = m_tabManager->isAutomationSpaceEffectivelyEnabled();
        int spaceOrder = 0;
        for (WorkspaceEntry const& ws : m_tabManager->workspaces()) {
            if (m_tabManager->isAutomationWorkspace(ws.id) && !autoSpaceVisible)
                continue;
            if (forSocket && isWorkspaceHiddenFromSocket(ws.id))
                continue;
            int const count = m_tabManager->workspaceTabCount(ws.id);
            QString const subtitle = (count == 0)
                ? QStringLiteral("Empty Space")
                : (count == 1 ? QStringLiteral("1 tab") : QStringLiteral("%1 tabs").arg(count));
            QStringList badges;
            if (ws.id == activeWsId)
                badges.append(QStringLiteral("Active"));

            // Keep a uniform boost across Spaces so the palette preserves the user's Space order.
            int const mruBoost = 6;
            int const score = scoreItem(ws.name, subtitle, QStringLiteral("Space"), 560, mruBoost);
            int const order = spaceOrder++;
            if (score <= 0)
                continue;

            pushResult(PaletteItemResult {
                .id = QStringLiteral("space:%1").arg(ws.id),
                .kind = QStringLiteral("space"),
                .title = ws.name,
                .subtitle = subtitle,
                .workspace = ws.name,
                .workspaceAccent = ws.accent.isValid() ? ws.accent.name() : QStringLiteral("#7AA2F7"),
                .favicon = QString(),
                .shortcut = QString(),
                .badges = badges,
                .score = score,
            }, /*tieGroup=*/2, order);
        }
    }

    // 3. Archived Tabs
    if (m_tabManager && (normalizedKind == QStringLiteral("all") || normalizedKind == QStringLiteral("archive"))) {
        struct ArchiveMatch {
            ArchivedTabEntry const* entry;
            WorkspaceEntry const* workspace;
            QString title;
            QString subtitle;
            int score;
        };
        auto subtitleFor = [](QString const& url) {
            QString const host = TabManager::displayHostForUrl(url);
            return host.isEmpty() ? url : host;
        };
        QVector<ArchiveMatch> matches;
        for (auto const& entry : m_tabManager->archivedTabEntries()) {
            if (entry.archiveId.isEmpty() || (forSocket && (entry.sandboxed || isWorkspaceHiddenFromSocket(entry.workspaceId))))
                continue;

            QString title = strip_url_display_controls(entry.title).trimmed();
            QString subtitle;
            if (!emptyQuery || title.isEmpty())
                subtitle = subtitleFor(entry.url);
            if (title.isEmpty())
                title = !subtitle.isEmpty() ? subtitle : QStringLiteral("Archived Tab");

            WorkspaceEntry const* ws = m_tabManager->workspaceById(entry.workspaceId);
            QString const wsName = ws ? ws->name : QStringLiteral("Default");
            int const score = scoreItem(title, subtitle, wsName, 360, 0, entry.url);
            if (score > 0)
                matches.append({ &entry, ws, std::move(title), std::move(subtitle), score });
        }

        // Only these matches can survive the final limit, even in All. For equal scores and
        // titles, preserve the drawer's newest-first order and the stored order within a batch.
        auto const end = matches.begin() + std::min<qsizetype>(matches.size(), clampedLimit);
        std::partial_sort(matches.begin(), end, matches.end(), [](ArchiveMatch const& a, ArchiveMatch const& b) {
            if (a.score != b.score)
                return a.score > b.score;
            if (int const cmp = a.title.compare(b.title, Qt::CaseInsensitive); cmp != 0)
                return cmp < 0;
            if (a.entry->archivedAtMs != b.entry->archivedAtMs)
                return a.entry->archivedAtMs > b.entry->archivedAtMs;
            return a.entry < b.entry; // Same contiguous archive.
        });
        for (auto it = matches.begin(); it != end; ++it) {
            auto const* ws = it->workspace;
            pushResult(PaletteItemResult {
                .id = QStringLiteral("archive:%1").arg(it->entry->archiveId),
                .kind = QStringLiteral("archive"),
                .title = it->title,
                .subtitle = it->subtitle.isEmpty() ? subtitleFor(it->entry->url) : it->subtitle,
                .workspace = ws ? ws->name : QStringLiteral("Default"),
                .workspaceAccent = (ws && ws->accent.isValid()) ? ws->accent.name() : QStringLiteral("#7AA2F7"),
                .favicon = it->entry->faviconSource,
                .shortcut = QString(),
                .badges = { QStringLiteral("Archived") },
                .score = it->score,
            });
        }
    }

    // 4. Allow-listed Instant Actions
    if (normalizedKind == QStringLiteral("all") || normalizedKind == QStringLiteral("action")) {
        int actionOrderBoost = 20;
        for (ActionSpec const& spec : kAllowedActions) {
            QString const slug = QString::fromLatin1(spec.slug);
            QString const title = QString::fromLatin1(spec.title);
            QString subtitle = QString::fromLatin1(spec.subtitle);
            if (isMiniRavelsAction(slug)) {
                int const open = (m_tabManager && !forSocket) ? m_tabManager->miniRavelCount() : 0;
                if (open == 0)
                    continue;
                subtitle = QStringLiteral("%1 open").arg(open);
            }
            QString shortcut = QString::fromLatin1(spec.defaultShortcut);
            if (slug == QStringLiteral("toggle-sidebar") && cfg)
                shortcut = cfg->toggleSidebarKey();

            int const score = scoreItem(title, subtitle, QStringLiteral("Action"), 480, std::max(0, actionOrderBoost));
            actionOrderBoost -= 2;
            if (score <= 0)
                continue;

            pushResult(PaletteItemResult {
                .id = QStringLiteral("action:%1").arg(slug),
                .kind = QStringLiteral("action"),
                .title = title,
                .subtitle = subtitle,
                .workspace = QString(),
                .workspaceAccent = QString(),
                .favicon = QString(),
                .shortcut = shortcut,
                .badges = {},
                .score = score,
            });
        }
    }

    if (m_tabManager && (normalizedKind == QStringLiteral("all") || normalizedKind == QStringLiteral("action"))
        && !(forSocket && isWorkspaceHiddenFromSocket(m_tabManager->activeWorkspaceId()))) {
        QVariantMap const split = m_tabManager->splitInfo(m_tabManager->activeTabId());
        for (ActionSpec const& spec : kSplitActions) {
            QString const slug = QString::fromLatin1(spec.slug);
            if (!splitActionApplies(split, slug, forSocket))
                continue;
            QString const title = splitActionTitle(spec, split);
            QString const subtitle = QString::fromLatin1(spec.subtitle);
            int const score = scoreItem(title, subtitle, QStringLiteral("Action"), 470, 0);
            if (score <= 0)
                continue;
            pushResult(PaletteItemResult {
                .id = QStringLiteral("action:%1").arg(slug),
                .kind = QStringLiteral("action"),
                .title = title,
                .subtitle = subtitle,
                .workspace = QString(),
                .workspaceAccent = QString(),
                .favicon = QString(),
                .shortcut = QString::fromLatin1(spec.defaultShortcut),
                .badges = {},
                .score = score,
            });
        }
    }

    bool const miniFirst = query.trimmed().compare(QStringLiteral("mini"), Qt::CaseInsensitive) == 0;
    std::stable_sort(entries.begin(), entries.end(), [miniFirst](SortEntry const& a, SortEntry const& b) {
        if (miniFirst && (a.item.kind == QStringLiteral("mini") || b.item.kind == QStringLiteral("mini")))
            return a.item.kind != b.item.kind && a.item.kind == QStringLiteral("mini"); // retain list order
        if (a.item.score != b.item.score)
            return a.item.score > b.item.score;
        if (a.tieGroup != b.tieGroup)
            return a.tieGroup < b.tieGroup;
        if (a.tieGroup == 0) {
            if (a.tabLastUsedMs != b.tabLastUsedMs)
                return a.tabLastUsedMs > b.tabLastUsedMs;
            return a.tabOrder < b.tabOrder;
        }
        if (a.tieGroup == 2)
            return a.spaceOrder < b.spaceOrder;
        return a.item.title.compare(b.item.title, Qt::CaseInsensitive) < 0;
    });

    int const outCount = std::min<int>(static_cast<int>(entries.size()), clampedLimit);
    QVector<PaletteItemResult> results;
    results.reserve(outCount);
    for (int i = 0; i < outCount; ++i)
        results.append(std::move(entries[i].item));

    return results;
}

QVariantList PaletteProvider::search(QString const& query, QString const& kind, int limit) const
{
    QVector<PaletteItemResult> const items = searchItems(query, kind, limit);
    QVariantList out;
    out.reserve(items.size());
    for (PaletteItemResult const& item : items)
        out.append(item.toVariantMap());
    return out;
}

QVariantMap PaletteProvider::buildWebSearchItem(QString const& query) const
{
    QString const clean = RavelConfig::normalizeSearchQuery(query);
    if (clean.isEmpty())
        return {};
    RavelConfig const* cfg = effectiveConfig();
    QString const title = cfg
        ? cfg->searchActionLabel(clean, 48)
        : RavelConfig::searchActionLabelFor(QStringLiteral("duckduckgo"), QString(), clean, 48);
    QString const subtitle = (!cfg || cfg->peekEnabled())
        ? QStringLiteral("Open in Mini Ravel \u00B7 Ctrl+Enter for new tab")
        : QStringLiteral("Open in new tab");
    return {
        { QStringLiteral("id"), QStringLiteral("search:web") },
        { QStringLiteral("kind"), QStringLiteral("search") },
        { QStringLiteral("title"), title },
        { QStringLiteral("subtitle"), subtitle },
        { QStringLiteral("searchQuery"), clean },
        { QStringLiteral("workspace"), QString() },
        { QStringLiteral("workspaceAccent"), QString() },
        { QStringLiteral("favicon"), QString() },
        { QStringLiteral("shortcut"), QString() },
        { QStringLiteral("badges"), QStringList {} },
        { QStringLiteral("score"), 0 },
    };
}

QVariantMap PaletteProvider::buildGoToItem(QString const& query) const
{
    RavelConfig::TypedText const typed = RavelConfig::judgeTypedText(query);
    if (typed.kind != RavelConfig::TypedTextKind::Address
        && typed.kind != RavelConfig::TypedTextKind::Unclear
        && typed.kind != RavelConfig::TypedTextKind::InternalAddress) {
        return {};
    }
    QString plainName, site;
    QString const title = RavelConfig::goToAddressLabel(typed.url, 60, &plainName, &site);
    QString const opens = QStringLiteral("Open in new tab");
    bool const isInternal = (typed.kind == RavelConfig::TypedTextKind::InternalAddress);
    return {
        { QStringLiteral("id"), QStringLiteral("go:address") },
        { QStringLiteral("kind"), QStringLiteral("navigate") },
        { QStringLiteral("title"), title },
        { QStringLiteral("subtitle"), plainName.isEmpty() ? opens : plainName + QStringLiteral(" \u00B7 ") + opens },
        { QStringLiteral("url"), typed.url },
        { QStringLiteral("plainName"), plainName },
        { QStringLiteral("site"), site },
        { QStringLiteral("isAddress"), typed.kind == RavelConfig::TypedTextKind::Address || isInternal },
        { QStringLiteral("isInternal"), isInternal },
        { QStringLiteral("workspace"), QString() },
        { QStringLiteral("workspaceAccent"), QString() },
        { QStringLiteral("favicon"), QString() },
        { QStringLiteral("shortcut"), QString() },
        { QStringLiteral("badges"), QStringList {} },
        { QStringLiteral("score"), 0 },
    };
}

QVariantMap PaletteProvider::openTabItemForAddress(QString const& query) const
{
    RavelConfig::TypedText const typed = RavelConfig::judgeTypedText(query);
    if (typed.kind != RavelConfig::TypedTextKind::Address || !m_tabManager)
        return {};
    TypedMatcher const matcher(query, typed.url);
    // Best first, so the most recently used of several tabs on that address.
    for (PaletteItemResult const& item : searchItems(query, QStringLiteral("tab"), kMaxSearchLimit)) {
        if (item.score < TypedMatcher::kSameAddress)
            break;
        int tabId = -1;
        TabEntry const* tab = parseStrictPositiveInt(item.id.section(QLatin1Char(':'), 1), tabId)
            ? m_tabManager->tabById(tabId)
            : nullptr;
        if (!tab || item.isActive || !matcher.isSameAddress(tab->url))
            continue;
        QVariantMap row = item.toVariantMap();
        row.insert(QStringLiteral("title"),
            QStringLiteral("Switch to tab \u201C%1\u201D").arg(RavelConfig::shortenForLabel(item.title, 48)));
        return row;
    }
    return {};
}

QVariantList PaletteProvider::searchCommandPalette(QString const& query, QString const& kind, int limit) const
{
    QVariantList const matches = search(query, kind, limit);
    int const clampedLimit = std::clamp(limit <= 0 ? kDefaultSearchLimit : limit, 1, kMaxSearchLimit);
    QVariantMap const goTo = buildGoToItem(query);
    bool const isInternal = goTo.value(QStringLiteral("isInternal")).toBool();
    // FIX-04 (ROUTE-01): Never offer an external web search row for internal/local addresses
    // (file://, about:, ravel://, data:) or sensitive local paths / credentials.
    bool const suppressWebSearch = isInternal || RavelConfig::isSensitiveNonSearchInput(query);
    QVariantMap const webSearch = suppressWebSearch ? QVariantMap() : buildWebSearchItem(query);

    // RAV-223: an address goes there first; anything else is found first, then searched for, and
    // only then opened as the address it might be.
    if (goTo.value(QStringLiteral("isAddress")).toBool()) {
        QVariantList out { goTo };
        QString const kindFilter = normalizeKindFilter(kind);
        QVariantMap const openTab = (kindFilter == QStringLiteral("all") || kindFilter == QStringLiteral("tab"))
            ? openTabItemForAddress(query)
            : QVariantMap();
        if (!openTab.isEmpty())
            out.append(openTab);
        if (!webSearch.isEmpty())
            out.append(webSearch);
        for (QVariant const& match : matches) {
            if (openTab.isEmpty() || match.toMap().value(QStringLiteral("id")) != openTab.value(QStringLiteral("id")))
                out.append(match);
        }
        return out.mid(0, clampedLimit);
    }

    QVariantList last;
    if (!webSearch.isEmpty())
        last.append(webSearch);
    if (!goTo.isEmpty() && clampedLimit > 1)
        last.append(goTo);
    return matches.mid(0, clampedLimit - last.size()) + last;
}

QJsonArray PaletteProvider::searchJson(QString const& query, QString const& kind, int limit) const
{
    QJsonArray out;
    if (RavelConfig const* cfg = effectiveConfig(); !cfg || !cfg->paletteEnabled())
        return out;
    QVector<PaletteItemResult> items = searchItems(query, kind, limit, /*forSocket=*/true);
    for (PaletteItemResult& item : items) {
        item.title = sanitizeSocketText(item.title);
        item.subtitle = sanitizeSocketText(item.subtitle);
        item.workspace = sanitizeSocketText(item.workspace);
        for (QString& badge : item.badges)
            badge = sanitizeSocketText(badge);
        out.append(item.toJsonObject());
    }
    return out;
}

bool PaletteProvider::isWorkspaceHiddenFromSocket(QString const& workspaceId) const
{
    RavelConfig const* cfg = effectiveConfig();
    if (!cfg || !cfg->paletteEnabled())
        return true;
    if (workspaceId.isEmpty() || !m_tabManager)
        return false;
    // Sandboxed Spaces run in Ravel's private session (their tabs' views use it), the only private
    // browsing Ravel has; they never reach a launcher. Agent trust doesn't matter here: a launcher
    // isn't an agent and can't read pages.
    return cfg->spaceSharedOnly(workspaceId) || m_tabManager->isWorkspaceSandboxed(workspaceId);
}

QString PaletteProvider::sanitizeSocketText(QString const& text, int maxChars)
{
    QString out;
    out.reserve(std::min<qsizetype>(text.size(), maxChars));
    int chars = 0;
    for (qsizetype i = 0; i < text.size() && chars < maxChars; ++i) {
        char32_t cp = text.at(i).unicode();
        qsizetype width = 1;
        if (text.at(i).isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate()) {
            cp = QChar::surrogateToUcs4(text.at(i), text.at(i + 1));
            width = 2;
        } else if (text.at(i).isSurrogate()) {
            continue; // a lone surrogate
        }
        if (cp == '\t' || cp == '\n' || cp == '\r') {
            if (!out.isEmpty() && !out.endsWith(QLatin1Char(' '))) {
                out.append(QLatin1Char(' '));
                ++chars;
            }
            continue;
        }
        bool const control = cp < 0x20 || (cp >= 0x7f && cp <= 0x9f);
        bool const bidi = (cp >= 0x202a && cp <= 0x202e) || (cp >= 0x2066 && cp <= 0x2069) || cp == 0x200e
            || cp == 0x200f || cp == 0x061c;
        // Zero-width joiner (U+200D) stays: it can't reorder text, and emoji sequences such as
        // family or profession emoji need it. Soft hyphen and interlinear annotation marks go.
        bool const invisible = cp == 0x200b || cp == 0x200c || (cp >= 0x2060 && cp <= 0x2064) || cp == 0xfeff
            || (cp >= 0xe0000 && cp <= 0xe007f) || cp == 0x2028 || cp == 0x2029 || cp == 0x00ad
            || (cp >= 0xfff9 && cp <= 0xfffb);
        if (control || bidi || invisible)
            continue;
        out.append(text.mid(i, width));
        i += width - 1;
        ++chars;
    }
    return out.trimmed();
}

QVariantMap PaletteProvider::executeFromSocket(QString const& itemId)
{
    QString const trimmed = itemId.trimmed();
    qsizetype const colonIdx = trimmed.indexOf(QLatin1Char(':'));
    QString const prefix = colonIdx > 0 ? trimmed.left(colonIdx) : QString();
    QString const target = colonIdx > 0 ? trimmed.mid(colonIdx + 1) : QString();
    RavelConfig const* cfg = effectiveConfig();
    if (!cfg || !cfg->paletteEnabled())
        return makeExecResult(false, itemId, {}, QStringLiteral("Desktop launcher search is off"));

    // history: and an archived tab whose Space is gone open in the active Space: never while that
    // is a Sandboxed Space, or any local process could load shared-history pages into the
    // Sandboxed session.
    bool const activeSpaceHidden = m_tabManager && isWorkspaceHiddenFromSocket(m_tabManager->activeWorkspaceId());

    if (prefix == QStringLiteral("action")) {
        bool const createSpace = target == QStringLiteral("new-space");
        if (activeSpaceHidden && (createSpace || target == QStringLiteral("reader-mode")
                || target == QStringLiteral("move-tab-to-space") || target == QStringLiteral("split-new-tab")
                || target == QStringLiteral("site-controls") || target == QStringLiteral("open-peek")))
            return makeExecResult(false, {}, {}, QStringLiteral("error"));
        if (createSpace) {
            // All local clients share the same allowance on the GUI thread.
            static QElapsedTimer lastCreation;
            if (lastCreation.isValid() && lastCreation.elapsed() < 1000)
                return makeExecResult(false, {}, {}, QStringLiteral("error"));
            lastCreation.start();
        }
    }

    // Same answer as for an id that doesn't exist, so the socket can't probe hidden Spaces.
    if (prefix == QStringLiteral("tab") && m_tabManager) {
        int tabId = -1;
        if (parseStrictPositiveInt(target, tabId)) {
            if (TabEntry const* entry = m_tabManager->tabById(tabId); entry && (entry->miniRavelLink || isWorkspaceHiddenFromSocket(entry->workspaceId)))
                return makeExecResult(false, itemId, {}, QStringLiteral("Tab not found"));
        }
    } else if (prefix == QStringLiteral("mini") || (prefix == QStringLiteral("action") && isMiniRavelsAction(target))) {
        return makeExecResult(false, itemId, {}, QStringLiteral("Unknown or disallowed palette item"));
    } else if (prefix == QStringLiteral("space")) {
        if (isWorkspaceHiddenFromSocket(target))
            return makeExecResult(false, itemId, {}, QStringLiteral("Space not found"));
    } else if (prefix == QStringLiteral("history")) {
        if (activeSpaceHidden)
            return makeExecResult(false, itemId, {}, QStringLiteral("History entry not found"));
        if (HistoryStore const* history = effectiveHistoryStore()) {
            for (HistoryEntry const& entry : history->entries()) {
                QString const id = !entry.stableId.isEmpty() ? entry.stableId : HistoryStore::stableIdForUrl(entry.url);
                if (id == target && !entry.workspaceId.isEmpty() && isWorkspaceHiddenFromSocket(entry.workspaceId))
                    return makeExecResult(false, itemId, {}, QStringLiteral("History entry not found"));
            }
        }
    } else if (prefix == QStringLiteral("archive") && m_tabManager) {
        // Recheck every matching ID against the live archive, including the first stored
        // row that restoreArchivedTab will take. A hidden duplicate must also veto the request.
        for (auto const& entry : m_tabManager->archivedTabEntries()) {
            if (entry.archiveId != target)
                continue;
            bool const orphaned = !m_tabManager->workspaceById(entry.workspaceId);
            if (isWorkspaceHiddenFromSocket(entry.workspaceId) || entry.sandboxed
                || (orphaned && activeSpaceHidden))
                return makeExecResult(false, itemId, {}, QStringLiteral("Archived tab not found"));
        }
    } else if (prefix == QStringLiteral("action") && target == QStringLiteral("open-fallback") && m_tabManager) {
        // Hands the active page's address to another browser: never for a Sandboxed tab. Same
        // answer as when there is no page, so the socket can't tell a Sandboxed tab is active.
        if (TabEntry const* active = m_tabManager->tabById(m_tabManager->activeTabId());
            active && isWorkspaceHiddenFromSocket(active->workspaceId))
            return makeExecResult(false, trimmed, target, QStringLiteral("No active web page to launch"));
    } else if (prefix == QStringLiteral("action") && m_tabManager) {
        // The split actions work on the page in front: the same Space rule as the list, and no closing.
        for (ActionSpec const& spec : kSplitActions) {
            if (target == QLatin1StringView(spec.slug) && (activeSpaceHidden || target == QStringLiteral("split-close")))
                return makeExecResult(false, itemId, {}, QStringLiteral("Unknown or disallowed action '%1'").arg(target));
        }
    }
    QVariantMap result = execute(itemId);
    result.insert(QStringLiteral("message"), sanitizeSocketText(result.value(QStringLiteral("message")).toString()));
    return result;
}

QVariantMap PaletteProvider::execute(QString const& itemId)
{
    if (hasControlChars(itemId))
        return makeExecResult(false, itemId, {}, QStringLiteral("Invalid palette item ID"));

    QString const trimmed = itemId.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 128)
        return makeExecResult(false, itemId, {}, QStringLiteral("Invalid palette item ID"));

    qsizetype const colonIdx = trimmed.indexOf(QLatin1Char(':'));
    if (colonIdx <= 0 || colonIdx + 1 >= trimmed.size())
        return makeExecResult(false, itemId, {}, QStringLiteral("Malformed palette item ID"));

    QString const prefix = trimmed.left(colonIdx);
    QString const target = trimmed.mid(colonIdx + 1);

    if (prefix == QStringLiteral("tab")) {
        int tabId = -1;
        if (!parseStrictPositiveInt(target, tabId))
            return makeExecResult(false, itemId, {}, QStringLiteral("Invalid tab ID"));
        TabEntry const* entry = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
        if (!entry)
            return makeExecResult(false, itemId, {}, QStringLiteral("Tab not found"));

        QString const targetWs = entry->workspaceId;
        bool const isEssential = entry->isEssential;
        if (!isEssential && !targetWs.isEmpty() && targetWs != m_tabManager->activeWorkspaceId())
            m_tabManager->switchWorkspace(targetWs);

        bool const ok = m_tabManager->activateTab(tabId);
        if (ok)
            emit raiseMainWindowRequested();
        return makeExecResult(
            ok,
            trimmed,
            QStringLiteral("activate_tab"),
            ok ? QStringLiteral("Switched to tab %1").arg(tabId) : QStringLiteral("Failed to switch tab"));
    }

    if (prefix == QStringLiteral("mini")) {
        bool ok = false;
        int const id = target.toInt(&ok);
        if (!ok || !m_tabManager || (id != TabManager::kMiniRavelOwnPage && !m_tabManager->isTabInMiniRavel(id)))
            return makeExecResult(false, itemId, {}, QStringLiteral("Mini Ravel not found"));
        emit showMiniRavelRequested(id);
        return makeExecResult(true, trimmed, QStringLiteral("show_mini_ravel"), QStringLiteral("Showing Mini Ravel"));
    }

    if (prefix == QStringLiteral("history")) {
        if (!HistoryStore::isValidStableId(target))
            return makeExecResult(false, itemId, {}, QStringLiteral("Invalid history item ID"));
        HistoryStore const* history = effectiveHistoryStore();
        QString const url = history ? history->urlForStableId(target) : QString();
        if (!HistoryStore::isRecordableUrl(url))
            return makeExecResult(false, itemId, {}, QStringLiteral("History entry not found"));
        if (!m_tabManager)
            return makeExecResult(false, itemId, {}, QStringLiteral("Tab manager unavailable"));
        int const createdId = m_tabManager->createTab(url, true, -1, /*skipStartPage=*/false, /*askedByPerson=*/true);
        bool const ok = createdId >= 0;
        if (ok)
            emit raiseMainWindowRequested();
        return makeExecResult(
            ok,
            trimmed,
            QStringLiteral("open_history"),
            ok ? QStringLiteral("Opened history entry in tab %1").arg(createdId)
               : QStringLiteral("Failed to open history entry"));
    }

    if (prefix == QStringLiteral("space")) {
        if (!m_tabManager || !m_tabManager->workspaceById(target))
            return makeExecResult(false, itemId, {}, QStringLiteral("Space not found"));

        WorkspaceEntry const* ws = m_tabManager->workspaceById(target);
        QString const wsName = ws ? ws->name : target;
        bool const ok = m_tabManager->switchWorkspace(target);
        if (ok)
            emit raiseMainWindowRequested();
        return makeExecResult(
            ok,
            trimmed,
            QStringLiteral("switch_space"),
            ok ? QStringLiteral("Switched to Space '%1'").arg(wsName) : QStringLiteral("Failed to switch Space"));
    }

    if (prefix == QStringLiteral("archive")) {
        if (!m_tabManager)
            return makeExecResult(false, itemId, {}, QStringLiteral("Tab manager unavailable"));
        auto const& archive = m_tabManager->archivedTabEntries();
        if (std::none_of(archive.cbegin(), archive.cend(), [&](auto const& entry) { return entry.archiveId == target; }))
            return makeExecResult(false, itemId, {}, QStringLiteral("Archived tab not found"));

        int const restoredTabId = m_tabManager->restoreArchivedTab(target);
        bool const ok = restoredTabId >= 0;
        if (ok)
            emit raiseMainWindowRequested();
        return makeExecResult(
            ok,
            trimmed,
            QStringLiteral("restore_archive"),
            ok ? QStringLiteral("Restored archived tab as tab %1").arg(restoredTabId)
               : QStringLiteral("Failed to restore archived tab"));
    }

    if (prefix == QStringLiteral("action")) {
        if (!isAllowedActionSlug(target))
            return makeExecResult(false, itemId, {}, QStringLiteral("Unknown or disallowed action '%1'").arg(target));

        RavelConfig* cfg = effectiveConfig();

        if (target == QStringLiteral("new-tab")) {
            if (!m_tabManager)
                return makeExecResult(false, trimmed, target, QStringLiteral("Tab manager unavailable"));
            if (receivers(SIGNAL(newTabRequested())) > 0)
                emit newTabRequested();
            else
                m_tabManager->beginDraft();
            emit raiseMainWindowRequested();
            return makeExecResult(true, trimmed, target, QStringLiteral("Opened new tab"));
        }
        if (target == QStringLiteral("settings")) {
            if (receivers(SIGNAL(openSettingsRequested(QString))) > 0) {
                emit openSettingsRequested(QString());
            } else if (m_tabManager) {
                m_tabManager->openSettings();
            }
            emit raiseMainWindowRequested();
            return makeExecResult(true, trimmed, target, QStringLiteral("Opened Settings"));
        }
        if (target == QStringLiteral("toggle-sidebar")) {
            if (receivers(SIGNAL(toggleSidebarRequested())) > 0) {
                emit toggleSidebarRequested();
            } else if (cfg) {
                cfg->setSidebarCollapsed(!cfg->sidebarCollapsed());
            }
            emit raiseMainWindowRequested();
            return makeExecResult(true, trimmed, target, QStringLiteral("Toggled sidebar"));
        }
        if (target == QStringLiteral("toggle-theme")) {
            if (!cfg)
                return makeExecResult(false, trimmed, target, QStringLiteral("Configuration unavailable"));
            cfg->cycleThemeMode();
            return makeExecResult(
                true,
                trimmed,
                target,
                QStringLiteral("Theme switched to %1").arg(cfg->themeMode()));
        }
        if (target == QStringLiteral("split-new-tab")) {
            if (!m_tabManager || m_tabManager->activeTabId() < 0)
                return makeExecResult(false, trimmed, target, QStringLiteral("No active tab to split"));
            int const newPaneId = m_tabManager->createSplitWithNewTab(m_tabManager->activeTabId());
            emit raiseMainWindowRequested();
            return makeExecResult(
                newPaneId >= 0,
                trimmed,
                target,
                newPaneId >= 0 ? QStringLiteral("Opened Split View with tab %1").arg(newPaneId)
                               : QStringLiteral("Could not open Split View"));
        }
        for (ActionSpec const& spec : kSplitActions) {
            if (target != QLatin1StringView(spec.slug))
                continue;
            int const tabId = m_tabManager ? m_tabManager->activeTabId() : -1;
            QVariantMap const split = m_tabManager ? m_tabManager->splitInfo(tabId) : QVariantMap();
            if (!splitActionApplies(split, target, false))
                return makeExecResult(false, trimmed, target, QStringLiteral("Not possible in this split"));
            QString const splitId = split.value(QStringLiteral("id")).toString();
            bool ok = true;
            if (target == QStringLiteral("split-swap"))
                ok = m_tabManager->swapSplitPanes(splitId);
            else if (target.startsWith(QStringLiteral("split-move-")))
                ok = m_tabManager->moveSplitPane(tabId, target.mid(11));
            else if (target == QStringLiteral("split-even"))
                ok = m_tabManager->resetSplitPaneRatios(splitId);
            else if (target == QStringLiteral("split-out"))
                ok = m_tabManager->unsplitTab(tabId);
            else if (target == QStringLiteral("split-close"))
                ok = m_tabManager->requestCloseSplitGroup(splitId);
            else
                m_tabManager->setTabPinned(tabId, target == QStringLiteral("split-pin"));
            emit raiseMainWindowRequested();
            return makeExecResult(ok, trimmed, target, ok ? splitActionTitle(spec, split) : QStringLiteral("Could not change the split"));
        }
        if (target == QStringLiteral("open-peek")) {
            if (receivers(SIGNAL(openPeekRequested())) > 0) {
                emit openPeekRequested();
            } else if (m_tabManager) {
                QString const wsId = m_tabManager->activeWorkspaceId();
                bool const isPrivate = m_tabManager->isWorkspaceSandboxed(wsId);
                m_tabManager->requestOpenInPeekForSpace(QString(), true, wsId, isPrivate);
            }
            return makeExecResult(true, trimmed, target, QStringLiteral("Opened Mini Ravel"));
        }
        if (isMiniRavelsAction(target)) {
            if (target == QStringLiteral("close-mini-ravels"))
                emit closeMiniRavelsRequested();
            else
                emit openMiniRavelsAsTabsRequested();
            return makeExecResult(true, trimmed, target, QString());
        }
        if (target == QStringLiteral("open-fallback")) {
            if (receivers(SIGNAL(openFallbackRequested())) > 0) {
                emit openFallbackRequested();
                return makeExecResult(true, trimmed, target, QStringLiteral("Launched current page in fallback browser"));
            }
            FallbackLauncher* fb = m_fallbackLauncher ? m_fallbackLauncher.data() : FallbackLauncher::instance();
            QString const activeUrl = m_tabManager ? m_tabManager->activeUrl().trimmed() : QString();
            if (activeUrl.isEmpty())
                return makeExecResult(false, trimmed, target, QStringLiteral("No active web page to launch"));
            bool const ok = fb && fb->openInFallback(activeUrl, m_tabManager && m_tabManager->isWorkspaceSandboxed(m_tabManager->activeWorkspaceId()));
            return makeExecResult(
                ok,
                trimmed,
                target,
                ok ? QStringLiteral("Opened current page in fallback browser")
                   : QStringLiteral("No fallback browser available"));
        }
        if (target == QStringLiteral("site-controls")) {
            emit openSiteControlsRequested();
            emit raiseMainWindowRequested();
            return makeExecResult(true, trimmed, target, QStringLiteral("Opened Site Controls"));
        }
        if (target == QStringLiteral("reader-mode")) {
            if (!m_tabManager || m_tabManager->activeTabId() < 0)
                return makeExecResult(false, trimmed, target, QStringLiteral("No active tab"));
            bool const wasActiveOrLoading = m_tabManager->activeReaderState() != QStringLiteral("off");
            bool const ok = m_tabManager->toggleReaderModeActive();
            emit raiseMainWindowRequested();
            QString const msg = !ok
                ? QStringLiteral("Reader Mode isn't available here")
                : (wasActiveOrLoading ? QStringLiteral("Reader Mode off") : QStringLiteral("Reader Mode on"));
            return makeExecResult(ok, trimmed, target, msg);
        }
        if (target == QStringLiteral("new-space")) {
            if (receivers(SIGNAL(newSpaceRequested())) > 0) {
                emit newSpaceRequested();
                emit raiseMainWindowRequested();
                return makeExecResult(true, trimmed, target, QStringLiteral("Created new Space"));
            }
            if (!m_tabManager)
                return makeExecResult(false, trimmed, target, QStringLiteral("Tab manager unavailable"));
            QString const spaceName = QStringLiteral("Space %1").arg(m_tabManager->workspaceCount() + 1);
            QString const newId = m_tabManager->createWorkspace(spaceName);
            bool const ok = !newId.isEmpty();
            if (ok) {
                m_tabManager->switchWorkspace(newId);
                emit raiseMainWindowRequested();
            }
            return makeExecResult(
                ok,
                trimmed,
                target,
                ok ? QStringLiteral("Created Space '%1'").arg(spaceName) : QStringLiteral("Failed to create Space"));
        }
        if (target == QStringLiteral("organize-spaces")) {
            if (receivers(SIGNAL(organizeSpacesRequested())) > 0) {
                emit organizeSpacesRequested();
                emit raiseMainWindowRequested();
                return makeExecResult(true, trimmed, target, QStringLiteral("Toggled Space Organizer"));
            }
            return makeExecResult(false, trimmed, target, QStringLiteral("Organizer unavailable"));
        }
        if (target == QStringLiteral("move-tab-to-space")) {
            if (!m_tabManager || m_tabManager->activeTabId() < 0)
                return makeExecResult(false, trimmed, target, QStringLiteral("No active tab to move"));
            if (m_tabManager->moveDestinationsFor(QStringLiteral("tab"), QString::number(m_tabManager->activeTabId())).isEmpty())
                return makeExecResult(false, trimmed, target, QStringLiteral("No other Space available"));
            if (receivers(SIGNAL(moveActiveTabToSpaceRequested())) > 0) {
                emit moveActiveTabToSpaceRequested();
                emit raiseMainWindowRequested();
                return makeExecResult(true, trimmed, target, QStringLiteral("Choose destination Space"));
            }
            return makeExecResult(false, trimmed, target, QStringLiteral("Organizer unavailable"));
        }
        if (target == QStringLiteral("open-archive")) {
            emit openArchiveRequested();
            emit raiseMainWindowRequested();
            return makeExecResult(true, trimmed, target, QStringLiteral("Opened Archive"));
        }
        if (target == QStringLiteral("pause-idle-tabs")) {
            TabLifecycleManager* lifecycle = m_lifecycleManager ? m_lifecycleManager.data() : TabLifecycleManager::instance();
            int slept = 0;
            if (m_tabManager && lifecycle)
                slept = lifecycle->sleepHiddenTabsNow();
            return makeExecResult(
                true,
                trimmed,
                target,
                slept == 1 ? QStringLiteral("Slept 1 hidden tab")
                    : slept > 0 ? QStringLiteral("Slept %1 hidden tabs").arg(slept)
                                : QStringLiteral("No hidden tabs could sleep"));
        }
    }

    return makeExecResult(false, itemId, {}, QStringLiteral("Unknown or disallowed palette item"));
}

}
