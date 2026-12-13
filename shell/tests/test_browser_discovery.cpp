#include "config/BrowserDiscovery.h"
#include "config/FallbackLauncher.h"
#include "config/RavelConfig.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

using Ravel::BrowserCandidate;
using Ravel::BrowserDiscovery;
using Ravel::DiscoveryEnv;
using Ravel::FallbackLauncher;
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

bool writeFile(QString const& path, QByteArray const& data, bool executable = false)
{
    QFileInfo const fi(path);
    QDir().mkpath(fi.absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    bool const ok = f.write(data) == data.size() && f.flush();
    f.close();
    if (ok && executable)
        ::chmod(QFile::encodeName(path).constData(), 0755);
    return ok;
}

QString createArgRecorderStub(QString const& path, QString const& logPath)
{
    QByteArray const script = QByteArray("#!/bin/sh\n"
                                         "printf 'RUN\\n' >> \"")
        + QFile::encodeName(logPath)
        + QByteArray("\"\n"
                     "for a in \"$@\"; do printf 'ARG:%s\\n' \"$a\" >> \"")
        + QFile::encodeName(logPath)
        + QByteArray("\"; done\n");
    writeFile(path, script, /*executable=*/true);
    return path;
}

QString createStubExe(QString const& path)
{
    writeFile(path, "#!/bin/sh\nexit 0\n", /*executable=*/true);
    return path;
}

BrowserCandidate const* findById(QVector<BrowserCandidate> const& list, QString const& id)
{
    for (auto const& c : list) {
        if (c.id == id)
            return &c;
    }
    return nullptr;
}

void testErikFixturesAndDedupAndMimeapps()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid"));

    QString const userData = tmp.filePath(QStringLiteral("user-share"));
    QString const sysData = tmp.filePath(QStringLiteral("sys-share"));
    QString const flatpakData = tmp.filePath(QStringLiteral("flatpak-share"));
    QString const userConfig = tmp.filePath(QStringLiteral("user-config"));
    QString const binDir = tmp.filePath(QStringLiteral("bin"));

    createStubExe(binDir + QStringLiteral("/appimage-run"));
    createStubExe(binDir + QStringLiteral("/flatpak"));
    createStubExe(binDir + QStringLiteral("/helium"));
    createStubExe(binDir + QStringLiteral("/helium-launcher"));
    createStubExe(binDir + QStringLiteral("/chi"));
    createStubExe(binDir + QStringLiteral("/ask"));
    // Non-launcher CLI on PATH (must NEVER be listed from PATH!)
    createStubExe(binDir + QStringLiteral("/ardia"));

    // ardia.desktop + ardia-nightly.desktop both run appimage-run ... %U -> MUST produce 2 distinct entries!
    writeFile(userData + QStringLiteral("/applications/ardia.desktop"),
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Ardia\n"
        "Exec=appimage-run /opt/appimages/Ardia.AppImage %U\n"
        "MimeType=x-scheme-handler/http;x-scheme-handler/https;\n");
    writeFile(userData + QStringLiteral("/applications/ardia-nightly.desktop"),
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Ardia Nightly\n"
        "Exec=appimage-run /opt/appimages/Ardia-Nightly.AppImage %U\n"
        "MimeType=x-scheme-handler/http;x-scheme-handler/https;\n");

    // helium.desktop (runs launcher) + PATH helium -> MUST dedup to 1 "Helium" (desktop wins!)
    writeFile(sysData + QStringLiteral("/applications/helium.desktop"),
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Helium\n"
        "Exec=helium-launcher %U\n"
        "MimeType=text/html;x-scheme-handler/http;x-scheme-handler/https;\n");

    // Zen Flatpak with [Desktop Action] and @@u %u @@ markers
    writeFile(flatpakData + QStringLiteral("/applications/app.zen_browser.zen.desktop"),
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Zen Browser\n"
        "Exec=flatpak run --branch=stable --arch=x86_64 --command=launch-script.sh --file-forwarding app.zen_browser.zen @@u %u @@\n"
        "MimeType=x-scheme-handler/http;x-scheme-handler/https;\n"
        "\n"
        "[Desktop Action new-window]\n"
        "Name=New Window\n"
        "Exec=flatpak run app.zen_browser.zen --new-window\n");

    // Ladybird Flatpak with [Desktop Action] -> present, autoEligible == false
    writeFile(flatpakData + QStringLiteral("/applications/org.ladybird.Ladybird.desktop"),
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Ladybird\n"
        "Exec=flatpak run --file-forwarding org.ladybird.Ladybird @@u %u @@\n"
        "MimeType=x-scheme-handler/http;x-scheme-handler/https;\n"
        "\n"
        "[Desktop Action private]\n"
        "Name=Private\n"
        "Exec=flatpak run org.ladybird.Ladybird --private\n");

    // chi.desktop (NoDisplay=true) -> excluded
    writeFile(userData + QStringLiteral("/applications/chi.desktop"),
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Chi\n"
        "NoDisplay=true\n"
        "Exec=chi %u\n"
        "MimeType=x-scheme-handler/https;\n");

    // ask.desktop (no http/https MIME) -> excluded
    writeFile(userData + QStringLiteral("/applications/ask.desktop"),
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Ask\n"
        "Exec=ask %u\n"
        "MimeType=text/plain;\n");

    // mimeapps.list setting default https handler to ardia-nightly.desktop
    writeFile(userConfig + QStringLiteral("/mimeapps.list"),
        "[Default Applications]\n"
        "x-scheme-handler/https=ardia-nightly.desktop\n");

    DiscoveryEnv env;
    env.dataDirs = { userData, sysData, flatpakData };
    env.configDirs = { userConfig };
    env.pathDirs = { binDir };
    env.currentDesktops = { QStringLiteral("Hyprland") };
    env.selfExecutable = QCoreApplication::applicationFilePath();

    QVector<BrowserCandidate> const found = BrowserDiscovery::discoverBrowsers(env);

    auto findById = [&](QString const& id) -> BrowserCandidate const* {
        for (auto const& c : found) {
            if (c.id == id)
                return &c;
        }
        return nullptr;
    };

    expect(findById(QStringLiteral("ardia.desktop")) != nullptr, QStringLiteral("ardia.desktop discovered"));
    expect(findById(QStringLiteral("ardia-nightly.desktop")) != nullptr, QStringLiteral("ardia-nightly.desktop discovered"));

    int heliumCount = 0;
    for (auto const& c : found) {
        if (c.name.compare(QStringLiteral("Helium"), Qt::CaseInsensitive) == 0)
            ++heliumCount;
    }
    expect(heliumCount == 1 && findById(QStringLiteral("helium.desktop")) != nullptr,
        QStringLiteral("helium.desktop + PATH helium dedups to 1 Helium (desktop entry wins)"));

    auto const* zen = findById(QStringLiteral("app.zen_browser.zen.desktop"));
    expect(zen != nullptr
            && zen->argTemplate.contains(QStringLiteral("@@u"))
            && zen->argTemplate.contains(QStringLiteral("@@"))
            && !zen->argTemplate.contains(QStringLiteral("--new-window")),
        QStringLiteral("Zen Flatpak entry discovered with @@u %u @@ intact and [Desktop Action] ignored"));

    expect(findById(QStringLiteral("chi.desktop")) == nullptr, QStringLiteral("chi.desktop (NoDisplay) excluded"));
    expect(findById(QStringLiteral("ask.desktop")) == nullptr, QStringLiteral("ask.desktop (no http MIME) excluded"));

    auto const* lb = findById(QStringLiteral("org.ladybird.Ladybird.desktop"));
    expect(lb != nullptr && !lb->autoEligible, QStringLiteral("Ladybird present with autoEligible=false"));

    auto const autoPick = BrowserDiscovery::resolveAuto(found);
    expect(autoPick.has_value() && autoPick->name == QStringLiteral("Ardia Nightly") && autoPick->isSystemDefault,
        QStringLiteral("Auto picks system default 'Ardia Nightly'"));

    // hyprland-mimeapps.list beats mimeapps.list when XDG_CURRENT_DESKTOP=Hyprland
    writeFile(userConfig + QStringLiteral("/hyprland-mimeapps.list"),
        "[Default Applications]\n"
        "x-scheme-handler/https=helium.desktop;\n");
    auto const foundHypr = BrowserDiscovery::discoverBrowsers(env);
    auto const autoHypr = BrowserDiscovery::resolveAuto(foundHypr);
    expect(autoHypr.has_value() && autoHypr->id == QStringLiteral("helium.desktop"),
        QStringLiteral("hyprland-mimeapps.list beats mimeapps.list when XDG_CURRENT_DESKTOP=Hyprland"));

    // Default pointing to ravel.desktop or chi.desktop falls through to priority list (Zen beats Helium)
    writeFile(userConfig + QStringLiteral("/hyprland-mimeapps.list"),
        "[Default Applications]\n"
        "x-scheme-handler/https=ravel.desktop;chi.desktop;\n");
    QFile::remove(userConfig + QStringLiteral("/mimeapps.list"));
    auto const foundFallback = BrowserDiscovery::discoverBrowsers(env);
    auto const autoFallback = BrowserDiscovery::resolveAuto(foundFallback);
    expect(autoFallback.has_value() && autoFallback->id == QStringLiteral("app.zen_browser.zen.desktop"),
        QStringLiteral("ravel.desktop / chi.desktop default falls through to priority list (Zen Browser)"));

    // PATH `ardia` without any desktop entry -> MUST NOT be listed!
    DiscoveryEnv pathOnlyEnv;
    pathOnlyEnv.pathDirs = { binDir };
    pathOnlyEnv.selfExecutable = QCoreApplication::applicationFilePath();
    auto const pathOnlyFound = BrowserDiscovery::discoverBrowsers(pathOnlyEnv);
    bool sawArdia = false;
    for (auto const& c : pathOnlyFound) {
        if (c.configValue.toLower() == QStringLiteral("ardia") || c.name.toLower() == QStringLiteral("ardia"))
            sawArdia = true;
    }
    expect(!sawArdia, QStringLiteral("PATH ardia CLI stub without desktop entry is NEVER listed"));
    expect(BrowserDiscovery::isKnownNonLauncher(QStringLiteral("ardia")), QStringLiteral("ardia is in kKnownNonLaunchers"));
}

