#include "config/ChromeResolver.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QQmlComponent>
#include <QQmlError>
#include <QStandardPaths>

#include <iostream>

namespace Ravel {

namespace {

QStringList const& supported_slot_list()
{
    static QStringList const slotNames = {
        QStringLiteral("ChromeHost"),
        QStringLiteral("Sidebar"),
        QStringLiteral("TopUtilityRow"),
        QStringLiteral("UrlPill"),
        QStringLiteral("EssentialTile"),
        QStringLiteral("StackPopover"),
        QStringLiteral("TabGroupSection"),
        QStringLiteral("TabRow"),
        QStringLiteral("SpaceSwitcher"),
        QStringLiteral("WebCanvasFrame"),
    };
    return slotNames;
}

QString format_compile_error(QString const& slotName, QQmlComponent const& component)
{
    QList<QQmlError> const errors = component.errors();
    if (!errors.isEmpty()) {
        QQmlError const& first = errors.first();
        QString desc = first.description().trimmed();
        if (desc.isEmpty())
            desc = QStringLiteral("component compilation failed");
        if (first.line() > 0) {
            return QStringLiteral("Custom chrome: %1.qml:%2 — %3. Using default.")
                .arg(slotName)
                .arg(first.line())
                .arg(desc);
        }
        return QStringLiteral("Custom chrome: %1.qml — %2. Using default.")
            .arg(slotName)
            .arg(desc);
    }
    return QStringLiteral("Custom chrome: %1.qml — component failed to load. Using default.").arg(slotName);
}

}

ChromeResolver::ChromeResolver(bool autoWatch, QObject* parent)
    : QObject(parent)
    , m_overrideDir(defaultOverrideDir())
    , m_watchEnabled(autoWatch)
{
    m_debounceTimer.setSingleShot(true);
    m_debounceTimer.setInterval(150);
    connect(&m_debounceTimer, &QTimer::timeout, this, &ChromeResolver::reload);

    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this](QString const&) {
        scheduleReload();
    });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this](QString const&) {
        scheduleReload();
    });

    for (QString const& slot : supported_slot_list()) {
        m_slotFingerprints.insert(slot, readSlotFingerprint(slot));
        m_slotGenerations.insert(slot, 0);
    }
    updateWatchers();
}

ChromeResolver* ChromeResolver::instance()
{
    static ChromeResolver* s_instance = new ChromeResolver(true);
    return s_instance;
}

ChromeResolver* ChromeResolver::create(QQmlEngine* qmlEngine, QJSEngine*)
{
    auto* inst = instance();
    if (qmlEngine)
        inst->setQmlEngine(qmlEngine);
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

QString ChromeResolver::defaultOverrideDir()
{
    QString configBase = QString::fromLocal8Bit(qgetenv("XDG_CONFIG_HOME")).trimmed();
    if (configBase.isEmpty())
        configBase = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
    if (configBase.isEmpty())
        configBase = QDir::homePath() + QStringLiteral("/.config");
    return QDir(configBase).filePath(QStringLiteral("ravel/chrome"));
}

QStringList ChromeResolver::supportedSlots()
{
    return supported_slot_list();
}

bool ChromeResolver::isSupportedSlot(QString const& slotName)
{
    return supported_slot_list().contains(slotName);
}

void ChromeResolver::setQmlEngine(QQmlEngine* engine)
{
    if (m_engine == engine)
        return;
    m_engine = engine;
    m_cache.clear();
}

void ChromeResolver::setOverrideDirForTesting(QString const& dir, bool watch)
{
    m_debounceTimer.stop();
    m_overrideDir = dir;
    m_watchEnabled = watch;
    m_cache.clear();
    m_lastError.clear();
    for (QString const& slot : supported_slot_list())
        m_slotFingerprints.insert(slot, readSlotFingerprint(slot));
    updateWatchers();
}

void ChromeResolver::setBuiltinBaseUrlForTesting(QUrl const& baseUrl)
{
    if (m_builtinBaseUrl == baseUrl)
        return;
    m_builtinBaseUrl = baseUrl;
    m_cache.clear();
}

void ChromeResolver::resetForTesting()
{
    m_debounceTimer.stop();
    m_overrideDir = defaultOverrideDir();
    m_builtinBaseUrl = QUrl(QStringLiteral("qrc:/qt/qml/Ravel/Shell/components/"));
    m_watchEnabled = false;
    m_cache.clear();
    m_lastError.clear();
    m_reloadGeneration = 0;
    for (QString const& slot : supported_slot_list()) {
        m_slotFingerprints.insert(slot, readSlotFingerprint(slot));
        m_slotGenerations.insert(slot, 0);
    }
    updateWatchers();
}

QUrl ChromeResolver::builtinUrlForSlot(QString const& slotName) const
{
    QString base = m_builtinBaseUrl.toString();
    if (!base.endsWith(QLatin1Char('/')))
        base.append(QLatin1Char('/'));
    return QUrl(base + slotName + QStringLiteral(".qml"));
}

QString ChromeResolver::overridePathForSlot(QString const& slotName) const
{
    if (m_overrideDir.isEmpty())
        return {};
    return QDir(m_overrideDir).filePath(slotName + QStringLiteral(".qml"));
}

QByteArray ChromeResolver::readSlotFingerprint(QString const& slotName) const
{
    QString const path = overridePathForSlot(slotName);
    if (path.isEmpty())
        return {};
    QFile file(path);
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return {};
    return QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256);
}

