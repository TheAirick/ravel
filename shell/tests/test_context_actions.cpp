#include "actions/ContextActionParser.h"
#include "actions/ContextActionsManager.h"
#include "config/HostEnvironment.h"
#include "config/RavelConfig.h"
#include "engine/EmbeddedMetadata.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QThread>
#if defined(RAVEL_HAS_QT_DBUS)
#    include <QDBusConnection>
#    include <QDBusMessage>
#    include <QDBusObjectPath>
#    include <QDBusUnixFileDescriptor>
#    include <QDBusVirtualObject>
#    include <QMutex>
#    include <QProcess>
#endif
#include <QStandardPaths>
#include <QTemporaryDir>

#include <atomic>
#include <cstring>
#include <functional>
#include <iostream>
#include <spawn.h>
#include <sstream>
#include <string>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <utility>

using Ravel::ContextAction;
using Ravel::ContextActionParser;
using Ravel::ContextActionPayload;
using Ravel::ContextActionsManager;
using Ravel::EmbeddedMetadata;
using Ravel::RavelConfig;
namespace HostEnvironment = Ravel::HostEnvironment;

namespace {

int g_failures = 0;
int g_skipped = 0;

void expect(bool cond, QString const& msg)
{
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << "\n";
        ++g_failures;
    }
}

bool writeTextFile(QString const& path, QByteArray const& bytes, bool executable = false)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    bool const ok = f.write(bytes) == bytes.size() && f.flush();
    f.close();
    if (ok && executable)
        ::chmod(QFile::encodeName(path).constData(), 0755);
    return ok;
}

QByteArray readRawFile(QString const& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

bool waitUntil(std::function<bool()> const& pred, int timeoutMs = 4000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (pred())
            return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        ::usleep(5000);
    }
    return pred();
}

void testTomlParsingSingleAndMulti()
{
    QString const singleToml = QStringLiteral(
        "# Single action file\n"
        "id = \"send-to-mpv\"\n"
        "label = \"Play in mpv\"\n"
        "scopes = [\"link\", \"video\", \"page\"]\n"
        "domains = [\"youtube.com\", \"*.youtu.be\"]\n"
        "command = [\n"
        "    \"mpv\",\n"
        "    \"--no-terminal\",\n"
        "    \"{target_url}\",\n"
        "]\n"
        "stdin_json = true\n"
        "enabled = true\n");

    auto parsed = ContextActionParser::parseToml(singleToml, QStringLiteral("/tmp/send-to-mpv.toml"));
    expect(parsed.errors.isEmpty(), QStringLiteral("single TOML parses with 0 errors"));
    expect(parsed.actions.size() == 1, QStringLiteral("single TOML yields 1 action"));
    if (parsed.actions.size() == 1) {
        auto const& a = parsed.actions.first();
        expect(a.id == QStringLiteral("send-to-mpv"), QStringLiteral("parsed id"));
        expect(a.label == QStringLiteral("Play in mpv"), QStringLiteral("parsed label"));
        expect(a.kind == QStringLiteral("command"), QStringLiteral("parsed kind command"));
        expect(a.scopes == QStringList({ QStringLiteral("link"), QStringLiteral("video"), QStringLiteral("page") }),
            QStringLiteral("parsed scopes"));
        expect(a.domains == QStringList({ QStringLiteral("youtube.com"), QStringLiteral("*.youtu.be") }),
            QStringLiteral("parsed domains"));
        expect(a.command == QStringList({ QStringLiteral("mpv"), QStringLiteral("--no-terminal"), QStringLiteral("{target_url}") }),
            QStringLiteral("parsed multiline command argv"));
        expect(a.stdinJson, QStringLiteral("parsed stdin_json true"));
        expect(a.enabled, QStringLiteral("parsed enabled true"));
    }

    QString const multiToml = QStringLiteral(
        "[[action]]\n"
        "id = \"clip-org\"\n"
        "label = \"Copy Org Link\"\n"
        "kind = \"clipboard\"\n"
        "scopes = [\"page\", \"link\"]\n"
        "template = \"[[{target_url}][{title}]]\"\n"
        "\n"
        "[[action]]\n"
        "id = \"sock-hermes\"\n"
        "label = \"Send to Hermes\"\n"
        "scopes = [\"page\", \"selection\"]\n"
        "socket = \"/tmp/hermes.sock\"\n");

    auto multi = ContextActionParser::parseToml(multiToml, QStringLiteral("/tmp/multi.toml"));
    expect(multi.errors.isEmpty(), QStringLiteral("multi [[action]] TOML parses with 0 errors"));
    expect(multi.actions.size() == 2, QStringLiteral("multi [[action]] yields 2 actions"));
    if (multi.actions.size() == 2) {
        expect(multi.actions[0].kind == QStringLiteral("clipboard"), QStringLiteral("first multi action is clipboard"));
        expect(multi.actions[0].clipboardTemplate == QStringLiteral("[[{target_url}][{title}]]"),
            QStringLiteral("first multi template preserved"));
        expect(multi.actions[1].kind == QStringLiteral("socket"), QStringLiteral("second multi action inferred socket kind"));
        expect(multi.actions[1].socketPath == QStringLiteral("/tmp/hermes.sock"), QStringLiteral("socket path preserved"));
    }

    // Malformed action rejected cleanly without crashing
    auto bad = ContextActionParser::parseToml(
        QStringLiteral("id = \"bad\"\nlabel = \"Bad\"\nscopes = [\"bogus\"]\ncommand = [\"echo\"]\n"));
    expect(!bad.errors.isEmpty(), QStringLiteral("unknown scope produces error"));
    expect(bad.actions.isEmpty(), QStringLiteral("invalid action rejected"));
}

void testScopeDomainAndInternalPageFiltering()
{
    ContextAction ytAction;
    ytAction.id = QStringLiteral("yt");
    ytAction.label = QStringLiteral("YT");
    ytAction.scopes = { QStringLiteral("link"), QStringLiteral("video") };
    ytAction.domains = { QStringLiteral("youtube.com"), QStringLiteral("*.youtu.be") };
    ytAction.command = { QStringLiteral("mpv"), QStringLiteral("{target_url}") };

    ContextActionPayload p;
    p.url = QStringLiteral("https://news.ycombinator.com/item?id=1");
    p.linkUrl = QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ");
    p.scopes = { QStringLiteral("link"), QStringLiteral("page") };
    expect(ContextActionParser::matchesContext(ytAction, p), QStringLiteral("matches subdomain www.youtube.com link"));

    p.linkUrl = QStringLiteral("https://evil-youtube.com/watch?v=1");
    expect(!ContextActionParser::matchesContext(ytAction, p), QStringLiteral("rejects partial suffix evil-youtube.com"));

    p.linkUrl = QStringLiteral("https://m.youtu.be/abc");
    expect(ContextActionParser::matchesContext(ytAction, p), QStringLiteral("matches wildcard *.youtu.be"));

    // Multi-scope linked image
    ContextAction imgAction;
    imgAction.id = QStringLiteral("img");
    imgAction.label = QStringLiteral("Img");
    imgAction.scopes = { QStringLiteral("image") };
    imgAction.command = { QStringLiteral("echo"), QStringLiteral("{image_url}") };

    ContextActionPayload imgPayload;
    imgPayload.url = QStringLiteral("https://example.com/gallery");
    imgPayload.linkUrl = QStringLiteral("https://example.com/full");
    imgPayload.imageUrl = QStringLiteral("https://example.com/pic.png");
    imgPayload.scopes = { QStringLiteral("link"), QStringLiteral("image"), QStringLiteral("page") };
    expect(ContextActionParser::matchesContext(imgAction, imgPayload), QStringLiteral("matches linked image scope"));

    // Internal pages like ravel://settings NEVER match external web context actions
    ContextAction pageAction;
    pageAction.id = QStringLiteral("any-page");
    pageAction.label = QStringLiteral("Any Page");
    pageAction.scopes = { QStringLiteral("page") };
    pageAction.command = { QStringLiteral("echo"), QStringLiteral("{url}") };

    for (QString const& blocked : {
             QStringLiteral("ravel://settings"),
             QStringLiteral("about:blank"),
             QStringLiteral("file:///etc/passwd"),
             QStringLiteral("javascript:alert(1)"),
             QStringLiteral("data:text/html,hi"),
         }) {
        ContextActionPayload bp;
        bp.url = blocked;
        bp.scopes = { QStringLiteral("page") };
        expect(!ContextActionParser::matchesContext(pageAction, bp),
            QStringLiteral("blocks internal/non-http page URL: %1").arg(blocked));
    }
}

void testUrlValidationAndJsonSizeCap()
{
    ContextActionPayload evil;
    evil.url = QStringLiteral("https://example.com/page");
    evil.linkUrl = QStringLiteral("file:///etc/passwd");
    evil.title = QStringLiteral("Hello\r\n\t\x07World");
    evil.space = QStringLiteral("Work");
    evil.scopes = { QStringLiteral("link"), QStringLiteral("page") };

    QStringList argv;
    QString err;
    bool const okFile = ContextActionParser::expandArgvTemplate(
        { QStringLiteral("/bin/echo"), QStringLiteral("{link_url}") },
        evil,
        { QStringLiteral("link") },
        argv,
        err);
    expect(!okFile, QStringLiteral("rejects file:// URL in {link_url}"));

    evil.linkUrl = QStringLiteral("javascript:alert(1)");
    bool const okJs = ContextActionParser::expandArgvTemplate(
        { QStringLiteral("/bin/echo"), QStringLiteral("{link_url}") },
        evil,
        { QStringLiteral("link") },
        argv,
        err);
    expect(!okJs, QStringLiteral("rejects javascript: URL in {link_url}"));

    evil.linkUrl = QStringLiteral("https://example.com/a\nb");
    bool const okCtrl = ContextActionParser::expandArgvTemplate(
        { QStringLiteral("/bin/echo"), QStringLiteral("{link_url}") },
        evil,
        { QStringLiteral("link") },
        argv,
        err);
    expect(!okCtrl, QStringLiteral("rejects control char in URL"));

    // Control chars stripped from title, and placeholder rejected in argv[0]
    bool const okArg0 = ContextActionParser::expandArgvTemplate(
        { QStringLiteral("{title}") },
        evil,
        { QStringLiteral("page") },
        argv,
        err);
    expect(!okArg0, QStringLiteral("rejects placeholder in argv[0]"));

    evil.linkUrl = QStringLiteral("https://example.com/clean");
    bool const okClean = ContextActionParser::expandArgvTemplate(
        { QStringLiteral("/bin/echo"), QStringLiteral("{title}"), QStringLiteral("{link_url}") },
        evil,
        { QStringLiteral("link") },
        argv,
        err);
    expect(okClean && argv.size() == 3, QStringLiteral("expands clean argv"));
    expect(argv.at(1) == QStringLiteral("Hello World"), QStringLiteral("control chars stripped from title"));
    expect(argv.at(2) == QStringLiteral("https://example.com/clean"), QStringLiteral("clean link_url expanded"));

    // JSON payload size strictly capped <= 256 KiB and valid JSON even with huge page_markdown
    ContextActionPayload huge;
    huge.url = QStringLiteral("https://example.com/big");
    huge.title = QStringLiteral("Huge");
    huge.pageMarkdown = QString(400000, QLatin1Char('A'));
    QByteArray const capped = ContextActionParser::buildJsonPayload(huge, ContextActionParser::kMaxStdinJsonBytes);
    expect(capped.size() <= ContextActionParser::kMaxStdinJsonBytes,
        QStringLiteral("JSON payload capped <= 256 KiB (got %1)").arg(capped.size()));
    QJsonParseError jerr {};
    auto const doc = QJsonDocument::fromJson(capped, &jerr);
    expect(jerr.error == QJsonParseError::NoError && doc.isObject(),
        QStringLiteral("capped JSON payload remains valid JSON"));

    // Non-http URLs stripped from JSON payload
    huge.linkUrl = QStringLiteral("file:///etc/shadow");
    huge.pageMarkdown = QStringLiteral("# Hello");
    QJsonObject const obj = QJsonDocument::fromJson(ContextActionParser::buildJsonPayload(huge)).object();
    expect(obj.value(QStringLiteral("link_url")).toString().isEmpty(),
        QStringLiteral("file:// link_url scrubbed from JSON payload"));

    // Post-serialization size cap strictly rejects payloads that still exceed maxBytes after text truncation
    ContextActionPayload oversizedUrl;
    oversizedUrl.url = QStringLiteral("https://example.com/") + QString(20000, QLatin1Char('u'));
    oversizedUrl.title = QStringLiteral("Long URL");
    QByteArray const tooBigSock = ContextActionParser::buildJsonPayload(oversizedUrl, ContextActionParser::kMaxSocketJsonBytes);
    expect(tooBigSock.isEmpty(),
        QStringLiteral("buildJsonPayload returns empty when serialized JSON still exceeds 16 KiB socket cap"));

    // Option-injection guard: leading '-' from untrusted page text blocked unless preceded by '--' or flag prefix
    ContextActionPayload flagTitle;
    flagTitle.url = QStringLiteral("https://example.com/page");
    flagTitle.title = QStringLiteral("--exec=evil");
    flagTitle.scopes = { QStringLiteral("page") };
    bool const okBareFlag = ContextActionParser::expandArgvTemplate(
        { QStringLiteral("/bin/echo"), QStringLiteral("{title}") },
        flagTitle,
        { QStringLiteral("page") },
        argv,
        err);
    expect(!okBareFlag, QStringLiteral("blocks leading '-' option injection in bare {title} arg"));

    bool const okAfterDoubleDash = ContextActionParser::expandArgvTemplate(
        { QStringLiteral("/bin/echo"), QStringLiteral("--"), QStringLiteral("{title}") },
        flagTitle,
        { QStringLiteral("page") },
        argv,
        err);
    expect(okAfterDoubleDash && argv.size() == 3 && argv.at(2) == QStringLiteral("--exec=evil"),
        QStringLiteral("allows leading '-' text after explicit '--' option terminator"));

    bool const okPrefixed = ContextActionParser::expandArgvTemplate(
        { QStringLiteral("/bin/echo"), QStringLiteral("--title={title}") },
        flagTitle,
        { QStringLiteral("page") },
        argv,
        err);
    expect(okPrefixed && argv.size() == 2 && argv.at(1) == QStringLiteral("--title=--exec=evil"),
        QStringLiteral("allows leading '-' text inside explicit --flag={title} prefix"));
}

