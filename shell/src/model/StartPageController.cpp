#include "model/StartPageController.h"

#include "model/TabManager.h"

#include <QSet>

namespace Ravel {

StartPageController::StartPageController(QObject* parent)
    : QObject(parent)
{
}

StartPageController::~StartPageController()
{
    if (m_tabManager && !m_registeredKey.isEmpty())
        m_tabManager->unregisterWindowActiveTab(m_registeredKey);
}

void StartPageController::setTabManager(TabManager* manager)
{
    if (m_tabManager == manager)
        return;
    if (m_tabManager && !m_registeredKey.isEmpty())
        m_tabManager->unregisterWindowActiveTab(m_registeredKey);
    m_tabManager = manager;
    reconnectManagerSignals();
    syncRegistration();
    emit tabManagerChanged();
    emit windowActiveTabIdChanged();
    emit startPageStateChanged();
}

void StartPageController::setWindowKey(QString const& key)
{
    QString const normalized = key.trimmed().isEmpty() ? QStringLiteral("main") : key.trimmed();
    if (m_windowKey == normalized)
        return;
    if (m_tabManager && !m_registeredKey.isEmpty())
        m_tabManager->unregisterWindowActiveTab(m_registeredKey);
    m_windowKey = normalized;
    syncRegistration();
    emit windowKeyChanged();
}

void StartPageController::setIsPrimaryWindow(bool primary)
{
    if (m_isPrimaryWindow == primary)
        return;
    m_isPrimaryWindow = primary;
    syncRegistration();
    emit isPrimaryWindowChanged();
    emit windowActiveTabIdChanged();
    emit startPageStateChanged();
}

QString StartPageController::startPageState() const
{
    if (m_isPrimaryWindow && m_tabManager)
        return m_tabManager->startPageState();
    return m_localState;
}

int StartPageController::draftReturnTabId() const
{
    if (m_isPrimaryWindow && m_tabManager)
        return m_tabManager->draftReturnTabId();
    return m_localDraftReturnTabId;
}

bool StartPageController::quietResting() const
{
    if (m_isPrimaryWindow && m_tabManager)
        return m_tabManager->quietResting();
    return m_localQuietResting;
}

int StartPageController::windowActiveTabId() const
{
    if (m_isPrimaryWindow && m_tabManager)
        return m_tabManager->activeTabId();
    return m_localActiveTabId;
}

void StartPageController::setWindowActiveTabId(int tabId)
{
    if (m_isPrimaryWindow) {
        if (m_tabManager && tabId >= 0)
            m_tabManager->activateTab(tabId);
        return;
    }
    int resolved = -1;
    if (tabId >= 0 && m_tabManager && m_tabManager->tabById(tabId) != nullptr)
        resolved = tabId;
    bool const activeChanged = (m_localActiveTabId != resolved);
    m_localActiveTabId = resolved;
    QString const nextState = (resolved >= 0) ? QStringLiteral("none") : QStringLiteral("resting");
    bool const stateChanged = (m_localState != nextState || (resolved >= 0 && m_localDraftReturnTabId != -1));
    if (resolved >= 0) {
        m_localState = QStringLiteral("none");
        m_localDraftReturnTabId = -1;
        m_localQuietResting = false;
    } else if (m_localState == QLatin1String("none")) {
        m_localState = QStringLiteral("resting");
    }
    syncRegistration();
    if (activeChanged)
        emit windowActiveTabIdChanged();
    if (stateChanged)
        emit startPageStateChanged();
}

void StartPageController::beginDraft()
{
    if (m_isPrimaryWindow) {
        if (m_tabManager)
            m_tabManager->beginDraft();
        return;
    }
    if (m_localState == QLatin1String("draft")) {
        emit draftFocusRequested();
        return;
    }
    int returnId = -1;
    if (m_localActiveTabId >= 0 && m_tabManager && m_tabManager->isTabAwake(m_localActiveTabId))
        returnId = m_localActiveTabId;
    m_localDraftReturnTabId = returnId;
    m_localQuietResting = false;
    m_localActiveTabId = -1;
    m_localState = QStringLiteral("draft");
    syncRegistration();
    emit windowActiveTabIdChanged();
    emit startPageStateChanged();
    emit draftStarted();
}

void StartPageController::promoteRestingToDraft()
{
    if (m_isPrimaryWindow) {
        if (m_tabManager)
            m_tabManager->promoteRestingToDraft();
        return;
    }
    if (m_localState != QLatin1String("resting"))
        return;
    m_localDraftReturnTabId = -1;
    m_localQuietResting = false;
    m_localState = QStringLiteral("draft");
    emit startPageStateChanged();
    emit draftStarted();
}

int StartPageController::commitDraft(QString const& rawUrl)
{
    if (m_isPrimaryWindow)
        return m_tabManager ? m_tabManager->commitDraft(rawUrl) : -1;
    if (!m_tabManager)
        return -1;
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return -1;
    int const createdId = m_tabManager->createTab(trimmed, /*activate=*/false, -1, /*skipStartPage=*/true);
    if (createdId >= 0) {
        m_localActiveTabId = createdId;
        m_localDraftReturnTabId = -1;
        m_localQuietResting = false;
        m_localState = QStringLiteral("none");
        syncRegistration();
        emit windowActiveTabIdChanged();
        emit startPageStateChanged();
    }
    return createdId;
}

bool StartPageController::cancelDraft()
{
    if (m_isPrimaryWindow)
        return m_tabManager ? m_tabManager->cancelDraft() : false;
    if (m_localState != QLatin1String("draft"))
        return false;
    int const retId = m_localDraftReturnTabId;
    if (retId >= 0
        && m_tabManager
        && m_tabManager->isTabAwake(retId)
        && !m_tabManager->isTabInCollapsedFolder(retId)
        && !m_tabManager->activeTabIdsInOtherWindows(m_windowKey).contains(retId)) {
        m_localActiveTabId = retId;
        m_localDraftReturnTabId = -1;
        m_localState = QStringLiteral("none");
    } else {
        m_localActiveTabId = -1;
        m_localDraftReturnTabId = -1;
        m_localState = QStringLiteral("resting");
    }
    m_localQuietResting = false;
    syncRegistration();
    emit windowActiveTabIdChanged();
    emit startPageStateChanged();
    emit draftCancelled();
    return true;
}

void StartPageController::enterRestingStartPage(bool quiet)
{
    if (m_isPrimaryWindow) {
        if (m_tabManager)
            m_tabManager->enterRestingStartPage(quiet);
        return;
    }
    bool const changed = (m_localState != QLatin1String("resting"))
        || (m_localDraftReturnTabId != -1)
        || (m_localQuietResting != quiet)
        || (m_localActiveTabId != -1);
    m_localActiveTabId = -1;
    m_localDraftReturnTabId = -1;
    m_localQuietResting = quiet;
    m_localState = QStringLiteral("resting");
    syncRegistration();
    emit windowActiveTabIdChanged();
    if (changed)
        emit startPageStateChanged();
}

bool StartPageController::closeWindowActiveTab(QString const& workspaceId)
{
    if (!m_tabManager)
        return false;
    if (m_isPrimaryWindow)
        return m_tabManager->closeTab(m_tabManager->activeTabId());
    if (m_localActiveTabId < 0)
        return false;
    int const closingId = m_localActiveTabId;
    QString wsId = workspaceId;
    if (wsId.isEmpty()) {
        if (auto const* closingTab = m_tabManager->tabById(closingId))
            wsId = closingTab->workspaceId;
        else
            wsId = m_tabManager->activeWorkspaceId();
    }
    int const nextId = m_tabManager->pickNextTabId(wsId, { closingId }, -1, m_windowKey, true);
    m_localActiveTabId = nextId;
    syncRegistration();
    bool const closed = m_tabManager->closeTab(closingId);
    if (nextId >= 0) {
        m_localState = QStringLiteral("none");
    } else {
        m_localState = QStringLiteral("resting");
    }
    m_localDraftReturnTabId = -1;
    m_localQuietResting = false;
    emit windowActiveTabIdChanged();
    emit startPageStateChanged();
    return closed;
}

void StartPageController::syncRegistration()
{
    if (!m_tabManager) {
        m_registeredKey.clear();
        return;
    }
    m_registeredKey = m_windowKey;
    m_tabManager->registerWindowActiveTab(m_registeredKey, windowActiveTabId());
}

void StartPageController::reconnectManagerSignals()
{
    for (auto const& conn : m_managerConns)
        QObject::disconnect(conn);
    m_managerConns.clear();
    if (!m_tabManager)
        return;
    m_managerConns.append(connect(m_tabManager, &TabManager::activeTabChanged, this, [this]() {
        if (m_isPrimaryWindow) {
            syncRegistration();
            emit windowActiveTabIdChanged();
        }
    }));
    m_managerConns.append(connect(m_tabManager, &TabManager::startPageStateChanged, this, [this]() {
        if (m_isPrimaryWindow)
            emit startPageStateChanged();
    }));
    m_managerConns.append(connect(m_tabManager, &TabManager::draftStarted, this, [this]() {
        if (m_isPrimaryWindow)
            emit draftStarted();
    }));
    m_managerConns.append(connect(m_tabManager, &TabManager::draftFocusRequested, this, [this]() {
        if (m_isPrimaryWindow)
            emit draftFocusRequested();
    }));
    m_managerConns.append(connect(m_tabManager, &TabManager::draftCancelled, this, [this]() {
        if (m_isPrimaryWindow)
            emit draftCancelled();
    }));
    m_managerConns.append(connect(m_tabManager, &TabManager::tabClosed, this, [this](int closedId) {
        if (!m_isPrimaryWindow && m_localActiveTabId == closedId) {
            m_localActiveTabId = -1;
            m_localState = QStringLiteral("resting");
            syncRegistration();
            emit windowActiveTabIdChanged();
            emit startPageStateChanged();
        }
    }));
}

}
