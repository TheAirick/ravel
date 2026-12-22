#include "importer/BrowserImportService.h"

#include "importer/BookmarkParsers.h"
#include "importer/BrowserProfileDiscovery.h"
#include "importer/ImportPlanner.h"
#include "importer/ImportSafety.h"
#include "model/TabManager.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJSEngine>
#include <QMetaObject>
#include <QMutexLocker>
#include <QQuickWindow>
#include <QSqlDatabase>
#include <QThread>
#include <QThreadPool>
#include <QWindow>

#include <iostream>
#include <utility>

namespace Ravel {

namespace {

QString pluralize(int n, QString const& singular, QString const& plural)
{
    return QStringLiteral("%1 %2").arg(n).arg(n == 1 ? singular : plural);
}

QVariantMap profileToVariantMap(ImportProfile const& p)
{
    QVariantMap row;
    row.insert(QStringLiteral("sourceId"), p.sourceId);
    row.insert(QStringLiteral("browserId"), p.browserId);
    row.insert(QStringLiteral("browserName"), p.browserName);
    row.insert(QStringLiteral("profileName"), p.profileName);
    row.insert(QStringLiteral("packaging"), p.packaging);
    row.insert(QStringLiteral("kind"), importProfileKindToString(p.kind));
    row.insert(QStringLiteral("isDefault"), p.isDefault);
    row.insert(QStringLiteral("disabledReason"), p.disabledReason);
    return row;
}

} // namespace

BrowserImportService::BrowserImportService(QObject* parent)
    : QObject(parent)
{
}

BrowserImportService* BrowserImportService::instance()
{
    static BrowserImportService* s_instance = new BrowserImportService(nullptr);
    return s_instance;
}

BrowserImportService* BrowserImportService::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

bool BrowserImportService::sqliteAvailable() const
{
    return QSqlDatabase::isDriverAvailable(QStringLiteral("QSQLITE"));
}

ImportEnv BrowserImportService::effectiveEnv() const
{
    if (m_envOverride.has_value())
        return *m_envOverride;
    return BrowserProfileDiscovery::systemImportEnv();
}

void BrowserImportService::recordProbedPath(QString const& path)
{
    QMutexLocker lock(&m_probedMutex);
    m_probedPaths.append(path);
}

ImportProbeHook BrowserImportService::makeProbeHook()
{
    QPointer<BrowserImportService> self(this);
    return [self](QString const& path) {
        if (self)
            self->recordProbedPath(path);
    };
}

QVariantList BrowserImportService::sources() const
{
    QVariantList out;
    out.reserve(m_profiles.size() + (m_htmlProfile.has_value() ? 1 : 0));
    for (ImportProfile const& p : m_profiles)
        out.append(profileToVariantMap(p));
    if (m_htmlProfile.has_value())
        out.append(profileToVariantMap(*m_htmlProfile));
    return out;
}

void BrowserImportService::bindTabManager(TabManager* manager)
{
    m_tabManager = manager;
    recomputePreviewForTarget();
}

QVariantList BrowserImportService::eligibleTargetSpaces() const
{
    QVariantList out;
    if (!m_tabManager)
        return out;
    QString const activeId = m_tabManager->activeWorkspaceId();
    for (WorkspaceEntry const& ws : m_tabManager->workspaces()) {
        if (m_tabManager->isWorkspaceSandboxed(ws.id) || m_tabManager->isAutomationWorkspace(ws.id))
            continue;
        QVariantMap row;
        row.insert(QStringLiteral("id"), ws.id);
        row.insert(QStringLiteral("name"), ws.name);
        row.insert(QStringLiteral("isActive"), ws.id == activeId);
        out.append(row);
    }
    return out;
}

void BrowserImportService::setImportEnvForTesting(ImportEnv const& env)
{
    m_envOverride = env;
}

void BrowserImportService::clearImportEnvOverrideForTesting()
{
    m_envOverride.reset();
}

QStringList BrowserImportService::probedPathsForTesting() const
{
    QMutexLocker lock(&m_probedMutex);
    return m_probedPaths;
}

void BrowserImportService::clearProbedPathsForTesting()
{
    QMutexLocker lock(&m_probedMutex);
    m_probedPaths.clear();
}

void BrowserImportService::setWorkerHookForTesting(std::function<void()> hook)
{
    m_workerHook = std::move(hook);
}

bool BrowserImportService::waitForIdleForTesting(int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (!m_scanning && !m_busy && m_activeWorkers.load(std::memory_order_acquire) == 0) {
            // Drain any final queued GUI completions
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            if (!m_scanning && !m_busy && m_activeWorkers.load(std::memory_order_acquire) == 0)
                return true;
        }
        QThread::msleep(5);
    }
    return !m_scanning && !m_busy && m_activeWorkers.load(std::memory_order_acquire) == 0;
}