void testFifoAndSizeLimitsAndHotReload()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid"));

    QString const actionsDir = tmp.filePath(QStringLiteral("actions"));
    QDir().mkpath(actionsDir);

    // 1. FIFO in actions/ must NEVER block
    QString const fifoPath = actionsDir + QStringLiteral("/evil.toml");
    expect(::mkfifo(QFile::encodeName(fifoPath).constData(), 0600) == 0, QStringLiteral("created test FIFO"));

    // 2. Oversized (> 64 KiB) TOML file rejected
    QString const bigPath = actionsDir + QStringLiteral("/huge.toml");
    QByteArray bigContent = "id = \"huge\"\nlabel = \"Huge\"\ncommand = [\"echo\"]\n# ";
    bigContent.append(QByteArray(ContextActionParser::kMaxActionFileBytes + 1024, 'x'));
    expect(writeTextFile(bigPath, bigContent), QStringLiteral("wrote oversized TOML"));

    // 3. Valid custom action file
    QString const goodPath = actionsDir + QStringLiteral("/good.toml");
    expect(writeTextFile(goodPath,
               "id = \"custom-good\"\n"
               "label = \"Custom Good\"\n"
               "scopes = [\"page\"]\n"
               "command = [\"/bin/true\"]\n"),
        QStringLiteral("wrote valid TOML"));

    ContextActionsManager mgr(nullptr);
    QElapsedTimer loadTimer;
    loadTimer.start();
    mgr.setActionsDirForTesting(actionsDir, true);
    mgr.setSearchPathsForTesting({});
    expect(loadTimer.elapsed() < 2000, QStringLiteral("FIFO did not block loader"));
    expect(mgr.customActions().size() == 1, QStringLiteral("loaded exactly 1 valid custom action"));
    expect(mgr.loadErrors().size() >= 2, QStringLiteral("recorded errors for FIFO and oversized file"));

    // 4. Hot-reload via QFileSystemWatcher when adding a new .toml file
    QString const addedPath = actionsDir + QStringLiteral("/second.toml");
    expect(writeTextFile(addedPath,
               "id = \"custom-second\"\n"
               "label = \"Custom Second\"\n"
               "scopes = [\"page\"]\n"
               "command = [\"/bin/true\"]\n"),
        QStringLiteral("wrote second TOML for hot-reload"));

    bool const hotReloaded = waitUntil([&]() { return mgr.customActions().size() == 2; }, 2500);
    expect(hotReloaded, QStringLiteral("QFileSystemWatcher hot-reloaded newly added action file"));

    mgr.clearTestingOverrides();
}

void testArgvNonShellInjectionAndStdinJsonDelivery()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid"));

    QString const actionsDir = tmp.filePath(QStringLiteral("actions"));
    QString const binDir = tmp.filePath(QStringLiteral("bin"));
    QDir().mkpath(actionsDir);
    QDir().mkpath(binDir);

    QString const outArgvPath = tmp.filePath(QStringLiteral("argv.txt"));
    QString const outStdinPath = tmp.filePath(QStringLiteral("stdin.json"));
    QString const pwnMarkerPath = tmp.filePath(QStringLiteral("pwned_marker"));

    // Stub executable using /usr/bin/env sh (executable script itself) that records raw argv and stdin
    QString const stubPath = binDir + QStringLiteral("/capture-action");
    QByteArray const stubScript = QStringLiteral(
        "#!/bin/sh\n"
        "printf '%s\\n' \"$@\" > \"%1\"\n"
        "cat > \"%2\"\n")
                                      .arg(outArgvPath, outStdinPath)
                                      .toUtf8();
    expect(writeTextFile(stubPath, stubScript, true), QStringLiteral("wrote capture-action stub"));

    // Also create fake mpv / yt-dlp / runic in binDir to test distro-agnostic auto-detected built-ins
    expect(writeTextFile(binDir + QStringLiteral("/mpv"), "#!/bin/sh\nexit 0\n", true), QStringLiteral("wrote fake mpv"));
    expect(writeTextFile(binDir + QStringLiteral("/yt-dlp"), "#!/bin/sh\nexit 0\n", true), QStringLiteral("wrote fake yt-dlp"));
    expect(writeTextFile(binDir + QStringLiteral("/runic"), "#!/bin/sh\ncat > /dev/null\n", true), QStringLiteral("wrote fake runic"));
    // Fast-exit stub that exits 0 immediately without reading stdin (tests >128 KiB SIGPIPE safety!)
    expect(writeTextFile(binDir + QStringLiteral("/fast-exit"), "#!/bin/sh\nexit 0\n", true), QStringLiteral("wrote fast-exit stub"));

    QString const toml = QStringLiteral(
        "[[action]]\n"
        "id = \"capture-json\"\n"
        "label = \"Capture JSON\"\n"
        "scopes = [\"page\", \"link\"]\n"
        "command = [\"capture-action\", \"--title\", \"{title}\", \"--url\", \"{target_url}\"]\n"
        "stdin_json = true\n"
        "\n"
        "[[action]]\n"
        "id = \"sigpipe-probe\"\n"
        "label = \"Fast Exit Probe\"\n"
        "scopes = [\"page\"]\n"
        "command = [\"fast-exit\"]\n"
        "stdin_json = true\n");
    expect(writeTextFile(actionsDir + QStringLiteral("/capture.toml"), toml.toUtf8()), QStringLiteral("wrote capture.toml"));

    ContextActionsManager mgr(nullptr);
    mgr.setActionsDirForTesting(actionsDir, false);
    mgr.setSearchPathsForTesting({ binDir });

    // Verify distro-agnostic auto-detected built-ins (mpv & yt-dlp with Download working dir; zero RunicOS hardcoding!)
    bool sawMpv = false;
    bool sawYtDlp = false;
    bool ytDlpHasWorkDir = false;
    bool sawRunicBuiltin = false;
    for (QVariant const& item : mgr.builtinActions()) {
        QVariantMap const m = item.toMap();
        QString const id = m.value(QStringLiteral("id")).toString();
        if (id == QStringLiteral("builtin:play-mpv"))
            sawMpv = true;
        if (id == QStringLiteral("builtin:download-yt-dlp")) {
            sawYtDlp = true;
            ytDlpHasWorkDir = !m.value(QStringLiteral("workingDirectory")).toString().isEmpty();
        }
        if (id == QStringLiteral("builtin:send-runic-library"))
            sawRunicBuiltin = true;
    }
    expect(sawMpv, QStringLiteral("auto-detected builtin:play-mpv when mpv on PATH"));
    expect(sawYtDlp && ytDlpHasWorkDir, QStringLiteral("auto-detected builtin:download-yt-dlp with Download workingDirectory"));
    expect(!sawRunicBuiltin, QStringLiteral("core built-ins stay strictly distro-agnostic (no hardcoded RunicOS action)"));

    // Verify actionNeedsJsonPayload / actionNeedsDomExtraction gating (zero extra JS on plain URL / clipboard / builtin actions)
    expect(mgr.actionNeedsJsonPayload(QStringLiteral("capture-json")),
        QStringLiteral("actionNeedsJsonPayload is true for stdin_json=true command"));
    expect(mgr.actionNeedsDomExtraction(QStringLiteral("capture-json")),
        QStringLiteral("actionNeedsDomExtraction is true for stdin_json=true command"));
    expect(!mgr.actionNeedsJsonPayload(QStringLiteral("builtin:play-mpv")),
        QStringLiteral("actionNeedsJsonPayload is false for builtin:play-mpv"));
    expect(!mgr.actionNeedsDomExtraction(QStringLiteral("builtin:play-mpv")),
        QStringLiteral("actionNeedsDomExtraction is false for builtin:play-mpv (zero JS work)"));
    expect(!mgr.actionNeedsJsonPayload(QStringLiteral("builtin:download-yt-dlp")),
        QStringLiteral("actionNeedsJsonPayload is false for builtin:download-yt-dlp"));
    expect(!mgr.actionNeedsDomExtraction(QStringLiteral("builtin:download-yt-dlp")),
        QStringLiteral("actionNeedsDomExtraction is false for builtin:download-yt-dlp (zero JS work)"));
    expect(!mgr.actionNeedsJsonPayload(QStringLiteral("builtin:copy-markdown-link")),
        QStringLiteral("actionNeedsJsonPayload is false for clipboard action"));
    expect(!mgr.actionNeedsJsonPayload(QStringLiteral("builtin:copy-selection-markdown")),
        QStringLiteral("actionNeedsJsonPayload is false for selection clipboard action"));

    // Malicious shell metacharacters in title & URL — MUST NOT execute shell commands!
    QString const evilTitle = QStringLiteral("Docs $(touch %1) `touch %1` ; touch %1 | cat").arg(pwnMarkerPath);
    QString const evilUrl = QStringLiteral("https://example.com/path?a=1&b=$(touch_%1)").arg(pwnMarkerPath);

    bool succeeded = false;
    QString toastOut;
    QObject::connect(&mgr, &ContextActionsManager::actionSucceeded,
        [&](QString const& id, QString const&, QString const& toast) {
            if (id == QStringLiteral("capture-json")) {
                succeeded = true;
                toastOut = toast;
            }
        });

    QVariantMap payload;
    payload.insert(QStringLiteral("url"), QStringLiteral("https://example.com/article"));
    payload.insert(QStringLiteral("title"), evilTitle);
    payload.insert(QStringLiteral("link_url"), evilUrl);
    payload.insert(QStringLiteral("link_text"), QStringLiteral("Read More"));
    payload.insert(QStringLiteral("selection_text"), QStringLiteral("Selected text"));
    payload.insert(QStringLiteral("selection_markdown"), QStringLiteral("**Selected** text"));
    payload.insert(QStringLiteral("page_markdown"), QStringLiteral("# Heading\n\nBody paragraph"));
    payload.insert(QStringLiteral("image_url"), QStringLiteral("https://example.com/img.png"));
    payload.insert(QStringLiteral("media_url"), QStringLiteral("https://example.com/vid.mp4"));
    payload.insert(QStringLiteral("space"), QStringLiteral("Research"));
    payload.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("link"), QStringLiteral("page") }));
    payload.insert(QStringLiteral("embedded"), QVariantMap {
        { QStringLiteral("canonical"), QStringLiteral("/canonical-article") },
        { QStringLiteral("open_graph"), QVariantMap {
            { QStringLiteral("og:title"), QStringLiteral("Ravel Article") },
            { QStringLiteral("og:image"), QStringLiteral("/poster.jpg") },
            { QStringLiteral("og:url"), QStringLiteral("javascript:alert(1)") },
        } },
    });

    expect(mgr.executeAction(QStringLiteral("capture-json"), payload), QStringLiteral("executeAction started capture-json"));
    expect(waitUntil([&]() { return succeeded; }), QStringLiteral("capture-json finished with actionSucceeded"));
    expect(toastOut == QStringLiteral("Sent to Capture JSON"), QStringLiteral("toast message matches label"));
    expect(!QFileInfo::exists(pwnMarkerPath), QStringLiteral("ZERO shell injection: pwned_marker was NOT created"));

    QStringList const recordedArgv = QString::fromUtf8(readRawFile(outArgvPath)).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    expect(recordedArgv.size() == 4, QStringLiteral("stub received exact 4 argv elements"));
    if (recordedArgv.size() == 4) {
        expect(recordedArgv[0] == QStringLiteral("--title"), QStringLiteral("argv[1] == --title"));
        expect(recordedArgv[1] == evilTitle, QStringLiteral("argv[2] preserved literal shell metacharacters"));
        expect(recordedArgv[2] == QStringLiteral("--url"), QStringLiteral("argv[3] == --url"));
        expect(recordedArgv[3] == evilUrl, QStringLiteral("argv[4] preserved target_url"));
    }

    QJsonObject const stdinObj = QJsonDocument::fromJson(readRawFile(outStdinPath)).object();
    expect(stdinObj.value(QStringLiteral("url")).toString() == QStringLiteral("https://example.com/article"),
        QStringLiteral("stdin JSON url"));
    expect(stdinObj.value(QStringLiteral("title")).toString() == evilTitle, QStringLiteral("stdin JSON title"));
    expect(stdinObj.value(QStringLiteral("link_url")).toString() == evilUrl, QStringLiteral("stdin JSON link_url"));
    expect(stdinObj.value(QStringLiteral("link_text")).toString() == QStringLiteral("Read More"), QStringLiteral("stdin JSON link_text"));
    expect(stdinObj.value(QStringLiteral("selection_text")).toString() == QStringLiteral("Selected text"),
        QStringLiteral("stdin JSON selection_text"));
    expect(stdinObj.value(QStringLiteral("selection_markdown")).toString() == QStringLiteral("**Selected** text"),
        QStringLiteral("stdin JSON selection_markdown"));
    expect(stdinObj.value(QStringLiteral("page_markdown")).toString() == QStringLiteral("# Heading\n\nBody paragraph"),
        QStringLiteral("stdin JSON page_markdown"));
    expect(stdinObj.value(QStringLiteral("image_url")).toString() == QStringLiteral("https://example.com/img.png"),
        QStringLiteral("stdin JSON image_url"));
    expect(stdinObj.value(QStringLiteral("media_url")).toString() == QStringLiteral("https://example.com/vid.mp4"),
        QStringLiteral("stdin JSON media_url"));
    expect(stdinObj.value(QStringLiteral("space")).toString() == QStringLiteral("Research"),
        QStringLiteral("stdin JSON space"));
    QJsonObject const stdinEmbedded = stdinObj.value(QStringLiteral("embedded")).toObject();
    expect(stdinEmbedded.value(QStringLiteral("canonical")).toString() == QStringLiteral("https://example.com/canonical-article"),
        QStringLiteral("stdin JSON embedded canonical resolved"));
    expect(stdinEmbedded.value(QStringLiteral("open_graph")).toObject().value(QStringLiteral("og:image")).toString()
            == QStringLiteral("https://example.com/poster.jpg"),
        QStringLiteral("stdin JSON embedded og:image resolved"));
    expect(!stdinEmbedded.value(QStringLiteral("open_graph")).toObject().contains(QStringLiteral("og:url")),
        QStringLiteral("stdin JSON embedded strips javascript: og:url"));

    // MUST-FIX 2 regression: piping >128 KiB stdin JSON to a child that exits immediately without
    // reading stdin MUST NOT crash the process with SIGPIPE, and completes cleanly with actionSucceeded!
    bool sigpipeSurvived = false;
    QObject::connect(&mgr, &ContextActionsManager::actionSucceeded,
        [&](QString const& id, QString const&, QString const&) {
            if (id == QStringLiteral("sigpipe-probe"))
                sigpipeSurvived = true;
        });
    QVariantMap hugeStdinPayload;
    hugeStdinPayload.insert(QStringLiteral("url"), QStringLiteral("https://example.com/long-article"));
    hugeStdinPayload.insert(QStringLiteral("title"), QStringLiteral("Long Article"));
    hugeStdinPayload.insert(QStringLiteral("page_markdown"), QString(160 * 1024, QLatin1Char('M')));
    hugeStdinPayload.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("page") }));
    expect(mgr.executeAction(QStringLiteral("sigpipe-probe"), hugeStdinPayload),
        QStringLiteral("executeAction started >128 KiB SIGPIPE regression probe"));
    expect(waitUntil([&]() { return sigpipeSurvived; }),
        QStringLiteral("MUST-FIX 2: >128 KiB payload to fast-exit child survived without SIGPIPE crash"));

    // Runtime re-check: disabled action is rejected by executeAction
    mgr.setActionEnabled(QStringLiteral("capture-json"), false);
    bool disabledRejected = false;
    QObject::connect(&mgr, &ContextActionsManager::actionFailed,
        [&](QString const& id, QString const&, QString const&) {
            if (id == QStringLiteral("capture-json"))
                disabledRejected = true;
        });
    expect(!mgr.executeAction(QStringLiteral("capture-json"), payload) && disabledRejected,
        QStringLiteral("executeAction re-checks enabled state and rejects disabled action"));
    mgr.setActionEnabled(QStringLiteral("capture-json"), true);

    // Test built-in Copy Markdown Link & Copy Selection as Markdown
    QString copiedText;
    mgr.setClipboardHookForTesting([&](QString const& text) {
        copiedText = text;
        return true;
    });

    QVariantMap pagePayload;
    pagePayload.insert(QStringLiteral("url"), QStringLiteral("https://ravelbrowser.com/docs"));
    pagePayload.insert(QStringLiteral("title"), QStringLiteral("Ravel Docs"));
    pagePayload.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("page") }));
    expect(mgr.executeAction(QStringLiteral("builtin:copy-markdown-link"), pagePayload),
        QStringLiteral("Copy Markdown Link executes"));
    expect(copiedText == QStringLiteral("[Ravel Docs](https://ravelbrowser.com/docs)"),
        QStringLiteral("Copy Markdown Link formats [Title](URL) cleanly"));

    QVariantMap selPayload = pagePayload;
    selPayload.insert(QStringLiteral("selection_markdown"), QStringLiteral("`composed` for **Linux**"));
    selPayload.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("selection"), QStringLiteral("page") }));
    expect(mgr.executeAction(QStringLiteral("builtin:copy-selection-markdown"), selPayload),
        QStringLiteral("Copy Selection as Markdown executes"));
    expect(copiedText == QStringLiteral("`composed` for **Linux**"),
        QStringLiteral("Copy Selection as Markdown copies markdown cleanly"));

    // Test openActionsFolder seeds README + example without touching user home
    QString openedFolder;
    QString const freshConfig = tmp.filePath(QStringLiteral("fresh-config"));
    QString const freshDir = freshConfig + QStringLiteral("/ravel/actions");
    mgr.setActionsDirForTesting(freshDir, false);
    mgr.setOpenFolderHookForTesting([&](QString const& path) {
        openedFolder = path;
        return true;
    });
    expect(mgr.openActionsFolder(), QStringLiteral("openActionsFolder succeeds"));
    expect(openedFolder == freshDir, QStringLiteral("openActionsFolder opened sandboxed dir"));
    for (QString const& folder : { freshConfig, freshConfig + QStringLiteral("/ravel"), freshDir }) {
        struct stat st {};
        ::stat(QFile::encodeName(folder).constData(), &st); // mode 0 if it isn't there
        expect((st.st_mode & 07777) == 0700,
            QStringLiteral("RAV-225: openActionsFolder makes %1 for this user only (mode %2)")
                .arg(folder.mid(tmp.path().size()))
                .arg(st.st_mode & 07777, 0, 8));
    }
    expect(QFileInfo::exists(freshDir + QStringLiteral("/README.txt")), QStringLiteral("seeded README.txt"));
    expect(QFileInfo::exists(freshDir + QStringLiteral("/example.toml.example")), QStringLiteral("seeded example.toml.example"));
    QString const exampleBody = QString::fromUtf8(readRawFile(freshDir + QStringLiteral("/example.toml.example")));
    expect(exampleBody.contains(QStringLiteral("save-to-runic-library")),
        QStringLiteral("example.toml.example carries optional commented external-library example"));

    mgr.clearTestingOverrides();
}

