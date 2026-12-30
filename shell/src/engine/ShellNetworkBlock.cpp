#include "engine/ShellNetworkBlock.h"
#include "engine/FaviconPalette.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QQmlEngine>
#include <QStandardPaths>

namespace Ravel {
namespace {

class DeniedNetworkReply final : public QNetworkReply {
public:
    DeniedNetworkReply(QNetworkAccessManager::Operation operation, QNetworkRequest const& request, QObject* parent)
        : QNetworkReply(parent)
    {
        setOperation(operation);
        setRequest(request);
        setUrl(request.url());
        open(ReadOnly);
        setError(ContentAccessDenied, QStringLiteral("Blocked by Ravel"));
        setFinished(true);
        QMetaObject::invokeMethod(this, &QNetworkReply::finished, Qt::QueuedConnection);
    }

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return 0; }
    void abort() override { }
    qint64 readData(char*, qint64) override { return -1; }
};

bool allowedImage(QUrl const& url)
{
    constexpr qsizetype maxBytes = 256 * 1024;
    QString const data = url.toString(QUrl::FullyEncoded);
    if (data.startsWith(pngDataPrefix))
        return hasBoundedPngHeader(boundedImageBytes(data, pngDataPrefix, maxBytes), 8192);
    if (data.startsWith(QLatin1String("data:image/jpeg;base64,")))
        return boundedImageBytes(data, QLatin1String("data:image/jpeg;base64,"), maxBytes).startsWith("\xff\xd8\xff");
    auto const bytes = boundedImageBytes(data, QLatin1String("data:image/webp;base64,"), maxBytes);
    return bytes.size() >= 12 && bytes.startsWith("RIFF") && bytes.sliced(8, 4) == "WEBP";
}

QString allowedFile(QUrl const& url)
{
    auto const local = url.toLocalFile();
    if (!QDir::isAbsolutePath(local) || local.contains(QChar::Null) || local.split('/').contains(QStringLiteral("..")))
        return {};
    QFileInfo const file(local);
    QString const path = file.canonicalFilePath();
    if (path.isEmpty() || !file.isFile())
        return {};
    auto inside = [&](QFileInfo const& root) {
        auto const dir = root.canonicalFilePath();
        return !dir.isEmpty() && !root.isSymLink() && path.startsWith(dir + QLatin1Char('/'));
    };
    auto const config = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    if (!config.isEmpty() && inside(QFileInfo(config + QStringLiteral("/ravel/chrome"))))
        return path;
    QFileInfo const assets(QCoreApplication::applicationDirPath() + QStringLiteral("/../share/ravel"));
    if (inside(assets) && !assets.isWritable() && !file.isWritable())
        return path;
    return {};
}

class ShellNetworkAccessManager final : public QNetworkAccessManager {
public:
    using QNetworkAccessManager::QNetworkAccessManager;

    QNetworkReply* createRequest(Operation op, QNetworkRequest const& request, QIODevice* data) override
    {
        QUrl const url = request.url();
        if ((op == GetOperation || op == HeadOperation) && url.isValid() && url.authority().isEmpty()) {
            if ((url.scheme() == QStringLiteral("qrc") && url.path().startsWith('/'))
                || (url.scheme() == QStringLiteral("data") && allowedImage(url)))
                return QNetworkAccessManager::createRequest(op, request, data);
            if (url.isLocalFile()) {
                auto const path = allowedFile(url);
                if (!path.isEmpty())
                    return QNetworkAccessManager::createRequest(op, QNetworkRequest(QUrl::fromLocalFile(path)), data);
            }
        }
        return new DeniedNetworkReply(op, request, this);
    }
};

}

ShellNetworkBlockFactory::ShellNetworkBlockFactory(QQmlEngine* engine)
    : QObject(engine)
{
    if (engine)
        engine->addUrlInterceptor(this);
}

QUrl ShellNetworkBlockFactory::intercept(QUrl const& url, DataType type)
{
    // Qt Quick reads local images directly, bypassing createRequest(). Leave
    // module imports alone and apply the same policy to resolved asset URLs.
    if (type == UrlString && url.isLocalFile()) {
        auto const path = url.authority().isEmpty() ? allowedFile(url) : QString();
        return path.isEmpty() ? QUrl(QStringLiteral("denied:/asset")) : QUrl::fromLocalFile(path);
    }
    return url;
}

QNetworkAccessManager* ShellNetworkBlockFactory::create(QObject* parent)
{
    return new ShellNetworkAccessManager(parent);
}

}