void BrowserImportService::refreshSources()
{
    quint64 const gen = ++m_scanGen;
    if (!m_scanning) {
        m_scanning = true;
        emit scanningChanged();
    }

    ImportEnv const env = effectiveEnv();
    auto const probeHook = makeProbeHook();
    QPointer<BrowserImportService> self(this);
    m_activeWorkers.fetch_add(1, std::memory_order_acq_rel);

    QThreadPool::globalInstance()->start([self, gen, env, probeHook]() {
        QVector<ImportProfile> found = BrowserProfileDiscovery::discoverProfiles(env, {}, probeHook);
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, gen, found = std::move(found)]() mutable {
                if (self)
                    self->m_activeWorkers.fetch_sub(1, std::memory_order_acq_rel);
                if (!self || gen != self->m_scanGen)
                    return;
                self->m_profiles = std::move(found);
                bool const wasScanning = self->m_scanning;
                self->m_scanning = false;
                if (wasScanning)
                    emit self->scanningChanged();
                emit self->sourcesChanged();
            },
            Qt::QueuedConnection);
    }, /*priority=*/-1);
}

void BrowserImportService::previewSource(QString const& sourceId)
{
    if (m_cancelToken)
        m_cancelToken->store(true, std::memory_order_relaxed);

    quint64 const jobId = ++m_previewJobId;
    m_selectedSourceId = sourceId;
    m_cachedTree.reset();
    m_cachedFullPlan.reset();

    ImportProfile const* foundProfile = nullptr;
    for (ImportProfile const& p : m_profiles) {
        if (p.sourceId == sourceId) {
            foundProfile = &p;
            break;
        }
    }
    if (!foundProfile && m_htmlProfile.has_value() && m_htmlProfile->sourceId == sourceId)
        foundProfile = &(*m_htmlProfile);

    if (!foundProfile) {
        if (m_busy) {
            m_busy = false;
            emit busyChanged();
        }
        m_previewMap = QVariantMap {
            { QStringLiteral("sourceId"), sourceId },
            { QStringLiteral("kind"), QString() },
            { QStringLiteral("isArdiaSession"), false },
            { QStringLiteral("reading"), false },
            { QStringLiteral("folders"), 0 },
            { QStringLiteral("bookmarks"), 0 },
            { QStringLiteral("pinned"), 0 },
            { QStringLiteral("essentials"), 0 },
            { QStringLiteral("openTabs"), 0 },
            { QStringLiteral("availableEssentials"), 0 },
            { QStringLiteral("availableOpenTabs"), 0 },
            { QStringLiteral("duplicatesInTarget"), 0 },
            { QStringLiteral("skippedUnsafe"), 0 },
            { QStringLiteral("skippedCredentialed"), 0 },
            { QStringLiteral("truncated"), false },
            { QStringLiteral("walFallbackUsed"), false },
            { QStringLiteral("error"), QString() },
        };
        emit previewChanged();
        return;
    }

    if (!foundProfile->disabledReason.isEmpty()) {
        if (m_busy) {
            m_busy = false;
            emit busyChanged();
        }
        m_previewMap = QVariantMap {
            { QStringLiteral("sourceId"), sourceId },
            { QStringLiteral("kind"), importProfileKindToString(foundProfile->kind) },
            { QStringLiteral("isArdiaSession"), foundProfile->kind == ImportProfileKind::ArdiaSession },
            { QStringLiteral("reading"), false },
            { QStringLiteral("folders"), 0 },
            { QStringLiteral("bookmarks"), 0 },
            { QStringLiteral("pinned"), 0 },
            { QStringLiteral("essentials"), 0 },
            { QStringLiteral("openTabs"), 0 },
            { QStringLiteral("availableEssentials"), 0 },
            { QStringLiteral("availableOpenTabs"), 0 },
            { QStringLiteral("duplicatesInTarget"), 0 },
            { QStringLiteral("skippedUnsafe"), 0 },
            { QStringLiteral("skippedCredentialed"), 0 },
            { QStringLiteral("truncated"), false },
            { QStringLiteral("walFallbackUsed"), false },
            { QStringLiteral("error"), foundProfile->disabledReason },
        };
        emit previewChanged();
        return;
    }

    ImportProfile const profileCopy = *foundProfile;
    ImportEnv const env = effectiveEnv();
    CancelToken const token = makeCancelToken();
    m_cancelToken = token;

    if (!m_busy) {
        m_busy = true;
        emit busyChanged();
    }
    m_previewMap = QVariantMap {
        { QStringLiteral("sourceId"), sourceId },
        { QStringLiteral("kind"), importProfileKindToString(profileCopy.kind) },
        { QStringLiteral("isArdiaSession"), profileCopy.kind == ImportProfileKind::ArdiaSession },
        { QStringLiteral("reading"), true },
        { QStringLiteral("folders"), 0 },
        { QStringLiteral("bookmarks"), 0 },
        { QStringLiteral("pinned"), 0 },
        { QStringLiteral("essentials"), 0 },
        { QStringLiteral("openTabs"), 0 },
        { QStringLiteral("availableEssentials"), 0 },
        { QStringLiteral("availableOpenTabs"), 0 },
        { QStringLiteral("duplicatesInTarget"), 0 },
        { QStringLiteral("skippedUnsafe"), 0 },
        { QStringLiteral("skippedCredentialed"), 0 },
        { QStringLiteral("truncated"), false },
        { QStringLiteral("walFallbackUsed"), false },
        { QStringLiteral("error"), QString() },
    };
    emit previewChanged();

    auto const probeHook = makeProbeHook();
    auto const workerHook = m_workerHook;
    ImportPlanOptions const planOpts { m_includeEssentials, m_includeOpenTabs, m_toolbarFolder };
    QPointer<BrowserImportService> self(this);
    m_activeWorkers.fetch_add(1, std::memory_order_acq_rel);

    QThreadPool::globalInstance()->start([self, jobId, profileCopy, env, token, probeHook, workerHook, planOpts]() {
        if (workerHook)
            workerHook();

        QDeadlineTimer const deadline(ImportLimits::kParseDeadlineMs);
        ImportTree tree;
        if (isCancelled(token)) {
            tree.cancelled = true;
        } else if (profileCopy.kind == ImportProfileKind::ArdiaSession) {
            tree = parseArdiaSession(profileCopy, token, deadline, probeHook);
        } else if (profileCopy.kind == ImportProfileKind::Chromium) {
            tree = parseChromiumBookmarks(profileCopy, token, deadline, probeHook);
        } else if (profileCopy.kind == ImportProfileKind::Firefox) {
            tree = parseFirefoxPlaces(profileCopy, env, token, deadline, probeHook);
        } else {
            tree = parseNetscapeHtml(profileCopy.bookmarksPath, token, deadline, probeHook);
            tree.sourceId = profileCopy.sourceId;
        }

        // Build full un-capped plan off the GUI thread so apply & target-space dedup stay fast.
        ImportPlan fullPlan;
        if (!tree.cancelled && tree.error.isEmpty())
            fullPlan = buildImportPlan(tree, /*existingDedupKeys=*/nullptr, /*enforceItemCap=*/false, planOpts);

        if (!self)
            return;

        QMetaObject::invokeMethod(
            self,
            [self, jobId, tree = std::move(tree), fullPlan = std::move(fullPlan)]() mutable {
                if (self)
                    self->m_activeWorkers.fetch_sub(1, std::memory_order_acq_rel);
                if (!self || jobId != self->m_previewJobId)
                    return;

                bool const wasBusy = self->m_busy;
                self->m_busy = false;
                if (wasBusy)
                    emit self->busyChanged();

                if (tree.cancelled)
                    return;

                if (!tree.error.isEmpty()) {
                    self->m_cachedTree.reset();
                    self->m_cachedFullPlan.reset();
                    self->m_previewMap = QVariantMap {
                        { QStringLiteral("sourceId"), tree.sourceId },
                        { QStringLiteral("kind"), importProfileKindToString(tree.kind) },
                        { QStringLiteral("isArdiaSession"), tree.kind == ImportProfileKind::ArdiaSession },
                        { QStringLiteral("reading"), false },
                        { QStringLiteral("folders"), 0 },
                        { QStringLiteral("bookmarks"), 0 },
                        { QStringLiteral("pinned"), 0 },
                        { QStringLiteral("essentials"), 0 },
                        { QStringLiteral("openTabs"), 0 },
                        { QStringLiteral("availableEssentials"), 0 },
                        { QStringLiteral("availableOpenTabs"), 0 },
                        { QStringLiteral("duplicatesInTarget"), 0 },
                        { QStringLiteral("skippedUnsafe"), tree.counts.skippedUnsafe },
                        { QStringLiteral("skippedCredentialed"), tree.counts.skippedCredentialed },
                        { QStringLiteral("truncated"), tree.counts.truncated },
                        { QStringLiteral("walFallbackUsed"), tree.counts.walFallbackUsed },
                        { QStringLiteral("error"), tree.error },
                    };
                    emit self->previewChanged();
                    return;
                }

                self->m_cachedTree = std::move(tree);
                self->m_cachedFullPlan = std::move(fullPlan);
                self->recomputePreviewForTarget();
            },
            Qt::QueuedConnection);
    }, /*priority=*/0);
}