void testUnixSocketPayloadDelivery()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid"));

    QString const sockPath = tmp.filePath(QStringLiteral("test-action.sock"));
    int const serverFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    expect(serverFd >= 0, QStringLiteral("created AF_UNIX server socket"));

    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    QByteArray const pathBytes = QFile::encodeName(sockPath);
    std::memcpy(addr.sun_path, pathBytes.constData(), static_cast<size_t>(pathBytes.size()) + 1);
    expect(::bind(serverFd, reinterpret_cast<struct sockaddr const*>(&addr), sizeof(addr)) == 0,
        QStringLiteral("bound AF_UNIX test socket"));
    expect(::listen(serverFd, 4) == 0, QStringLiteral("listening on AF_UNIX test socket"));

    QByteArray received;
    std::atomic<bool> serverDone { false };
    std::thread serverThread([&]() {
        int const clientFd = ::accept(serverFd, nullptr, nullptr);
        if (clientFd >= 0) {
            char buf[4096];
            for (;;) {
                ssize_t const n = ::read(clientFd, buf, sizeof(buf));
                if (n <= 0)
                    break;
                received.append(buf, static_cast<qsizetype>(n));
            }
            ::close(clientFd);
        }
        serverDone.store(true);
    });

    QString const actionsDir = tmp.filePath(QStringLiteral("actions"));
    QDir().mkpath(actionsDir);
    QString const toml = QStringLiteral(
        "id = \"sock-test\"\n"
        "label = \"Local Daemon\"\n"
        "scopes = [\"page\"]\n"
        "socket = \"%1\"\n")
                             .arg(sockPath);
    expect(writeTextFile(actionsDir + QStringLiteral("/sock.toml"), toml.toUtf8()), QStringLiteral("wrote sock.toml"));

    ContextActionsManager mgr(nullptr);
    mgr.setActionsDirForTesting(actionsDir, false);
    expect(mgr.actionNeedsJsonPayload(QStringLiteral("sock-test")),
        QStringLiteral("actionNeedsJsonPayload is true for socket action"));
    expect(mgr.actionNeedsDomExtraction(QStringLiteral("sock-test")),
        QStringLiteral("actionNeedsDomExtraction is true for socket action"));

    bool sockOk = false;
    QObject::connect(&mgr, &ContextActionsManager::actionSucceeded,
        [&](QString const& id, QString const&, QString const&) {
            if (id == QStringLiteral("sock-test"))
                sockOk = true;
        });

    QVariantMap payload;
    payload.insert(QStringLiteral("url"), QStringLiteral("https://example.com/socket-note"));
    payload.insert(QStringLiteral("title"), QStringLiteral("Socket Note"));
    payload.insert(QStringLiteral("space"), QStringLiteral("Inbox"));
    payload.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("page") }));
    payload.insert(QStringLiteral("embedded"), QVariantMap {
        { QStringLiteral("open_graph"), QVariantMap {
            { QStringLiteral("og:title"), QStringLiteral("Socket OG Title") },
            { QStringLiteral("og:type"), QStringLiteral("website") },
        } },
    });

    expect(mgr.executeAction(QStringLiteral("sock-test"), payload), QStringLiteral("executeAction started sock-test"));
    expect(waitUntil([&]() { return sockOk && serverDone.load(); }), QStringLiteral("Unix socket received NDJSON payload"));

    serverThread.join();
    ::close(serverFd);

    expect(received.endsWith('\n'), QStringLiteral("Unix socket frame ends with newline (NDJSON)"));
    QJsonObject const obj = QJsonDocument::fromJson(received.trimmed()).object();
    expect(obj.value(QStringLiteral("url")).toString() == QStringLiteral("https://example.com/socket-note"),
        QStringLiteral("Unix socket JSON url matches"));
    expect(obj.value(QStringLiteral("space")).toString() == QStringLiteral("Inbox"),
        QStringLiteral("Unix socket JSON space matches"));
    expect(obj.value(QStringLiteral("embedded")).toObject().value(QStringLiteral("open_graph")).toObject().value(QStringLiteral("og:title")).toString()
            == QStringLiteral("Socket OG Title"),
        QStringLiteral("Unix socket JSON preserves embedded metadata"));

    // Verify non-socket regular file is rejected cleanly
    QString const fakeSock = tmp.filePath(QStringLiteral("not-a-socket"));
    expect(writeTextFile(fakeSock, "nope"), QStringLiteral("created fake non-socket file"));
    expect(writeTextFile(actionsDir + QStringLiteral("/bad-sock.toml"),
               QStringLiteral("id = \"bad-sock\"\nlabel = \"Bad Sock\"\nscopes = [\"page\"]\nsocket = \"%1\"\n")
                   .arg(fakeSock)
                   .toUtf8()),
        QStringLiteral("wrote bad-sock.toml"));
    mgr.reload();

    bool badSockFailed = false;
    QObject::connect(&mgr, &ContextActionsManager::actionFailed,
        [&](QString const& id, QString const&, QString const&) {
            if (id == QStringLiteral("bad-sock"))
                badSockFailed = true;
        });
    mgr.executeAction(QStringLiteral("bad-sock"), payload);
    expect(waitUntil([&]() { return badSockFailed; }), QStringLiteral("rejects non-socket regular file"));

    // Should-Fix (a): verify symlink to a valid Unix socket is rejected via lstat()
    QString const liveSock2 = tmp.filePath(QStringLiteral("real-target.sock"));
    int const serverFd2 = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un addr2 {};
    addr2.sun_family = AF_UNIX;
    QByteArray const pathBytes2 = QFile::encodeName(liveSock2);
    std::memcpy(addr2.sun_path, pathBytes2.constData(), static_cast<size_t>(pathBytes2.size()) + 1);
    expect(serverFd2 >= 0 && ::bind(serverFd2, reinterpret_cast<struct sockaddr const*>(&addr2), sizeof(addr2)) == 0
            && ::listen(serverFd2, 2) == 0,
        QStringLiteral("created real Unix socket target for symlink test"));
    QString const symSock = tmp.filePath(QStringLiteral("symlink-to.sock"));
    expect(::symlink(pathBytes2.constData(), QFile::encodeName(symSock).constData()) == 0,
        QStringLiteral("created symlink pointing to Unix socket"));
    expect(writeTextFile(actionsDir + QStringLiteral("/sym-sock.toml"),
               QStringLiteral("id = \"sym-sock\"\nlabel = \"Symlink Sock\"\nscopes = [\"page\"]\nsocket = \"%1\"\n")
                   .arg(symSock)
                   .toUtf8()),
        QStringLiteral("wrote sym-sock.toml"));
    mgr.reload();

    bool symSockFailed = false;
    QObject::connect(&mgr, &ContextActionsManager::actionFailed,
        [&](QString const& id, QString const&, QString const&) {
            if (id == QStringLiteral("sym-sock"))
                symSockFailed = true;
        });
    mgr.executeAction(QStringLiteral("sym-sock"), payload);
    expect(waitUntil([&]() { return symSockFailed; }), QStringLiteral("lstat() rejects symlink pointing to Unix socket"));

    // Should-Fix (b): oversized URL exceeding 16 KiB socket cap fails cleanly
    expect(writeTextFile(actionsDir + QStringLiteral("/cap-sock.toml"),
               QStringLiteral("id = \"cap-sock\"\nlabel = \"Cap Sock\"\nscopes = [\"page\"]\nsocket = \"%1\"\n")
                   .arg(liveSock2)
                   .toUtf8()),
        QStringLiteral("wrote cap-sock.toml"));
    mgr.reload();
    QVariantMap oversizedSockPayload = payload;
    oversizedSockPayload.insert(QStringLiteral("url"), QStringLiteral("https://example.com/") + QString(20000, QLatin1Char('z')));
    bool capSockFailed = false;
    QObject::connect(&mgr, &ContextActionsManager::actionFailed,
        [&](QString const& id, QString const&, QString const&) {
            if (id == QStringLiteral("cap-sock"))
                capSockFailed = true;
        });
    expect(!mgr.executeAction(QStringLiteral("cap-sock"), oversizedSockPayload) && capSockFailed,
        QStringLiteral("rejects >16 KiB serialized socket payload before writing"));

    ::close(serverFd2);
    mgr.clearTestingOverrides();
}