void testPrecedenceExclusionsExecAndLimits()
{
    QTemporaryDir tmp;
    QString const userData = tmp.filePath(QStringLiteral("user-share"));
    QString const sysData = tmp.filePath(QStringLiteral("sys-share"));
    QString const binDir = tmp.filePath(QStringLiteral("bin"));

    createStubExe(binDir + QStringLiteral("/firefox"));
    createStubExe(binDir + QStringLiteral("/chromium"));
    createStubExe(binDir + QStringLiteral("/flatpak"));
    createStubExe(binDir + QStringLiteral("/appimage-run"));
    createStubExe(binDir + QStringLiteral("/xdg-open"));
    createStubExe(binDir + QStringLiteral("/gio"));
    createStubExe(binDir + QStringLiteral("/sh"));
    createStubExe(binDir + QStringLiteral("/env"));
    createStubExe(binDir + QStringLiteral("/goodbrowser"));

    // 1. Precedence: user dir shadows system dir; Hidden=true in user dir hides system entry.
    writeFile(sysData + QStringLiteral("/applications/firefox.desktop"),
        "[Desktop Entry]\nType=Application\nName=System Firefox\nExec=firefox %u\nMimeType=x-scheme-handler/https;\n");
    writeFile(userData + QStringLiteral("/applications/firefox.desktop"),
        "[Desktop Entry]\nType=Application\nName=User Firefox\nExec=firefox --private-window %u\nMimeType=x-scheme-handler/https;\n");

    writeFile(sysData + QStringLiteral("/applications/chromium.desktop"),
        "[Desktop Entry]\nType=Application\nName=Chromium\nExec=chromium %u\nMimeType=x-scheme-handler/https;\n");
    writeFile(userData + QStringLiteral("/applications/chromium.desktop"),
        "[Desktop Entry]\nType=Application\nHidden=true\n");

    // 2. Exclusions: ravel.desktop, flatpak Ravel, AppImage Ravel, xdg-open, gio, self executable.
    writeFile(userData + QStringLiteral("/applications/ravel.desktop"),
        "[Desktop Entry]\nType=Application\nName=Ravel\nExec=goodbrowser %u\nMimeType=x-scheme-handler/https;\n");
    writeFile(userData + QStringLiteral("/applications/ravel-fp.desktop"),
        "[Desktop Entry]\nType=Application\nName=Ravel FP\nExec=flatpak run com.ravelbrowser.Ravel %u\nMimeType=x-scheme-handler/https;\n");
    writeFile(userData + QStringLiteral("/applications/ravel-ai.desktop"),
        "[Desktop Entry]\nType=Application\nName=Ravel AI\nExec=appimage-run /opt/Ravel.AppImage %u\nMimeType=x-scheme-handler/https;\n");
    writeFile(userData + QStringLiteral("/applications/disp1.desktop"),
        "[Desktop Entry]\nType=Application\nName=Disp1\nExec=xdg-open %u\nMimeType=x-scheme-handler/https;\n");
    writeFile(userData + QStringLiteral("/applications/disp2.desktop"),
        "[Desktop Entry]\nType=Application\nName=Disp2\nExec=gio open %u\nMimeType=x-scheme-handler/https;\n");
    writeFile(userData + QStringLiteral("/applications/self.desktop"),
        QStringLiteral("[Desktop Entry]\nType=Application\nName=Self\nExec=%1 %u\nMimeType=x-scheme-handler/https;\n")
            .arg(QCoreApplication::applicationFilePath())
            .toUtf8());

    // 3. Exec edge cases (bad entries rejected, valid entries parsed faithfully).
    writeFile(userData + QStringLiteral("/applications/bad-quoted-u.desktop"),
        "[Desktop Entry]\nType=Application\nName=BadQuotedU\nExec=goodbrowser \"%u\"\nMimeType=x-scheme-handler/https;\n");
    writeFile(userData + QStringLiteral("/applications/bad-semicolon.desktop"),
        "[Desktop Entry]\nType=Application\nName=BadSemi\nExec=goodbrowser %u; id\nMimeType=x-scheme-handler/https;\n");
    writeFile(userData + QStringLiteral("/applications/bad-pipe.desktop"),
        "[Desktop Entry]\nType=Application\nName=BadPipe\nExec=goodbrowser %u | cat\nMimeType=x-scheme-handler/https;\n");
    writeFile(userData + QStringLiteral("/applications/bad-shell.desktop"),
        "[Desktop Entry]\nType=Application\nName=BadShell\nExec=sh -c \"goodbrowser\"\nMimeType=x-scheme-handler/https;\n");
    writeFile(userData + QStringLiteral("/applications/bad-env-shell.desktop"),
        "[Desktop Entry]\nType=Application\nName=BadEnvShell\nExec=env FOO=1 sh -c \"goodbrowser\"\nMimeType=x-scheme-handler/https;\n");

    // Valid complex Exec: quoted arg with escaped quote, %i %c %k %%, deprecated %d, embedded --app=%u
    writeFile(userData + QStringLiteral("/applications/complex-ok.desktop"),
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Complex Browser\n"
        "Exec=goodbrowser \"--title=My \\\"App\\\"\" %i %d --name=%c --file=%k --pct=%% --app=%u\n"
        "MimeType=x-scheme-handler/https;\n");

    // Valid Exec with no field code -> URL appended
    writeFile(userData + QStringLiteral("/applications/no-field.desktop"),
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=No Field Browser\n"
        "Exec=goodbrowser --new-tab\n"
        "MimeType=x-scheme-handler/https;\n");

    // 4. Limits: > 64 KiB file skipped, FIFO skipped without blocking!
    QByteArray bigDesktop = "[Desktop Entry]\nType=Application\nName=Huge\nExec=goodbrowser %u\nMimeType=x-scheme-handler/https;\n#";
    bigDesktop.append(QByteArray(66 * 1024, 'x'));
    writeFile(userData + QStringLiteral("/applications/huge.desktop"), bigDesktop);

    QString const fifoPath = userData + QStringLiteral("/applications/trap.desktop");
    expect(::mkfifo(QFile::encodeName(fifoPath).constData(), 0600) == 0, QStringLiteral("mkfifo trap.desktop"));

    DiscoveryEnv env;
    env.dataDirs = { userData, sysData };
    env.pathDirs = { binDir };
    env.selfExecutable = QCoreApplication::applicationFilePath();

    QElapsedTimer timer;
    timer.start();
    auto const found = BrowserDiscovery::discoverBrowsers(env);
    expect(timer.elapsed() < 2000, QStringLiteral("FIFO trap.desktop skipped without blocking"));

    auto hasId = [&](QString const& id) {
        for (auto const& c : found) {
            if (c.id == id)
                return true;
        }
        return false;
    };

    // Check precedence
    bool foundUserFirefox = false;
    for (auto const& c : found) {
        if (c.id == QStringLiteral("firefox.desktop"))
            foundUserFirefox = (c.name == QStringLiteral("User Firefox"));
    }
    expect(foundUserFirefox, QStringLiteral("user dir shadows system dir for firefox.desktop"));
    expect(!hasId(QStringLiteral("chromium.desktop")), QStringLiteral("Hidden=true in user dir hides system chromium.desktop"));

    // Check exclusions
    expect(!hasId(QStringLiteral("ravel.desktop")), QStringLiteral("ravel.desktop excluded"));
    expect(!hasId(QStringLiteral("ravel-fp.desktop")), QStringLiteral("flatpak com.ravelbrowser.Ravel excluded"));
    expect(!hasId(QStringLiteral("ravel-ai.desktop")), QStringLiteral("Ravel.AppImage excluded"));
    expect(!hasId(QStringLiteral("disp1.desktop")), QStringLiteral("xdg-open excluded"));
    expect(!hasId(QStringLiteral("disp2.desktop")), QStringLiteral("gio excluded"));
    expect(!hasId(QStringLiteral("self.desktop")), QStringLiteral("test binary self executable excluded"));
    expect(!hasId(QStringLiteral("bad-quoted-u.desktop")), QStringLiteral("quoted \"%u\" rejected"));
    expect(!hasId(QStringLiteral("bad-semicolon.desktop")), QStringLiteral("unquoted ';' rejected"));
    expect(!hasId(QStringLiteral("bad-pipe.desktop")), QStringLiteral("unquoted '|' rejected"));
    expect(!hasId(QStringLiteral("bad-shell.desktop")), QStringLiteral("sh -c rejected"));
    expect(!hasId(QStringLiteral("bad-env-shell.desktop")), QStringLiteral("env sh -c rejected"));
    expect(!hasId(QStringLiteral("huge.desktop")), QStringLiteral("65 KiB desktop file skipped"));
    expect(!hasId(QStringLiteral("trap.desktop")), QStringLiteral("FIFO desktop file skipped"));

    // Check complex Exec expansion
    auto const complexSpec = BrowserDiscovery::resolveLaunch(
        QStringLiteral("complex-ok.desktop"),
        QStringLiteral("https://example.com/a?x=1&y=2"),
        found,
        env);
    expect(complexSpec.has_value(), QStringLiteral("complex-ok.desktop resolves"));
    if (complexSpec.has_value()) {
        expect(complexSpec->args.contains(QStringLiteral("--title=My \"App\"")), QStringLiteral("quoted escapes decoded"));
        expect(complexSpec->args.contains(QStringLiteral("--name=Complex Browser")), QStringLiteral("%c expanded"));
        expect(complexSpec->args.contains(QStringLiteral("--file=") + userData + QStringLiteral("/applications/complex-ok.desktop")),
            QStringLiteral("%k expanded"));
        expect(complexSpec->args.contains(QStringLiteral("--pct=%")), QStringLiteral("%% expanded to %"));
        expect(complexSpec->args.contains(QStringLiteral("--app=https://example.com/a?x=1&y=2")),
            QStringLiteral("embedded --app=%u substituted"));
        expect(!complexSpec->args.contains(QStringLiteral("%i")) && !complexSpec->args.contains(QStringLiteral("%d")),
            QStringLiteral("%i and deprecated %d dropped"));
    }

    // Check no-field-code appends URL
    auto const noFieldSpec = BrowserDiscovery::resolveLaunch(
        QStringLiteral("no-field.desktop"),
        QStringLiteral("https://example.org"),
        found,
        env);
    expect(noFieldSpec.has_value()
            && noFieldSpec->args == QStringList({ QStringLiteral("--new-tab"), QStringLiteral("https://example.org") }),
        QStringLiteral("no field code appends URL"));

    // 5. 4001st file limit test
    QTemporaryDir limitDir;
    QString const limApps = limitDir.filePath(QStringLiteral("share/applications"));
    QDir().mkpath(limApps);
    // Create 4000 minimal non-browser desktop files (0000..3999) + 1 valid browser at zzzz-4001.desktop.
    for (int i = 0; i < 4000; ++i) {
        QString const name = QStringLiteral("%1.desktop").arg(i, 4, 10, QLatin1Char('0'));
        writeFile(limApps + QLatin1Char('/') + name, "[Desktop Entry]\nType=Link\n");
    }
    writeFile(limApps + QStringLiteral("/zzzz-4001.desktop"),
        "[Desktop Entry]\nType=Application\nName=OverflowBrowser\nExec=goodbrowser %u\nMimeType=x-scheme-handler/https;\n");
    DiscoveryEnv limitEnv;
    limitEnv.dataDirs = { limitDir.filePath(QStringLiteral("share")) };
    limitEnv.pathDirs = { binDir };
    auto const limitFound = BrowserDiscovery::discoverBrowsers(limitEnv);
    bool foundOverflow = false;
    for (auto const& c : limitFound) {
        if (c.id == QStringLiteral("zzzz-4001.desktop"))
            foundOverflow = true;
    }
    expect(!foundOverflow, QStringLiteral("4001st desktop file is ignored by 4000-file cap"));
}