void BrowserImportService::startHtmlPreview(QString const& filePath)
{
    QString const cleaned = filePath.trimmed();
    if (cleaned.isEmpty())
        return;

    ImportProfile prof;
    prof.sourceId = QStringLiteral("html:%1").arg(cleaned);
    prof.browserId = QStringLiteral("html");
    prof.browserName = QStringLiteral("bookmarks.html");
    prof.profileDirName = QFileInfo(cleaned).fileName();
    prof.profileName = QFileInfo(cleaned).fileName();
    prof.packaging = QString();
    prof.kind = ImportProfileKind::Html;
    prof.bookmarksPath = cleaned;
    prof.isDefault = true;

    m_htmlProfile = prof;
    emit sourcesChanged();
    previewSource(prof.sourceId);
}

void BrowserImportService::previewHtmlFileForTesting(QString const& path)
{
    startHtmlPreview(path);
}

void BrowserImportService::chooseHtmlFile()
{
    if (!qobject_cast<QApplication*>(QCoreApplication::instance()))
        return;

    if (m_activeFileDialog) {
        m_activeFileDialog->raise();
        m_activeFileDialog->activateWindow();
        return;
    }

    auto* dialog = new QFileDialog();
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    dialog->setAcceptMode(QFileDialog::AcceptOpen);
    dialog->setFileMode(QFileDialog::ExistingFile);
    dialog->setNameFilter(QStringLiteral("Bookmarks (*.html *.htm)"));
    dialog->setWindowTitle(QStringLiteral("Import Bookmarks HTML"));

    for (QWindow* win : QGuiApplication::topLevelWindows()) {
        if (auto* qWin = qobject_cast<QQuickWindow*>(win); qWin && qWin->isVisible()) {
            dialog->setAttribute(Qt::WA_NativeWindow, true);
            dialog->winId();
            if (QWindow* dlgWin = dialog->windowHandle())
                dlgWin->setTransientParent(qWin);
            break;
        }
    }

    m_activeFileDialog = dialog;
    QPointer<BrowserImportService> self(this);
    QObject::connect(dialog, &QFileDialog::fileSelected, dialog, [self](QString const& selected) {
        if (!self)
            return;
        self->m_activeFileDialog = nullptr;
        self->startHtmlPreview(selected);
    });
    QObject::connect(dialog, &QDialog::rejected, dialog, [self]() {
        if (self)
            self->m_activeFileDialog = nullptr;
    });
    dialog->open();
}