void testEmbeddedMetadataSanitizationAndTruncation()
{
    QString const pageUrl = QStringLiteral("https://example.com/catalog/item");

    // 1. Valid OpenGraph + Twitter Card + canonical + Schema.org JSON-LD (Movie, Restaurant, Product)
    QJsonObject rawEmbedded;
    rawEmbedded.insert(QStringLiteral("canonical"), QStringLiteral("/canonical/item"));
    rawEmbedded.insert(QStringLiteral("open_graph"), QJsonObject {
        { QStringLiteral("og:title"), QStringLiteral("Dune: Part Two\r\n\tExtra") },
        { QStringLiteral("og:description"), QStringLiteral("Sci-fi epic film.") },
        { QStringLiteral("og:image"), QStringLiteral("/posters/dune.jpg") },
        { QStringLiteral("og:type"), QStringLiteral("video.movie") },
        { QStringLiteral("og:site_name"), QStringLiteral("CinemaDB") },
        { QStringLiteral("og:url"), QStringLiteral("javascript:alert(1)") },
        { QStringLiteral("og:video"), QStringLiteral("file:///etc/passwd") },
        { QStringLiteral("og:audio"), QStringLiteral("https://user:secret@evil.com/a.mp3") },
    });
    rawEmbedded.insert(QStringLiteral("meta"), QJsonObject {
        { QStringLiteral("description"), QStringLiteral("Meta description") },
        { QStringLiteral("twitter:card"), QStringLiteral("summary_large_image") },
        { QStringLiteral("twitter:title"), QStringLiteral("Twitter Dune") },
        { QStringLiteral("twitter:image"), QStringLiteral("//cdn.example.com/tw-poster.jpg") },
        { QStringLiteral("twitter:url"), QStringLiteral("data:text/html,<script>alert(1)</script>") },
        { QStringLiteral("evil_meta"), QStringLiteral("must be dropped") },
    });

    QJsonObject movieLd {
        { QStringLiteral("@context"), QStringLiteral("https://schema.org") },
        { QStringLiteral("@type"), QStringLiteral("Movie") },
        { QStringLiteral("name"), QStringLiteral("Dune: Part Two") },
        { QStringLiteral("image"), QStringLiteral("/posters/movie.jpg") },
        { QStringLiteral("url"), QStringLiteral("https://example.com/movies/dune-2") },
        { QStringLiteral("sameAs"), QJsonArray { QStringLiteral("https://www.imdb.com/title/tt15239678/"), QStringLiteral("javascript:evil()") } },
        { QStringLiteral("__proto__"), QJsonObject { { QStringLiteral("polluted"), true } } },
    };
    QJsonObject restaurantLd {
        { QStringLiteral("@context"), QStringLiteral("https://schema.org") },
        { QStringLiteral("@type"), QStringLiteral("Restaurant") },
        { QStringLiteral("name"), QStringLiteral("Noma") },
        { QStringLiteral("servesCuisine"), QStringLiteral("Nordic") },
        { QStringLiteral("image"), QStringLiteral("file:///etc/shadow") },
    };
    QJsonObject productLd {
        { QStringLiteral("@context"), QStringLiteral("https://schema.org") },
        { QStringLiteral("@type"), QStringLiteral("Product") },
        { QStringLiteral("name"), QStringLiteral("Mechanical Keyboard") },
        { QStringLiteral("offers"), QJsonObject {
            { QStringLiteral("@type"), QStringLiteral("Offer") },
            { QStringLiteral("price"), QStringLiteral("199.00") },
            { QStringLiteral("priceCurrency"), QStringLiteral("USD") },
        } },
    };
    rawEmbedded.insert(QStringLiteral("json_ld"), QJsonArray { movieLd, restaurantLd, productLd });

    QJsonObject const clean = EmbeddedMetadata::sanitize(rawEmbedded, pageUrl);
    expect(clean.value(QStringLiteral("canonical")).toString() == QStringLiteral("https://example.com/canonical/item"),
        QStringLiteral("relative canonical resolves to https://"));
    QJsonObject const cleanOg = clean.value(QStringLiteral("open_graph")).toObject();
    expect(cleanOg.value(QStringLiteral("og:title")).toString() == QStringLiteral("Dune: Part Two Extra"),
        QStringLiteral("og:title strips control characters"));
    expect(cleanOg.value(QStringLiteral("og:description")).toString() == QStringLiteral("Sci-fi epic film."),
        QStringLiteral("og:description preserved"));
    expect(cleanOg.value(QStringLiteral("og:image")).toString() == QStringLiteral("https://example.com/posters/dune.jpg"),
        QStringLiteral("relative og:image resolved"));
    expect(cleanOg.value(QStringLiteral("og:type")).toString() == QStringLiteral("video.movie"),
        QStringLiteral("og:type preserved"));
    expect(cleanOg.value(QStringLiteral("og:site_name")).toString() == QStringLiteral("CinemaDB"),
        QStringLiteral("og:site_name preserved"));
    expect(!cleanOg.contains(QStringLiteral("og:url")), QStringLiteral("javascript: og:url stripped"));
    expect(!cleanOg.contains(QStringLiteral("og:video")), QStringLiteral("file:// og:video stripped"));
    expect(!cleanOg.contains(QStringLiteral("og:audio")), QStringLiteral("userinfo og:audio stripped"));

    QJsonObject const cleanMeta = clean.value(QStringLiteral("meta")).toObject();
    expect(cleanMeta.value(QStringLiteral("twitter:image")).toString() == QStringLiteral("https://cdn.example.com/tw-poster.jpg"),
        QStringLiteral("protocol-relative twitter:image resolved"));
    expect(!cleanMeta.contains(QStringLiteral("twitter:url")), QStringLiteral("data: twitter:url stripped"));
    expect(!cleanMeta.contains(QStringLiteral("evil_meta")), QStringLiteral("non-allowlisted meta key stripped"));

    QJsonArray const cleanLd = clean.value(QStringLiteral("json_ld")).toArray();
    expect(cleanLd.size() == 3, QStringLiteral("all 3 Schema.org JSON-LD objects preserved"));
    if (cleanLd.size() == 3) {
        QJsonObject const m0 = cleanLd.at(0).toObject();
        expect(m0.value(QStringLiteral("@type")).toString() == QStringLiteral("Movie"), QStringLiteral("Movie @type preserved"));
        expect(m0.value(QStringLiteral("image")).toString() == QStringLiteral("https://example.com/posters/movie.jpg"),
            QStringLiteral("Movie relative image resolved"));
        expect(m0.value(QStringLiteral("sameAs")).toArray().size() == 1
                && m0.value(QStringLiteral("sameAs")).toArray().first().toString() == QStringLiteral("https://www.imdb.com/title/tt15239678/"),
            QStringLiteral("Movie sameAs strips javascript: and keeps https://"));
        expect(!m0.contains(QStringLiteral("__proto__")), QStringLiteral("__proto__ key stripped from JSON-LD"));

        QJsonObject const r1 = cleanLd.at(1).toObject();
        expect(r1.value(QStringLiteral("@type")).toString() == QStringLiteral("Restaurant"), QStringLiteral("Restaurant @type preserved"));
        expect(!r1.contains(QStringLiteral("image")), QStringLiteral("Restaurant file:// image stripped"));

        QJsonObject const p2 = cleanLd.at(2).toObject();
        expect(p2.value(QStringLiteral("@type")).toString() == QStringLiteral("Product")
                && p2.value(QStringLiteral("offers")).toObject().value(QStringLiteral("price")).toString() == QStringLiteral("199.00"),
            QStringLiteral("Product + nested Offer preserved"));
    }

    // 2. Hostile URLs & internal pages: strictly omitted from payload
    expect(EmbeddedMetadata::sanitizeHttpUrl(QStringLiteral("javascript:alert(1)"), pageUrl).isEmpty(),
        QStringLiteral("sanitizeHttpUrl rejects javascript:"));
    expect(EmbeddedMetadata::sanitizeHttpUrl(QStringLiteral("java\nscript:alert(1)"), pageUrl).isEmpty(),
        QStringLiteral("sanitizeHttpUrl rejects newline-obfuscated javascript:"));
    expect(EmbeddedMetadata::sanitizeHttpUrl(QStringLiteral("file:///etc/passwd"), pageUrl).isEmpty(),
        QStringLiteral("sanitizeHttpUrl rejects file://"));
    expect(EmbeddedMetadata::sanitizeHttpUrl(QStringLiteral("ravel://settings"), pageUrl).isEmpty(),
        QStringLiteral("sanitizeHttpUrl rejects ravel://"));
    expect(EmbeddedMetadata::sanitizeHttpUrl(QStringLiteral("data:image/png;base64,AA=="), pageUrl).isEmpty(),
        QStringLiteral("sanitizeHttpUrl rejects data:"));

    for (QString const& internalUrl : QStringList {
             QStringLiteral("ravel://settings"),
             QStringLiteral("about:blank"),
             QStringLiteral("file:///tmp/test.html"),
         }) {
        expect(EmbeddedMetadata::sanitize(rawEmbedded, internalUrl).isEmpty(),
            QStringLiteral("EmbeddedMetadata::sanitize returns empty for internal page"));
        ContextActionPayload ip;
        ip.url = internalUrl;
        ip.title = QStringLiteral("Internal");
        ip.embedded = rawEmbedded;
        QJsonObject const built = QJsonDocument::fromJson(ContextActionParser::buildJsonPayload(ip)).object();
        expect(!built.contains(QStringLiteral("embedded")),
            QStringLiteral("buildJsonPayload strictly omits embedded on internal page"));
    }

    // Empty or all-unsafe embedded is strictly omitted (no empty "embedded":{} key)
    ContextActionPayload unsafeOnly;
    unsafeOnly.url = pageUrl;
    unsafeOnly.title = QStringLiteral("Clean Page");
    unsafeOnly.embedded = QJsonObject {
        { QStringLiteral("open_graph"), QJsonObject {
            { QStringLiteral("og:image"), QStringLiteral("javascript:alert(1)") },
            { QStringLiteral("og:url"), QStringLiteral("file:///etc/passwd") },
        } },
        { QStringLiteral("canonical"), QStringLiteral("ravel://settings") },
    };
    QJsonObject const unsafeBuilt = QJsonDocument::fromJson(ContextActionParser::buildJsonPayload(unsafeOnly)).object();
    expect(!unsafeBuilt.contains(QStringLiteral("embedded")),
        QStringLiteral("buildJsonPayload omits embedded when all fields were unsafe/stripped"));

    // 3. Huge (>64 KiB) JSON-LD + deep nesting + >8 blocks strictly bounded to <= 32 KiB
    QJsonObject deepObj { { QStringLiteral("leaf"), QStringLiteral("too deep") } };
    for (int d = 0; d < 20; ++d) {
        QJsonObject wrapper;
        wrapper.insert(QStringLiteral("level"), deepObj);
        deepObj = wrapper;
    }
    QJsonArray hugeReviews;
    for (int i = 0; i < 120; ++i) {
        hugeReviews.append(QJsonObject {
            { QStringLiteral("@type"), QStringLiteral("Review") },
            { QStringLiteral("reviewBody"), QString(900, QLatin1Char('R')) },
        });
    }
    QJsonObject hugeProduct {
        { QStringLiteral("@context"), QStringLiteral("https://schema.org") },
        { QStringLiteral("@type"), QStringLiteral("Product") },
        { QStringLiteral("name"), QStringLiteral("Ultra Monitor") },
        { QStringLiteral("description"), QString(20000, QLatin1Char('D')) },
        { QStringLiteral("review"), hugeReviews },
        { QStringLiteral("deep"), deepObj },
    };
    for (int k = 0; k < 40; ++k) {
        hugeProduct.insert(QStringLiteral("extra_%1").arg(k), QString(1200, QLatin1Char('X')));
    }
    QJsonArray manyBlocks;
    for (int b = 0; b < 12; ++b)
        manyBlocks.append(hugeProduct);

    QJsonObject hugeRaw;
    hugeRaw.insert(QStringLiteral("canonical"), QStringLiteral("https://example.com/ultra-monitor"));
    hugeRaw.insert(QStringLiteral("open_graph"), QJsonObject {
        { QStringLiteral("og:title"), QStringLiteral("Ultra Monitor") },
        { QStringLiteral("og:image"), QStringLiteral("https://example.com/monitor.jpg") },
    });
    hugeRaw.insert(QStringLiteral("json_ld"), manyBlocks);
    qsizetype const rawBytes = QJsonDocument(hugeRaw).toJson(QJsonDocument::Compact).size();
    expect(rawBytes > 64 * 1024, QStringLiteral("huge test JSON-LD fixture is > 64 KiB"));

    QJsonObject const bounded = EmbeddedMetadata::sanitize(hugeRaw, pageUrl);
    qsizetype const boundedBytes = QJsonDocument(bounded).toJson(QJsonDocument::Compact).size();
    expect(!bounded.isEmpty() && boundedBytes <= EmbeddedMetadata::kMaxEmbeddedBytes,
        QStringLiteral("huge JSON-LD strictly bounded <= 32 KiB"));
    expect(bounded.value(QStringLiteral("open_graph")).toObject().value(QStringLiteral("og:title")).toString()
            == QStringLiteral("Ultra Monitor"),
        QStringLiteral("huge JSON-LD bounding preserves open_graph"));
    QJsonArray const boundedLd = bounded.value(QStringLiteral("json_ld")).toArray();
    expect(!boundedLd.isEmpty() && boundedLd.size() <= EmbeddedMetadata::kMaxJsonLdBlocks,
        QStringLiteral("huge JSON-LD capped to <= 8 blocks while preserving core schema"));
    if (!boundedLd.isEmpty()) {
        expect(boundedLd.first().toObject().value(QStringLiteral("@type")).toString() == QStringLiteral("Product"),
            QStringLiteral("huge JSON-LD bounding preserves @type=Product"));
        expect(boundedLd.first().toObject().value(QStringLiteral("name")).toString() == QStringLiteral("Ultra Monitor"),
            QStringLiteral("huge JSON-LD bounding preserves name"));
    }

    // 4. Progressive truncation with huge >256 KiB page_markdown:
    // page_markdown shrinks FIRST while embedded survives 100% intact!
    ContextActionPayload bigMdPayload;
    bigMdPayload.url = pageUrl;
    bigMdPayload.title = QStringLiteral("Huge Article");
    bigMdPayload.selectionText = QStringLiteral("Short selection");
    bigMdPayload.selectionMarkdown = QStringLiteral("**Short** selection");
    bigMdPayload.pageMarkdown = QString(320 * 1024, QLatin1Char('M'));
    bigMdPayload.space = QStringLiteral("Reading");
    bigMdPayload.embedded = rawEmbedded;

    QByteArray const builtBigMd = ContextActionParser::buildJsonPayload(bigMdPayload, ContextActionParser::kMaxStdinJsonBytes);
    expect(!builtBigMd.isEmpty() && builtBigMd.size() <= ContextActionParser::kMaxStdinJsonBytes,
        QStringLiteral("huge page_markdown + embedded payload capped <= 256 KiB"));
    QJsonParseError jerr {};
    QJsonDocument const bigDoc = QJsonDocument::fromJson(builtBigMd, &jerr);
    expect(jerr.error == QJsonParseError::NoError && bigDoc.isObject(),
        QStringLiteral("huge page_markdown + embedded payload is valid JSON"));
    QJsonObject const bigObj = bigDoc.object();
    expect(bigObj.value(QStringLiteral("embedded")).toObject() == clean,
        QStringLiteral("embedded survives 100% intact when >256 KiB page_markdown shrinks"));
    expect(bigObj.value(QStringLiteral("selection_markdown")).toString() == QStringLiteral("**Short** selection"),
        QStringLiteral("selection_markdown survives when shrinking page_markdown alone suffices"));
    expect(bigObj.value(QStringLiteral("page_markdown")).toString().size() < 260 * 1024,
        QStringLiteral("page_markdown shrank to fit within 256 KiB cap"));

    // 5. M1 regression: 16 KiB Unix socket cap with 500-char user selection + ~32 KiB embedded JSON-LD/OG:
    // page_markdown shrinks first, then embedded shrinks/bounds BEFORE selection_text/selection_markdown are ever touched!
    QString const userSelText = QStringLiteral("User highlighted quote: ") + QString(476, QLatin1Char('S'));
    QString const userSelMd = QStringLiteral("**User highlighted quote:** ") + QString(472, QLatin1Char('M'));
    ContextActionPayload sockHugeEmb;
    sockHugeEmb.url = pageUrl;
    sockHugeEmb.title = QStringLiteral("Socket Huge Embedded");
    sockHugeEmb.selectionText = userSelText;
    sockHugeEmb.selectionMarkdown = userSelMd;
    sockHugeEmb.pageMarkdown = QString(20 * 1024, QLatin1Char('P'));
    sockHugeEmb.embedded = hugeRaw;
    QByteArray const sockBytes = ContextActionParser::buildJsonPayload(sockHugeEmb, ContextActionParser::kMaxSocketJsonBytes - 1);
    expect(!sockBytes.isEmpty() && sockBytes.size() <= ContextActionParser::kMaxSocketJsonBytes - 1,
        QStringLiteral("M1: oversized embedded + 500-char selection fits strictly <= 16 KiB socket cap"));
    QJsonObject const sockObj = QJsonDocument::fromJson(sockBytes).object();
    expect(sockObj.value(QStringLiteral("page_markdown")).toString().isEmpty(),
        QStringLiteral("M1: page_markdown shrunk first on 16 KiB socket cap"));
    expect(sockObj.value(QStringLiteral("selection_text")).toString() == userSelText,
        QStringLiteral("M1: 500-char selection_text survives 100% intact before embedded shrinks"));
    expect(sockObj.value(QStringLiteral("selection_markdown")).toString() == userSelMd,
        QStringLiteral("M1: 500-char selection_markdown survives 100% intact before embedded shrinks"));
    expect(sockObj.value(QStringLiteral("embedded")).toObject().value(QStringLiteral("open_graph")).toObject().value(QStringLiteral("og:title")).toString()
            == QStringLiteral("Ultra Monitor"),
        QStringLiteral("M1: compact open_graph still survives alongside intact selection on 16 KiB socket cap"));

    // 6. S1 regression: legitimate page URL with unencoded { } | ^ in query string preserves embedded metadata
    QString const tolerantUrl = QStringLiteral("https://example.com/search?q={a|b}^c");
    QJsonObject const tolerantRaw {
        { QStringLiteral("canonical"), QStringLiteral("/search-results") },
        { QStringLiteral("open_graph"), QJsonObject {
            { QStringLiteral("og:title"), QStringLiteral("Query Results") },
            { QStringLiteral("og:image"), QStringLiteral("/thumb.png") },
        } },
        { QStringLiteral("json_ld"), QJsonArray {
            QJsonObject {
                { QStringLiteral("@type"), QStringLiteral("SearchResultsPage") },
                { QStringLiteral("name"), QStringLiteral("Results for {a|b}^c") },
            },
        } },
    };
    expect(EmbeddedMetadata::isHttpPageUrl(tolerantUrl),
        QStringLiteral("S1: isHttpPageUrl accepts { } | ^ in query string"));
    QJsonObject const tolerantSanitized = EmbeddedMetadata::sanitize(tolerantRaw, tolerantUrl);
    expect(tolerantSanitized.value(QStringLiteral("canonical")).toString() == QStringLiteral("https://example.com/search-results")
            && tolerantSanitized.value(QStringLiteral("open_graph")).toObject().value(QStringLiteral("og:image")).toString()
                == QStringLiteral("https://example.com/thumb.png")
            && !tolerantSanitized.value(QStringLiteral("json_ld")).toArray().isEmpty(),
        QStringLiteral("S1: EmbeddedMetadata::sanitize preserves embedded on URL with { } | ^ query"));
    ContextActionPayload tolerantPayload;
    tolerantPayload.url = tolerantUrl;
    tolerantPayload.title = QStringLiteral("Search");
    tolerantPayload.embedded = tolerantRaw;
    QJsonObject const tolerantBuilt = QJsonDocument::fromJson(ContextActionParser::buildJsonPayload(tolerantPayload)).object();
    expect(tolerantBuilt.value(QStringLiteral("embedded")).toObject().value(QStringLiteral("open_graph")).toObject().value(QStringLiteral("og:title")).toString()
            == QStringLiteral("Query Results"),
        QStringLiteral("S1: buildJsonPayload preserves embedded on URL with { } | ^ query"));

    // 7. S2 regression: plain-text strings starting with "About:", "Data:", "File:" survive in OG/meta/JSON-LD,
    // while unsafe schemes in URL-typed fields (og:image, JSON-LD url, JSON-LD @id) are still stripped!
    QJsonObject const plainTextPrefixRaw {
        { QStringLiteral("open_graph"), QJsonObject {
            { QStringLiteral("og:title"), QStringLiteral("About: Our Company") },
            { QStringLiteral("og:description"), QStringLiteral("Data: Summary of Q4 Results") },
            { QStringLiteral("og:image"), QStringLiteral("javascript:alert(1)") },
        } },
        { QStringLiteral("meta"), QJsonObject {
            { QStringLiteral("description"), QStringLiteral("File: Annual Report") },
            { QStringLiteral("twitter:title"), QStringLiteral("About: Our Company") },
            { QStringLiteral("twitter:image"), QStringLiteral("file:///etc/passwd") },
        } },
        { QStringLiteral("json_ld"), QJsonArray {
            QJsonObject {
                { QStringLiteral("@type"), QStringLiteral("Organization") },
                { QStringLiteral("@id"), QStringLiteral("javascript:evil()") },
                { QStringLiteral("name"), QStringLiteral("About: Our Company") },
                { QStringLiteral("description"), QStringLiteral("Data: Summary") },
                { QStringLiteral("url"), QStringLiteral("javascript:alert(1)") },
            },
            QJsonObject {
                { QStringLiteral("@type"), QStringLiteral("Article") },
                { QStringLiteral("@id"), QStringLiteral("#article-1") },
                { QStringLiteral("headline"), QStringLiteral("Data: Summary") },
            },
        } },
    };
    QJsonObject const s2Clean = EmbeddedMetadata::sanitize(plainTextPrefixRaw, pageUrl);
    QJsonObject const s2Og = s2Clean.value(QStringLiteral("open_graph")).toObject();
    QJsonObject const s2Meta = s2Clean.value(QStringLiteral("meta")).toObject();
    QJsonArray const s2Ld = s2Clean.value(QStringLiteral("json_ld")).toArray();
    expect(s2Og.value(QStringLiteral("og:title")).toString() == QStringLiteral("About: Our Company"),
        QStringLiteral("S2: og:title 'About: Our Company' survives"));
    expect(s2Og.value(QStringLiteral("og:description")).toString() == QStringLiteral("Data: Summary of Q4 Results"),
        QStringLiteral("S2: og:description 'Data: Summary of Q4 Results' survives"));
    expect(!s2Og.contains(QStringLiteral("og:image")),
        QStringLiteral("S2: javascript: og:image is still stripped"));
    expect(s2Meta.value(QStringLiteral("description")).toString() == QStringLiteral("File: Annual Report")
            && s2Meta.value(QStringLiteral("twitter:title")).toString() == QStringLiteral("About: Our Company")
            && !s2Meta.contains(QStringLiteral("twitter:image")),
        QStringLiteral("S2: plain-text meta prefixes survive while file:// twitter:image is stripped"));
    expect(s2Ld.size() == 2, QStringLiteral("S2: both JSON-LD items preserved"));
    if (s2Ld.size() == 2) {
        QJsonObject const org = s2Ld.at(0).toObject();
        expect(org.value(QStringLiteral("name")).toString() == QStringLiteral("About: Our Company")
                && org.value(QStringLiteral("description")).toString() == QStringLiteral("Data: Summary")
                && !org.contains(QStringLiteral("url"))
                && !org.contains(QStringLiteral("@id")),
            QStringLiteral("S2: JSON-LD plain text survives while javascript: url and @id are stripped"));
        QJsonObject const art = s2Ld.at(1).toObject();
        expect(art.value(QStringLiteral("@id")).toString() == pageUrl + QStringLiteral("#article-1")
                && art.value(QStringLiteral("headline")).toString() == QStringLiteral("Data: Summary"),
            QStringLiteral("S2: valid relative JSON-LD @id resolves cleanly while plain text survives"));
    }

    // 8. S2 tightening regression: URL-suffix keys (downloadUrl, etc.), target/urlTemplate/license/hasMap,
    // and arbitrary custom keys with bare dangerous URIs are ALL stripped while plain-text prefixes survive!
    QJsonObject const s2TightRaw {
        { QStringLiteral("json_ld"), QJsonArray {
            QJsonObject {
                { QStringLiteral("@type"), QStringLiteral("SoftwareApplication") },
                { QStringLiteral("name"), QStringLiteral("About: Our Company") },
                { QStringLiteral("description"), QStringLiteral("Data: Summary") },
                { QStringLiteral("downloadUrl"), QStringLiteral("javascript:alert(1)") },
                { QStringLiteral("target"), QStringLiteral("file:///etc/passwd") },
                { QStringLiteral("urlTemplate"), QStringLiteral("data:text/html,x") },
                { QStringLiteral("license"), QStringLiteral("ravel://settings") },
                { QStringLiteral("hasMap"), QStringLiteral("javascript:alert(2)") },
                { QStringLiteral("potentialAction"), QJsonObject {
                    { QStringLiteral("@type"), QStringLiteral("SearchAction") },
                    { QStringLiteral("target"), QStringLiteral("javascript:alert(3)") },
                } },
                { QStringLiteral("customUnsafeJs"), QStringLiteral("javascript:alert(1)") },
                { QStringLiteral("customUnsafeFile"), QStringLiteral("file:///etc/passwd") },
                { QStringLiteral("customUnsafeData"), QStringLiteral("data:text/html,x") },
                { QStringLiteral("customUnsafeRavel"), QStringLiteral("ravel://settings") },
                { QStringLiteral("customSafeText"), QStringLiteral("File: Notes") },
            },
        } },
    };
    QJsonObject const s2TightClean = EmbeddedMetadata::sanitize(s2TightRaw, pageUrl);
    QJsonArray const s2TightLd = s2TightClean.value(QStringLiteral("json_ld")).toArray();
    expect(s2TightLd.size() == 1, QStringLiteral("S2 tightening: SoftwareApplication block preserved"));
    if (s2TightLd.size() == 1) {
        QJsonObject const app = s2TightLd.first().toObject();
        expect(app.value(QStringLiteral("name")).toString() == QStringLiteral("About: Our Company")
                && app.value(QStringLiteral("description")).toString() == QStringLiteral("Data: Summary")
                && app.value(QStringLiteral("customSafeText")).toString() == QStringLiteral("File: Notes"),
            QStringLiteral("S2 tightening: plain-text About:/Data:/File: strings survive"));
        expect(!app.contains(QStringLiteral("downloadUrl"))
                && !app.contains(QStringLiteral("target"))
                && !app.contains(QStringLiteral("urlTemplate"))
                && !app.contains(QStringLiteral("license"))
                && !app.contains(QStringLiteral("hasMap"))
                && !app.value(QStringLiteral("potentialAction")).toObject().contains(QStringLiteral("target"))
                && !app.contains(QStringLiteral("customUnsafeJs"))
                && !app.contains(QStringLiteral("customUnsafeFile"))
                && !app.contains(QStringLiteral("customUnsafeData"))
                && !app.contains(QStringLiteral("customUnsafeRavel")),
            QStringLiteral("S2 tightening: downloadUrl/target/urlTemplate/license/hasMap and custom bare dangerous URIs all stripped"));
    }

    // 9. Nit 1 regression: huge CJK selection on 16 KiB socket cap shrinks selection_markdown before dropping embedded,
    // preserving BOTH full selection_text AND compact embedded metadata!
    QString const cjkSelection(3000, QChar(0x6F22)); // 3000 CJK chars = 9000 UTF-8 bytes
    ContextActionPayload cjkSockPayload;
    cjkSockPayload.url = pageUrl;
    cjkSockPayload.title = QStringLiteral("CJK Article");
    cjkSockPayload.selectionText = cjkSelection;
    cjkSockPayload.selectionMarkdown = QStringLiteral("**") + cjkSelection + QStringLiteral("**");
    cjkSockPayload.embedded = QJsonObject {
        { QStringLiteral("open_graph"), QJsonObject {
            { QStringLiteral("og:title"), QStringLiteral("CJK OG Title") },
        } },
    };
    QByteArray const cjkSockBytes = ContextActionParser::buildJsonPayload(
        cjkSockPayload, ContextActionParser::kMaxSocketJsonBytes - 1);
    expect(!cjkSockBytes.isEmpty() && cjkSockBytes.size() <= ContextActionParser::kMaxSocketJsonBytes - 1,
        QStringLiteral("Nit 1: huge CJK selection + embedded fits <= 16 KiB socket cap"));
    QJsonObject const cjkSockObj = QJsonDocument::fromJson(cjkSockBytes).object();
    expect(cjkSockObj.value(QStringLiteral("selection_text")).toString() == cjkSelection,
        QStringLiteral("Nit 1: huge CJK selection_text survives 100% intact"));
    expect(cjkSockObj.value(QStringLiteral("embedded")).toObject().value(QStringLiteral("open_graph")).toObject().value(QStringLiteral("og:title")).toString()
            == QStringLiteral("CJK OG Title"),
        QStringLiteral("Nit 1: embedded survives alongside huge CJK selection_text by shrinking selection_markdown first"));
}

}

