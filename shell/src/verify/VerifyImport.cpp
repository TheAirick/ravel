#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "importer/BrowserImportService.h"
#include "model/TabManager.h"
#include "verify/RowHighlightCheck.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1Char>
#include <QList>
#include <QMetaObject>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <algorithm>
#include <atomic>
#include <functional>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

bool runVerifyImport(VerifyContext& ctx)
{
    QTimer::singleShot(120, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto const& verifySandboxSessionPath = ctx.verifySandboxSessionPath;
        auto const& realUserRavelConfigDir = ctx.snapshots.realUserRavelConfigDir;
        auto const& realUserRavelExistedBefore = ctx.snapshots.realUserRavelExistedBefore;
        auto const& realUserRavelMtimeBefore = ctx.snapshots.realUserRavelMtimeBefore;
        auto const& realUserRavelStateDir = ctx.snapshots.realUserRavelStateDir;
        auto const& realUserStateExistedBefore = ctx.snapshots.realUserStateExistedBefore;
        auto const& realUserStateMtimeBefore = ctx.snapshots.realUserStateMtimeBefore;
        auto const& realBrowserSnapshotsBefore = ctx.snapshots.realBrowserSnapshotsBefore;
        QObject* rootObj = engine.rootObjects().constFirst();
                int importFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-import [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL");
                    if (!detail.isEmpty())
                        std::cout << " — " << detail.toStdString();
                    std::cout << '\n' << std::flush;
                    if (!ok)
                        ++importFailures;
                };

                auto pumpMs = [&](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        QThread::msleep(5);
                    }
                };
                auto pumpUntil = [&](std::function<bool()> pred, int timeoutMs = 4000) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        if (pred())
                            return true;
                        QThread::msleep(5);
                    }
                    return pred();
                };
                auto findQuickItem = [](QQuickItem* root, QString const& objectName) -> QQuickItem* {
                    if (!root)
                        return nullptr;
                    QVector<QQuickItem*> stack { root };
                    while (!stack.isEmpty()) {
                        QQuickItem* cur = stack.takeLast();
                        if (cur->objectName() == objectName)
                            return cur;
                        for (QQuickItem* ch : cur->childItems()) {
                            if (ch)
                                stack.append(ch);
                        }
                    }
                    return nullptr;
                };
                auto writeFixtureFile = [](QString const& path, QByteArray const& bytes) -> bool {
                    QDir().mkpath(QFileInfo(path).absolutePath());
                    QFile f(path);
                    return f.open(QIODevice::WriteOnly | QIODevice::Truncate)
                        && f.write(bytes) == bytes.size() && f.flush();
                };
                struct FileFp {
                    QByteArray sha256;
                    qint64 size { -1 };
                    qint64 mtimeSec { 0 };
                    qint64 mtimeNsec { 0 };
                };
                auto fpOf = [](QString const& path) -> FileFp {
                    FileFp fp;
                    struct stat st {};
                    if (::stat(QFile::encodeName(path).constData(), &st) == 0) {
                        fp.size = static_cast<qint64>(st.st_size);
                        fp.mtimeSec = static_cast<qint64>(st.st_mtim.tv_sec);
                        fp.mtimeNsec = static_cast<qint64>(st.st_mtim.tv_nsec);
                    }
                    QFile f(path);
                    if (f.open(QIODevice::ReadOnly)) {
                        QCryptographicHash h(QCryptographicHash::Sha256);
                        h.addData(f.readAll());
                        fp.sha256 = h.result();
                    }
                    return fp;
                };
                auto readRssBytes = []() -> qint64 {
                    QFile f(QStringLiteral("/proc/self/statm"));
                    if (!f.open(QIODevice::ReadOnly))
                        return 0;
                    QList<QByteArray> const parts = f.readAll().trimmed().split(' ');
                    if (parts.size() < 2)
                        return 0;
                    qint64 const residentPages = parts.at(1).toLongLong();
                    long const pageSize = ::sysconf(_SC_PAGESIZE);
                    return residentPages * (pageSize > 0 ? pageSize : 4096);
                };

                auto* rootWindow = qobject_cast<QQuickWindow*>(rootObj);
                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* svc = Ravel::BrowserImportService::instance();
                if (!rootWindow || !tabMgr || !svc || !verifyConfigSandboxDir) {
                    reportStep(QStringLiteral("bootstrap"), false, QStringLiteral("missing rootWindow/tabManager/service/sandbox"));
                    QCoreApplication::exit(1);
                    return;
                }

                QString const sbRoot = QFileInfo(verifyConfigSandboxDir->path()).canonicalFilePath();
                QString const sbHome = verifyConfigSandboxDir->filePath(QStringLiteral("home"));
                QString const sbCfg = verifyConfigSandboxDir->filePath(QStringLiteral("config"));
                QString const sbData = verifyConfigSandboxDir->filePath(QStringLiteral("data"));
                QString const sbCache = verifyConfigSandboxDir->filePath(QStringLiteral("cache"));

                // ---- Build synthetic browser fixtures strictly inside sandbox ----
                QStringList watchedFixtureFiles;
                QStringList watchedFixtureDirs;

                // 1) Chromium: Default ("Personal") + Profile 1 ("Work") + planted gaia_name + folder hierarchy
                QString const chromRoot = sbCfg + QStringLiteral("/chromium");
                QString const chromLocalState = chromRoot + QStringLiteral("/Local State");
                QString const chromDefBm = chromRoot + QStringLiteral("/Default/Bookmarks");
                QString const chromDefPrefs = chromRoot + QStringLiteral("/Default/Preferences");
                QString const chromP1Bm = chromRoot + QStringLiteral("/Profile 1/Bookmarks");
                writeFixtureFile(chromLocalState,
                    R"JSON({"profile":{"info_cache":{"Default":{"name":"Personal","gaia_name":"SECRET_GAIA_DO_NOT_LEAK","user_name":"secret@example.test"},"Profile 1":{"name":"Work"}}}})JSON");

                // Chromium Default bookmarks:
                // - toolbar loose: 1
                // - toolbar F -> G -> H -> I (deep bookmark) + F -> G (direct bookmark) + EmptyFolder
                // - other loose: 1
                // - pinned_tabs: 2
                // Expected plan: folders = 4 (F, G, "G / H / I", Other Bookmarks), bookmarks = 4, pinned = 2
                QJsonObject const chromDefDoc {
                    { QStringLiteral("version"), 1 },
                    { QStringLiteral("roots"), QJsonObject {
                          { QStringLiteral("bookmark_bar"), QJsonObject {
                                { QStringLiteral("type"), QStringLiteral("folder") },
                                { QStringLiteral("children"), QJsonArray {
                                      QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("Bar Loose") }, { QStringLiteral("url"), QStringLiteral("https://bar-loose.example.test/") } },
                                      QJsonObject { { QStringLiteral("type"), QStringLiteral("folder") }, { QStringLiteral("name"), QStringLiteral("EmptyTop") }, { QStringLiteral("children"), QJsonArray {} } },
                                      QJsonObject {
                                          { QStringLiteral("type"), QStringLiteral("folder") },
                                          { QStringLiteral("name"), QStringLiteral("F") },
                                          { QStringLiteral("children"), QJsonArray {
                                                QJsonObject {
                                                    { QStringLiteral("type"), QStringLiteral("folder") },
                                                    { QStringLiteral("name"), QStringLiteral("G") },
                                                    { QStringLiteral("children"), QJsonArray {
                                                          QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("In G") }, { QStringLiteral("url"), QStringLiteral("https://fg.example.test/") } },
                                                          QJsonObject {
                                                              { QStringLiteral("type"), QStringLiteral("folder") },
                                                              { QStringLiteral("name"), QStringLiteral("H") },
                                                              { QStringLiteral("children"), QJsonArray {
                                                                    QJsonObject {
                                                                        { QStringLiteral("type"), QStringLiteral("folder") },
                                                                        { QStringLiteral("name"), QStringLiteral("I") },
                                                                        { QStringLiteral("children"), QJsonArray {
                                                                              QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("In I") }, { QStringLiteral("url"), QStringLiteral("https://fghi.example.test/") } },
                                                                          } },
                                                                    },
                                                                } },
                                                          },
                                                      } },
                                                },
                                            } },
                                      },
                                  } },
                            } },
                          { QStringLiteral("other"), QJsonObject {
                                { QStringLiteral("type"), QStringLiteral("folder") },
                                { QStringLiteral("children"), QJsonArray {
                                      QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("Other Loose") }, { QStringLiteral("url"), QStringLiteral("https://other-loose.example.test/") } },
                                  } },
                            } },
                      } },
                };
                writeFixtureFile(chromDefBm, QJsonDocument(chromDefDoc).toJson(QJsonDocument::Compact));
                writeFixtureFile(chromDefPrefs, R"JSON({"pinned_tabs":[{"url":"https://pin1.example.test/"},{"url":"https://pin2.example.test/"}]})JSON");
                writeFixtureFile(chromP1Bm,
                    R"JSON({"version":1,"roots":{"bookmark_bar":{"type":"folder","children":[{"type":"url","name":"Work Item","url":"https://work.example.test/"}]}}})JSON");
                watchedFixtureFiles << chromLocalState << chromDefBm << chromDefPrefs << chromP1Bm;
                watchedFixtureDirs << (chromRoot + QStringLiteral("/Default")) << (chromRoot + QStringLiteral("/Profile 1"));

                // 2) Helium (net.imput.helium): 500 bookmarks for zero-webcontent check
                QString const heliumBm = sbCfg + QStringLiteral("/net.imput.helium/Default/Bookmarks");
                {
                    QJsonArray arr;
                    for (int i = 0; i < 500; ++i) {
                        arr.append(QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("url") },
                            { QStringLiteral("name"), QStringLiteral("Helium %1").arg(i) },
                            { QStringLiteral("url"), QStringLiteral("https://helium500.example.test/p/%1").arg(i) },
                        });
                    }
                    QJsonObject doc {
                        { QStringLiteral("version"), 1 },
                        { QStringLiteral("roots"), QJsonObject { { QStringLiteral("bookmark_bar"), QJsonObject { { QStringLiteral("type"), QStringLiteral("folder") }, { QStringLiteral("children"), arr } } } } },
                    };
                    writeFixtureFile(heliumBm, QJsonDocument(doc).toJson(QJsonDocument::Compact));
                    watchedFixtureFiles << heliumBm;
                    watchedFixtureDirs << (sbCfg + QStringLiteral("/net.imput.helium/Default"));
                }

                // 3) Brave Flatpak: small clean set for new-space check
                QString const braveBm = sbHome + QStringLiteral("/.var/app/com.brave.Browser/config/BraveSoftware/Brave-Browser/Default/Bookmarks");
                writeFixtureFile(braveBm,
                    R"JSON({"version":1,"roots":{"bookmark_bar":{"type":"folder","children":[{"type":"url","name":"Brave 1","url":"https://brave1.example.test/"},{"type":"url","name":"Brave 2","url":"https://brave2.example.test/"}]}}})JSON");
                watchedFixtureFiles << braveBm;
                watchedFixtureDirs << QFileInfo(braveBm).absolutePath();

                // 4) Ardia: malicious URLs + hostile titles fixture
                QString const ardiaBm = sbCfg + QStringLiteral("/ardia/Default/Bookmarks");
                {
                    QString const overlongUrl = QStringLiteral("https://overlong.example.test/") + QString(Ravel::ImportLimits::kMaxUrlChars, QLatin1Char('x'));
                    QString rloTitle = QStringLiteral("Clean");
                    rloTitle.append(QChar(0x202E));
                    rloTitle.append(QChar(0x2066));
                    rloTitle.append(QChar(0x200B));
                    rloTitle.append(QChar(0x0007));
                    rloTitle.append(QStringLiteral("Title"));
                    rloTitle.append(QChar(0x2069));
                    QString const long500Title(500, QLatin1Char('A'));

                    QJsonArray children {
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad1") }, { QStringLiteral("url"), QStringLiteral("javascript:alert(1)") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad2") }, { QStringLiteral("url"), QStringLiteral("JaVaScRiPt:alert(2)") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad3") }, { QStringLiteral("url"), QStringLiteral("data:text/html,<script>1</script>") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad4") }, { QStringLiteral("url"), QStringLiteral("file:///etc/passwd") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad5") }, { QStringLiteral("url"), QStringLiteral("chrome://settings") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad6") }, { QStringLiteral("url"), QStringLiteral("about:blank") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad7") }, { QStringLiteral("url"), QStringLiteral("ravel://settings") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad8") }, { QStringLiteral("url"), QStringLiteral("blob:https://example.test/1") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad9") }, { QStringLiteral("url"), QStringLiteral("place:sort=8") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("cred1") }, { QStringLiteral("url"), QStringLiteral("https://u:p@x.test/") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad10") }, { QStringLiteral("url"), QStringLiteral("https://evil.test\\@bank.test/") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad11") }, { QStringLiteral("url"), overlongUrl } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), rloTitle }, { QStringLiteral("url"), QStringLiteral("https://rlo-safe.example.test/") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), long500Title }, { QStringLiteral("url"), QStringLiteral("https://long-title.example.test/") } },
                    };
                    QJsonObject doc {
                        { QStringLiteral("version"), 1 },
                        { QStringLiteral("roots"), QJsonObject { { QStringLiteral("bookmark_bar"), QJsonObject { { QStringLiteral("type"), QStringLiteral("folder") }, { QStringLiteral("children"), children } } } } },
                    };
                    writeFixtureFile(ardiaBm, QJsonDocument(doc).toJson(QJsonDocument::Compact));
                    watchedFixtureFiles << ardiaBm;
                    watchedFixtureDirs << QFileInfo(ardiaBm).absolutePath();
                }

                // 4b) Native Ardia GPUI session.json (Personal + Work profiles, Essentials, Pinned Folders, Open Tabs)
                QString const ardiaSessionPath = sbData + QStringLiteral("/ardia-gpui/session.json");
                {
                    QJsonObject const ardiaSessionDoc {
                        { QStringLiteral("profileOrder"), QJsonArray { QStringLiteral("p-personal"), QStringLiteral("p-work") } },
                        { QStringLiteral("profiles"), QJsonObject {
                              { QStringLiteral("p-personal"), QJsonObject { { QStringLiteral("id"), QStringLiteral("p-personal") }, { QStringLiteral("name"), QStringLiteral("Personal") }, { QStringLiteral("color"), QStringLiteral("#4f46e5") } } },
                              { QStringLiteral("p-work"), QJsonObject { { QStringLiteral("id"), QStringLiteral("p-work") }, { QStringLiteral("name"), QStringLiteral("Work") } } },
                          } },
                        { QStringLiteral("tabs"), QJsonObject {} },
                        { QStringLiteral("groups"), QJsonObject {} },
                        { QStringLiteral("parkedPins"), QJsonObject {
                              { QStringLiteral("p-personal"), QJsonObject {
                                    { QStringLiteral("groups"), QJsonArray {
                                          QJsonObject { { QStringLiteral("id"), QStringLiteral("g-dev") }, { QStringLiteral("name"), QStringLiteral("Dev") }, { QStringLiteral("collapsed"), false } },
                                      } },
                                    { QStringLiteral("tabs"), QJsonArray {
                                          QJsonObject { { QStringLiteral("id"), QStringLiteral("ae1") }, { QStringLiteral("url"), QStringLiteral("https://ardia-mail.example.test/inbox") }, { QStringLiteral("pinnedUrl"), QStringLiteral("https://ardia-mail.example.test/") }, { QStringLiteral("title"), QStringLiteral("Inbox") }, { QStringLiteral("customTitle"), QStringLiteral("Mail") }, { QStringLiteral("pin"), QJsonObject { { QStringLiteral("as"), QStringLiteral("tile") } } }, { QStringLiteral("profileId"), QStringLiteral("p-personal") } },
                                          QJsonObject { { QStringLiteral("id"), QStringLiteral("ae2") }, { QStringLiteral("url"), QStringLiteral("https://ardia-cal.example.test/") }, { QStringLiteral("title"), QStringLiteral("Calendar") }, { QStringLiteral("pin"), QJsonObject { { QStringLiteral("as"), QStringLiteral("tile") } } }, { QStringLiteral("profileId"), QStringLiteral("p-personal") } },
                                          QJsonObject { { QStringLiteral("id"), QStringLiteral("ap1") }, { QStringLiteral("url"), QStringLiteral("https://ardia-docs.example.test/") }, { QStringLiteral("title"), QStringLiteral("Docs") }, { QStringLiteral("pin"), QJsonObject { { QStringLiteral("as"), QStringLiteral("pinned") } } }, { QStringLiteral("groupId"), QStringLiteral("g-dev") }, { QStringLiteral("profileId"), QStringLiteral("p-personal") } },
                                          QJsonObject { { QStringLiteral("id"), QStringLiteral("ap2") }, { QStringLiteral("url"), QStringLiteral("https://ardia-notes.example.test/") }, { QStringLiteral("title"), QStringLiteral("Notes") }, { QStringLiteral("pin"), QJsonValue::Null }, { QStringLiteral("groupId"), QJsonValue::Null }, { QStringLiteral("profileId"), QStringLiteral("p-personal") } },
                                      } },
                                } },
                              { QStringLiteral("p-work"), QJsonObject {
                                    { QStringLiteral("groups"), QJsonArray {} },
                                    { QStringLiteral("tabs"), QJsonArray {
                                          QJsonObject { { QStringLiteral("id"), QStringLiteral("aw1") }, { QStringLiteral("url"), QStringLiteral("https://ardia-work.example.test/") }, { QStringLiteral("title"), QStringLiteral("Work Board") }, { QStringLiteral("pin"), QJsonObject { { QStringLiteral("as"), QStringLiteral("tile") } } }, { QStringLiteral("profileId"), QStringLiteral("p-work") } },
                                      } },
                                } },
                          } },
                        { QStringLiteral("closedWindows"), QJsonArray {
                              QJsonObject {
                                  { QStringLiteral("lastWindow"), true },
                                  { QStringLiteral("window"), QJsonObject { { QStringLiteral("profileId"), QStringLiteral("p-personal") } } },
                                  { QStringLiteral("tabs"), QJsonArray {
                                        QJsonObject { { QStringLiteral("tabId"), QStringLiteral("ao1") }, { QStringLiteral("url"), QStringLiteral("https://ardia-open1.example.test/") }, { QStringLiteral("title"), QStringLiteral("Open 1") }, { QStringLiteral("pin"), QJsonValue::Null } },
                                        QJsonObject { { QStringLiteral("tabId"), QStringLiteral("ao2") }, { QStringLiteral("url"), QStringLiteral("https://ardia-open2.example.test/") }, { QStringLiteral("title"), QStringLiteral("Open 2") }, { QStringLiteral("pin"), QJsonValue::Null } },
                                    } },
                                  { QStringLiteral("groups"), QJsonArray {} },
                              },
                          } },
                    };
                    writeFixtureFile(ardiaSessionPath, QJsonDocument(ardiaSessionDoc).toJson(QJsonDocument::Compact));
                    watchedFixtureFiles << ardiaSessionPath;
                    watchedFixtureDirs << QFileInfo(ardiaSessionPath).absolutePath();
                }

                // Helper to create Firefox-style places.sqlite
                auto buildFirefoxPlaces = [&](QString const& dbPath, bool walMode, QString const& hostPrefix) {
                    QDir().mkpath(QFileInfo(dbPath).absolutePath());
                    QString const cn = QStringLiteral("vi-ff-create-%1").arg(qHash(dbPath));
                    {
                        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), cn);
                        db.setDatabaseName(dbPath);
                        if (db.open()) {
                            QSqlQuery q(db);
                            if (walMode)
                                q.exec(QStringLiteral("PRAGMA journal_mode=WAL"));
                            q.exec(QStringLiteral("CREATE TABLE moz_places (id INTEGER PRIMARY KEY, url TEXT, title TEXT)"));
                            q.exec(QStringLiteral("CREATE TABLE moz_bookmarks (id INTEGER PRIMARY KEY, type INTEGER, fk INTEGER, parent INTEGER, position INTEGER, title TEXT, guid TEXT)"));
                            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (1, 2, NULL, 0, 0, '', 'root________')"));
                            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (2, 2, NULL, 1, 0, 'Menu', 'menu________')"));
                            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (3, 2, NULL, 1, 1, 'Toolbar', 'toolbar_____')"));
                            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (4, 2, NULL, 1, 2, 'Tags', 'tags________')"));
                            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (5, 2, NULL, 1, 3, 'Other', 'unfiled_____')"));
                            q.exec(QStringLiteral("INSERT INTO moz_places VALUES (10, 'https://%1-base.example.test/', 'Base Place')").arg(hostPrefix));
                            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (100, 1, 10, 3, 0, 'Base BM', 'bmbase______')"));
                            db.close();
                        }
                    }
                    QSqlDatabase::removeDatabase(cn);
                };

                // 5) Firefox XDG + legacy (with [Install] default) + Zen Flatpak + LibreWolf
                QString const ffXdgRoot = sbCfg + QStringLiteral("/mozilla/firefox");
                QString const ffXdgProf = ffXdgRoot + QStringLiteral("/aaaa1111.xdg-release");
                buildFirefoxPlaces(ffXdgProf + QStringLiteral("/places.sqlite"), /*walMode=*/true, QStringLiteral("ffxdg"));
                writeFixtureFile(ffXdgRoot + QStringLiteral("/profiles.ini"),
                    "[Install9999]\nDefault=aaaa1111.xdg-release\n\n[Profile0]\nName=XdgRelease\nIsRelative=1\nPath=aaaa1111.xdg-release\nDefault=0\n");

                QString const ffLegRoot = sbHome + QStringLiteral("/.mozilla/firefox");
                QString const ffLegProf = ffLegRoot + QStringLiteral("/bbbb2222.legacy-default");
                buildFirefoxPlaces(ffLegProf + QStringLiteral("/places.sqlite"), /*walMode=*/false, QStringLiteral("ffleg"));
                writeFixtureFile(ffLegRoot + QStringLiteral("/profiles.ini"),
                    "[Profile0]\nName=LegacyDefault\nIsRelative=1\nPath=bbbb2222.legacy-default\nDefault=1\n");
                watchedFixtureFiles << (ffLegProf + QStringLiteral("/places.sqlite"));
                watchedFixtureDirs << ffLegProf;

                QString const zenRoot = sbHome + QStringLiteral("/.var/app/app.zen_browser.zen/.zen");
                QString const zenProf = zenRoot + QStringLiteral("/cccc3333.zen-default");
                buildFirefoxPlaces(zenProf + QStringLiteral("/places.sqlite"), /*walMode=*/false, QStringLiteral("zen"));
                writeFixtureFile(zenRoot + QStringLiteral("/profiles.ini"),
                    "[Profile0]\nName=ZenDefault\nIsRelative=1\nPath=cccc3333.zen-default\nDefault=1\n");
                watchedFixtureFiles << (zenProf + QStringLiteral("/places.sqlite"));
                watchedFixtureDirs << zenProf;

                QString const lwRoot = sbHome + QStringLiteral("/.librewolf");
                QString const lwProf = lwRoot + QStringLiteral("/dddd4444.lw-default");
                buildFirefoxPlaces(lwProf + QStringLiteral("/places.sqlite"), /*walMode=*/false, QStringLiteral("librewolf"));
                writeFixtureFile(lwRoot + QStringLiteral("/profiles.ini"),
                    "[Profile0]\nName=LibreWolfDefault\nIsRelative=1\nPath=dddd4444.lw-default\nDefault=1\n");
                watchedFixtureFiles << (lwProf + QStringLiteral("/places.sqlite"));
                watchedFixtureDirs << lwProf;

                // ---- Check 2: sqlite-driver ----
                bool const sqliteOk = QSqlDatabase::isDriverAvailable(QStringLiteral("QSQLITE")) && svc->sqliteAvailable();
                reportStep(QStringLiteral("sqlite-driver"), sqliteOk, QStringLiteral("QSQLITE=%1").arg(sqliteOk ? "true" : "false"));

                // ---- Check 3: discovery ----
                svc->clearProbedPathsForTesting();
                svc->refreshSources();
                svc->waitForIdleForTesting(5000);
                QVariantList const sources = svc->sources();

                auto findSource = [&](QString const& browserId, QString const& profileNameSub = QString(), QString const& kindFilter = QString()) -> QVariantMap {
                    for (QVariant const& v : sources) {
                        QVariantMap const m = v.toMap();
                        if (m.value(QStringLiteral("browserId")).toString() != browserId)
                            continue;
                        if (!kindFilter.isEmpty() && m.value(QStringLiteral("kind")).toString() != kindFilter)
                            continue;
                        if (!profileNameSub.isEmpty() && !m.value(QStringLiteral("profileName")).toString().contains(profileNameSub))
                            continue;
                        return m;
                    }
                    return {};
                };

                QVariantMap const chromPersonal = findSource(QStringLiteral("chromium"), QStringLiteral("Personal"));
                QVariantMap const chromWork = findSource(QStringLiteral("chromium"), QStringLiteral("Work"));
                QVariantMap const heliumSrc = findSource(QStringLiteral("helium"));
                QVariantMap const braveSrc = findSource(QStringLiteral("brave"));
                QVariantMap const ardiaNativePersonal = findSource(QStringLiteral("ardia"), QStringLiteral("Personal"), QStringLiteral("ardia-session"));
                QVariantMap const ardiaNativeWork = findSource(QStringLiteral("ardia"), QStringLiteral("Work"), QStringLiteral("ardia-session"));
                QVariantMap const ardiaSrc = findSource(QStringLiteral("ardia"), QString(), QStringLiteral("chromium"));
                QVariantMap const ffXdgSrc = findSource(QStringLiteral("firefox"), QStringLiteral("XdgRelease"));
                QVariantMap const ffLegSrc = findSource(QStringLiteral("firefox"), QStringLiteral("LegacyDefault"));
                QVariantMap const zenSrc = findSource(QStringLiteral("zen"));
                QVariantMap const lwSrc = findSource(QStringLiteral("librewolf"));

                bool noAbsentBrowsers = true;
                bool noGaiaLeak = true;
                QStringList const absentIds = {
                    QStringLiteral("chrome"), QStringLiteral("vivaldi"), QStringLiteral("edge"),
                    QStringLiteral("thorium"), QStringLiteral("floorp"), QStringLiteral("waterfox"),
                };
                for (QVariant const& v : sources) {
                    QVariantMap const m = v.toMap();
                    if (absentIds.contains(m.value(QStringLiteral("browserId")).toString()))
                        noAbsentBrowsers = false;
                    QByteArray const jsonRow = QJsonDocument::fromVariant(m).toJson(QJsonDocument::Compact);
                    if (jsonRow.contains("SECRET_GAIA") || jsonRow.contains("secret@example.test"))
                        noGaiaLeak = false;
                }
                bool const discoveryOk = !chromPersonal.isEmpty() && chromPersonal.value(QStringLiteral("isDefault")).toBool()
                    && !chromWork.isEmpty() && !chromWork.value(QStringLiteral("isDefault")).toBool()
                    && !heliumSrc.isEmpty()
                    && !braveSrc.isEmpty() && braveSrc.value(QStringLiteral("packaging")).toString() == QStringLiteral("Flatpak")
                    && !ardiaNativePersonal.isEmpty() && ardiaNativePersonal.value(QStringLiteral("isDefault")).toBool()
                    && !ardiaNativeWork.isEmpty() && !ardiaNativeWork.value(QStringLiteral("isDefault")).toBool()
                    && !ardiaSrc.isEmpty() && ardiaSrc.value(QStringLiteral("packaging")).toString() == QStringLiteral("Bookmarks")
                    && !ffXdgSrc.isEmpty() && ffXdgSrc.value(QStringLiteral("isDefault")).toBool()
                    && !ffLegSrc.isEmpty()
                    && !zenSrc.isEmpty() && zenSrc.value(QStringLiteral("packaging")).toString() == QStringLiteral("Flatpak")
                    && !lwSrc.isEmpty()
                    && noAbsentBrowsers && noGaiaLeak;
                reportStep(QStringLiteral("discovery"), discoveryOk,
                    QStringLiteral("count=%1 noAbsent=%2 noGaiaLeak=%3").arg(sources.size()).arg(noAbsentBrowsers).arg(noGaiaLeak));

                // ---- Check 1: sandbox-isolation ----
                QString const envHome = QFileInfo(qEnvironmentVariable("HOME")).canonicalFilePath();
                QString const envCfg = QFileInfo(qEnvironmentVariable("XDG_CONFIG_HOME")).canonicalFilePath();
                QString const envData = QFileInfo(qEnvironmentVariable("XDG_DATA_HOME")).canonicalFilePath();
                QString const envCache = QFileInfo(qEnvironmentVariable("XDG_CACHE_HOME")).canonicalFilePath();
                QStringList const probed = svc->probedPathsForTesting();
                bool allProbedInSandbox = !probed.isEmpty();
                for (QString const& p : probed) {
                    QFileInfo const fi(p);
                    QString resolved = fi.canonicalFilePath();
                    if (resolved.isEmpty())
                        resolved = QDir::cleanPath(fi.absoluteFilePath());
                    if (!resolved.startsWith(sbRoot + QLatin1Char('/')) && resolved != sbRoot) {
                        allProbedInSandbox = false;
                        break;
                    }
                }
                bool const sandboxOk = envHome.startsWith(sbRoot + QLatin1Char('/'))
                    && envCfg.startsWith(sbRoot + QLatin1Char('/'))
                    && envData.startsWith(sbRoot + QLatin1Char('/'))
                    && envCache.startsWith(sbRoot + QLatin1Char('/'))
                    && allProbedInSandbox;
                reportStep(QStringLiteral("sandbox-isolation"), sandboxOk,
                    QStringLiteral("probed=%1 allInSandbox=%2").arg(probed.size()).arg(allProbedInSandbox));

                // Record fingerprints of all non-locked fixtures BEFORE previews/imports
                QHash<QString, FileFp> fpBefore;
                for (QString const& f : watchedFixtureFiles)
                    fpBefore.insert(f, fpOf(f));
                QHash<QString, QStringList> dirBefore;
                for (QString const& d : watchedFixtureDirs)
                    dirBefore.insert(d, QDir(d).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name));

                // ---- Check 4: chromium-preview ----
                QString const chromDefSid = chromPersonal.value(QStringLiteral("sourceId")).toString();
                svc->setTarget(QStringLiteral("current"), QStringLiteral("pinned"));
                svc->previewSource(chromDefSid);
                svc->waitForIdleForTesting(5000);
                QVariantMap const chromPrev = svc->preview();
                bool const chromPreviewOk = chromPrev.value(QStringLiteral("error")).toString().isEmpty()
                    && chromPrev.value(QStringLiteral("folders")).toInt() == 4
                    && chromPrev.value(QStringLiteral("bookmarks")).toInt() == 4
                    && chromPrev.value(QStringLiteral("pinned")).toInt() == 2;
                reportStep(QStringLiteral("chromium-preview"), chromPreviewOk,
                    QStringLiteral("folders=%1 bookmarks=%2 pinned=%3")
                        .arg(chromPrev.value(QStringLiteral("folders")).toInt())
                        .arg(chromPrev.value(QStringLiteral("bookmarks")).toInt())
                        .arg(chromPrev.value(QStringLiteral("pinned")).toInt()));

                // ---- Check 10: folder-mapping (import Chromium Default into a clean Space) ----
                QString const mapSpaceId = tabMgr->createWorkspace(QStringLiteral("MapTest"));
                svc->setTarget(mapSpaceId, QStringLiteral("pinned"));
                svc->importSelected();
                bool barLooseTop = false;
                bool fgSubOk = false;
                bool fghiFlatOk = false;
                bool otherFolderOk = false;
                bool noEmptyTop = true;
                bool allNewCollapsed = true;
                QString fGroupId;
                for (auto const& g : tabMgr->groups()) {
                    if (g.workspaceId != mapSpaceId)
                        continue;
                    if (g.isExpanded)
                        allNewCollapsed = false;
                    if (g.name == QStringLiteral("EmptyTop"))
                        noEmptyTop = false;
                    if (g.name == QStringLiteral("F") && g.parentGroupId.isEmpty())
                        fGroupId = g.id;
                }
                for (auto const& g : tabMgr->groups()) {
                    if (g.workspaceId != mapSpaceId)
                        continue;
                    if (g.name == QStringLiteral("G") && g.parentGroupId == fGroupId)
                        fgSubOk = true;
                    if (g.name == QStringLiteral("G / H / I") && g.parentGroupId == fGroupId)
                        fghiFlatOk = true;
                    if (g.name == QStringLiteral("Other Bookmarks") && g.parentGroupId.isEmpty())
                        otherFolderOk = true;
                }
                for (auto const& t : tabMgr->tabs()) {
                    if (t.workspaceId == mapSpaceId && t.url == QStringLiteral("https://bar-loose.example.test/") && t.groupId.isEmpty())
                        barLooseTop = true;
                }
                bool const folderMapOk = barLooseTop && fgSubOk && fghiFlatOk && otherFolderOk && noEmptyTop && allNewCollapsed;
                reportStep(QStringLiteral("folder-mapping"), folderMapOk,
                    QStringLiteral("barLoose=%1 fg=%2 fghi=%3 other=%4 noEmpty=%5 collapsed=%6")
                        .arg(barLooseTop).arg(fgSubOk).arg(fghiFlatOk).arg(otherFolderOk).arg(noEmptyTop).arg(allNewCollapsed));

                // ---- Check 11: dedup (re-import same Chromium Default into mapSpaceId) ----
                int const groupsBeforeReimport = tabMgr->groups().size();
                svc->importSelected();
                QVariantMap const reimportRes = svc->lastResult();
                bool const dedupOk = reimportRes.value(QStringLiteral("addedTabs")).toInt() == 0
                    && reimportRes.value(QStringLiteral("skippedDuplicates")).toInt() == 6
                    && tabMgr->groups().size() == groupsBeforeReimport;
                reportStep(QStringLiteral("dedup"), dedupOk,
                    QStringLiteral("added=%1 skippedDup=%2 groups=%3->%4")
                        .arg(reimportRes.value(QStringLiteral("addedTabs")).toInt())
                        .arg(reimportRes.value(QStringLiteral("skippedDuplicates")).toInt())
                        .arg(groupsBeforeReimport)
                        .arg(tabMgr->groups().size()));

                // ---- Check 5: firefox-locked (WAL mode + exclusive writer + >=5 WAL-only rows) ----
                bool firefoxLockedOk = false;
                QString ffLockedDetail;
                {
                    QString const ffLockDbPath = ffXdgProf + QStringLiteral("/places.sqlite");
                    QString const lockConn = QStringLiteral("vi-ff-exclusive-lock");
                    {
                        QSqlDatabase lockDb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), lockConn);
                        lockDb.setDatabaseName(ffLockDbPath);
                        if (lockDb.open()) {
                            QSqlQuery lq(lockDb);
                            lq.exec(QStringLiteral("PRAGMA wal_autocheckpoint=0"));
                            lq.exec(QStringLiteral("PRAGMA locking_mode=EXCLUSIVE"));
                            lq.exec(QStringLiteral("BEGIN IMMEDIATE"));
                            for (int i = 1; i <= 5; ++i) {
                                lq.exec(QStringLiteral("INSERT INTO moz_places VALUES (%1, 'https://wal-row-%2.example.test/', 'WAL Row %2')").arg(200 + i).arg(i));
                                lq.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (%1, 1, %2, 3, %3, 'WAL BM %4', 'walbm%4______')").arg(300 + i).arg(200 + i).arg(i).arg(i));
                            }
                            lq.exec(QStringLiteral("COMMIT"));
                            // Hold an active exclusive write transaction during snapshot & preview & import!
                            lq.exec(QStringLiteral("BEGIN IMMEDIATE"));

                            QStringList const lockedDirBefore = QDir(ffXdgProf).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name);
                            FileFp const lockedMainBefore = fpOf(ffLockDbPath);
                            FileFp const lockedWalBefore = fpOf(ffLockDbPath + QStringLiteral("-wal"));

                            QString const ffSpaceId = tabMgr->createWorkspace(QStringLiteral("FirefoxTest"));
                            svc->setTarget(ffSpaceId, QStringLiteral("pinned"));
                            svc->previewSource(ffXdgSrc.value(QStringLiteral("sourceId")).toString());
                            svc->waitForIdleForTesting(5000);
                            QVariantMap const ffPrev = svc->preview();
                            svc->importSelected();
                            QVariantMap const ffRes = svc->lastResult();

                            int walImported = 0;
                            for (auto const& t : tabMgr->tabs()) {
                                if (t.workspaceId == ffSpaceId && t.url.contains(QStringLiteral("wal-row-")))
                                    ++walImported;
                            }

                            QStringList const lockedDirAfter = QDir(ffXdgProf).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name);
                            FileFp const lockedMainAfter = fpOf(ffLockDbPath);
                            FileFp const lockedWalAfter = fpOf(ffLockDbPath + QStringLiteral("-wal"));
                            bool const lockedSourceUnchanged = (lockedDirBefore == lockedDirAfter)
                                && lockedMainBefore.sha256 == lockedMainAfter.sha256 && lockedMainBefore.size == lockedMainAfter.size
                                && lockedWalBefore.sha256 == lockedWalAfter.sha256 && lockedWalBefore.size == lockedWalAfter.size;

                            firefoxLockedOk = ffPrev.value(QStringLiteral("error")).toString().isEmpty()
                                && ffPrev.value(QStringLiteral("bookmarks")).toInt() == 6
                                && ffRes.value(QStringLiteral("addedTabs")).toInt() == 6
                                && walImported == 5
                                && lockedSourceUnchanged;
                            ffLockedDetail = QStringLiteral("preview=%1 added=%2 walImported=%3 untouched=%4")
                                                 .arg(ffPrev.value(QStringLiteral("bookmarks")).toInt())
                                                 .arg(ffRes.value(QStringLiteral("addedTabs")).toInt())
                                                 .arg(walImported)
                                                 .arg(lockedSourceUnchanged);

                            lq.exec(QStringLiteral("ROLLBACK"));
                            lockDb.close();
                        }
                    }
                    QSqlDatabase::removeDatabase(lockConn);
                }
                reportStep(QStringLiteral("firefox-locked"), firefoxLockedOk, ffLockedDetail);

                // Also preview legacy Firefox (non-WAL) to confirm no -shm/-journal appears next to source
                svc->previewSource(ffLegSrc.value(QStringLiteral("sourceId")).toString());
                svc->waitForIdleForTesting(5000);

                // ---- Check 7: malicious-urls & Check 8: title-sanitize ----
                QString const malSpaceId = tabMgr->createWorkspace(QStringLiteral("HygieneTest"));
                svc->setTarget(malSpaceId, QStringLiteral("pinned"));
                svc->previewSource(ardiaSrc.value(QStringLiteral("sourceId")).toString());
                svc->waitForIdleForTesting(5000);
                QVariantMap const malPrev = svc->preview();
                svc->importSelected();

                // Also test HTML entity-encoded javascript&#58;
                QString const malHtmlPath = verifyConfigSandboxDir->filePath(QStringLiteral("malicious.html"));
                writeFixtureFile(malHtmlPath,
                    "<!DOCTYPE NETSCAPE-Bookmark-file-1><DL><p><DT><A HREF=\"javascript&#58;alert(3)\">BadHtml</A><DT><A HREF=\"https://good-html.example.test/\">GoodHtml</A></DL>");
                svc->previewHtmlFileForTesting(malHtmlPath);
                svc->waitForIdleForTesting(5000);
                QVariantMap const htmlMalPrev = svc->preview();
                svc->importSelected();

                bool zeroMaliciousInModel = true;
                bool rloStrippedOk = false;
                bool long500CappedOk = false;
                for (auto const& t : tabMgr->tabs()) {
                    if (t.workspaceId != malSpaceId)
                        continue;
                    if (!t.url.startsWith(QStringLiteral("https://"))
                        || t.url.contains(QStringLiteral("u:p@"))
                        || t.url.contains(QStringLiteral("evil.test"))
                        || t.url.contains(QStringLiteral("overlong"))) {
                        zeroMaliciousInModel = false;
                    }
                    if (t.url == QStringLiteral("https://rlo-safe.example.test/"))
                        rloStrippedOk = (t.title == QStringLiteral("CleanTitle"));
                    if (t.url == QStringLiteral("https://long-title.example.test/"))
                        long500CappedOk = (t.title.size() == 200 && t.title.endsWith(QChar(0x2026)));
                }
                bool const malUrlsOk = malPrev.value(QStringLiteral("skippedUnsafe")).toInt() == 11
                    && malPrev.value(QStringLiteral("skippedCredentialed")).toInt() == 1
                    && htmlMalPrev.value(QStringLiteral("skippedUnsafe")).toInt() == 1
                    && zeroMaliciousInModel;
                reportStep(QStringLiteral("malicious-urls"), malUrlsOk,
                    QStringLiteral("jsonUnsafe=%1 cred=%2 htmlUnsafe=%3 zeroInModel=%4")
                        .arg(malPrev.value(QStringLiteral("skippedUnsafe")).toInt())
                        .arg(malPrev.value(QStringLiteral("skippedCredentialed")).toInt())
                        .arg(htmlMalPrev.value(QStringLiteral("skippedUnsafe")).toInt())
                        .arg(zeroMaliciousInModel));
                reportStep(QStringLiteral("title-sanitize"), rloStrippedOk && long500CappedOk,
                    QStringLiteral("rloStripped=%1 longCapped200=%2").arg(rloStrippedOk).arg(long500CappedOk));

                // ---- Check 9: zero-webcontent (500 items, RSS delta < 16 MiB, 0 WebView/WebContent) ----
                QString const perfSpaceId = tabMgr->createWorkspace(QStringLiteral("Perf500"));
                int const activeTabBefore500 = tabMgr->activeTabId();
                QString const activeWsBefore500 = tabMgr->activeWorkspaceId();
                svc->setTarget(perfSpaceId, QStringLiteral("pinned"));
                svc->previewSource(heliumSrc.value(QStringLiteral("sourceId")).toString());
                svc->waitForIdleForTesting(5000);
                pumpMs(40);
                qint64 const rssBefore = readRssBytes();
                QElapsedTimer perfTimer;
                perfTimer.start();
                svc->importSelected();
                pumpMs(80);
                qint64 const importMs = perfTimer.elapsed();
                qint64 const rssAfter = readRssBytes();
                qint64 const rssDeltaBytes = std::max<qint64>(0, rssAfter - rssBefore);

                int imported500Count = 0;
                bool allDiscardedZeroWeb = true;
                for (auto const& t : tabMgr->tabs()) {
                    if (t.workspaceId != perfSpaceId)
                        continue;
                    ++imported500Count;
                    auto* wv = tabMgr->webViewForTab(t.id);
                    bool const webOk = (wv == nullptr) || (wv->webContentPid() == 0);
                    if (tabMgr->tabLifecycleState(t.id) != QStringLiteral("discarded")
                        || t.isLoaded || !t.explicitlyUnloaded || !webOk) {
                        allDiscardedZeroWeb = false;
                    }
                }
                bool const zeroWebOk = (imported500Count == 500)
                    && allDiscardedZeroWeb
                    && (tabMgr->activeTabId() == activeTabBefore500)
                    && (tabMgr->activeWorkspaceId() == activeWsBefore500)
                    && (rssDeltaBytes < 16LL * 1024 * 1024);
                reportStep(QStringLiteral("zero-webcontent"), zeroWebOk,
                    QStringLiteral("imported=%1 allDiscardedZeroWeb=%2 rssDeltaKiB=%3 timeMs=%4")
                        .arg(imported500Count)
                        .arg(allDiscardedZeroWeb)
                        .arg(rssDeltaBytes / 1024)
                        .arg(importMs));

                // ---- Check 12: new-space ("Brave", current Space not switched) ----
                QString const wsBeforeNew = tabMgr->activeWorkspaceId();
                svc->setTarget(QStringLiteral("new"), QStringLiteral("pinned"));
                svc->previewSource(braveSrc.value(QStringLiteral("sourceId")).toString());
                svc->waitForIdleForTesting(5000);
                svc->importSelected();
                QVariantMap const newSpaceRes = svc->lastResult();
                QString const createdSpaceId = newSpaceRes.value(QStringLiteral("newSpaceId")).toString();
                auto const* createdWs = tabMgr->workspaceById(createdSpaceId);
                bool const newSpaceOk = (createdWs != nullptr)
                    && (createdWs->name == QStringLiteral("Brave"))
                    && (tabMgr->workspaceTabCount(createdSpaceId) == 2)
                    && (tabMgr->activeWorkspaceId() == wsBeforeNew);
                reportStep(QStringLiteral("new-space"), newSpaceOk,
                    QStringLiteral("name='%1' tabs=%2 stayedInCurWs=%3")
                        .arg(createdWs ? createdWs->name : QString())
                        .arg(createdWs ? tabMgr->workspaceTabCount(createdSpaceId) : 0)
                        .arg(tabMgr->activeWorkspaceId() == wsBeforeNew));

                // ---- Check 13: caps (2,500 -> 2,000 + 33 MiB refused) ----
                QString const capsHtmlPath = verifyConfigSandboxDir->filePath(QStringLiteral("caps2500.html"));
                {
                    QByteArray html = "<!DOCTYPE NETSCAPE-Bookmark-file-1><DL><p>\n";
                    for (int i = 0; i < 2500; ++i) {
                        html += "<DT><A HREF=\"https://cap.example.test/" + QByteArray::number(i) + "\">Cap " + QByteArray::number(i) + "</A>\n";
                    }
                    html += "</DL>\n";
                    writeFixtureFile(capsHtmlPath, html);
                }
                QString const capsSpaceId = tabMgr->createWorkspace(QStringLiteral("CapsTest"));
                svc->setTarget(capsSpaceId, QStringLiteral("pinned"));
                svc->previewHtmlFileForTesting(capsHtmlPath);
                svc->waitForIdleForTesting(8000);
                svc->importSelected();
                QVariantMap const capsRes = svc->lastResult();

                // 33 MiB oversize JSON refusal
                QString const big33Path = verifyConfigSandboxDir->filePath(QStringLiteral("big33.html"));
                {
                    QFile f(big33Path);
                    if (f.open(QIODevice::WriteOnly))
                        f.resize(33LL * 1024 * 1024);
                }
                svc->previewHtmlFileForTesting(big33Path);
                svc->waitForIdleForTesting(5000);
                QString const bigErr = svc->preview().value(QStringLiteral("error")).toString();
                bool const capsOk = capsRes.value(QStringLiteral("addedTabs")).toInt() == 2000
                    && capsRes.value(QStringLiteral("summary")).toString().contains(QStringLiteral("Stopped at 2,000 bookmarks"))
                    && bigErr == QStringLiteral("This bookmarks file is too large (over 32 MB).");
                reportStep(QStringLiteral("caps"), capsOk,
                    QStringLiteral("added=%1 hasBanner=%2 bigErr='%3'")
                        .arg(capsRes.value(QStringLiteral("addedTabs")).toInt())
                        .arg(capsRes.value(QStringLiteral("summary")).toString().contains(QStringLiteral("Stopped at 2,000 bookmarks")))
                        .arg(bigErr));

                // ---- Check 14: cancel (worker hook blocks, cancel(), 0 model changes, 0 snapshot dirs) ----
                int const rowsBeforeCancel = tabMgr->rowCount();
                int const groupsBeforeCancel = tabMgr->groups().size();
                std::atomic<bool> hookEntered { false };
                std::atomic<bool> hookRelease { false };
                svc->setWorkerHookForTesting([&]() {
                    hookEntered.store(true, std::memory_order_release);
                    while (!hookRelease.load(std::memory_order_acquire))
                        QThread::msleep(5);
                });
                svc->previewSource(zenSrc.value(QStringLiteral("sourceId")).toString());
                bool const workerBlocked = pumpUntil([&]() { return hookEntered.load(std::memory_order_acquire); }, 3000);
                svc->cancel();
                hookRelease.store(true, std::memory_order_release);
                svc->waitForIdleForTesting(5000);
                svc->setWorkerHookForTesting({});
                QStringList const leftoverSnaps = QDir(sbCache + QStringLiteral("/ravel"))
                                                      .entryList(QStringList { QStringLiteral("import-snapshot-*") }, QDir::Dirs | QDir::NoDotAndDotDot);
                bool const cancelOk = workerBlocked
                    && tabMgr->rowCount() == rowsBeforeCancel
                    && tabMgr->groups().size() == groupsBeforeCancel
                    && leftoverSnaps.isEmpty();
                reportStep(QStringLiteral("cancel"), cancelOk,
                    QStringLiteral("blocked=%1 rowsUnchanged=%2 groupsUnchanged=%3 leftoverSnaps=%4")
                        .arg(workerBlocked)
                        .arg(tabMgr->rowCount() == rowsBeforeCancel)
                        .arg(tabMgr->groups().size() == groupsBeforeCancel)
                        .arg(leftoverSnaps.size()));

                // ---- Check 15: undo (removes unloaded tabs + empty groups, keeps woken tab) ----
                QString const undoSpaceId = tabMgr->createWorkspace(QStringLiteral("UndoTest"));
                svc->setTarget(undoSpaceId, QStringLiteral("pinned"));
                svc->previewSource(chromDefSid);
                svc->waitForIdleForTesting(5000);
                int const rowsBeforeUndoImport = tabMgr->rowCount();
                int const groupsBeforeUndoImport = tabMgr->groups().size();
                svc->importSelected();
                int wokenTabId = -1;
                for (auto const& t : tabMgr->tabs()) {
                    if (t.workspaceId == undoSpaceId && t.url == QStringLiteral("https://bar-loose.example.test/")) {
                        wokenTabId = t.id;
                        break;
                    }
                }
                if (wokenTabId > 0)
                    tabMgr->setTabLoaded(wokenTabId, true);
                bool const undoDone = svc->undoLastImport();
                bool const wokenSurvived = wokenTabId > 0 && tabMgr->tabById(wokenTabId) != nullptr;
                bool const undoOk = undoDone && wokenSurvived
                    && (tabMgr->rowCount() == rowsBeforeUndoImport + 1)
                    && (tabMgr->groups().size() == groupsBeforeUndoImport);
                reportStep(QStringLiteral("undo"), undoOk,
                    QStringLiteral("undone=%1 wokenSurvived=%2 rows=%3->%4 groups=%5->%6")
                        .arg(undoDone).arg(wokenSurvived)
                        .arg(rowsBeforeUndoImport).arg(tabMgr->rowCount())
                        .arg(groupsBeforeUndoImport).arg(tabMgr->groups().size()));

                // ---- Check 17: ardia-native-import (discovery, preview toggles, Essentials+Folders+Pinned+Open Today, 0 WebContent, Undo) ----
                {
                    QString const ardiaSid = ardiaNativePersonal.value(QStringLiteral("sourceId")).toString();
                    QString const wsBeforeArdia = tabMgr->activeWorkspaceId();
                    int const essSlotsBeforeArdia = static_cast<int>(tabMgr->essentialSlots().size());
                    svc->setTarget(QStringLiteral("new"), QStringLiteral("pinned"));
                    svc->setArdiaOptions(true, true);
                    svc->previewSource(ardiaSid);
                    svc->waitForIdleForTesting(5000);
                    QVariantMap const ardiaPrev = svc->preview();
                    bool const ardiaPreviewOk = ardiaPrev.value(QStringLiteral("error")).toString().isEmpty()
                        && ardiaPrev.value(QStringLiteral("isArdiaSession")).toBool()
                        && ardiaPrev.value(QStringLiteral("essentials")).toInt() == 2
                        && ardiaPrev.value(QStringLiteral("pinned")).toInt() == 2
                        && ardiaPrev.value(QStringLiteral("folders")).toInt() == 1
                        && ardiaPrev.value(QStringLiteral("openTabs")).toInt() == 2;

                    svc->setIncludeEssentials(false);
                    bool const toggleEssOk = svc->preview().value(QStringLiteral("essentials")).toInt() == 0;
                    svc->setIncludeOpenTabs(false);
                    bool const toggleOpenOk = svc->preview().value(QStringLiteral("openTabs")).toInt() == 0;
                    svc->setArdiaOptions(true, true);

                    svc->importSelected();
                    QVariantMap const ardiaRes = svc->lastResult();
                    QString const ardiaWsId = ardiaRes.value(QStringLiteral("newSpaceId")).toString();
                    auto const* ardiaWs = tabMgr->workspaceById(ardiaWsId);

                    int ardiaEssCount = 0;
                    int ardiaPinCount = 0;
                    int ardiaOpenCount = 0;
                    bool ardiaZeroWeb = true;
                    for (auto const& t : tabMgr->tabs()) {
                        if (!t.url.contains(QStringLiteral("ardia-")))
                            continue;
                        auto* wv = tabMgr->webViewForTab(t.id);
                        if (t.isLoaded || !t.explicitlyUnloaded || (wv != nullptr && wv->webContentPid() != 0))
                            ardiaZeroWeb = false;
                        if (t.isEssential)
                            ++ardiaEssCount;
                        else if (t.workspaceId == ardiaWsId && t.isPinned)
                            ++ardiaPinCount;
                        else if (t.workspaceId == ardiaWsId && !t.isPinned)
                            ++ardiaOpenCount;
                    }
                    bool ardiaFolderOk = false;
                    for (auto const& g : tabMgr->groups()) {
                        if (g.workspaceId == ardiaWsId && g.name == QStringLiteral("Dev") && g.isPinned && !g.isExpanded)
                            ardiaFolderOk = true;
                    }
                    bool const ardiaImportOk = ardiaWs != nullptr
                        && ardiaWs->name == QStringLiteral("Ardia")
                        && tabMgr->activeWorkspaceId() == wsBeforeArdia
                        && ardiaRes.value(QStringLiteral("addedTabs")).toInt() == 6
                        && ardiaEssCount == 2 && ardiaPinCount == 2 && ardiaOpenCount == 2
                        && ardiaFolderOk && ardiaZeroWeb
                        && tabMgr->essentialSlots().size() == essSlotsBeforeArdia + 2;

                    bool const ardiaUndoOk = svc->undoLastImport()
                        && tabMgr->workspaceById(ardiaWsId) == nullptr
                        && tabMgr->essentialSlots().size() == essSlotsBeforeArdia;
                    bool zeroDanglingSlots = true;
                    for (QString const& slot : tabMgr->essentialSlots()) {
                        if (slot.startsWith(QStringLiteral("tab:")) && tabMgr->tabById(slot.mid(4).toInt()) == nullptr)
                            zeroDanglingSlots = false;
                    }

                    reportStep(QStringLiteral("ardia-native-import"),
                        ardiaPreviewOk && toggleEssOk && toggleOpenOk && ardiaImportOk && ardiaUndoOk && zeroDanglingSlots,
                        QStringLiteral("preview=%1 toggles=%2/%3 import=%4 undo=%5 zeroDangling=%6")
                            .arg(ardiaPreviewOk).arg(toggleEssOk).arg(toggleOpenOk)
                            .arg(ardiaImportOk).arg(ardiaUndoOk).arg(zeroDanglingSlots));
                }

                // ---- Check 6: source-untouched (sha256/size/mtime + dir listing on all fixtures) ----
                bool allFixturesUntouched = true;
                for (QString const& f : watchedFixtureFiles) {
                    FileFp const before = fpBefore.value(f);
                    FileFp const after = fpOf(f);
                    if (before.sha256 != after.sha256 || before.size != after.size
                        || before.mtimeSec != after.mtimeSec || before.mtimeNsec != after.mtimeNsec) {
                        allFixturesUntouched = false;
                        break;
                    }
                }
                for (QString const& d : watchedFixtureDirs) {
                    if (dirBefore.value(d) != QDir(d).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name)) {
                        allFixturesUntouched = false;
                        break;
                    }
                }
                reportStep(QStringLiteral("source-untouched"), allFixturesUntouched,
                    QStringLiteral("files=%1 dirs=%2").arg(watchedFixtureFiles.size()).arg(watchedFixtureDirs.size()));

                // ---- Check 16: ui (settingsCategory_import, importButton disabled while busy, banner text, session.json) ----
                tabMgr->setSessionPathForTesting(verifySandboxSessionPath);
                tabMgr->setAutoSaveEnabled(true);
                QString const uiSpaceId = tabMgr->createWorkspace(QStringLiteral("UiTest"));
                tabMgr->switchWorkspace(uiSpaceId);
                tabMgr->openSettings(QStringLiteral("import"));

                QQuickItem* importCat = nullptr;
                QQuickItem* importBtn = nullptr;
                QQuickItem* resultBanner = nullptr;
                QQuickItem* spaceDropdown = nullptr;
                QQuickItem* ardiaEssToggle = nullptr;
                QQuickItem* ardiaOpenToggle = nullptr;
                pumpUntil([&]() {
                    importCat = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsCategory_import"));
                    if (!importCat)
                        return false;
                    importBtn = findQuickItem(importCat, QStringLiteral("importButton"));
                    resultBanner = findQuickItem(importCat, QStringLiteral("importResultBanner"));
                    spaceDropdown = findQuickItem(importCat, QStringLiteral("importControl_space"));
                    ardiaEssToggle = findQuickItem(importCat, QStringLiteral("importControl_ardiaEssentials"));
                    ardiaOpenToggle = findQuickItem(importCat, QStringLiteral("importControl_ardiaOpenTabs"));
                    return importBtn != nullptr && resultBanner != nullptr && spaceDropdown != nullptr;
                }, 3000);
                svc->waitForIdleForTesting(5000);
                pumpMs(40);

                // Verify Space dropdown defaults to "new" ("New Space (<Browser>)") and Ardia toggles + "items" button show when Ardia is selected
                bool const defaultNewSpaceOk = spaceDropdown != nullptr
                    && spaceDropdown->property("currentValue").toString() == QStringLiteral("new");
                QMetaObject::invokeMethod(
                    importCat,
                    "selectSource",
                    Q_ARG(QVariant, ardiaNativePersonal.value(QStringLiteral("sourceId"))),
                    Q_ARG(QVariant, QStringLiteral("ardia")));
                svc->waitForIdleForTesting(5000);
                pumpMs(40);
                bool const ardiaUiTogglesOk = ardiaEssToggle != nullptr && ardiaOpenToggle != nullptr
                    && ardiaEssToggle->isVisible() && ardiaOpenToggle->isVisible();
                QString const ardiaBtnAccessibleName = importBtn ? importBtn->property("Accessible.name").toString() : QString();
                // Also inspect inner Text directly if Accessible.name isn't exposed as dynamic property
                QString ardiaBtnText;
                if (importBtn) {
                    for (QQuickItem* ch : importBtn->childItems()) {
                        if (ch && ch->property("text").isValid() && !ch->property("text").toString().isEmpty()) {
                            ardiaBtnText = ch->property("text").toString();
                            break;
                        }
                    }
                }
                bool const ardiaBtnLabelOk = ardiaBtnText.contains(QStringLiteral("item"))
                    && !ardiaBtnText.contains(QStringLiteral("bookmark"));
                Q_UNUSED(ardiaBtnAccessibleName);

                // Verify importButton is disabled while busy
                bool btnDisabledWhileBusy = false;
                if (importBtn) {
                    std::atomic<bool> uiHookEntered { false };
                    std::atomic<bool> uiHookRelease { false };
                    svc->setWorkerHookForTesting([&]() {
                        uiHookEntered.store(true, std::memory_order_release);
                        while (!uiHookRelease.load(std::memory_order_acquire))
                            QThread::msleep(5);
                    });
                    svc->setTarget(QStringLiteral("current"), QStringLiteral("pinned"));
                    svc->previewSource(chromP1Bm.isEmpty() ? chromDefSid : chromWork.value(QStringLiteral("sourceId")).toString());
                    pumpUntil([&]() { return uiHookEntered.load(std::memory_order_acquire) && svc->busy(); }, 2000);
                    pumpMs(20);
                    btnDisabledWhileBusy = svc->busy() && !importBtn->isEnabled();
                    uiHookRelease.store(true, std::memory_order_release);
                    svc->waitForIdleForTesting(5000);
                    svc->setWorkerHookForTesting({});
                }

                // Trigger import and check banner text + session.json unloaded=true
                svc->importSelected();
                pumpMs(60);
                QString const expectedSummary = svc->lastResult().value(QStringLiteral("summary")).toString();
                QString const bannerText = resultBanner ? resultBanner->property("text").toString() : QString();
                bool const bannerMatches = !expectedSummary.isEmpty() && bannerText == expectedSummary;

                bool sessionHasUnloaded = false;
                {
                    QFile sf(verifySandboxSessionPath);
                    if (sf.open(QIODevice::ReadOnly)) {
                        QJsonDocument const sdoc = QJsonDocument::fromJson(sf.readAll());
                        for (auto const& v : sdoc.object().value(QStringLiteral("tabs")).toArray()) {
                            QJsonObject const o = v.toObject();
                            if (o.value(QStringLiteral("url")).toString() == QStringLiteral("https://work.example.test/")
                                && o.value(QStringLiteral("unloaded")).toBool(false)) {
                                sessionHasUnloaded = true;
                                break;
                            }
                        }
                    }
                }

                // Verify real user browser profile roots & ravel dirs are completely untouched
                bool realHomeUntouched = true;
                for (RealPathSnapshot const& snap : realBrowserSnapshotsBefore) {
                    QFileInfo const afterFi(snap.path);
                    bool const existedAfter = afterFi.exists();
                    qint64 const mtimeAfter = existedAfter ? afterFi.lastModified().toMSecsSinceEpoch() : -1;
                    if (existedAfter != snap.existed || mtimeAfter != snap.mtimeMs)
                        realHomeUntouched = false;
                }
                {
                    QFileInfo const cfgAfter(realUserRavelConfigDir);
                    if (cfgAfter.exists() != realUserRavelExistedBefore
                        || (realUserRavelExistedBefore && cfgAfter.lastModified().toMSecsSinceEpoch() != realUserRavelMtimeBefore)) {
                        realHomeUntouched = false;
                    }
                    QFileInfo const stAfter(realUserRavelStateDir);
                    if (stAfter.exists() != realUserStateExistedBefore
                        || (realUserStateExistedBefore && stAfter.lastModified().toMSecsSinceEpoch() != realUserStateMtimeBefore)) {
                        realHomeUntouched = false;
                    }
                }

                bool const uiOk = (importCat != nullptr) && importCat->isVisible()
                    && defaultNewSpaceOk && ardiaUiTogglesOk && ardiaBtnLabelOk
                    && btnDisabledWhileBusy && bannerMatches && sessionHasUnloaded
                    && realHomeUntouched && qmlWarnings.isEmpty();
                reportStep(QStringLiteral("ui"), uiOk,
                    QStringLiteral("loaded=%1 defaultNew=%2 ardiaToggles=%3 ardiaBtn='%4' busyDisablesBtn=%5 bannerMatch=%6 sessionUnloaded=%7 realHomeUntouched=%8 warnings=%9")
                        .arg(importCat != nullptr && importCat->isVisible())
                        .arg(defaultNewSpaceOk)
                        .arg(ardiaUiTogglesOk)
                        .arg(ardiaBtnText)
                        .arg(btnDisabledWhileBusy)
                        .arg(bannerMatches)
                        .arg(sessionHasUnloaded)
                        .arg(realHomeUntouched)
                        .arg(qmlWarnings.size()));

                // ---- Check 18: the first and last browser's highlight stays inside the rounded box, and the pointer is a hand (RAV-314) ----
                QQuickItem* const card = importCat ? findQuickItem(importCat, QStringLiteral("importCard_sources")) : nullptr;
                QList<QQuickItem*> browsers;
                if (card) {
                    for (QQuickItem* row : card->childItems().constFirst()->childItems()) {
                        if (row->objectName().startsWith(QStringLiteral("importSource_")) && row->isVisible())
                            browsers.append(row);
                    }
                }
                int highlights = 0;
                int hands = 0;
                int hoveredRows = 0;
                QStringList spilled;
                if (browsers.size() >= 2) {
                    auto rectOf = [](QQuickItem* item) { return QRectF(item->mapToScene(QPointF(0, 0)), QSizeF(item->width(), item->height())); };
                    auto pointAt = [&](QPointF at) {
                        QMouseEvent ev(QEvent::MouseMove, at, rootWindow->mapToGlobal(at), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(rootWindow, &ev);
                    };
                    auto grab = [&]() {
                        rootWindow->requestUpdate();
                        pumpMs(60);
                        return rootWindow->grabWindow();
                    };
                    auto measure = [&](QString const& what, QImage const& before, QImage const& after, QQuickItem* row) {
                        RowHighlight const hl = measureRowHighlight(before, after, rectOf(card), rectOf(row),
                            card->property("radius").toReal(), qreal(before.width()) / rootWindow->width());
                        ++highlights;
                        if (!hl.ok())
                            spilled.append(QStringLiteral("%1 %2: %3").arg(row->objectName(), what, hl.text()));
                    };
                    QPointF const away(rootWindow->width() - 4, rootWindow->height() - 4);
                    pointAt(away);
                    importCat->setProperty("selectedSourceId", QString());
                    pumpMs(250);
                    QImage const plain = grab();
                    for (QQuickItem* row : { browsers.constFirst(), browsers.constLast() }) {
                        importCat->setProperty("selectedSourceId", row->property("activeSid"));
                        measure(QStringLiteral("selected"), plain, grab(), row);
                        importCat->setProperty("selectedSourceId", QString());
                        if (row->property("isDisabled").toBool())
                            continue;
                        // Over the browser's letter tile, then the middle of the row.
                        bool hand = true;
                        for (qreal const x : { rectOf(row).left() + 30, rectOf(row).center().x() }) {
                            pointAt(QPointF(x, rectOf(row).center().y()));
                            pumpMs(20);
                            pointAt(QPointF(x + 1, rectOf(row).center().y()));
                            hand = hand && rootWindow->cursor().shape() == Qt::PointingHandCursor;
                        }
                        ++hoveredRows;
                        hands += hand ? 1 : 0;
                        measure(QStringLiteral("hovered"), plain, grab(), row);
                        pointAt(away);
                        pumpMs(60);
                    }
                }
                reportStep(QStringLiteral("browser-row-highlight"), highlights >= 3 && spilled.isEmpty() && hoveredRows > 0 && hands == hoveredRows,
                    QStringLiteral("browsers=%1 highlights=%2 hands=%3/%4 %5").arg(browsers.size()).arg(highlights).arg(hands).arg(hoveredRows).arg(spilled.join(QStringLiteral("; "))));

                if (importFailures > 0 || !qmlWarnings.isEmpty()) {
                    std::cerr << "ravel-shell: verify-import FAILED (" << importFailures
                              << " check(s) failed, warnings=" << qmlWarnings.size() << ")\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-import OK (18/18 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