void BrowserImportService::setTarget(QString const& spaceChoice, QString const& mode)
{
    QString const cleanSpace = spaceChoice.trimmed().isEmpty() ? QStringLiteral("new") : spaceChoice.trimmed();
    QString const cleanMode = (mode.trimmed().compare(QStringLiteral("today"), Qt::CaseInsensitive) == 0)
        ? QStringLiteral("today")
        : QStringLiteral("pinned");
    m_targetSpaceChoice = cleanSpace;
    m_importMode = cleanMode;
    recomputePreviewForTarget();
}

void BrowserImportService::setIncludeEssentials(bool include)
{
    if (m_includeEssentials == include)
        return;
    m_includeEssentials = include;
    emit importOptionsChanged();
    recomputePreviewForTarget();
}

void BrowserImportService::setIncludeOpenTabs(bool include)
{
    if (m_includeOpenTabs == include)
        return;
    m_includeOpenTabs = include;
    emit importOptionsChanged();
    recomputePreviewForTarget();
}

void BrowserImportService::setToolbarFolder(QString const& name)
{
    if (std::exchange(m_toolbarFolder, name) != name)
        recomputePreviewForTarget();
}

void BrowserImportService::setArdiaOptions(bool includeEssentials, bool includeOpenTabs)
{
    bool const changed = (m_includeEssentials != includeEssentials) || (m_includeOpenTabs != includeOpenTabs);
    m_includeEssentials = includeEssentials;
    m_includeOpenTabs = includeOpenTabs;
    if (changed)
        emit importOptionsChanged();
    recomputePreviewForTarget();
}