// RAV-58: off NixOS, ravel-portable points Mesa, libglvnd and the Vulkan loader at the Mesa it ships,
// for Ravel only (config/HostEnvironment.h). No program Ravel starts on the host may inherit those
// variables: a host app that loaded Nix's Mesa would mix two C libraries.
QStringList const kRavelOnlyGlVariables = {
    QStringLiteral("__EGL_VENDOR_LIBRARY_DIRS"),
    QStringLiteral("__EGL_EXTERNAL_PLATFORM_CONFIG_DIRS"),
    QStringLiteral("LIBVA_DRIVERS_PATH"),
    QStringLiteral("LIBGL_DRIVERS_PATH"),
    QStringLiteral("GBM_BACKENDS_PATH"),
    QStringLiteral("VK_DRIVER_FILES"),
    QStringLiteral("VK_ICD_FILENAMES"),
    QStringLiteral("VK_LOADER_LAYERS_DISABLE"),
};

QMap<QString, QString> readEnvDump(QString const& path)
{
    QMap<QString, QString> env;
    for (QByteArray const& line : readRawFile(path).split('\0')) {
        qsizetype const eq = line.indexOf('=');
        if (eq > 0)
            env.insert(QString::fromLocal8Bit(line.left(eq)), QString::fromLocal8Bit(line.mid(eq + 1)));
    }
    return env;
}

// What a host program saw: none of Ravel's own GL variables, the user's own XDG_DATA_DIRS, and no
// RAVEL_FALLBACK_GL_DRIVER_DIR.
void expectHostEnvironment(QString const& dumpPath, QString const& how)
{
    expect(waitUntil([&]() { return QFileInfo(dumpPath).size() > 0; }, 6000),
        QStringLiteral("%1: the host program ran and wrote its environment").arg(how));
    QMap<QString, QString> const env = readEnvDump(dumpPath);
    for (QString const& name : kRavelOnlyGlVariables)
        expect(!env.contains(name), QStringLiteral("%1: host program does not get %2 (was %3)").arg(how, name, env.value(name)));
    expect(env.value(QStringLiteral("XDG_DATA_DIRS")) == QStringLiteral("/usr/share/user-own"),
        QStringLiteral("%1: host program gets the user's own XDG_DATA_DIRS back (got %2)").arg(how, env.value(QStringLiteral("XDG_DATA_DIRS"))));
    expect(!env.contains(QStringLiteral("RAVEL_FALLBACK_GL_DRIVER_DIR")),
        QStringLiteral("%1: host program does not get RAVEL_FALLBACK_GL_DRIVER_DIR").arg(how));
    expect(env.value(QStringLiteral("RAVEL_HOST_ENV_PROBE")) == QStringLiteral("kept"),
        QStringLiteral("%1: host program still gets the rest of the environment").arg(how));
}

