#pragma once

#include <QDateTime>
#include <QLocale>
#include <QObject>
#include <QQmlEngine>
#include <QString>

namespace Ravel {

// RAV-51 §7: read-only build facts for Settings → About. Nothing here touches the network.
class BuildInfo : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QString version READ version CONSTANT)
    Q_PROPERTY(QString channel READ channel CONSTANT)
    Q_PROPERTY(QDateTime buildDate READ buildDate CONSTANT)
    Q_PROPERTY(qint64 buildTimestamp READ buildTimestamp CONSTANT)
    Q_PROPERTY(QString buildDateText READ buildDateText CONSTANT)
    Q_PROPERTY(QString buildRev READ buildRev CONSTANT)
    Q_PROPERTY(QString versionLine READ versionLine CONSTANT)
    Q_PROPERTY(QString engineRev READ engineRev CONSTANT)
    Q_PROPERTY(QString engineRevFull READ engineRevFull CONSTANT)
    Q_PROPERTY(QString engineDate READ engineDate CONSTANT)
    Q_PROPERTY(QString qtVersion READ qtVersion CONSTANT)
    Q_PROPERTY(QString builtWith READ builtWith CONSTANT)
    Q_PROPERTY(QString releaseNotesUrl READ releaseNotesUrl CONSTANT)
    Q_PROPERTY(QString repositoryUrl READ repositoryUrl CONSTANT)
    Q_PROPERTY(QString websiteUrl READ websiteUrl CONSTANT)

public:
    explicit BuildInfo(bool standalone, QObject* parent = nullptr);

    static BuildInfo* instance();
    static BuildInfo* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static QString version();
    static QString channel();
    static QDateTime buildDate();
    static qint64 buildTimestamp();
    static QString buildDateText();
    static QString buildDateIso();
    static QString buildRev();
    static QString versionLine();
    static QString cliVersion();
    static void initFromEnvironment();
    void setPresentationGpu(quint32 vendor, quint32 device);
    static void resetRuntimeBuildInfoForTesting();
    static QString sanitizeBuildVersion(QString const& raw);
    static QString sanitizeBuildRev(QString const& raw);
    static QString engineRev();
    static QString engineRevFull();
    static QString engineDate();
    static QString qtVersion();
    static QString builtWith();
    // The release notes page on our website, at the running build (RAV-261).
    static QString releaseNotesUrl();
    // The same page for any version: at that build for exactly "X.Y.Z-nightly.N" (as in CHANGELOG.md),
    // at the top for everything else ("+dev" test builds, plain versions, unknown text).
    static QString releaseNotesUrlForVersion(QString const& version);
    static QString repositoryUrl();
    static QString websiteUrl();

    static qint64 parseBuildTimestamp(QString const& raw);
    static QString formatBuildDate(qint64 epochSeconds, QLocale const& locale = QLocale());
    static QString formatDisplayVersion(QString const& version);
    static QString formatVersionLine(QString const& version, qint64 epochSeconds, QLocale const& locale = QLocale());
    static QString formatVersionInfoHeader(QString const& version, QString const& channel, qint64 epochSeconds, QString const& buildRev);
    static QString formatCliVersion(QString const& version, qint64 epochSeconds, QString const& buildRev);

    // Plain-text block for "Copy version info" and the bug report body. No paths, user or host names.
    Q_INVOKABLE static QString versionInfoText();
    Q_INVOKABLE static QString reportProblemUrl(QString const& crashId = QString(), bool crashed = false);
    // Sub-page text for each bundled open-source license (key: "ladybird", "qt", "inter", "lucide").
    Q_INVOKABLE static QString licenseText(QString const& key);

private:
    static QString systemDetails(bool forReport);
    QString m_gpuModel;
};

} // namespace Ravel