QString BrowserImportService::resolveTargetWorkspaceIdForPreview() const
{
    if (!m_tabManager)
        return {};
    if (m_targetSpaceChoice == QStringLiteral("new"))
        return QString(); // New space has only global Essentials
    if (m_targetSpaceChoice == QStringLiteral("current") || m_targetSpaceChoice.isEmpty())
        return m_tabManager->activeWorkspaceId();
    if (m_tabManager->workspaceById(m_targetSpaceChoice))
        return m_targetSpaceChoice;
    return m_tabManager->activeWorkspaceId();
}

void BrowserImportService::recomputePreviewForTarget()
{
    if (!m_cachedTree.has_value())
        return;

    ImportPlanOptions const planOpts { m_includeEssentials, m_includeOpenTabs, m_toolbarFolder };
    m_cachedFullPlan = buildImportPlan(*m_cachedTree, /*existingDedupKeys=*/nullptr, /*enforceItemCap=*/false, planOpts);

    QSet<QString> existingKeys;
    if (m_tabManager) {
        QString const wsId = resolveTargetWorkspaceIdForPreview();
        existingKeys = m_tabManager->importDedupKeysForWorkspace(wsId);
    }

    int dupCount = 0;
    for (ImportPlanItem const& item : m_cachedFullPlan->items) {
        if (existingKeys.contains(importDedupKey(item.url)))
            ++dupCount;
    }

    int const totalItems = static_cast<int>(m_cachedFullPlan->items.size());
    int const remainingAfterDedup = std::max(0, totalItems - dupCount);
    bool const willTruncate = m_cachedFullPlan->counts.truncated
        || (remainingAfterDedup > ImportLimits::kMaxImportedItems);
    bool const isArdia = (m_cachedTree->kind == ImportProfileKind::ArdiaSession);

    m_previewMap = QVariantMap {
        { QStringLiteral("sourceId"), m_cachedTree->sourceId },
        { QStringLiteral("kind"), importProfileKindToString(m_cachedTree->kind) },
        { QStringLiteral("isArdiaSession"), isArdia },
        { QStringLiteral("reading"), false },
        { QStringLiteral("folders"), m_cachedFullPlan->counts.folders },
        { QStringLiteral("bookmarks"), m_cachedFullPlan->counts.bookmarks },
        { QStringLiteral("pinned"), m_cachedFullPlan->counts.pinned },
        { QStringLiteral("essentials"), m_cachedFullPlan->counts.essentials },
        { QStringLiteral("openTabs"), m_cachedFullPlan->counts.openTabs },
        { QStringLiteral("availableEssentials"), static_cast<int>(m_cachedTree->essentials.size()) },
        { QStringLiteral("availableOpenTabs"), static_cast<int>(m_cachedTree->openTabs.size()) },
        { QStringLiteral("duplicatesInTarget"), dupCount },
        { QStringLiteral("skippedUnsafe"), m_cachedFullPlan->counts.skippedUnsafe },
        { QStringLiteral("skippedCredentialed"), m_cachedFullPlan->counts.skippedCredentialed },
        { QStringLiteral("truncated"), willTruncate },
        { QStringLiteral("walFallbackUsed"), m_cachedFullPlan->counts.walFallbackUsed },
        { QStringLiteral("error"), QString() },
    };
    emit previewChanged();
}

