#include "engine/ShellNetworkBlock.h"

#include <QBuffer>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlError>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>

#include <iostream>
#include <memory>

namespace {

int failed = 0;
void check(bool ok, char const* name)
{
    if (!ok)
        ++failed;
    std::cout << (ok ? "PASS " : "FAIL ") << name << '\n';
}

void settle(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

bool request(QNetworkAccessManager& network, QUrl const& url, bool allowed)
{
    std::unique_ptr<QNetworkReply> reply(network.get(QNetworkRequest(url)));
    QEventLoop loop;
    bool finished = false;
    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, [&] {
        finished = true;
        loop.quit();
    });
    QTimer::singleShot(3000, &loop, &QEventLoop::quit);
    loop.exec();
    if (!finished || !reply->isFinished())
        return false;
    if (allowed)
        return reply->error() == QNetworkReply::NoError && !reply->readAll().isEmpty();
    return reply->error() == QNetworkReply::ContentAccessDenied && reply->isSequential()
        && reply->bytesAvailable() == 0 && reply->readAll().isEmpty();
}

void exerciseQml(QTcpServer& server, bool blocked)
{
    QQmlApplicationEngine engine;
    if (blocked)
        engine.setNetworkAccessManagerFactory(new Ravel::ShellNetworkBlockFactory(&engine));
    engine.setOutputWarningsToStandardError(false);
    int unexpected = 0;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&](QList<QQmlError> const& errors) {
        for (auto const& error : errors) {
            if (blocked && error.description().contains(QStringLiteral("Blocked by Ravel")))
                continue;
            std::cerr << error.toString().toStdString() << '\n';
            ++unexpected;
        }
    });
    int hits = 0;
    QByteArray requests;
    QFile png(QStringLiteral(":/icons/ravel-64.png"));
    if (!png.open(QFile::ReadOnly)) {
        check(false, "read bundled canary PNG");
        return;
    }
    auto const body = png.readAll();
    QObject::connect(&server, &QTcpServer::newConnection, &engine, [&] {
        ++hits;
        auto* socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, &engine, [&, socket] {
            requests += socket->readAll();
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nConnection: close\r\nContent-Length: "
                + QByteArray::number(body.size()) + "\r\n\r\n" + body);
            socket->disconnectFromHost();
        });
    });

    auto const base = QStringLiteral("http://127.0.0.1:%1/%2/").arg(server.serverPort()).arg(blocked ? "blocked" : "control");
    QQmlComponent component(&engine);
    component.setData(QStringLiteral(R"QML(
        import QtQuick
        Item {
            property string markup: '<img src="%1title"><b>HTML</b>'
            Image { id: direct; cache: false; source: "%1direct" }
            Text { textFormat: Text.AutoText; text: parent.markup }
            Text { id: literal; textFormat: Text.PlainText; text: '<img src="%1literal"><b>HTML</b>' }
            Text { id: reference; textFormat: Text.PlainText; text: "HTML" }
            Image { id: local; source: "qrc:/icons/ravel-64.png" }
            property bool ready: direct.status === Image.Ready
            property bool denied: direct.status === Image.Error
            property bool plain: literal.contentWidth > reference.contentWidth * 3
            property bool bundled: local.status === Image.Ready
        }
    )QML").arg(base).toUtf8(), QUrl(QStringLiteral("qrc:/NetworkTest.qml")));
    std::unique_ptr<QObject> item(component.create());
    if (!item) {
        std::cerr << component.errorString().toStdString();
        check(false, "instantiate QML controls");
        return;
    }
    settle(500);
    if (blocked) {
        check(item->property("denied").toBool() && hits == 0 && requests.isEmpty(),
            "QML Image and AutoText sent zero TCP connections");
        check(item->property("bundled").toBool(), "bundled icon rendered");
        check(item->property("plain").toBool(), "PlainText lays out the literal tags");
    } else {
        check(item->property("ready").toBool() && requests.contains("/control/direct")
                && requests.contains("/control/title") && !requests.contains("/control/literal"),
            "control sees both requests without the factory and none from PlainText");
    }
    check(unexpected == 0, "no unexpected QML warnings");
}

}

