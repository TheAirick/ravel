#include "actions/ContextActionParser.h"
#include "actions/ContextActionsManager.h"
#include "config/RavelConfig.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <atomic>
#include <cstring>
#include <functional>
#include <iostream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

using Ravel::ContextAction;
using Ravel::ContextActionParser;
using Ravel::ContextActionPayload;
using Ravel::ContextActionsManager;
using Ravel::RavelConfig;

namespace {

int g_failures = 0;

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
    QString const freshDir = tmp.filePath(QStringLiteral("fresh-actions"));
    mgr.setActionsDirForTesting(freshDir, false);
    mgr.setOpenFolderHookForTesting([&](QString const& path) {
        openedFolder = path;
        return true;
    });
    expect(mgr.openActionsFolder(), QStringLiteral("openActionsFolder succeeds"));
    expect(openedFolder == freshDir, QStringLiteral("openActionsFolder opened sandboxed dir"));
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

    if (g_failures > 0) {
        std::cerr << "ravel-actions-tests: FAILED (" << g_failures << " failure(s))\n";
        return 1;
    }
    std::cout << "ravel-actions-tests: ALL PASSED\n";
    return 0;
}