void testAllFiveLaunchFormsAndBackgroundThread()
{
    QTemporaryDir tmp;
    QString const dataDir = tmp.filePath(QStringLiteral("share"));
    QString const binDir = tmp.filePath(QStringLiteral("bin"));
    QString const spacedDir = tmp.filePath(QStringLiteral("dir with space"));
    QString const logFile = tmp.filePath(QStringLiteral("argv.log"));

    QString const firefoxStub = createArgRecorderStub(binDir + QStringLiteral("/firefox"), logFile);
    QString const spacedStub = createArgRecorderStub(spacedDir + QStringLiteral("/my browser"), logFile);
    QString const flatpakStub = createArgRecorderStub(binDir + QStringLiteral("/flatpak"), logFile);
    Q_UNUSED(firefoxStub);
    Q_UNUSED(flatpakStub);

    writeFile(dataDir + QStringLiteral("/applications/custom-fp.desktop"),
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Custom FP\n"
        "Exec=flatpak run org.example.Browser %u\n"
        "MimeType=x-scheme-handler/https;\n");

    DiscoveryEnv env;
    env.dataDirs = { dataDir };
    env.pathDirs = { binDir };
    env.selfExecutable = QCoreApplication::applicationFilePath();

    QVector<BrowserCandidate> const discovered = BrowserDiscovery::discoverBrowsers(env);
    QString const testUrl = QStringLiteral("https://example.com/watch?v=1&list=2");

    // Form 1: "auto"
    auto const s1 = BrowserDiscovery::resolveLaunch(QStringLiteral("auto"), testUrl, discovered, env);
    expect(s1.has_value() && s1->displayName == QStringLiteral("Firefox") && s1->args == QStringList { testUrl },
        QStringLiteral("resolveLaunch form 1 (auto) resolves Firefox"));

    // Form 2: ".desktop" ID
    auto const s2 = BrowserDiscovery::resolveLaunch(QStringLiteral("custom-fp.desktop"), testUrl, discovered, env);
    expect(s2.has_value()
            && s2->args == QStringList({ QStringLiteral("run"), QStringLiteral("org.example.Browser"), testUrl }),
        QStringLiteral("resolveLaunch form 2 (.desktop ID) expands argv cleanly"));

    // Form 3: Existing executable path with spaces
    auto const s3 = BrowserDiscovery::resolveLaunch(spacedStub, testUrl, discovered, env);
    expect(s3.has_value() && s3->program == QDir::cleanPath(QFileInfo(spacedStub).absoluteFilePath()) && s3->args == QStringList { testUrl },
        QStringLiteral("resolveLaunch form 3 (executable path with spaces)"));

    // Form 4: Multi-token command line (rejects shell, accepts valid command with %u)
    auto const s4Bad = BrowserDiscovery::resolveLaunch(QStringLiteral("sh -c echo"), testUrl, discovered, env);
    expect(!s4Bad.has_value(), QStringLiteral("resolveLaunch form 4 rejects shell"));
    auto const s4Good = BrowserDiscovery::resolveLaunch(
        QStringLiteral("flatpak run org.example.Browser --open %u"), testUrl, discovered, env);
    expect(s4Good.has_value()
            && s4Good->args == QStringList({ QStringLiteral("run"), QStringLiteral("org.example.Browser"), QStringLiteral("--open"), testUrl }),
        QStringLiteral("resolveLaunch form 4 splits command and substitutes %u"));

    // Form 5: Bare name on PATH
    auto const s5 = BrowserDiscovery::resolveLaunch(QStringLiteral("firefox"), testUrl, discovered, env);
    expect(s5.has_value() && s5->args == QStringList { testUrl },
        QStringLiteral("resolveLaunch form 5 (bare name)"));

    // Actually launch Form 2 via QProcess::startDetached and verify exact argv recorded without shell interpolation!
    expect(QProcess::startDetached(s2->program, s2->args), QStringLiteral("startDetached form 2 stub"));
    QElapsedTimer waitLog;
    waitLog.start();
    QByteArray logBytes;
    while (waitLog.elapsed() < 1500) {
        QFile lf(logFile);
        if (lf.open(QIODevice::ReadOnly)) {
            logBytes = lf.readAll();
            if (logBytes.contains("ARG:https://example.com/watch?v=1&list=2"))
                break;
        }
        ::usleep(15000);
    }
    expect(logBytes.contains("ARG:run\nARG:org.example.Browser\nARG:https://example.com/watch?v=1&list=2\n"),
        QStringLiteral("stub received exact argv with URL as one argument and zero shell expansion"));

    // Background discovery thread assertion (§4.2)
    FallbackLauncher launcher(nullptr);
    launcher.setDiscoveryEnvForTesting(env);
    std::atomic<bool> ranOffGuiThread { false };
    std::atomic<bool> hookCalled { false };
    QThread* mainThread = QCoreApplication::instance()->thread();
    launcher.setDiscoveryThreadHookForTesting([&]() {
        hookCalled.store(true);
        ranOffGuiThread.store(QThread::currentThread() != mainThread);
    });

    QEventLoop loop;
    QObject::connect(&launcher, &FallbackLauncher::availableBrowsersChanged, &loop, &QEventLoop::quit);
    launcher.refreshBrowsers();
    QTimer::singleShot(2000, &loop, &QEventLoop::quit);
    if (launcher.discovering())
        loop.exec();

    expect(hookCalled.load() && ranOffGuiThread.load(),
        QStringLiteral("FallbackLauncher::refreshBrowsers runs discovery off the GUI thread"));
    expect(!launcher.discovering() && launcher.availableBrowsers().size() >= 2,
        QStringLiteral("FallbackLauncher populated availableBrowsers from background scan"));
    expect(launcher.autoBrowserName() == QStringLiteral("Firefox"),
        QStringLiteral("FallbackLauncher autoBrowserName populated cleanly"));
}