// RAV-224: folder variables that aren't full paths don't count for Ravel, but stay the user's own.
void testRelativeXdgFoldersAreIgnored()
{
    QList<QByteArray> const names { "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME" };
    QList<std::pair<bool, QByteArray>> before;
    for (QByteArray const& name : names)
        before.append({ qEnvironmentVariableIsSet(name.constData()), qgetenv(name.constData()) });

    qputenv("XDG_CONFIG_HOME", "/full/path");
    qputenv("XDG_DATA_HOME", "some/folder");
    qputenv("XDG_STATE_HOME", "./state\n");
    qunsetenv("XDG_CACHE_HOME");
    std::ostringstream said;
    auto* const cerrBuffer = std::cerr.rdbuf(said.rdbuf());
    HostEnvironment::ignoreRelativeXdgFolders();
    std::cerr.rdbuf(cerrBuffer);
    std::string const home = QFile::encodeName(QDir::homePath()).toStdString();
    expect(said.str()
            == "ravel-shell: ignored XDG_DATA_HOME=\"some/folder\" because it isn't a full path (one that starts with /). Using " + home
                + "/.local/share instead.\nravel-shell: ignored XDG_STATE_HOME=\"./state?\" because it isn't a full path (one that starts with /). Using "
                + home + "/.local/state instead.\n",
        QStringLiteral("RAV-224: one line for each ignored folder says why and which one is used (%1)").arg(QString::fromStdString(said.str())));
    expect(qgetenv("XDG_CONFIG_HOME") == "/full/path", QStringLiteral("RAV-224: a full path is kept"));
    expect(!qEnvironmentVariableIsSet("XDG_DATA_HOME") && !qEnvironmentVariableIsSet("XDG_STATE_HOME") && !qEnvironmentVariableIsSet("XDG_CACHE_HOME"),
        QStringLiteral("RAV-224: relative folders are ignored"));
    QProcessEnvironment const host = HostEnvironment::forHostPrograms();
    expect(host.value(QStringLiteral("XDG_CONFIG_HOME")) == QStringLiteral("/full/path")
            && host.value(QStringLiteral("XDG_DATA_HOME")) == QStringLiteral("some/folder")
            && host.value(QStringLiteral("XDG_STATE_HOME")) == QStringLiteral("./state\n")
            && !host.contains(QStringLiteral("XDG_CACHE_HOME")),
        QStringLiteral("RAV-224: programs Ravel starts get the user's own values"));

    HostEnvironment::resetForTesting();
    for (qsizetype i = 0; i < names.size(); ++i) {
        if (before[i].first)
            qputenv(names[i].constData(), before[i].second);
        else
            qunsetenv(names[i].constData());
    }
}

void testHostProgramsGetHostEnvironment()
{
    QTemporaryDir tmp;
    QString const binDir = tmp.filePath(QStringLiteral("bin"));
    QString const actionsDir = tmp.filePath(QStringLiteral("actions"));
    QString const dumps = tmp.filePath(QStringLiteral("dumps"));
    QDir().mkpath(binDir);
    QDir().mkpath(actionsDir);
    QDir().mkpath(dumps);
    // env -0: values may contain newlines. The stdin_json stub reads its payload first.
    expect(writeTextFile(binDir + QStringLiteral("/env-dump"), "#!/bin/sh\nenv -0 > \"$1.tmp\" && mv \"$1.tmp\" \"$1\"\n", true),
        QStringLiteral("wrote env-dump stub"));
    expect(writeTextFile(binDir + QStringLiteral("/env-dump-stdin"), "#!/bin/sh\ncat > /dev/null\nenv -0 > \"$1.tmp\" && mv \"$1.tmp\" \"$1\"\n", true),
        QStringLiteral("wrote env-dump-stdin stub"));
    expect(writeTextFile(binDir + QStringLiteral("/xdg-open"),
               QByteArray("#!/bin/sh\nenv -0 > \"") + QFile::encodeName(dumps) + "/xdg-open.tmp\" && mv \"" + QFile::encodeName(dumps)
                   + "/xdg-open.tmp\" \"" + QFile::encodeName(dumps) + "/xdg-open\"\n",
               true),
        QStringLiteral("wrote fake xdg-open"));
    QString const toml = QStringLiteral(
        "[[action]]\n"
        "id = \"stdin-env\"\n"
        "label = \"Stdin Env\"\n"
        "scopes = [\"page\"]\n"
        "command = [\"env-dump-stdin\", \"%1/stdin-json\"]\n"
        "stdin_json = true\n"
        "\n"
        "[[action]]\n"
        "id = \"detached-env\"\n"
        "label = \"Detached Env\"\n"
        "scopes = [\"page\"]\n"
        "command = [\"env-dump\", \"%1/detached\"]\n"
        "stdin_json = false\n")
                             .arg(dumps);
    expect(writeTextFile(actionsDir + QStringLiteral("/env.toml"), toml.toUtf8()), QStringLiteral("wrote env.toml"));

    QByteArray const oldPath = qgetenv("PATH");
    bool const hadXdgDataDirs = qEnvironmentVariableIsSet("XDG_DATA_DIRS");
    QByteArray const oldXdgDataDirs = qgetenv("XDG_DATA_DIRS");
    QMap<QString, QByteArray> oldGl;
    for (QString const& name : kRavelOnlyGlVariables) {
        if (qEnvironmentVariableIsSet(name.toLatin1().constData()))
            oldGl.insert(name, qgetenv(name.toLatin1().constData()));
        qunsetenv(name.toLatin1().constData());
    }
    qputenv("PATH", QFile::encodeName(binDir) + ":" + oldPath);
    qputenv("XDG_DATA_DIRS", "/usr/share/user-own");
    qputenv("RAVEL_HOST_ENV_PROBE", "kept");
    // What apply_gl_driver_env() does with ravel-portable's Mesa.
    qputenv("RAVEL_FALLBACK_GL_DRIVER_DIR", "/nix/store/fake-mesa");
    expect(HostEnvironment::takeForRavel("RAVEL_FALLBACK_GL_DRIVER_DIR") == "/nix/store/fake-mesa"
            && !qEnvironmentVariableIsSet("RAVEL_FALLBACK_GL_DRIVER_DIR"),
        QStringLiteral("takeForRavel reads RAVEL_FALLBACK_GL_DRIVER_DIR and removes it from Ravel's environment"));
    for (QString const& name : kRavelOnlyGlVariables)
        HostEnvironment::setForRavelOnly(name.toLatin1().constData(), "/nix/store/fake-mesa/" + name.toLatin1());
    HostEnvironment::setForRavelOnly("XDG_DATA_DIRS", "/usr/share/user-own:/nix/store/fake-mesa/share");
    expect(HostEnvironment::changed() && qgetenv("LIBGL_DRIVERS_PATH") == "/nix/store/fake-mesa/LIBGL_DRIVERS_PATH",
        QStringLiteral("Ravel itself runs with its own GL variables"));

    {
        ContextActionsManager mgr(nullptr);
        mgr.setActionsDirForTesting(actionsDir, false);
        mgr.setSearchPathsForTesting({ binDir });
        QVariantMap payload;
        payload.insert(QStringLiteral("url"), QStringLiteral("https://example.com/"));
        payload.insert(QStringLiteral("title"), QStringLiteral("Example"));
        payload.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("page") }));

        // 1. Send To with stdin_json = true: posix_spawn in runCommandWithStdinJson.
        expect(mgr.executeAction(QStringLiteral("stdin-env"), payload), QStringLiteral("executeAction started stdin-env"));
        expectHostEnvironment(dumps + QStringLiteral("/stdin-json"), QStringLiteral("stdin_json action (posix_spawn)"));
        // 2. Send To without stdin_json: HostEnvironment::startDetached.
        expect(!mgr.actionNeedsJsonPayload(QStringLiteral("detached-env")), QStringLiteral("detached-env is a detached (stdin_json = false) action"));
        expect(mgr.executeAction(QStringLiteral("detached-env"), payload), QStringLiteral("executeAction started detached-env"));
        expectHostEnvironment(dumps + QStringLiteral("/detached"), QStringLiteral("detached action (QProcess::startDetached)"));
        // 3. Open Actions Folder: HostEnvironment::openUrl through xdg-open.
        expect(mgr.openActionsFolder(), QStringLiteral("openActionsFolder started xdg-open"));
        expectHostEnvironment(dumps + QStringLiteral("/xdg-open"), QStringLiteral("openActionsFolder (xdg-open)"));
    }
    // 4. HostEnvironment::startDetached itself, as FallbackLauncher and the rules editor use it.
    expect(HostEnvironment::startDetached(binDir + QStringLiteral("/env-dump"), { dumps + QStringLiteral("/start-detached") }),
        QStringLiteral("HostEnvironment::startDetached started env-dump"));
    expectHostEnvironment(dumps + QStringLiteral("/start-detached"), QStringLiteral("HostEnvironment::startDetached"));

    HostEnvironment::resetForTesting();
    expect(!HostEnvironment::changed() && !qEnvironmentVariableIsSet("LIBGL_DRIVERS_PATH"),
        QStringLiteral("resetForTesting puts this process's variables back"));
    qputenv("PATH", oldPath);
    if (hadXdgDataDirs)
        qputenv("XDG_DATA_DIRS", oldXdgDataDirs);
    else
        qunsetenv("XDG_DATA_DIRS");
    qunsetenv("RAVEL_HOST_ENV_PROBE");
    for (auto it = oldGl.cbegin(); it != oldGl.cend(); ++it)
        qputenv(it.key().toLatin1().constData(), it.value());
}

#if defined(RAVEL_HAS_QT_DBUS)
// A stand-in for xdg-desktop-portal's OpenURI, served from its own thread on a private bus.
class StubPortal : public QDBusVirtualObject {
public:
    QString introspect(QString const&) const override { return {}; }
    bool handleMessage(QDBusMessage const& message, QDBusConnection const& connection) override
    {
        QString what = message.member();
        QList<QVariant> const args = message.arguments();
        if (message.member() == QStringLiteral("OpenURI") && args.size() == 3)
            what += QLatin1Char(' ') + args.at(1).toString();
        if (message.member() == QStringLiteral("OpenFile") && args.size() == 3) {
            QDBusUnixFileDescriptor const fd = qvariant_cast<QDBusUnixFileDescriptor>(args.at(1));
            what += QLatin1Char(' ') + QFile::symLinkTarget(QStringLiteral("/proc/self/fd/%1").arg(fd.fileDescriptor()));
        }
        {
            QMutexLocker lock(&mutex);
            calls.append(message.interface() + QLatin1Char('.') + what);
        }
        connection.send(message.createReply(QVariant::fromValue(QDBusObjectPath(QStringLiteral("/org/freedesktop/portal/desktop/request/1/ravel")))));
        return true;
    }
    QStringList takeCalls()
    {
        QMutexLocker lock(&mutex);
        return std::exchange(calls, {});
    }

private:
    QMutex mutex;
    QStringList calls;
};
#endif