QString BrowserImportService::computeNewSpaceName() const
{
    QString baseName = QStringLiteral("Imported");
    if (m_cachedTree.has_value() && !m_cachedTree->browserName.isEmpty()) {
        if (m_cachedTree->browserName == QStringLiteral("bookmarks.html"))
            baseName = QStringLiteral("Bookmarks");
        else
            baseName = m_cachedTree->browserName;
    }
    return baseName;
}

QString BrowserImportService::formatResultSummary(
    bool isArdiaSession,
    int addedTabs,
    int addedEssentials,
    int addedPinnedTabs,
    int addedOpenTabs,
    int addedFolders,
    int skippedDuplicates,
    int skippedUnsafe,
    int skippedCredentialed,
    int skippedOverLimit,
    bool truncated,
    bool walFallbackUsed,
    bool autoSaveEnabled,
    QString const& createdSpaceName) const
{
    QStringList parts;
    if (isArdiaSession) {
        QStringList breakdown;
        if (addedEssentials > 0)
            breakdown.append(pluralize(addedEssentials, QStringLiteral("essential"), QStringLiteral("essentials")));
        if (addedPinnedTabs > 0)
            breakdown.append(QStringLiteral("%1 pinned").arg(addedPinnedTabs));
        if (addedFolders > 0)
            breakdown.append(pluralize(addedFolders, QStringLiteral("folder"), QStringLiteral("folders")));
        if (addedOpenTabs > 0)
            breakdown.append(pluralize(addedOpenTabs, QStringLiteral("open tab"), QStringLiteral("open tabs")));

        if (!createdSpaceName.isEmpty()) {
            parts.append(QStringLiteral("Imported %1 into the new Space \u201C%2\u201D.")
                             .arg(pluralize(addedTabs, QStringLiteral("item"), QStringLiteral("items")),
                                 createdSpaceName));
        } else {
            parts.append(QStringLiteral("Imported %1")
                             .arg(pluralize(addedTabs, QStringLiteral("item"), QStringLiteral("items"))));
        }
        if (!breakdown.isEmpty())
            parts.append(breakdown.join(QStringLiteral(", ")));
    } else if (!createdSpaceName.isEmpty()) {
        parts.append(QStringLiteral("Imported %1 into the new Space \u201C%2\u201D.")
                         .arg(pluralize(addedTabs, QStringLiteral("bookmark"), QStringLiteral("bookmarks")),
                             createdSpaceName));
    } else if (addedFolders > 0) {
        parts.append(QStringLiteral("Imported %1 in %2")
                         .arg(pluralize(addedTabs, QStringLiteral("bookmark"), QStringLiteral("bookmarks")),
                             pluralize(addedFolders, QStringLiteral("folder"), QStringLiteral("folders"))));
    } else {
        parts.append(QStringLiteral("Imported %1")
                         .arg(pluralize(addedTabs, QStringLiteral("bookmark"), QStringLiteral("bookmarks"))));
    }

    if (skippedDuplicates > 0) {
        parts.append(QStringLiteral("Skipped %1")
                         .arg(pluralize(skippedDuplicates, QStringLiteral("duplicate"), QStringLiteral("duplicates"))));
    }
    if (skippedUnsafe > 0) {
        parts.append(QStringLiteral("Skipped %1")
                         .arg(pluralize(skippedUnsafe, QStringLiteral("unsafe link"), QStringLiteral("unsafe links"))));
    }
    if (skippedCredentialed > 0) {
        parts.append(QStringLiteral("Skipped %1")
                         .arg(pluralize(skippedCredentialed,
                             QStringLiteral("link containing a password"),
                             QStringLiteral("links containing a password"))));
    }
    if (skippedOverLimit > 0 || truncated) {
        parts.append(isArdiaSession
                ? QStringLiteral("Stopped at 2,000 items")
                : QStringLiteral("Stopped at 2,000 bookmarks"));
    }
    if (walFallbackUsed) {
        parts.append(QStringLiteral("Some very recent bookmarks may be missing. Close Firefox and import again to include them."));
    }
    if (!autoSaveEnabled) {
        parts.append(QStringLiteral("Imported for this session only (saving is off)."));
    }

    return parts.join(QStringLiteral(" \u00B7 "));
}