QUrl ChromeResolver::resolveComponent(QString const& slotName)
{
    if (!isSupportedSlot(slotName))
        return {};

    if (auto it = m_cache.constFind(slotName); it != m_cache.constEnd())
        return it->url;

    QUrl const builtinUrl = builtinUrlForSlot(slotName);
    QString const overridePath = overridePathForSlot(slotName);

    if (overridePath.isEmpty() || !QFileInfo::exists(overridePath)) {
        m_cache.insert(slotName, { builtinUrl, false, {} });
        return builtinUrl;
    }

    QUrl const overrideUrl = QUrl::fromLocalFile(QFileInfo(overridePath).absoluteFilePath());
    if (!m_engine) {
        // Without an attached QQmlEngine we cannot pre-validate safely; fall back to built-in.
        QString const msg = QStringLiteral("Custom chrome: %1.qml — QML engine unavailable for validation. Using default.").arg(slotName);
        m_cache.insert(slotName, { builtinUrl, false, msg });
        m_lastError = msg;
        emit errorOccurred(msg);
        return builtinUrl;
    }

    QQmlComponent component(m_engine, overrideUrl, QQmlComponent::PreferSynchronous);
    if (component.status() == QQmlComponent::Ready && !component.isError()) {
        m_cache.insert(slotName, { overrideUrl, true, {} });
        return overrideUrl;
    }

    QString const errMsg = format_compile_error(slotName, component);
    std::cerr << "ravel-shell: " << errMsg.toStdString() << '\n';
    m_cache.insert(slotName, { builtinUrl, false, errMsg });
    m_lastError = errMsg;
    emit errorOccurred(errMsg);
    return builtinUrl;
}

bool ChromeResolver::hasValidOverride(QString const& slotName)
{
    if (!isSupportedSlot(slotName))
        return false;
    resolveComponent(slotName);
    auto it = m_cache.constFind(slotName);
    return it != m_cache.constEnd() && it->isOverride;
}

int ChromeResolver::slotGeneration(QString const& slotName) const
{
    return m_slotGenerations.value(slotName, 0);
}

void ChromeResolver::reload()
{
    m_debounceTimer.stop();
    m_cache.clear();
    if (m_engine)
        m_engine->clearComponentCache();

    for (QString const& slot : supported_slot_list()) {
        QByteArray const nextFp = readSlotFingerprint(slot);
        if (m_slotFingerprints.value(slot) != nextFp) {
            m_slotFingerprints.insert(slot, nextFp);
            m_slotGenerations.insert(slot, m_slotGenerations.value(slot, 0) + 1);
        }
    }

    updateWatchers();
    ++m_reloadGeneration;
    emit chromeReloaded();
}

void ChromeResolver::clearError()
{
    m_lastError.clear();
}

void ChromeResolver::scheduleReload()
{
    m_debounceTimer.start();
}

void ChromeResolver::updateWatchers()
{
    QStringList const existingDirs = m_watcher.directories();
    if (!existingDirs.isEmpty())
        m_watcher.removePaths(existingDirs);
    QStringList const existingFiles = m_watcher.files();
    if (!existingFiles.isEmpty())
        m_watcher.removePaths(existingFiles);

    if (!m_watchEnabled || m_overrideDir.isEmpty())
        return;

    QFileInfo const dirInfo(m_overrideDir);
    if (dirInfo.exists() && dirInfo.isDir()) {
        m_watcher.addPath(dirInfo.absoluteFilePath());
        QDir const dir(dirInfo.absoluteFilePath());
        QFileInfoList const entries = dir.entryInfoList(
            QStringList { QStringLiteral("*.qml") },
            QDir::Files | QDir::Readable);
        for (QFileInfo const& entry : entries)
            m_watcher.addPath(entry.absoluteFilePath());
    } else {
        // Watch parent directory (~/.config/ravel) so creating chrome/ at runtime triggers reload.
        QString const parentPath = dirInfo.absolutePath();
        if (!parentPath.isEmpty() && QFileInfo::exists(parentPath))
            m_watcher.addPath(parentPath);
    }
}

}