// RAV-58 review: with Ravel's GL variables set, HostEnvironment::openUrl must never use Qt's own
// launcher (which, with no xdg-open, starts firefox or google-chrome with Ravel's environment).
// Each step is tried with a stub: xdg-open, then `gio open`, then the desktop portal, then false.
void testOpenUrlFallsBackWithoutQtsLauncher()
{
    QTemporaryDir tmp;
    QString const dumps = tmp.filePath(QStringLiteral("dumps"));
    QDir().mkpath(dumps);
    QString const envBin = QStandardPaths::findExecutable(QStringLiteral("env"));
    QString const mvBin = QStandardPaths::findExecutable(QStringLiteral("mv"));
    expect(!envBin.isEmpty() && !mvBin.isEmpty(), QStringLiteral("openUrl stubs: env and mv found"));
    // stub(dir, name): a program that writes its arguments, then its environment, to dumps/<name>.
    auto stub = [&](QString const& dir, QString const& name) {
        QDir().mkpath(dir);
        QByteArray const out = QFile::encodeName(dumps + QLatin1Char('/') + name);
        QByteArray const script = "#!/bin/sh\n{ printf '%s\\0' \"$@\"; printf 'ENV\\0'; '" + QFile::encodeName(envBin) + "' -0; } > '"
            + out + ".tmp' && '" + QFile::encodeName(mvBin) + "' '" + out + ".tmp' '" + out + "'\n";
        expect(writeTextFile(dir + QLatin1Char('/') + name, script, true), QStringLiteral("wrote %1 stub").arg(name));
    };
    // Qt's generic launcher would start one of these; none may ever run.
    QStringList const browsers = { QStringLiteral("firefox"), QStringLiteral("google-chrome"), QStringLiteral("mozilla"), QStringLiteral("netscape"), QStringLiteral("opera") };
    QString const xdgDir = tmp.filePath(QStringLiteral("with-xdg-open"));
    QString const gioDir = tmp.filePath(QStringLiteral("with-gio"));
    QString const noneDir = tmp.filePath(QStringLiteral("browsers-only"));
    stub(xdgDir, QStringLiteral("xdg-open"));
    stub(gioDir, QStringLiteral("gio"));
    for (QString const& dir : { xdgDir, gioDir, noneDir })
        for (QString const& b : browsers)
            stub(dir, b);
    auto argsAndEnv = [&](QString const& name, QStringList& args, QMap<QString, QString>& env) {
        args.clear();
        env.clear();
        bool inEnv = false;
        for (QByteArray const& item : readRawFile(dumps + QLatin1Char('/') + name).split('\0')) {
            if (!inEnv && item == "ENV") {
                inEnv = true;
                continue;
            }
            if (!inEnv) {
                args.append(QString::fromLocal8Bit(item));
            } else if (qsizetype const eq = item.indexOf('='); eq > 0) {
                env.insert(QString::fromLocal8Bit(item.left(eq)), QString::fromLocal8Bit(item.mid(eq + 1)));
            }
        }
    };
    auto noBrowserRan = [&](QString const& how) {
        expect(HostEnvironment::qtLauncherCallsForTesting() == 0, QStringLiteral("%1: Qt's own launcher (QDesktopServices) was never used").arg(how));
        ::usleep(300 * 1000);
        for (QString const& b : browsers)
            expect(!QFileInfo::exists(dumps + QLatin1Char('/') + b), QStringLiteral("%1: Qt's fallback browser %2 never ran").arg(how, b));
    };

    QByteArray const oldPath = qgetenv("PATH");
    bool const hadBus = qEnvironmentVariableIsSet("DBUS_SESSION_BUS_ADDRESS");
    QByteArray const oldBus = qgetenv("DBUS_SESSION_BUS_ADDRESS");
    for (QString const& name : kRavelOnlyGlVariables)
        HostEnvironment::setForRavelOnly(name.toLatin1().constData(), "/nix/store/fake-mesa/" + name.toLatin1());
    QUrl const web(QStringLiteral("https://example.com/a?b=1"));
    HostEnvironment::qtLauncherCallsForTesting() = 0;
    QString const localFile = tmp.filePath(QStringLiteral("open me.txt"));
    writeTextFile(localFile, "x");

    // 1. xdg-open.
    qputenv("PATH", QFile::encodeName(xdgDir));
    expect(HostEnvironment::openUrl(web), QStringLiteral("openUrl step 1: xdg-open started"));
    expect(waitUntil([&]() { return QFileInfo::exists(dumps + QStringLiteral("/xdg-open")); }), QStringLiteral("openUrl step 1: xdg-open ran"));
    QStringList args;
    QMap<QString, QString> env;
    argsAndEnv(QStringLiteral("xdg-open"), args, env);
    expect(args == QStringList { web.toString(QUrl::FullyEncoded) }, QStringLiteral("openUrl step 1: xdg-open got the URL (%1)").arg(args.join(QLatin1Char(' '))));
    expect(!env.contains(QStringLiteral("LIBGL_DRIVERS_PATH")) && !env.contains(QStringLiteral("VK_DRIVER_FILES")),
        QStringLiteral("openUrl step 1: xdg-open gets the host environment"));
    noBrowserRan(QStringLiteral("openUrl step 1"));

    // 2. No xdg-open: gio open.
    qputenv("PATH", QFile::encodeName(gioDir));
    expect(HostEnvironment::openUrl(QUrl::fromLocalFile(localFile)), QStringLiteral("openUrl step 2: gio started"));
    expect(waitUntil([&]() { return QFileInfo::exists(dumps + QStringLiteral("/gio")); }), QStringLiteral("openUrl step 2: gio ran"));
    argsAndEnv(QStringLiteral("gio"), args, env);
    expect(args == QStringList { QStringLiteral("open"), localFile }, QStringLiteral("openUrl step 2: `gio open <file>` (%1)").arg(args.join(QLatin1Char(' '))));
    // The user's own value may be set (nix develop sets __EGL_VENDOR_LIBRARY_DIRS): only Ravel's must not be.
    expect(!env.value(QStringLiteral("LIBGL_DRIVERS_PATH")).startsWith(QStringLiteral("/nix/store/fake-mesa/"))
            && !env.value(QStringLiteral("__EGL_VENDOR_LIBRARY_DIRS")).startsWith(QStringLiteral("/nix/store/fake-mesa/")),
        QStringLiteral("openUrl step 2: gio gets the host environment (EGL dirs '%1')").arg(env.value(QStringLiteral("__EGL_VENDOR_LIBRARY_DIRS"))));
    noBrowserRan(QStringLiteral("openUrl step 2"));

    // 3. Neither: the desktop portal over D-Bus (a stub on a private bus).
    qputenv("PATH", QFile::encodeName(noneDir));
#if defined(RAVEL_HAS_QT_DBUS)
    QString daemon = QStandardPaths::findExecutable(QStringLiteral("dbus-daemon"), { QString::fromLocal8Bit(oldPath).split(QLatin1Char(':')) });
#    if defined(RAVEL_TEST_DBUS_DAEMON)
    if (daemon.isEmpty())
        daemon = QString::fromUtf8(RAVEL_TEST_DBUS_DAEMON);
#    endif
    expect(!daemon.isEmpty(), QStringLiteral("openUrl step 3: dbus-daemon found for the stub portal"));
    QString const busSocket = tmp.filePath(QStringLiteral("bus"));
    QString const config = tmp.filePath(QStringLiteral("bus.conf"));
    writeTextFile(config, QStringLiteral(
        "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
        "<busconfig><type>session</type><listen>unix:path=%1</listen><auth>EXTERNAL</auth>"
        "<policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>\n")
                              .arg(busSocket).toUtf8());
    QProcess bus;
    bus.setProgram(daemon);
    bus.setArguments({ QStringLiteral("--config-file=") + config, QStringLiteral("--nofork"), QStringLiteral("--nopidfile") });
    bus.start();
    expect(waitUntil([&]() { return QFileInfo::exists(busSocket); }, 5000), QStringLiteral("openUrl step 3: private bus started"));
    QByteArray const address = "unix:path=" + QFile::encodeName(busSocket);
    qputenv("DBUS_SESSION_BUS_ADDRESS", address);

    QThread portalThread;
    portalThread.start();
    StubPortal portal;
    portal.moveToThread(&portalThread);
    QDBusConnection portalBus = QDBusConnection::connectToBus(QString::fromLatin1(address), QStringLiteral("ravel-stub-portal"));
    expect(portalBus.isConnected()
            && portalBus.registerVirtualObject(QStringLiteral("/org/freedesktop/portal/desktop"), &portal)
            && portalBus.registerService(QStringLiteral("org.freedesktop.portal.Desktop")),
        QStringLiteral("openUrl step 3: stub portal is on the bus"));
    expect(QDBusConnection::sessionBus().isConnected(), QStringLiteral("openUrl step 3: Ravel's session bus is the private bus"));

    expect(HostEnvironment::openUrl(web), QStringLiteral("openUrl step 3: the portal opened the web URL"));
    expect(HostEnvironment::openUrl(QUrl::fromLocalFile(localFile)), QStringLiteral("openUrl step 3: the portal opened the local file"));
    QStringList const calls = portal.takeCalls();
    expect(calls == QStringList { QStringLiteral("org.freedesktop.portal.OpenURI.OpenURI ") + web.toString(QUrl::FullyEncoded),
                         QStringLiteral("org.freedesktop.portal.OpenURI.OpenFile ") + localFile },
        QStringLiteral("openUrl step 3: OpenURI for the URL, OpenFile with a descriptor of the file (%1)").arg(calls.join(QStringLiteral(" | "))));
    noBrowserRan(QStringLiteral("openUrl step 3"));

    // 4. No portal either: false, and still no browser.
    portalBus.unregisterService(QStringLiteral("org.freedesktop.portal.Desktop"));
    portalBus.unregisterObject(QStringLiteral("/org/freedesktop/portal/desktop"));
    expect(!HostEnvironment::openUrl(web), QStringLiteral("openUrl step 4: with no xdg-open, gio or portal it returns false"));
    noBrowserRan(QStringLiteral("openUrl step 4"));

    QDBusConnection::disconnectFromBus(QStringLiteral("ravel-stub-portal"));
    portalThread.quit();
    portalThread.wait();
    bus.kill();
    bus.waitForFinished(3000);
#else
    expect(!HostEnvironment::openUrl(web), QStringLiteral("openUrl step 4 (no Qt D-Bus): with no xdg-open or gio it returns false"));
    noBrowserRan(QStringLiteral("openUrl step 4"));
#endif

    HostEnvironment::resetForTesting();
    qputenv("PATH", oldPath);
    if (hadBus)
        qputenv("DBUS_SESSION_BUS_ADDRESS", oldBus);
    else
        qunsetenv("DBUS_SESSION_BUS_ADDRESS");
}

// RAV-58: every way shell/src starts a host program must go through config/HostEnvironment.h, so a new
// launcher can't quietly pass Ravel's own GL variables on. This lists every process launch in the
// source; a new one fails here until it uses HostEnvironment (or is a test gate starting ravel-shell
// or hyprctl, and is added below with its reason).
void testEverySpawnPathUsesHostEnvironment()
{
#if defined(RAVEL_SHELL_SOURCE_DIR)
    QString const root = QStringLiteral(RAVEL_SHELL_SOURCE_DIR);
    struct Rule {
        QString what;
        QRegularExpression pattern;
        // file (relative to shell/) -> how many such lines it may have, and why
        QMap<QString, int> allowed;
    };
    QList<Rule> const rules = {
        { QStringLiteral("posix_spawn without HostEnvironment::Envp"),
            QRegularExpression(QStringLiteral(R"(\bposix_spawnp?\s*\((?!.*hostEnvp\.get\(\)))")), {} },
        { QStringLiteral("posix_spawn with HostEnvironment::Envp"),
            QRegularExpression(QStringLiteral(R"(\bposix_spawnp?\s*\(.*hostEnvp\.get\(\))")),
            { { QStringLiteral("src/actions/ContextActionsManager.cpp"), 1 }, { QStringLiteral("src/credentials/CredentialBackends.cpp"), 1 } } },
        { QStringLiteral("exec*/system/popen"),
            QRegularExpression(QStringLiteral(R"((\bexecv[pe]?\s*\(|\bexecl[pe]?\s*\(|\bfexecve\s*\(|\bexecveat\s*\(|(?<![\w.>])(std)?::system\s*\(|(?<![\w.:>])system\s*\(|\bpopen\s*\())")),
            // The helper launcher runs only the engine helper it stands in for (pinned, then by path),
            // with Ladybird's allowlisted helper environment unchanged.
            {
                { QStringLiteral("tools/ravel-helper-launcher.c"), 2 },
                { QStringLiteral("src/config/HostEnvironment.h"), 1 }, // startReplacement(): Ravel restarting itself
            } },
        { QStringLiteral("the raw environ"), QRegularExpression(QStringLiteral(R"(\benviron\b)")),
            {
                { QStringLiteral("src/config/HostEnvironment.h"), 2 },
                { QStringLiteral("src/verify/VerifyMiniRavelStart.cpp"), 1 }, // --verify-mini-ravel-start: only reads /proc/<pid>/environ
            } },
        { QStringLiteral("QProcess::startDetached (static)"),
            QRegularExpression(QStringLiteral(R"(QProcess::startDetached\s*\()")), {} },
        { QStringLiteral("QDesktopServices::openUrl / Qt.openUrlExternally"),
            QRegularExpression(QStringLiteral(R"((QDesktopServices::openUrl|openUrlExternally)\s*\()")),
            { { QStringLiteral("src/config/HostEnvironment.h"), 1 } } },
        { QStringLiteral("a QProcess object"), QRegularExpression(QStringLiteral(R"(^\s*QProcess\s+\w+\s*[;({])")),
            {
                { QStringLiteral("src/config/HostEnvironment.h"), 1 }, // startDetached() with forHostPrograms()
                { QStringLiteral("src/palette/LauncherHookup.h"), 1 }, // ravel launchers connect: forHostPrograms()
                { QStringLiteral("src/verify/VerifyLifecycle.cpp"), 1 }, // --verify-lifecycle: true
                { QStringLiteral("src/verify/VerifyPalette.cpp"), 1 }, // --verify-palette: the ravel CLI
                { QStringLiteral("src/verify/VerifyAgentBridge.cpp"), 1 }, // --verify-agent-bridge: the ravel CLI
                { QStringLiteral("src/verify/VerifyRenderCheck.cpp"), 2 }, // --verify-media-mpris: hyprctl (2)
                { QStringLiteral("src/verify/VerifySettings.cpp"), 1 }, // --verify-settings: ravel-shell
                { QStringLiteral("src/verify/VerifyWelcome.cpp"), 1 }, // --verify-welcome: ravel-shell itself (killed as the welcome ends)
                { QStringLiteral("src/verify/VerifyAgentLogins.cpp"), 1 }, // --verify-agent-logins: ravel-shell itself
                { QStringLiteral("src/verify/FakeSecretService.cpp"), 1 }, // --verify-agent-logins: a private dbus-daemon
                { QStringLiteral("src/verify/VerifySessionCookies.cpp"), 1 }, // --verify-session-cookies: ravel-shell itself
                { QStringLiteral("src/verify/VerifyMiniRavelStart.cpp"), 2 }, // --verify-mini-ravel-start: ravel-shell itself (2)
                { QStringLiteral("src/verify/VerifyMiniRavels.cpp"), 1 }, // --verify-mini-ravels: the test desktop's own swaymsg or niri
                { QStringLiteral("src/verify/VerifyZoom.cpp"), 1 }, // --verify-zoom: ravel-shell itself (restart persistence)
                { QStringLiteral("src/lifecycle/SmartResumeVerify.cpp"), 1 }, // --verify-resume: ravel-shell itself
                { QStringLiteral("src/engine/SelectDropdownVerify.cpp"), 1 }, // --verify-select: ravel-shell itself at scale 1.33
                { QStringLiteral("src/model/StartPageVerify.cpp"), 1 }, // --verify-start-page: ravel-shell itself at scales 1.6 and 2
                { QStringLiteral("src/engine/ContentBlockerVerify.cpp"), 1 }, // --verify-content-blocker: ravel-shell itself (--headless-read persistence)
                { QStringLiteral("src/engine/PageProblemVerify.cpp"), 1 }, // --verify-crash: ravel-shell itself (--verify-crash-log-probe)
                { QStringLiteral("src/motion/MotionHarness.cpp"), 1 }, // motion harness: a test helper
            } },
        { QStringLiteral("a QProcess on the heap"),
            QRegularExpression(QStringLiteral(R"((\bnew\s+QProcess\b|make_(unique|shared)\s*<\s*QProcess\s*>))")), {} },
        { QStringLiteral("QProcess::execute / startCommand"),
            QRegularExpression(QStringLiteral(R"((QProcess::execute\s*\(|\bstartCommand\s*\())")), {} },
        { QStringLiteral("fork()"), QRegularExpression(QStringLiteral(R"(\bfork\s*\(\s*\))")),
            { { QStringLiteral("src/verify/VerifyLifecycle.cpp"), 2 } } }, // --verify-lifecycle: fake helpers, no exec
        // RAV-48 review: a clone() child could exec a host program past HostEnvironment too. The only
        // one is the direct-placement placeholder, which never execs (and the shell never execs itself
        // in place: a CLONE_VM placeholder would keep the old address space alive).
        { QStringLiteral("clone() / clone3 / vfork()"), QRegularExpression(QStringLiteral(R"((\bclone3?\s*\(|\bvfork\s*\(|\bSYS_clone3?\b))")),
            {
                { QStringLiteral("src/lifecycle/CgroupFreezer.cpp"), 1 },
                { QStringLiteral("src/config/HostEnvironment.h"), 2 }, // startReplacement(): Ravel restarting itself
            } },
    };
    QMap<QString, QMap<QString, int>> found;
    QMap<QString, QStringList> where;
    int scanned = 0;
    for (QString const& sub : { QStringLiteral("src"), QStringLiteral("qml"), QStringLiteral("tools") }) {
        QDirIterator it(root + QLatin1Char('/') + sub, { QStringLiteral("*.cpp"), QStringLiteral("*.h"), QStringLiteral("*.c"), QStringLiteral("*.qml"), QStringLiteral("*.js") },
            QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            QString const path = it.next();
            QString const rel = QDir(root).relativeFilePath(path);
            QFile f(path);
            if (!f.open(QIODevice::ReadOnly))
                continue;
            ++scanned;
            int lineNo = 0;
            for (QByteArray const& raw : f.readAll().split('\n')) {
                ++lineNo;
                QString const line = QString::fromUtf8(raw);
                if (line.trimmed().startsWith(QStringLiteral("//")) || line.trimmed().startsWith(QStringLiteral("*")))
                    continue;
                for (Rule const& r : rules) {
                    if (r.pattern.match(line).hasMatch()) {
                        found[r.what][rel] += 1;
                        where[r.what].append(QStringLiteral("%1:%2").arg(rel).arg(lineNo));
                    }
                }
            }
        }
    }
    expect(scanned > 50, QStringLiteral("spawn scan read shell/src, shell/qml and shell/tools (%1 files)").arg(scanned));
    for (Rule const& r : rules) {
        QMap<QString, int> const& got = found.value(r.what);
        expect(got == r.allowed,
            QStringLiteral("every process launch goes through config/HostEnvironment.h: %1 found at %2 (allowed: %3)")
                .arg(r.what, where.value(r.what).join(QStringLiteral(", ")),
                    r.allowed.isEmpty() ? QStringLiteral("none") : QStringList(r.allowed.keys()).join(QStringLiteral(", "))));
    }
#else
    expect(false, QStringLiteral("RAVEL_SHELL_SOURCE_DIR is not defined for ravel-actions-tests"));
#endif
}

