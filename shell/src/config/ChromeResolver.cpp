#include "config/LocalTrustStore.h"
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

void ChromeResolver::setAllowCustomQml(bool allow)
{
    if (m_allowCustomQml == allow)
        return;
    m_allowCustomQml = allow;
    reload();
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

bool ChromeResolver::isSupportedSlot(QString const& slotName)
{
    return supported_slot_list().contains(slotName);
}

void ChromeResolver::clearCache()
{
    for (auto const& item : std::as_const(m_cache)) {
        if (item.compiled)
            item.compiled->deleteLater();
    }
    m_cache.clear();
}

void ChromeResolver::setQmlEngine(QQmlEngine* engine)
{
    if (m_engine == engine)
        return;
    m_engine = engine;
    clearCache();
}

void ChromeResolver::setOverrideDirForTesting(QString const& dir, bool watch)
{
    m_debounceTimer.stop();
    m_overrideDir = dir;
    m_watchEnabled = watch;
    clearCache();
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
    clearCache();
}

void ChromeResolver::resetForTesting()
{
    m_debounceTimer.stop();
    m_overrideDir = defaultOverrideDir();
    m_builtinBaseUrl = QUrl(QStringLiteral("qrc:/qt/qml/Ravel/Shell/components/"));
    m_watchEnabled = false;
    clearCache();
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
    if (!m_allowCustomQml)
        return {};
    QString const path = overridePathForSlot(slotName);
    if (path.isEmpty())
        return {};
    auto const read = LocalTrustStore::read(path, 256 * 1024, m_overrideDir);
    if (read.status != ReadFileStatus::Ok)
        return {};
    auto const hash = LocalTrustStore::digest(read.rawBytes);
    return hash + (LocalTrustStore::approved("chrome_qml", slotName, path, hash) ? '+' : '-');
}

QUrl ChromeResolver::resolveComponent(QString const& slotName)
{
    if (!isSupportedSlot(slotName))
        return {};

    if (auto it = m_cache.constFind(slotName); it != m_cache.constEnd())
        return it->url;
    QUrl const builtinUrl = builtinUrlForSlot(slotName);
    if (!m_allowCustomQml) {
        m_cache.insert(slotName, { builtinUrl, false });
        return builtinUrl;
    }
    QString const overridePath = overridePathForSlot(slotName);
    auto const read = LocalTrustStore::read(overridePath, 256 * 1024, m_overrideDir);
    if (read.status != ReadFileStatus::Ok || !LocalTrustStore::check("chrome_qml", slotName, overridePath,
            LocalTrustStore::digest(read.rawBytes), tr("Allow %1 to run with full browser access. Review its code first.").arg(overridePath))) {
        m_cache.insert(slotName, { builtinUrl, false });
        return builtinUrl;
    }
    QUrl const overrideUrl("qrc:/ravel-chrome/override/" + slotName + ".qml");
    if (!m_engine) {
        // Without an attached QQmlEngine we cannot pre-validate safely; fall back to built-in.
        QString const msg = QStringLiteral("Custom chrome: %1.qml — QML engine unavailable for validation. Using default.").arg(slotName);
        m_cache.insert(slotName, { builtinUrl, false });
        m_lastError = msg;
        emit errorOccurred(msg);
        return builtinUrl;
    }

    auto* compiled = new QQmlComponent(m_engine, this);
    auto& component = *compiled;
    component.setData(read.rawBytes, overrideUrl);
    if (component.status() == QQmlComponent::Ready && !component.isError()) {
        m_cache.insert(slotName, { overrideUrl, true, compiled });
        return overrideUrl;
    }

    compiled->deleteLater();
    QString const errMsg = format_compile_error(slotName, component);
    std::cerr << "ravel-shell: " << errMsg.toStdString() << '\n';
    m_cache.insert(slotName, { builtinUrl, false });
    m_lastError = errMsg;
    emit errorOccurred(errMsg);
    return builtinUrl;
}

QQmlComponent* ChromeResolver::loadComponent(QString const& slotName)
{
    auto const url = resolveComponent(slotName);
    if (!m_engine || url.isEmpty())
        return nullptr;
    auto& item = m_cache[slotName];
    if (!item.compiled)
        item.compiled = new QQmlComponent(m_engine, url, QQmlComponent::PreferSynchronous, this);
    return item.compiled;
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
    // Keep components that are still in use by an unchanged Loader.
    for (QString const& slot : supported_slot_list()) {
        QByteArray const nextFp = readSlotFingerprint(slot);
        if (m_slotFingerprints.value(slot) != nextFp) {
            if (auto component = m_cache.take(slot).compiled)
                component->deleteLater();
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

    if (!m_allowCustomQml) {
        if (!QDir(m_overrideDir).entryList({ "*.qml" }, QDir::Files).isEmpty())
            std::cerr << "ravel-shell: Custom browser controls are turned off. Using built-in controls.\n";
        return;
    }
    QFileInfo const store(LocalTrustStore::path());
    if (store.isFile() && !store.isSymLink())
        m_watcher.addPath(store.absoluteFilePath());
    if (store.dir().exists())
        m_watcher.addPath(store.absolutePath());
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