void testSymlinkMulticallAndShortDetail()
{
    QTemporaryDir root;
    expect(root.isValid(), QStringLiteral("symlink temp dir created"));

    QString const storeDir = root.filePath(QStringLiteral("store"));
    QString const binDir = root.filePath(QStringLiteral("sw/bin"));
    QString const dataDir = root.filePath(QStringLiteral("share"));
    QString const logFile = root.filePath(QStringLiteral("multicall-argv.log"));

    // Multi-call stub recording argv[0] and all args
    QString const multicallTarget = storeDir + QStringLiteral("/coreutils");
    QString const appimageBwrapTarget = storeDir + QStringLiteral("/axc8zd0h4kv4bjqkbd767cl0df94rga1-appimage-run-bwrap");
    QString const realHeliumTarget = storeDir + QStringLiteral("/real-helium-bin");
    QString const realShTarget = storeDir + QStringLiteral("/sh");
    QString const realXdgOpenTarget = storeDir + QStringLiteral("/xdg-open");

    QByteArray const argvLoggerScript = QByteArrayLiteral("#!/bin/sh\n{\n  printf 'ARGV0:%s\\n' \"$0\"\n  for a in \"$@\"; do printf 'ARG:%s\\n' \"$a\"; done\n} > ")
        + QFile::encodeName(logFile) + QByteArrayLiteral("\n");
    writeFile(multicallTarget, argvLoggerScript, /*executable=*/true);
    writeFile(appimageBwrapTarget, argvLoggerScript, /*executable=*/true);
    writeFile(realHeliumTarget, argvLoggerScript, /*executable=*/true);
    createStubExe(realShTarget);
    createStubExe(realXdgOpenTarget);

    QDir().mkpath(binDir);
    QString const envSymlink = binDir + QStringLiteral("/env");
    QString const appimageSymlink = binDir + QStringLiteral("/appimage-run");
    QString const heliumSymlink = binDir + QStringLiteral("/helium");
    QString const heliumAltSymlink = binDir + QStringLiteral("/helium-alt");
    QString const shSymlink = binDir + QStringLiteral("/sh");
    QString const disguisedDispatcher = binDir + QStringLiteral("/fake-browser");
    QString const xdgOpenSymlink = binDir + QStringLiteral("/xdg-open");

    expect(QFile::link(multicallTarget, envSymlink), QStringLiteral("linked env -> coreutils"));
    expect(QFile::link(appimageBwrapTarget, appimageSymlink), QStringLiteral("linked appimage-run -> hash-appimage-run-bwrap"));
    expect(QFile::link(realHeliumTarget, heliumSymlink), QStringLiteral("linked helium -> real-helium-bin"));
    expect(QFile::link(realHeliumTarget, heliumAltSymlink), QStringLiteral("linked helium-alt -> real-helium-bin"));
    expect(QFile::link(realShTarget, shSymlink), QStringLiteral("linked sh -> real sh"));
    expect(QFile::link(realXdgOpenTarget, disguisedDispatcher), QStringLiteral("linked fake-browser -> xdg-open"));
    expect(QFile::link(realHeliumTarget, xdgOpenSymlink), QStringLiteral("linked xdg-open -> real-helium-bin"));

    // Desktop entries:
    // 1. Valid AppImage via symlinked appimage-run
    writeFile(dataDir + QStringLiteral("/applications/ardia.desktop"),
        "[Desktop Entry]\nType=Application\nName=Ardia\nExec=appimage-run /opt/Ardia.AppImage %U\nMimeType=x-scheme-handler/https;\n");
    // 2. Valid env-wrapped browser via symlinked env -> coreutils
    writeFile(dataDir + QStringLiteral("/applications/helium-env.desktop"),
        "[Desktop Entry]\nType=Application\nName=Helium Env\nExec=env OZONE_PLATFORM=wayland helium %U\nMimeType=x-scheme-handler/https;\n");
    // 3. Malicious/shell env wrapper via symlinked env -> coreutils (MUST be rejected!)
    writeFile(dataDir + QStringLiteral("/applications/bad-env-shell.desktop"),
        "[Desktop Entry]\nType=Application\nName=Bad Env Shell\nExec=env FOO=1 sh -c \"echo %u\"\nMimeType=x-scheme-handler/https;\n");
    // 4. Two desktop entries using different symlinks to the same canonical helium target (MUST dedup!)
    writeFile(dataDir + QStringLiteral("/applications/helium-a.desktop"),
        "[Desktop Entry]\nType=Application\nName=Helium A\nExec=helium %U\nMimeType=x-scheme-handler/https;\n");
    writeFile(dataDir + QStringLiteral("/applications/helium-b.desktop"),
        "[Desktop Entry]\nType=Application\nName=Helium B\nExec=helium-alt %U\nMimeType=x-scheme-handler/https;\n");
    // 5. Disguised dispatcher & symlink named xdg-open (MUST be rejected!)
    writeFile(dataDir + QStringLiteral("/applications/disguised-dispatcher.desktop"),
        "[Desktop Entry]\nType=Application\nName=Fake\nExec=fake-browser %u\nMimeType=x-scheme-handler/https;\n");
    writeFile(dataDir + QStringLiteral("/applications/named-xdg.desktop"),
        "[Desktop Entry]\nType=Application\nName=NamedXdg\nExec=xdg-open %u\nMimeType=x-scheme-handler/https;\n");

    DiscoveryEnv env;
    env.dataDirs = { dataDir };
    env.pathDirs = { binDir };
    env.selfExecutable = QStringLiteral("/usr/bin/ravel-shell");

    auto const discovered = BrowserDiscovery::discoverBrowsers(env);

    // (b) env wrapping shell rejected even when env -> coreutils
    expect(findById(discovered, QStringLiteral("bad-env-shell.desktop")) == nullptr,
        QStringLiteral("env -> coreutils wrapping sh is rejected in desktop discovery"));
    auto const envShellForm4 = BrowserDiscovery::resolveLaunch(
        QStringLiteral("env FOO=1 sh -c echo"), QStringLiteral("https://example.com"), discovered, env);
    expect(!envShellForm4.has_value(),
        QStringLiteral("env -> coreutils wrapping sh is rejected in resolveLaunch form 4"));

    // Dispatcher safety checks both non-canonical and canonical names
    expect(findById(discovered, QStringLiteral("disguised-dispatcher.desktop")) == nullptr,
        QStringLiteral("symlink to xdg-open rejected by canonical dispatcher check"));
    expect(findById(discovered, QStringLiteral("named-xdg.desktop")) == nullptr,
        QStringLiteral("symlink named xdg-open rejected by non-canonical dispatcher check"));

    // (a) & (c) appimage-run symlink preserved for launch, detail, and preview
    auto const* ardia = findById(discovered, QStringLiteral("ardia.desktop"));
    expect(ardia != nullptr, QStringLiteral("ardia.desktop discovered via symlinked appimage-run"));
    if (ardia) {
        expect(ardia->program == QDir::cleanPath(appimageSymlink),
            QStringLiteral("ardia program preserves non-canonical appimage-run symlink"));
        expect(ardia->detail == QStringLiteral("AppImage"),
            QStringLiteral("appimage-run symlink still classified as AppImage detail"));
    }
    auto const ardiaLaunch = BrowserDiscovery::resolveLaunch(
        QStringLiteral("ardia.desktop"), QStringLiteral("https://example.com"), discovered, env);
    expect(ardiaLaunch.has_value()
            && ardiaLaunch->program == QDir::cleanPath(appimageSymlink)
            && ardiaLaunch->commandPreview == QStringLiteral("appimage-run /opt/Ardia.AppImage"),
        QStringLiteral("appimage-run launch preserves symlink program and clean preview"));

    // (a) env-wrapped browser preserves env symlink (not coreutils)
    auto const* heliumEnv = findById(discovered, QStringLiteral("helium-env.desktop"));
    expect(heliumEnv != nullptr && heliumEnv->program == QDir::cleanPath(envSymlink),
        QStringLiteral("env-wrapped desktop entry preserves non-canonical env symlink"));

    // (d) Dedup merges helium-a (helium) and helium-b (helium-alt) sharing canonical target,
    //     and keeps non-canonical symlink path + clean dir detail
    auto const* heliumA = findById(discovered, QStringLiteral("helium-a.desktop"));
    auto const* heliumB = findById(discovered, QStringLiteral("helium-b.desktop"));
    expect(heliumA != nullptr && heliumB == nullptr,
        QStringLiteral("dedup merges two symlinks pointing to same canonical target"));
    if (heliumA) {
        expect(heliumA->program == QDir::cleanPath(heliumSymlink),
            QStringLiteral("helium-a preserves non-canonical symlink path"));
        expect(heliumA->detail == QDir::cleanPath(binDir),
            QStringLiteral("path-only browser detail shows clean non-canonical directory"));
    }
    expect(findById(discovered, QStringLiteral("path:helium")) == nullptr,
        QStringLiteral("PATH helium shadowed by desktop entry with same canonical target"));

    // (a) Form 3 (direct symlink path) and Form 5 (bare name) preserve symlink path & argv[0]
    auto const form3 = BrowserDiscovery::resolveLaunch(
        heliumSymlink, QStringLiteral("https://example.com/test"), discovered, env);
    expect(form3.has_value()
            && form3->program == QDir::cleanPath(heliumSymlink)
            && form3->commandPreview == QStringLiteral("helium"),
        QStringLiteral("resolveLaunch form 3 preserves symlink path and preview"));
    auto const form5 = BrowserDiscovery::resolveLaunch(
        QStringLiteral("helium"), QStringLiteral("https://example.com/test"), discovered, env);
    expect(form5.has_value() && form5->program == QDir::cleanPath(heliumSymlink),
        QStringLiteral("resolveLaunch form 5 preserves symlink path"));

    // Actually exec the symlinked stub and prove argv[0] is the symlink path, NOT the canonical target!
    expect(QProcess::startDetached(form5->program, form5->args), QStringLiteral("startDetached symlinked helium stub"));
    QElapsedTimer waitLog;
    waitLog.start();
    QByteArray logBytes;
    while (waitLog.elapsed() < 1500) {
        QFile lf(logFile);
        if (lf.open(QIODevice::ReadOnly)) {
            logBytes = lf.readAll();
            if (logBytes.contains("ARG:https://example.com/test"))
                break;
        }
        ::usleep(15000);
    }
    expect(logBytes.contains("ARGV0:" + QFile::encodeName(QDir::cleanPath(heliumSymlink)) + "\n"),
        QStringLiteral("launched process received symlink path as argv[0], not canonical target"));
}

}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-browser-discovery-tests"));

    testErikFixturesAndDedupAndMimeapps();
    testPrecedenceExclusionsExecAndLimits();
    testAllFiveLaunchFormsAndBackgroundThread();
    testSymlinkMulticallAndShortDetail();

    if (g_failures > 0) {
        std::cerr << g_failures << " browser discovery test(s) failed\n";
        return 1;
    }
    std::cout << "All ravel-browser-discovery-tests passed!\n";
    return 0;
}