void BrowserImportService::importSelected()
{
    if (!m_tabManager || m_busy || !m_cachedTree.has_value() || !m_cachedFullPlan.has_value())
        return;

    QString targetSpaceId;
    QString createdSpaceId;
    QString createdSpaceName;

    if (m_targetSpaceChoice == QStringLiteral("new")) {
        createdSpaceName = computeNewSpaceName();
        createdSpaceId = m_tabManager->createWorkspace(createdSpaceName);
        targetSpaceId = createdSpaceId;
    } else if (m_targetSpaceChoice == QStringLiteral("current") || m_targetSpaceChoice.isEmpty()) {
        targetSpaceId = m_tabManager->activeWorkspaceId();
    } else {
        targetSpaceId = m_targetSpaceChoice;
    }

    if (targetSpaceId.isEmpty()
        || !m_tabManager->workspaceById(targetSpaceId)
        || m_tabManager->isWorkspaceSandboxed(targetSpaceId)
        || m_tabManager->isAutomationWorkspace(targetSpaceId)) {
        if (!createdSpaceId.isEmpty())
            m_tabManager->deleteWorkspace(createdSpaceId);
        m_lastResultMap = QVariantMap {
            { QStringLiteral("summary"), QStringLiteral("Choose a regular Space to import into. Nothing was imported.") },
            { QStringLiteral("variant"), QStringLiteral("danger") },
            { QStringLiteral("canUndo"), false },
            { QStringLiteral("newSpaceId"), QString() },
        };
        emit lastResultChanged();
        return;
    }

    bool const isArdia = (m_cachedTree->kind == ImportProfileKind::ArdiaSession);
    bool const pinned = isArdia ? true : (m_importMode != QStringLiteral("today"));
    TabManager::ImportApplyResult const applied = m_tabManager->applyImportPlan(
        targetSpaceId,
        pinned,
        m_cachedFullPlan->folders,
        m_cachedFullPlan->items);

    // If a new Space was created but no workspace-scoped tabs ended up inside it, delete the empty Space cleanly.
    // TabManager::deleteWorkspace reassigns any surviving global Essentials to a live Space first.
    if (!createdSpaceId.isEmpty() && (applied.addedTabs == 0 || m_tabManager->workspaceTabCount(createdSpaceId) == 0)) {
        m_tabManager->deleteWorkspace(createdSpaceId);
        if (m_tabManager->isAutoSaveEnabled())
            m_tabManager->saveSessionNow();
        createdSpaceId.clear();
        createdSpaceName.clear();
    }

    m_lastBatchId = applied.batchId;
    m_lastCreatedSpaceId = createdSpaceId;

    int const skippedUnsafe = m_cachedFullPlan->counts.skippedUnsafe;
    int const skippedCred = m_cachedFullPlan->counts.skippedCredentialed;
    bool const truncated = m_cachedFullPlan->counts.truncated || applied.skippedOverLimit > 0;
    bool const walFallback = m_cachedFullPlan->counts.walFallbackUsed;
    bool const autoSave = m_tabManager->isAutoSaveEnabled();

    QString const summary = formatResultSummary(
        isArdia,
        applied.addedTabs,
        applied.addedEssentials,
        applied.addedPinnedTabs,
        applied.addedOpenTabs,
        applied.addedFolders,
        applied.skippedDuplicates,
        skippedUnsafe,
        skippedCred,
        applied.skippedOverLimit,
        truncated,
        walFallback,
        autoSave,
        createdSpaceName);

    bool const hasWarning = skippedUnsafe > 0 || skippedCred > 0 || truncated || walFallback || !autoSave;
    QString const variant = hasWarning ? QStringLiteral("warning") : QStringLiteral("info");

    m_lastResultMap = QVariantMap {
        { QStringLiteral("summary"), summary },
        { QStringLiteral("variant"), variant },
        { QStringLiteral("canUndo"), applied.addedTabs > 0 && !applied.batchId.isEmpty() },
        { QStringLiteral("newSpaceId"), createdSpaceId },
        { QStringLiteral("addedTabs"), applied.addedTabs },
        { QStringLiteral("addedEssentials"), applied.addedEssentials },
        { QStringLiteral("addedPinnedTabs"), applied.addedPinnedTabs },
        { QStringLiteral("addedOpenTabs"), applied.addedOpenTabs },
        { QStringLiteral("addedFolders"), applied.addedFolders },
        { QStringLiteral("mergedFolders"), applied.mergedFolders },
        { QStringLiteral("skippedDuplicates"), applied.skippedDuplicates },
        { QStringLiteral("skippedOverLimit"), applied.skippedOverLimit },
    };

    // Info-level log shows counts and display names only, never URLs, titles, or absolute paths (§3.5).
    std::cout << "ravel-shell: imported " << applied.addedTabs
              << (isArdia ? " item(s) in " : " bookmark(s) in ")
              << applied.addedFolders << " folder(s) from "
              << m_cachedTree->browserName.toStdString()
              << " (" << m_cachedTree->profileName.toStdString() << ")\n";

    emit lastResultChanged();
    recomputePreviewForTarget();
}

