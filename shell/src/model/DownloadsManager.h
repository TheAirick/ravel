#pragma once

#include <QEventLoopLocker>
#include <QObject>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>

namespace WebView {
class FileDownloaderObserver;
}

namespace Ravel {

struct DownloadItem {
    QString id;
    quint64 nativeId { 0 };
    bool hasNativeId { false };
    bool isPrivate { false };
    quint64 privateSessionId { 0 };
    QString filename;
    QString url;
    QString destinationPath;
    qint64 receivedBytes { 0 };
    qint64 totalBytes { -1 };
    double progress { 0.0 };
    QString state { QStringLiteral("downloading") }; // "downloading" | "completed" | "failed" | "cancelled"
    QString error;
    qint64 startedAtMs { 0 };
    bool untouched { true };
    // A private download that went on after its last Sandboxed tab closed (see syncDetachedDownloads).
    bool detached { false };
    // True for executables, scripts, desktop entries, active web files, or ELF/#! magic bytes (L4-113).
    bool isDangerous { false };

    QVariantMap toVariantMap() const;
};

// Real Downloads Manager wired to upstream Ladybird's WebView::FileDownloader
// and BottomStrip's untouched-downloads indicator + popover (RAV-35).
class DownloadsManager : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QVariantList items READ items NOTIFY downloadsChanged)
    Q_PROPERTY(int activeCount READ activeCount NOTIFY downloadsChanged)
    Q_PROPERTY(bool hasUntouched READ hasUntouched NOTIFY downloadsChanged)
    Q_PROPERTY(QString downloadsDirectory READ downloadsDirectory NOTIFY downloadsDirectoryChanged)
    // RAV-304: with only Mini Ravel open, closing it doesn't cut off a running download. Ravel goes on
    // without a window and ends by itself when the last download has finished or failed.
    Q_PROPERTY(bool finishBeforeRavelEnds MEMBER m_finishBeforeRavelEnds WRITE setFinishBeforeRavelEnds NOTIFY finishBeforeRavelEndsChanged)

public:
    // Leave safe headroom inside Linux NAME_MAX (255 bytes) for collision suffixes.
    static constexpr qsizetype kMaxSanitizedFilenameUtf8Bytes = 235;
    static constexpr int kProgressCoalesceIntervalMs = 100;
    static constexpr int kDetachedProgressIntervalMs = 500;

    explicit DownloadsManager(bool standaloneForTesting, QObject* parent = nullptr);
    ~DownloadsManager() override;

    static DownloadsManager* instance();
    static DownloadsManager* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    QVariantList items() const;
    int activeCount() const;
    bool hasUntouched() const;
    QString downloadsDirectory() const;
    void setFinishBeforeRavelEnds(bool finish);

    Q_INVOKABLE void attachToWebApplication();
    Q_INVOKABLE void detachFromWebApplication();

    Q_INVOKABLE void markAllTouched();
    Q_INVOKABLE bool openDownload(QString const& id);
    Q_INVOKABLE bool revealDownload(QString const& id);
    Q_INVOKABLE bool cancelDownload(QString const& id);
    Q_INVOKABLE void clearCompleted();

    enum class FileSafety {
        Safe,
        Dangerous,
        Inconclusive,
    };

    // Pure security & path helpers (thoroughly unit-tested).
    static QString sanitizeFilename(QString const& rawName);
    static QString resolveUniqueDestinationPath(
        QString const& directory,
        QString const& rawFilename,
        QSet<QString> const* reservedPaths = nullptr);
    static bool isPathInsideDirectory(QString const& filePath, QString const& directory);
    // Pure filename/extension check (never opens files relative to CWD; safe during in-progress updates).
    static bool isDangerousFilename(QString const& filenameOrPath);
    // Full non-blocking O_NOFOLLOW inspection distinguishing Safe, Dangerous, and Inconclusive (I/O/non-regular errors).
    static FileSafety classifyDownloadFile(QString const& filePath);
    // Fail-closed helper: true for both Dangerous and Inconclusive files.
    static bool isDangerousDownloadFile(QString const& filePath);

    // Resolves and reserves a unique in-flight destination path until the download settles.
    QString resolveDestinationForFilename(QString const& rawFilename);
    void releaseReservedPath(QString const& path);
    int reservedPathCountForTesting() const { return static_cast<int>(m_reservedPaths.size()); }

    // Sandboxed testing helpers (never touch live ~/Downloads in tests/verify).
    void setDownloadsDirectoryForTesting(QString const& dir);
    void setOpenUrlHandlerForTesting(std::function<bool(QString const&)> handler);
    QString upsertDownloadForTesting(
        QString const& id,
        QString const& filename,
        QString const& url,
        QString const& destinationPath,
        qint64 receivedBytes,
        qint64 totalBytes,
        QString const& state,
        QString const& error = QString());
    void clearForTesting();

    // Internal sync hooks invoked by the Ladybird FileDownloaderObserver bridge.
    void syncFromNativeDownload(
        quint64 nativeId,
        QString const& url,
        QString const& destinationPath,
        qint64 receivedBytes,
        qint64 totalBytes,
        double progress,
        QString const& state,
        QString const& error,
        qint64 startedAtMs, bool isPrivate = false, quint64 privateSessionId = 0);
    void removeNativeDownload(quint64 nativeId);
    // The engine finishes a Sandboxed download whose last tab closed, but stops reporting it like
    // the others ("detached"). It stays in the list, so it can still be watched and cancelled.
    void syncDetachedDownloads(bool stillDownloading);
    // "Clear Sandbox": those entries go too.
    void forgetDetachedDownloads();

signals:
    void downloadsChanged();
    void downloadsDirectoryChanged();
    void finishBeforeRavelEndsChanged();

private:
    int findIndexById(QString const& id) const;
    int findIndexByNativeId(quint64 nativeId) const;
    void emitDownloadsChangedImmediate();
    void scheduleCoalescedProgressEmit();
    void updateRavelKeeper();

    QVector<DownloadItem> m_items;
    QSet<QString> m_reservedPaths;
    QString m_downloadsDirOverride;
    std::function<bool(QString const&)> m_openUrlOverride;
    std::unique_ptr<WebView::FileDownloaderObserver> m_observer;
    QTimer m_progressEmitTimer;
    bool m_progressEmitPending { false };
    bool m_finishBeforeRavelEnds { false };
    // While it exists, Qt doesn't end Ravel when its last window closes; when it goes and no window is
    // open, Qt ends Ravel.
    std::optional<QEventLoopLocker> m_ravelKeeper;
    QSet<quint64> m_forgottenPrivateSessions;
    QTimer m_detachedTimer; // follows the progress of detached downloads, which nothing reports
};

}