int main(int argc, char** argv)
{
    QTemporaryDir profile;
    if (!profile.isValid())
        return 1;
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("XDG_CONFIG_HOME", profile.path().toUtf8());
    QGuiApplication app(argc, argv);
    if (argc == 3 && QByteArray(argv[1]) == "--installed") {
        Ravel::ShellNetworkBlockFactory factory;
        std::unique_ptr<QNetworkAccessManager> manager(factory.create(nullptr));
        return request(*manager, QUrl::fromLocalFile(QString::fromLocal8Bit(argv[2])), true) ? 0 : 1;
    }
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost))
        return 1;
    exerciseQml(server, false);
    exerciseQml(server, true);

    Ravel::ShellNetworkBlockFactory factory;
    std::unique_ptr<QNetworkAccessManager> network(factory.create(nullptr));
    auto const chrome = profile.filePath(QStringLiteral("ravel/chrome"));
    auto const icon = chrome + QStringLiteral("/icon.png");
    auto const outside = profile.filePath(QStringLiteral("ravel/chrome-other.png"));
    auto const link = chrome + QStringLiteral("/link.png");
    auto const resource = QStringLiteral(":/icons/ravel-64.png");
    if (!QDir().mkpath(chrome) || !QFile::copy(resource, icon) || !QFile::copy(resource, outside)
        || !QFile::link(outside, link))
        return 1;
    auto const assets = profile.filePath(QStringLiteral("share/ravel"));
    auto const bin = profile.filePath(QStringLiteral("bin"));
    auto const exe = bin + QStringLiteral("/shell");
    auto const asset = assets + QStringLiteral("/icon.png");
    if (!QDir().mkpath(assets) || !QDir().mkpath(bin) || !QFile::copy(app.applicationFilePath(), exe)
        || !QFile::copy(resource, asset) || !QFile::setPermissions(assets, QFile::ReadOwner | QFile::ExeOwner))
        return 1;
    check(QProcess::execute(exe, { QStringLiteral("--installed"), asset }) == 0, "read-only installed asset");
    QFile::setPermissions(assets, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    check(request(*network, QUrl(QStringLiteral("qrc:/icons/ravel-64.png")), true), "qrc assets");
    check(request(*network, QUrl::fromLocalFile(icon), true), "local chrome icon");
    check(request(*network, QUrl::fromLocalFile(link), false), "symlink escape denied");
    {
        QQmlApplicationEngine engine;
        engine.setNetworkAccessManagerFactory(new Ravel::ShellNetworkBlockFactory(&engine));
        engine.setOutputWarningsToStandardError(false);
        QQmlComponent image(&engine);
        image.setData("import QtQuick\nImage { cache: false; property bool ready: status === Image.Ready; property bool denied: status === Image.Error }",
            QUrl(QStringLiteral("qrc:/FileTest.qml")));
        std::unique_ptr<QObject> item(image.create());
        if (!item)
            return 1;
        item->setProperty("source", QUrl::fromLocalFile(icon));
        settle(100);
        check(item->property("ready").toBool(), "QML Image reads a local chrome PNG");
        item->setProperty("source", QUrl::fromLocalFile(link));
        settle(100);
        check(item->property("denied").toBool(), "QML Image rejects local symlink escape");
        item->setProperty("source", QUrl(QStringLiteral("data:image/svg+xml;base64,PHN2Zy8+")));
        settle(100);
        check(item->property("denied").toBool(), "QML Image rejects inline SVG");
    }
    check(request(*network, QUrl::fromLocalFile(chrome + QStringLiteral("/../chrome-other.png")), false),
        "traversal denied");
    QFile png(icon);
    if (!png.open(QFile::ReadOnly))
        return 1;
    auto const bytes = png.readAll();
    auto const data = [](QByteArray const& raw) {
        return QUrl(QStringLiteral("data:image/png;base64,") + QString::fromLatin1(raw.toBase64()));
    };
    check(request(*network, data(bytes), true), "bounded PNG");
    QByteArray jpeg;
    QBuffer buffer(&jpeg);
    buffer.open(QIODevice::WriteOnly);
    check(QImage(icon).save(&buffer, "JPEG")
            && request(*network, QUrl(QStringLiteral("data:image/jpeg;base64,") + QString::fromLatin1(jpeg.toBase64())), true),
        "bounded JPEG");
    check(request(*network, QUrl(QStringLiteral("data:image/webp;base64,UklGRiIAAABXRUJQVlA4IBYAAAAwAQCdASoBAAEADsD+JaQAA3AAAAAA")), true),
        "bounded WebP");
    check(request(*network, data(bytes + QByteArray(256 * 1024 - bytes.size(), '\0')), true), "256 KiB boundary");
    check(request(*network, data(bytes + QByteArray(256 * 1024 + 1 - bytes.size(), '\0')), false), "oversize denied");
    for (auto const* denied : { "file:///etc/passwd", "file://localhost/etc/hosts", "https://example.invalid/",
             "ftp://example.invalid", "ws://example.invalid", "wss://example.invalid", "unknown:thing",
             "data:image/svg+xml;base64,PHN2Zy8+", "data:image/png;base64,PHN2Zy8+", "data:image/png;base64,!!!!" })
        check(request(*network, QUrl(QString::fromLatin1(denied)), false), denied);
    std::cout << "network checks complete, failures=" << failed << '\n';
    return failed ? 1 : 0;
}