void BrowserImportService::cancel()
{
    ++m_previewJobId;
    if (m_cancelToken)
        m_cancelToken->store(true, std::memory_order_relaxed);
    if (m_busy) {
        m_busy = false;
        emit busyChanged();
    }
    if (!m_previewMap.isEmpty() && m_previewMap.value(QStringLiteral("reading")).toBool()) {
        m_previewMap.insert(QStringLiteral("reading"), false);
        emit previewChanged();
    }
}

bool BrowserImportService::undoLastImport()
{
    if (!m_tabManager || m_lastBatchId.isEmpty())
        return false;

    bool const ok = m_tabManager->undoImportBatch(m_lastBatchId);
    m_lastBatchId.clear();

    if (ok && !m_lastCreatedSpaceId.isEmpty()) {
        if (m_tabManager->workspaceTabCount(m_lastCreatedSpaceId) == 0) {
            m_tabManager->deleteWorkspace(m_lastCreatedSpaceId);
            if (m_tabManager->isAutoSaveEnabled())
                m_tabManager->saveSessionNow();
        }
    }
    m_lastCreatedSpaceId.clear();

    if (ok) {
        m_lastResultMap = QVariantMap {
            { QStringLiteral("summary"), QStringLiteral("Import undone.") },
            { QStringLiteral("variant"), QStringLiteral("info") },
            { QStringLiteral("canUndo"), false },
            { QStringLiteral("newSpaceId"), QString() },
        };
        emit lastResultChanged();
        recomputePreviewForTarget();
    }
    return ok;
}

} // namespace Ravel