// RAV-48 review: Ravel raises its own soft open-file limit; programs it starts get the user's back.
void testHostProgramsGetTheOriginalFileLimit()
{
    struct rlimit original {};
    if (::getrlimit(RLIMIT_NOFILE, &original) != 0 || original.rlim_max == RLIM_INFINITY || original.rlim_max <= 1024) {
        ++g_skipped;
        std::cout << "SKIP: open-file limit test needs a readable, finite hard limit above 1024\n";
        return;
    }
    struct rlimit raised = original;
    raised.rlim_cur = original.rlim_max;
    struct rlimit userLimit = original;
    userLimit.rlim_cur = 1024;
    ::setrlimit(RLIMIT_NOFILE, &userLimit);
    ::setrlimit(RLIMIT_NOFILE, &raised); // as main() does at start
    HostEnvironment::rememberOriginalFileLimit(1024);
    QString const sh = QStandardPaths::findExecutable(QStringLiteral("sh"));
    QTemporaryDir dir;
    auto readBack = [](QString const& path) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 5000) {
            QFile f(path);
            if (f.open(QIODevice::ReadOnly)) {
                QByteArray const v = f.readAll().trimmed();
                if (!v.isEmpty())
                    return v;
            }
            QThread::msleep(20);
        }
        return QByteArray();
    };
    QString const detachedOut = dir.filePath(QStringLiteral("detached"));
    expect(!sh.isEmpty() && HostEnvironment::startDetached(sh, { QStringLiteral("-c"), QStringLiteral("ulimit -n > '%1.tmp' && mv '%1.tmp' '%1'").arg(detachedOut) }),
        QStringLiteral("startDetached runs sh"));
    QByteArray const detached = readBack(detachedOut);
    expect(detached == "1024", QStringLiteral("a program started with startDetached gets the user's limit 1024 (got '%1', Ravel has %2)")
                                   .arg(QString::fromLatin1(detached)).arg(static_cast<qulonglong>(raised.rlim_cur)));

    QString const spawnedOut = dir.filePath(QStringLiteral("spawned"));
    QByteArray const script = QStringLiteral("sleep 0.3; ulimit -n > '%1.tmp' && mv '%1.tmp' '%1'").arg(spawnedOut).toLocal8Bit();
    QByteArray const shPath = sh.toLocal8Bit();
    char* argv[] = { const_cast<char*>(shPath.constData()), const_cast<char*>("-c"), const_cast<char*>(script.constData()), nullptr };
    HostEnvironment::Envp hostEnvp;
    pid_t pid = 0;
    int const err = ::posix_spawn(&pid, argv[0], nullptr, nullptr, argv, hostEnvp.get());
    if (err == 0)
        HostEnvironment::restoreFileLimitOf(pid);
    QByteArray const spawned = readBack(spawnedOut);
    if (err == 0)
        ::waitpid(pid, nullptr, 0);
    expect(err == 0 && spawned == "1024", QStringLiteral("a posix_spawn()ed program gets the user's limit right after the spawn (got '%1')").arg(QString::fromLatin1(spawned)));

    // A link opened with nothing else changed in Ravel's environment: not through Qt's launcher
    // (which would pass the raised limit on), but xdg-open with the user's limit.
    QString const binDir = dir.filePath(QStringLiteral("bin"));
    QDir().mkpath(binDir);
    QString const openedOut = dir.filePath(QStringLiteral("opened"));
    writeTextFile(binDir + QStringLiteral("/xdg-open"),
        QStringLiteral("#!%1\nulimit -n > '%2.tmp' && mv '%2.tmp' '%2'\n").arg(sh, openedOut).toLocal8Bit(), true);
    QByteArray const oldPath = qgetenv("PATH");
    qputenv("PATH", QFile::encodeName(binDir) + ":" + oldPath);
    HostEnvironment::qtLauncherCallsForTesting() = 0;
    bool const openedOk = HostEnvironment::openUrl(QUrl(QStringLiteral("https://example.com/limit")));
    QByteArray const opened = readBack(openedOut);
    qputenv("PATH", oldPath);
    expect(openedOk && opened == "1024" && HostEnvironment::qtLauncherCallsForTesting() == 0,
        QStringLiteral("a link opened with a raised limit goes to xdg-open with the user's limit (got '%1', Qt launcher calls %2)")
            .arg(QString::fromLatin1(opened))
            .arg(HostEnvironment::qtLauncherCallsForTesting()));

    HostEnvironment::rememberOriginalFileLimit(0);
    ::setrlimit(RLIMIT_NOFILE, &original);
}

// RAV-98 (S5): Ravel disables core dumps for itself and engine helpers; host programs get the
// user's original soft RLIMIT_CORE back, and RAVEL_ALLOW_CORE_DUMPS=1 keeps dumps enabled.
void testHostProgramsGetTheOriginalCoreLimit()
{
    struct rlimit original {};
    if (::getrlimit(RLIMIT_CORE, &original) != 0 || (original.rlim_max != RLIM_INFINITY && original.rlim_max < 65536)) {
        ++g_skipped;
        std::cout << "SKIP: core limit test needs a readable hard limit of at least 65536 bytes\n";
        return;
    }

    QByteArray const oldAllow = qgetenv("RAVEL_ALLOW_CORE_DUMPS");
    bool const hadAllow = qEnvironmentVariableIsSet("RAVEL_ALLOW_CORE_DUMPS");

    // 1. RAVEL_ALLOW_CORE_DUMPS=1 keeps core dumps enabled.
    struct rlimit userLimit = original;
    userLimit.rlim_cur = (original.rlim_max == RLIM_INFINITY || original.rlim_max >= 65536) ? 65536 : original.rlim_max;
    ::setrlimit(RLIMIT_CORE, &userLimit);
    qputenv("RAVEL_ALLOW_CORE_DUMPS", "1");
    HostEnvironment::clearOriginalCoreLimit();
    bool const disabledWhenAllowed = HostEnvironment::disableCoreDumpsForRavel();
    struct rlimit afterAllow {};
    ::getrlimit(RLIMIT_CORE, &afterAllow);
    expect(!disabledWhenAllowed && afterAllow.rlim_cur == userLimit.rlim_cur && !HostEnvironment::originalCoreLimit().changed,
        QStringLiteral("RAVEL_ALLOW_CORE_DUMPS=1 leaves RLIMIT_CORE unchanged (got %1)")
            .arg(static_cast<qulonglong>(afterAllow.rlim_cur)));

    // 2. Default (unset) disables core dumps (soft=0) and remembers the user's limit.
    qunsetenv("RAVEL_ALLOW_CORE_DUMPS");
    bool const disabledOk = HostEnvironment::disableCoreDumpsForRavel();
    struct rlimit afterDisable {};
    ::getrlimit(RLIMIT_CORE, &afterDisable);
    expect(disabledOk && afterDisable.rlim_cur == 0 && afterDisable.rlim_max == original.rlim_max
            && HostEnvironment::originalCoreLimit().changed && HostEnvironment::originalCoreLimit().soft == userLimit.rlim_cur,
        QStringLiteral("disableCoreDumpsForRavel sets soft RLIMIT_CORE=0 while keeping hard limit (got soft=%1)")
            .arg(static_cast<qulonglong>(afterDisable.rlim_cur)));

    // 3. Host programs started via startDetached, posix_spawn + restoreHostLimitsOf, and openUrl get it back.
    QString const sh = QStandardPaths::findExecutable(QStringLiteral("sh"));
    QTemporaryDir dir;
    auto readBack = [](QString const& path) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 5000) {
            QFile f(path);
            if (f.open(QIODevice::ReadOnly)) {
                QByteArray const v = f.readAll().trimmed();
                if (!v.isEmpty())
                    return v;
            }
            QThread::msleep(20);
        }
        return QByteArray();
    };
    QByteArray const expectedBlocks = QByteArray::number(static_cast<qulonglong>(userLimit.rlim_cur / 512));

    QString const detachedOut = dir.filePath(QStringLiteral("core-detached"));
    expect(!sh.isEmpty() && HostEnvironment::startDetached(sh, { QStringLiteral("-c"), QStringLiteral("ulimit -c > '%1.tmp' && mv '%1.tmp' '%1'").arg(detachedOut) }),
        QStringLiteral("startDetached runs sh for core limit test"));
    QByteArray const detached = readBack(detachedOut);
    expect(detached == expectedBlocks,
        QStringLiteral("startDetached restores user RLIMIT_CORE (expected %1 blocks, got '%2')")
            .arg(QString::fromLatin1(expectedBlocks), QString::fromLatin1(detached)));

    QString const spawnedOut = dir.filePath(QStringLiteral("core-spawned"));
    QByteArray const script = QStringLiteral("sleep 0.3; ulimit -c > '%1.tmp' && mv '%1.tmp' '%1'").arg(spawnedOut).toLocal8Bit();
    QByteArray const shPath = sh.toLocal8Bit();
    char* argv[] = { const_cast<char*>(shPath.constData()), const_cast<char*>("-c"), const_cast<char*>(script.constData()), nullptr };
    HostEnvironment::Envp hostEnvp;
    pid_t pid = 0;
    int const err = ::posix_spawn(&pid, argv[0], nullptr, nullptr, argv, hostEnvp.get());
    if (err == 0)
        HostEnvironment::restoreHostLimitsOf(pid);
    QByteArray const spawned = readBack(spawnedOut);
    if (err == 0)
        ::waitpid(pid, nullptr, 0);
    expect(err == 0 && spawned == expectedBlocks,
        QStringLiteral("posix_spawn + restoreHostLimitsOf restores user RLIMIT_CORE (expected %1 blocks, got '%2')")
            .arg(QString::fromLatin1(expectedBlocks), QString::fromLatin1(spawned)));

    QString const binDir = dir.filePath(QStringLiteral("bin"));
    QDir().mkpath(binDir);
    QString const openedOut = dir.filePath(QStringLiteral("core-opened"));
    writeTextFile(binDir + QStringLiteral("/xdg-open"),
        QStringLiteral("#!%1\nulimit -c > '%2.tmp' && mv '%2.tmp' '%2'\n").arg(sh, openedOut).toLocal8Bit(), true);
    QByteArray const oldPath = qgetenv("PATH");
    qputenv("PATH", QFile::encodeName(binDir) + ":" + oldPath);
    HostEnvironment::qtLauncherCallsForTesting() = 0;
    bool const openedOk = HostEnvironment::openUrl(QUrl(QStringLiteral("https://example.com/core-limit")));
    QByteArray const opened = readBack(openedOut);
    qputenv("PATH", oldPath);
    expect(openedOk && opened == expectedBlocks && HostEnvironment::qtLauncherCallsForTesting() == 0,
        QStringLiteral("openUrl with disabled core dumps uses xdg-open with restored RLIMIT_CORE (expected %1, got '%2', qtCalls=%3)")
            .arg(QString::fromLatin1(expectedBlocks), QString::fromLatin1(opened))
            .arg(HostEnvironment::qtLauncherCallsForTesting()));

    HostEnvironment::clearOriginalCoreLimit();
    ::setrlimit(RLIMIT_CORE, &original);
    if (hadAllow)
        qputenv("RAVEL_ALLOW_CORE_DUMPS", oldAllow);
    else
        qunsetenv("RAVEL_ALLOW_CORE_DUMPS");
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // Sandbox RavelConfig completely away from live user ~/.config/ravel.
    QTemporaryDir cfgTmp;
    RavelConfig::instance()->setPersistenceEnabled(false);
    RavelConfig::instance()->loadFromPaths(
        cfgTmp.filePath(QStringLiteral("config.toml")),
        cfgTmp.filePath(QStringLiteral("theme.toml")),
        false);

    testTomlParsingSingleAndMulti();
    testScopeDomainAndInternalPageFiltering();
    testUrlValidationAndJsonSizeCap();
    testFifoAndSizeLimitsAndHotReload();
    testArgvNonShellInjectionAndStdinJsonDelivery();
    testUnixSocketPayloadDelivery();
    testEmbeddedMetadataSanitizationAndTruncation();
    testRelativeXdgFoldersAreIgnored();
    testHostProgramsGetHostEnvironment();
    testOpenUrlFallsBackWithoutQtsLauncher();
    testEverySpawnPathUsesHostEnvironment();
    testHostProgramsGetTheOriginalFileLimit();
    testHostProgramsGetTheOriginalCoreLimit();

    if (g_failures > 0) {
        std::cerr << "ravel-actions-tests: FAILED (" << g_failures << " failure(s))\n";
        return 1;
    }
    if (g_skipped)
        std::cout << "ravel-actions-tests: OK (limit tests skipped=" << g_skipped << ")\n";
    else
        std::cout << "ravel-actions-tests: ALL PASSED\n";
    return 0;
}
