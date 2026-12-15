#pragma once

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
    static QString engineRev();
    static QString engineRevFull();
    static QString engineDate();
    static QString qtVersion();
    static QString builtWith();
    static QString releaseNotesUrl();
    static QString repositoryUrl();
    static QString websiteUrl();

    // Plain-text block for "Copy version info" and the bug report body. No paths, user or host names.
    Q_INVOKABLE static QString versionInfoText();
    Q_INVOKABLE static QString reportProblemUrl();
    // Sub-page text for each bundled open-source license (key: "ladybird", "qt", "inter", "lucide").
    Q_INVOKABLE static QString licenseText(QString const& key);
};

} // namespace Ravel
