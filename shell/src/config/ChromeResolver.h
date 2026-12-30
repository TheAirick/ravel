#pragma once

#include <QByteArray>
#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QQmlComponent>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>

namespace Ravel {

// Tier-2 Custom QML Chrome resolver & hot-reload singleton (§6.2).
// Watches ~/.config/ravel/chrome/ for per-slot QML overrides, pre-validates
// each override synchronously with QQmlComponent before exposing it, and falls
// back cleanly to built-in qrc:/qt/qml/Ravel/Shell/components/<Slot>.qml with
// a user-facing error toast whenever an override fails to compile.
class ChromeResolver : public QObject {
    Q_OBJECT
    QML_NAMED_ELEMENT(Chrome)
    QML_SINGLETON

    Q_PROPERTY(int reloadGeneration READ reloadGeneration NOTIFY chromeReloaded)
    Q_PROPERTY(QString lastError READ lastError NOTIFY errorOccurred)
    Q_PROPERTY(QString overrideDir READ overrideDir CONSTANT)

public:
    explicit ChromeResolver(bool autoWatch, QObject* parent = nullptr);
    ~ChromeResolver() override = default;

    void setAllowCustomQml(bool);
    static ChromeResolver* instance();
    static ChromeResolver* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static QString defaultOverrideDir();
    static bool isSupportedSlot(QString const& slotName);

    void setQmlEngine(QQmlEngine* engine);
    void setOverrideDirForTesting(QString const& dir, bool watch = true);
    void setBuiltinBaseUrlForTesting(QUrl const& baseUrl);
    void resetForTesting();

    int reloadGeneration() const { return m_reloadGeneration; }
    QString lastError() const { return m_lastError; }
    QString overrideDir() const { return m_overrideDir; }

    Q_INVOKABLE QQmlComponent* loadComponent(QString const& slotName);
    Q_INVOKABLE QUrl resolveComponent(QString const& slotName);
    Q_INVOKABLE QUrl component(QString const& slotName) { return resolveComponent(slotName); }
    Q_INVOKABLE bool hasValidOverride(QString const& slotName);
    Q_INVOKABLE int slotGeneration(QString const& slotName) const;
    Q_INVOKABLE void reload();
    Q_INVOKABLE void clearError();

signals:
    void chromeReloaded();
    void errorOccurred(QString const& message);

private:
    QUrl builtinUrlForSlot(QString const& slotName) const;
    QString overridePathForSlot(QString const& slotName) const;
    QByteArray readSlotFingerprint(QString const& slotName) const;
    void clearCache();
    void scheduleReload();
    void updateWatchers();

    QPointer<QQmlEngine> m_engine;
    QString m_overrideDir;
    QUrl m_builtinBaseUrl { QStringLiteral("qrc:/qt/qml/Ravel/Shell/components/") };
    bool m_allowCustomQml { false };
    bool m_watchEnabled { false };
    QFileSystemWatcher m_watcher;
    QTimer m_debounceTimer;

    int m_reloadGeneration { 0 };
    QString m_lastError;

    struct CachedResolution {
        QUrl url;
        bool isOverride { false };
        QPointer<QQmlComponent> compiled {};
    };
    QHash<QString, CachedResolution> m_cache;
    QHash<QString, QByteArray> m_slotFingerprints;
    QHash<QString, int> m_slotGenerations;
};

}
