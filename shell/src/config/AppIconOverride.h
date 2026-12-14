#pragma once

#include <QByteArray>
#include <QString>

namespace Ravel {

struct AppIconPayloads {
    QByteArray png64;
    QByteArray png128;
    QByteArray png256;
    QByteArray png512;
};

struct AppIconOverrideRequest {
    QString variant { QStringLiteral("carbon") };
    bool desktopEnabled { true };
    bool writesAllowed { true };
    QString dataHome;
    QString stateHome;
    QString installedIconsDir;
    AppIconPayloads payloads;
};

struct AppIconOverrideResult {
    QString status { QStringLiteral("default") };
    QString errorReason;
    QString iconsDisplayDir;
    bool didMutate { false };

    QString statusText() const;
};

class AppIconOverride {
public:
    static QString resolveXdgDataHome();
    static QString resolveXdgStateHome();
    static bool isFlatpakEnvironment();
    static bool isPathUnderTempSandbox(QString const& path);

    static QByteArray scalePngTo128(QByteArray const& png256);
    static QByteArray buildSvgWrapper(QByteArray const& png256);
    static QString sha256Hex(QByteArray const& data);

    static AppIconOverrideResult reconcile(AppIconOverrideRequest const& request);
};

}
