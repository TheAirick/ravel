#include "model/StartPageVerify.h"

#include "config/RavelConfig.h"
#include "model/HistoryStore.h"
#include "model/StartPageController.h"
#include "model/TabManager.h"
#include "palette/PaletteProvider.h"
#include "verify/RowHighlightCheck.h"

#include <QAccessible>
#include <QBuffer>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <vector>

namespace Ravel {

namespace {

struct Checks {
    int failures { 0 };
    void step(QString const& name, bool ok, QString const& detail = QString())
    {
        QString const line = QStringLiteral("%1 %2%3").arg(ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"), name,
            detail.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(detail));
        if (ok) {
            std::cout << line.toStdString() << "\n" << std::flush;
        } else {
            ++failures;
            std::cerr << line.toStdString() << "\n" << std::flush;
        }
    }
};

bool pumpUntil(std::function<bool()> const& pred, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        if (pred())
            return true;
        QThread::msleep(5);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
    return pred();
}

void pumpMs(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
}

QQuickItem* findItem(QQuickItem* root, QString const& name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* found = findItem(child, name))
            return found;
    }
    return nullptr;
}

QQuickItem* findVisibleItem(QQuickItem* root, QString const& name)
{
    if (!root || !root->isVisible())
        return nullptr;
    if (root->objectName() == name)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* found = findVisibleItem(child, name))
            return found;
    }
    return nullptr;
}

QString pngFavicon(QString const& bgHex, QString const& letter)
{
    QImage image(32, 32, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(bgHex));
    painter.drawRoundedRect(image.rect(), 8, 8);
    painter.setPen(Qt::white);
    painter.drawText(image.rect(), Qt::AlignCenter, letter);
    painter.end();
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(bytes.toBase64());
}

QString dataUrl(QString const& title)
{
    return QStringLiteral("data:text/html;charset=utf-8,") + QString::fromUtf8(QUrl::toPercentEncoding(
        QStringLiteral("<title>%1</title><body style='background:#14171f;color:#dce0ea'><h1>%1</h1></body>").arg(title)));
}

int countLiveWebViews(TabManager const* tabs)
{
    if (!tabs)
        return 0;
    int live = 0;
    for (auto const& t : tabs->tabs()) {
        if (t.webView != nullptr)
            ++live;
    }
    return live;
}

QQuickItem* findInPopup(QObject* popup, QString const& name)
{
    if (!popup)
        return nullptr;
    if (auto* bg = popup->property("background").value<QQuickItem*>()) {
        if (auto* found = findItem(bg, name))
            return found;
    }
    if (auto* ci = popup->property("contentItem").value<QQuickItem*>()) {
        if (auto* found = findItem(ci, name))
            return found;
    }
    return nullptr;
}

bool isAncestorOrSelf(QQuickItem* candidate, QQuickItem* item)
{
    for (QQuickItem* cur = item; cur && candidate; cur = cur->parentItem()) {
        if (cur == candidate)
            return true;
    }
    return false;
}

bool colorsNear(QColor const& a, QColor const& b, int tol = 1)
{
    return std::abs(a.red() - b.red()) <= tol
        && std::abs(a.green() - b.green()) <= tol
        && std::abs(a.blue() - b.blue()) <= tol
        && std::abs(a.alpha() - b.alpha()) <= tol;
}

QtMessageHandler g_prevVerifyMsgHandler = nullptr;
QStringList* g_verifyShaderWarnings = nullptr;
void collectVerifyShaderWarnings(QtMsgType type, QMessageLogContext const& context, QString const& message)
{
    if (g_verifyShaderWarnings && message.contains(QStringLiteral("ShaderEffectSource")))
        g_verifyShaderWarnings->append(message);
    if (g_prevVerifyMsgHandler)
        g_prevVerifyMsgHandler(type, context, message);
}

struct BandingMetrics {
    int maxPlateau { 0 };
    double maxLocalDev { 0.0 };
    int rowsMeasured { 0 };
    int maxChannelSpan { 0 };
    int worstY { -1 };
    int worstX0 { -1 };
    int worstX1 { -1 };
    QRgb worstRgb { 0 };
    int imgW { 0 };
    int imgH { 0 };
    qreal dpr { 1.0 };
};

qreal effectiveDpr(QImage const& img, qreal logicalWindowWidth)
{
    // On QT_QPA_PLATFORM=offscreen with QT_SCALE_FACTOR=1.33, grabWindow() returns physical pixels
    // while img.devicePixelRatio() can still report 1.0; derive effective scale from window width.
    return (logicalWindowWidth > 0.0 && img.width() > 0)
        ? (qreal(img.width()) / logicalWindowWidth)
        : (img.devicePixelRatio() > 0.0 ? img.devicePixelRatio() : 1.0);
}

BandingMetrics measureGlowBanding(QImage const& rawImg, QRectF const& canvasSceneRect, qreal logicalWindowWidth)
{
    BandingMetrics out;
    if (rawImg.isNull() || canvasSceneRect.width() < 200 || canvasSceneRect.height() < 200)
        return out;
    QImage const img = rawImg.convertToFormat(QImage::Format_RGB32);
    qreal const dpr = effectiveDpr(img, logicalWindowWidth);
    out.imgW = img.width();
    out.imgH = img.height();
    out.dpr = dpr;

    int const x0 = std::clamp(int(std::round((canvasSceneRect.left() + canvasSceneRect.width() * 0.30) * dpr)), 4, img.width() - 5);
    int const x1 = std::clamp(int(std::round((canvasSceneRect.left() + canvasSceneRect.width() * 0.72) * dpr)), x0 + 1, img.width() - 5);
    int const y0 = std::clamp(int(std::round((canvasSceneRect.top() + canvasSceneRect.height() * 0.07) * dpr)), 4, img.height() - 5);
    int const y1 = std::clamp(int(std::round((canvasSceneRect.top() + canvasSceneRect.height() * 0.15) * dpr)), y0 + 1, img.height() - 5);

    for (int y = y0; y <= y1; ++y) {
        QRgb const* row = reinterpret_cast<QRgb const*>(img.constScanLine(y));
        int minR = 255, maxR = 0, minG = 255, maxG = 0, minB = 255, maxB = 0;
        for (int x = x0; x <= x1; ++x) {
            QRgb const p = row[x];
            minR = std::min(minR, qRed(p));
            maxR = std::max(maxR, qRed(p));
            minG = std::min(minG, qGreen(p));
            maxG = std::max(maxG, qGreen(p));
            minB = std::min(minB, qBlue(p));
            maxB = std::max(maxB, qBlue(p));
        }
        int const span = std::max({ maxR - minR, maxG - minG, maxB - minB });
        out.maxChannelSpan = std::max(out.maxChannelSpan, span);
        if (span < 4)
            continue;
        ++out.rowsMeasured;
        int run = 1;
        int runStart = x0;
        for (int x = x0 + 1; x <= x1; ++x) {
            if (row[x] == row[x - 1]) {
                ++run;
            } else {
                if (run > out.maxPlateau) {
                    out.maxPlateau = run;
                    out.worstY = y;
                    out.worstX0 = runStart;
                    out.worstX1 = x - 1;
                    out.worstRgb = row[x - 1];
                }
                run = 1;
                runStart = x;
            }
        }
        if (run > out.maxPlateau) {
            out.maxPlateau = run;
            out.worstY = y;
            out.worstX0 = runStart;
            out.worstX1 = x1;
            out.worstRgb = row[x1];
        }
    }

    // Check coarse noise / grain against local 9x9 mean on a sparse grid.
    int const stepX = std::max(1, (x1 - x0) / 40);
    int const stepY = std::max(1, (y1 - y0) / 6);
    for (int y = y0; y <= y1; y += stepY) {
        for (int x = x0; x <= x1; x += stepX) {
            double sr = 0.0, sg = 0.0, sb = 0.0;
            for (int dy = -4; dy <= 4; ++dy) {
                QRgb const* krow = reinterpret_cast<QRgb const*>(img.constScanLine(y + dy));
                for (int dx = -4; dx <= 4; ++dx) {
                    QRgb const kp = krow[x + dx];
                    sr += qRed(kp);
                    sg += qGreen(kp);
                    sb += qBlue(kp);
                }
            }
            QRgb const cp = reinterpret_cast<QRgb const*>(img.constScanLine(y))[x];
            double const dev = std::max({ std::abs(qRed(cp) - sr / 81.0),
                std::abs(qGreen(cp) - sg / 81.0),
                std::abs(qBlue(cp) - sb / 81.0) });
            out.maxLocalDev = std::max(out.maxLocalDev, dev);
        }
    }
    return out;
}

QImage cropGlowPatch(QImage const& rawImg, QRectF const& canvasSceneRect, qreal logicalWindowWidth, int zoom = 1)
{
    if (rawImg.isNull())
        return QImage();
    qreal const dpr = effectiveDpr(rawImg, logicalWindowWidth);
    QRect const cropRect(
        std::clamp(int(std::round((canvasSceneRect.left() + canvasSceneRect.width() * 0.24) * dpr)), 0, std::max(0, rawImg.width() - 1)),
        std::clamp(int(std::round((canvasSceneRect.top() + canvasSceneRect.height() * 0.03) * dpr)), 0, std::max(0, rawImg.height() - 1)),
        std::max(1, int(std::round(240 * dpr))),
        std::max(1, int(std::round(120 * dpr))));
    QImage const clipped = rawImg.copy(cropRect.intersected(rawImg.rect()));
    if (zoom <= 1 || clipped.isNull())
        return clipped;
    return clipped.scaled(clipped.width() * zoom, clipped.height() * zoom, Qt::IgnoreAspectRatio, Qt::FastTransformation);
}

QRectF sceneRectOf(QQuickItem* item)
{
    if (!item)
        return QRectF();
    QPointF const tl = item->mapToScene(QPointF(0, 0));
    return QRectF(tl.x(), tl.y(), item->width(), item->height());
}

// ---- RAV-314: the rows of Recently closed ----

constexpr char const* kRecentRowsOnlyEnv = "RAVEL_VERIFY_RECENT_ROWS_ONLY";

void collectVisibleTexts(QQuickItem* root, QStringList& out)
{
    if (!root || !root->isVisible() || root->opacity() < 0.01)
        return;
    QString const text = root->property("text").toString();
    if (!text.isEmpty())
        out.append(text);
    for (QQuickItem* child : root->childItems())
        collectVisibleTexts(child, out);
}

QStringList visibleTexts(QQuickItem* root)
{
    QStringList out;
    collectVisibleTexts(root, out);
    return out;
}

QQuickItem* findVisibleText(QQuickItem* root, QString const& text)
{
    if (!root || !root->isVisible() || root->opacity() < 0.01)
        return nullptr;
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* const found = findVisibleText(child, text))
            return found;
    }
    return root->property("text").toString() == text ? root : nullptr;
}

// Closes one thing of each kind, the last of `kinds` first, so they are listed in the order given. The
// addresses are real sites, only to be shown; a check that opens a row gives `localFolder`, for pages
// written there (a data: page is not kept in Recently closed).
void seedRecentRows(TabManager* tabs, QStringList const& kinds, QString const& localFolder = {})
{
    tabs->clearClosedTabsForTesting();
    auto page = [&](QString const& host, QString const& title, QString const& color) {
        int const id = tabs->createTab(QStringLiteral("about:blank"), false, -1, true);
        QString url = QStringLiteral("https://%1/").arg(host);
        if (!localFolder.isEmpty()) {
            QFile file(QDir(localFolder).filePath(host + QStringLiteral(".html")));
            if (file.open(QIODevice::WriteOnly))
                file.write(QStringLiteral("<title>%1</title><h1>%1</h1>").arg(title).toUtf8());
            url = QUrl::fromLocalFile(file.fileName()).toString();
        }
        tabs->setTabUrlForTesting(id, url);
        tabs->setTabPresentationForTesting(id, title, pngFavicon(color, title.left(1)));
        return id;
    };
    for (auto it = kinds.crbegin(); it != kinds.crend(); ++it) {
        if (*it == QStringLiteral("page")) {
            tabs->closeTab(page(QStringLiteral("nixos.org"), QStringLiteral("NixOS Manual"), QStringLiteral("#5277C3")));
        } else if (*it == QStringLiteral("split")) {
            int const a = page(QStringLiteral("ladybird.org"), QStringLiteral("Ladybird Browser"), QStringLiteral("#4E9A06"));
            int const b = page(QStringLiteral("docs.rs"), QStringLiteral("Docs.rs"), QStringLiteral("#D86327"));
            int const third = page(QStringLiteral("kde.org"), QStringLiteral("KDE"), QStringLiteral("#1793D1"));
            QString const split = tabs->splitTabs(a, b, false, false);
            tabs->splitTabs(b, third, false, false);
            tabs->requestCloseSplitGroup(split);
        } else if (*it == QStringLiteral("stack")) {
            int const a = page(QStringLiteral("lwn.net"), QStringLiteral("LWN"), QStringLiteral("#B03030"));
            int const b = page(QStringLiteral("lobste.rs"), QStringLiteral("Lobsters"), QStringLiteral("#8B0000"));
            tabs->setTabPinned(a, true);
            tabs->setTabPinned(b, true);
            QString const stack = tabs->stackTabs(a, b);
            tabs->renameStack(stack, QStringLiteral("Reading"));
            tabs->requestCloseStack(stack);
        } else {
            QString const folder = tabs->createGroup(QStringLiteral("Trip plans"), /*isPinned=*/true);
            for (char const* host : { "one.example", "two.example" }) {
                int const id = tabs->createTabInGroup(folder, QStringLiteral("about:blank"), false);
                tabs->setTabUrlForTesting(id, QStringLiteral("https://%1/").arg(QString::fromLatin1(host)));
            }
            tabs->closeGroup(folder);
        }
    }
}

// The rightmost column with something drawn in `area` (window coordinates), or -1 for none.
qreal inkRight(QImage const& img, QRectF const& area, qreal scale)
{
    int const x0 = std::max(0, qRound(area.left() * scale));
    int const x1 = std::min(img.width() - 1, qRound(area.right() * scale) - 1);
    int const y0 = std::max(0, qRound(area.top() * scale));
    int const y1 = std::min(img.height() - 1, qRound(area.bottom() * scale) - 1);
    if (x0 > x1 || y0 > y1)
        return -1;
    int const ground = qGray(img.pixel(x0, y0));
    for (int x = x1; x >= x0; --x) {
        for (int y = y0; y <= y1; ++y) {
            if (std::abs(qGray(img.pixel(x, y)) - ground) > 24)
                return (x + 1) / scale;
        }
    }
    return -1;
}

// RAV-353: the line drawn at a row's top edge, in drawn pixels.
struct RowLine {
    int thick { 0 };
    int left { 0 }; // its first column
    int right { 0 }; // the column after its last
    bool whole { true }; // no gaps, and every row of pixels has the same ends
};

// `edge` is that top edge and `box` the rounded box, in window coordinates. Icons and words stay further
// than 6 px from a row's edge, so only the line can differ from the bare box above and below it.
RowLine measureRowLine(QImage const& img, QRectF const& box, qreal edge, qreal scale)
{
    RowLine out;
    int const y0 = qRound((edge - 6) * scale);
    int const y1 = qRound((edge + 6) * scale);
    int const x0 = qCeil((box.left() + 2) * scale);
    int const x1 = qFloor((box.right() - 2) * scale) - 1;
    if (y0 < 0 || y1 >= img.height() || x0 < 0 || x1 >= img.width() || x0 >= x1)
        return out;
    auto drawn = [&](int x, int y) {
        QRgb const a = img.pixel(x, y0);
        QRgb const b = img.pixel(x, y1);
        QRgb const p = img.pixel(x, y);
        return std::max({ std::abs(2 * qRed(p) - qRed(a) - qRed(b)), std::abs(2 * qGreen(p) - qGreen(a) - qGreen(b)),
                   std::abs(2 * qBlue(p) - qBlue(a) - qBlue(b)) }) >= 10; // the line: about 30; the glow's grain: up to 3
    };
    for (int y = y0 + 1; y < y1; ++y) {
        if (!drawn((x0 + x1) / 2, y))
            continue;
        int first = -1;
        int last = -1;
        int count = 0;
        for (int x = x0; x <= x1; ++x) {
            if (!drawn(x, y))
                continue;
            first = first < 0 ? x : first;
            last = x;
            ++count;
        }
        if (out.thick++ == 0) {
            out.left = first;
            out.right = last + 1;
        }
        out.whole = out.whole && count == last + 1 - first && first == out.left && last + 1 == out.right;
    }
    return out;
}

// What each kind of row shows, that the lines between rows are equally thick with 12 px left free at both
// sides, and that the highlight of every row stays inside the box: 1, 2 and 4 rows, dark and light, at this
// window's scale. Every pointer move and click is a QMouseEvent sent to the shell's own offscreen window.
void checkRecentRows(Checks& c, QQuickWindow* window, TabManager* tabs, RavelConfig* config)
{
    QQuickItem* const content = window->contentItem();
    QString const prevTheme = config->themeMode();
    window->resize(1280, 800);
    config->setChromeMode(QStringLiteral("sidebar"));
    config->setMotionMode(QStringLiteral("off"));
    config->setNewTabPage(QStringLiteral("start-page"));
    config->setStartPageLayout(QStringLiteral("full"));

    auto grab = [&]() {
        window->requestUpdate();
        pumpMs(60);
        return window->grabWindow();
    };
    auto send = [&](QEvent::Type type, QPointF at, Qt::MouseButton button = Qt::NoButton, Qt::MouseButtons held = Qt::NoButton) {
        QMouseEvent ev(type, at, window->mapToGlobal(at), button, held, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &ev);
    };
    // The pointer's shape at a place, once it rests there: a hand says that a click does something.
    auto handAt = [&](QPointF at) {
        send(QEvent::MouseMove, at);
        pumpMs(20);
        send(QEvent::MouseMove, at + QPointF(1, 0));
        return window->cursor().shape() == Qt::PointingHandCursor;
    };
    auto rowAt = [&](int i) { return findVisibleItem(content, QStringLiteral("recentClosedRow_%1").arg(i)); };
    QPointF const away(window->width() - 30, window->height() - 30);
    qreal scale = 1;
    QString const shotDir = qEnvironmentVariable("RAVEL_START_PAGE_SHOT_DIR").trimmed();
    auto shoot = [&](QImage const& img, QRectF const& box, QString const& name) {
        if (shotDir.isEmpty())
            return;
        QDir().mkpath(shotDir);
        QRectF const part = box.adjusted(-16, -34, 16, 16);
        img.copy(QRectF(part.topLeft() * scale, part.size() * scale).toRect())
            .save(QDir(shotDir).filePath(QStringLiteral("recent-%1-%2x.png").arg(name).arg(qRound(scale))));
    };
    QList<QStringList> const sets {
        { QStringLiteral("split") },
        { QStringLiteral("stack"), QStringLiteral("folder") },
        { QStringLiteral("page"), QStringLiteral("split"), QStringLiteral("stack"), QStringLiteral("folder") },
    };

    for (QString const& theme : { QStringLiteral("dark"), QStringLiteral("light") }) {
        config->setThemeMode(theme);
        QStringList wrong;
        int measured = 0;
        for (QStringList const& kinds : sets) {
            send(QEvent::MouseMove, away);
            seedRecentRows(tabs, kinds);
            int const count = static_cast<int>(kinds.size());
            bool const shown = pumpUntil([&]() { return rowAt(count - 1) && !rowAt(count); }, 1500);
            if (!shown) {
                wrong.append(QStringLiteral("%1 rows not shown").arg(count));
                continue;
            }
            pumpMs(60);
            QImage const idle = grab();
            scale = qreal(idle.width()) / window->width();
            QQuickItem* const box = rowAt(0)->parentItem()->parentItem();
            QRectF const boxRect = sceneRectOf(box);
            QString const name = QStringLiteral("%1-%2rows").arg(theme).arg(count);
            shoot(idle, boxRect, name);
            for (int i = 0; i < count; ++i) {
                QRectF const rowRect = sceneRectOf(rowAt(i));
                bool const hand = handAt(rowRect.center());
                bool const hovered = pumpUntil([&]() { return rowAt(i) && rowAt(i)->property("hovered").toBool(); }, 800);
                QImage const lit = grab();
                RowHighlight const hl = measureRowHighlight(idle, lit, boxRect, rowRect, box->property("radius").toReal(), scale);
                ++measured;
                bool const handAway = handAt(away);
                if (!hovered || !hand || handAway || !hl.ok())
                    wrong.append(QStringLiteral("row %1 of %2: hovered=%3 hand=%4 handAway=%5 %6")
                            .arg(i + 1).arg(count).arg(hovered).arg(hand).arg(handAway).arg(hl.text()));
                shoot(lit, boxRect, QStringLiteral("%1-hover%2").arg(name).arg(i + 1));
            }
        }
        c.step(QStringLiteral("recent-rows.highlight-and-pointer.%1").arg(theme), wrong.isEmpty() && measured == 7,
            QStringLiteral("scale=%1 rows=%2 %3").arg(scale).arg(measured).arg(wrong.join(QStringLiteral("; "))));

        // The last set is one row of each kind.
        struct Expected {
            char const* kind;
            char const* words;
            char const* icon; // in the place of the site; "" for none
        };
        Expected const expected[] {
            { "page", "nixos.org", "" },
            { "split", "Split of 3 tabs", "split-view" },
            { "stack", "Stack of 2 tabs", "layers" },
            { "folder", "Folder of 2 tabs", "" },
        };
        QImage const idle = grab();

        // Three lines, and none above the first row. On Wayland at 1.2, 1.6 or 1.8 they came out 1 and 2 pixels thick.
        QStringList lines;
        bool even = rowAt(0) && !findVisibleItem(rowAt(0), QStringLiteral("recentClosedDivider"));
        int thick = 0;
        for (int i = 1; i < 4 && rowAt(i); ++i) {
            QRectF const box = sceneRectOf(rowAt(i)->parentItem()->parentItem());
            RowLine const line = measureRowLine(idle, box, sceneRectOf(rowAt(i)).top(), scale);
            thick = i == 1 ? line.thick : thick;
            even = even && line.whole && line.thick == thick && std::abs(line.thick - scale) <= 0.51
                && std::abs(line.left - (box.left() + 12) * scale) <= 1 && std::abs((box.right() - 12) * scale - line.right) <= 1;
            lines.append(QStringLiteral("%1px(left=%2 right=%3 whole=%4)").arg(line.thick)
                    .arg(line.left - box.left() * scale, 0, 'f', 1).arg(box.right() * scale - line.right, 0, 'f', 1).arg(line.whole));
        }
        c.step(QStringLiteral("recent-rows.lines.%1").arg(theme), even && lines.size() == 3,
            QStringLiteral("scale=%1 margin=%2 %3").arg(scale).arg(12 * scale).arg(lines.join(QLatin1Char(' '))));

        qreal siteRight = -1;
        for (int i = 0; i < 4; ++i) {
            Expected const& e = expected[i];
            QString const words = QString::fromLatin1(e.words);
            bool const isPage = i == 0;
            QQuickItem* const row = rowAt(i);
            QQuickItem* const time = findVisibleItem(row, QStringLiteral("recentClosedTime"));
            QQuickItem* const kindIcon = findVisibleItem(row, QStringLiteral("recentClosedKindIcon"));
            QString const icon = kindIcon ? kindIcon->property("resolvedName").toString() : QString();
            bool const wordsInRow = visibleTexts(row).contains(words);
            QAccessibleInterface* const reader = row ? QAccessible::queryAccessibleInterface(row) : nullptr;
            QString const told = reader ? reader->text(QAccessible::Name) : QString();

            // The end of the site's name, the split's and the stack's icon are on one line; a folder has nothing there.
            qreal right = -1;
            if (row && time) {
                QRectF const r = sceneRectOf(row);
                qreal const timeLeft = sceneRectOf(time).left();
                right = inkRight(idle, QRectF(timeLeft - 30, r.top() + 6, 28, r.height() - 12), scale);
            }
            if (isPage)
                siteRight = right;
            bool const linedUp = i == 3 ? (time && right < 0) : (right > 0 && std::abs(right - siteRight) <= 1.0);

            // Pointing at the icon says the words, the row stays lit and the pointer stays a hand: over the
            // icon, before and while its tooltip shows, and where the tooltip was, over a row again.
            bool tip = isPage;
            bool stillLit = isPage;
            bool handOnIcon = isPage;
            bool handOnTip = isPage;
            if (!isPage) {
                QQuickItem* const target = i == 3 ? findVisibleItem(row, QStringLiteral("recentClosedIcon")) : kindIcon;
                if (target) {
                    QPointF const at = sceneRectOf(target).center();
                    handOnIcon = handAt(at);
                    tip = pumpUntil([&]() { return visibleTexts(content).contains(words); }, 1500);
                    handOnIcon = handAt(at) && handOnIcon;
                    stillLit = row->property("hovered").toBool();
                    if (i == 1)
                        shoot(grab(), sceneRectOf(row->parentItem()->parentItem()), theme + QStringLiteral("-tooltip"));
                    if (QQuickItem* const tipText = findVisibleText(content, words)) {
                        QPointF const onTip = sceneRectOf(tipText).center();
                        handOnTip = sceneRectOf(row->parentItem()).contains(onTip) && handAt(onTip);
                    }
                    send(QEvent::MouseMove, away);
                    tip = pumpUntil([&]() { return !visibleTexts(content).contains(words); }, 1500) && tip;
                }
            }
            c.step(QStringLiteral("recent-rows.%1.%2").arg(QString::fromLatin1(e.kind), theme),
                wordsInRow == isPage && icon == QString::fromLatin1(e.icon) && told.contains(words) && linedUp && tip && stillLit && handOnIcon && handOnTip,
                QStringLiteral("scale=%1 words=%2 icon='%3' told='%4' end=%5 siteEnd=%6 tooltip=%7 lit=%8 handOnIcon=%9 handOnTooltip=%10")
                    .arg(scale).arg(wordsInRow).arg(icon, told).arg(right).arg(siteRight).arg(tip).arg(stillLit).arg(handOnIcon).arg(handOnTip));
        }
    }

    // A click on the split's icon still brings the split back. Its pages load, so they are local ones.
    QTemporaryDir const localPages;
    seedRecentRows(tabs, { QStringLiteral("split") }, localPages.path());
    pumpUntil([&]() { return rowAt(0) && !rowAt(1); }, 1500);
    pumpMs(60);
    QQuickItem* const icon = findVisibleItem(rowAt(0), QStringLiteral("recentClosedKindIcon"));
    int const before = tabs->rowCount();
    if (icon) {
        QPointF const at = sceneRectOf(icon).center();
        send(QEvent::MouseMove, at);
        send(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
        send(QEvent::MouseButtonRelease, at, Qt::LeftButton);
    }
    bool const back = pumpUntil([&]() { return tabs->rowCount() == before + 3; }, 1500);
    auto const* tab = tabs->tabById(tabs->activeTabId());
    bool const local = tab && tab->url.startsWith(QStringLiteral("file://"));
    c.step(QStringLiteral("recent-rows.click-on-the-icon"), icon && back && local,
        QStringLiteral("tabs %1 -> %2 local=%3").arg(before).arg(tabs->rowCount()).arg(local));
    if (back && tab)
        tabs->requestCloseSplitGroup(tab->splitGroupId);
    send(QEvent::MouseMove, away);
    tabs->clearClosedTabsForTesting();
    config->setThemeMode(prevTheme);
    pumpMs(40);
}

// The same rows in a second shell at another scale; its lines are passed on. Its verdict is its last
// line, not its exit status (see runScaledChild in SelectDropdownVerify.cpp).
void checkRecentRowsAtScale(Checks& c, QString const& factor)
{
    QProcess child;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("QT_SCALE_FACTOR"), factor);
    env.insert(QString::fromLatin1(kRecentRowsOnlyEnv), QStringLiteral("1"));
    child.setProcessEnvironment(env);
    child.setProcessChannelMode(QProcess::MergedChannels);
    child.start(QCoreApplication::applicationFilePath(), { QStringLiteral("--verify-start-page") });
    QByteArray output;
    QElapsedTimer waited;
    waited.start();
    auto done = [&] {
        return output.contains("ravel-shell: verify-start-page OK") || output.contains("ravel-shell: verify-start-page FAILED (");
    };
    child.waitForStarted(10000);
    while (!done() && child.state() != QProcess::NotRunning && waited.elapsed() < 90000) {
        child.waitForReadyRead(300);
        output += child.readAll();
    }
    if (!child.waitForFinished(10000))
        child.kill();
    output += child.readAll();
    int checks = 0;
    for (QString const& line : QString::fromUtf8(output).split(QLatin1Char('\n'))) {
        bool const failed = line.startsWith(QStringLiteral("FAIL "));
        if (!failed && !line.startsWith(QStringLiteral("PASS ")))
            continue;
        ++checks;
        c.step(factor + QStringLiteral("x.") + line.mid(5).section(QStringLiteral(" ("), 0, 0), !failed, line.section(QStringLiteral(" ("), 1).chopped(1));
    }
    c.step(QStringLiteral("recent-rows.scale-%1-run").arg(factor), done() && checks == 13, QStringLiteral("%1 checks in the second shell").arg(checks));
}


struct HoverResult {
    QVariant rowVar;
    bool rowInvoked;
    QQuickItem* tabRow;
    QQuickItem* tabListItem;
    bool openInvoked;
    bool hoverOpened;
};

HoverResult openHoverCard(QQuickWindow* window, QQuickItem* sidebarList, QObject* tabHoverCard, int tabForHover)
{
    QVariant rowVar;
    bool rowInvoked = false;
    QQuickItem* tabRow = nullptr;
    QQuickItem* tabListItem = sidebarList ? sidebarList->findChild<QQuickItem*>(QStringLiteral("tabList")) : nullptr;
    QObject* tabListObj = tabListItem;
    (void)window->grabWindow();
    if (tabListObj) {
        QMetaObject::invokeMethod(tabListObj, "positionViewAtIndex", Q_ARG(int, 0), Q_ARG(int, 0));
        QMetaObject::invokeMethod(tabListObj, "forceLayout");
    }
    pumpMs(30);
    pumpUntil([&]() {
        if (!sidebarList)
            return false;
        rowVar = QVariant();
        rowInvoked = QMetaObject::invokeMethod(sidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, rowVar), Q_ARG(QVariant, tabForHover));
        tabRow = qobject_cast<QQuickItem*>(rowVar.value<QObject*>());
        if (!tabRow)
            tabRow = rowVar.value<QQuickItem*>();
        return tabRow != nullptr;
    }, 600);
    bool const openInvoked = tabHoverCard && tabRow
        && QMetaObject::invokeMethod(tabHoverCard, "openForRow", Q_ARG(QVariant, QVariant::fromValue(tabRow)));
    bool const hoverOpened = pumpUntil([&]() { return tabHoverCard && tabHoverCard->property("visible").toBool(); }, 800);
    return { rowVar, rowInvoked, tabRow, tabListItem, openInvoked, hoverOpened };
}
} // namespace

void runStartPageVerify(QQmlApplicationEngine& engine)
{
    Checks c;
    auto* config = RavelConfig::instance();
    if (engine.rootObjects().isEmpty()) {
        c.step(QStringLiteral("0.bootstrap"), false, QStringLiteral("no root object"));
        QCoreApplication::exit(1);
        return;
    }

    auto* rootObj = engine.rootObjects().first();
    auto* window = qobject_cast<QQuickWindow*>(rootObj);
    auto* tabs = rootObj->findChild<TabManager*>(QStringLiteral("tabManager"));
    if (!window || !tabs || !config) {
        c.step(QStringLiteral("0.bootstrap"), false, QStringLiteral("missing window/tabManager/config"));
        QCoreApplication::exit(1);
        return;
    }

    QQuickItem* content = window->contentItem();
    config->setMotionMode(QStringLiteral("off"));
    config->flushPendingWrites();
    pumpMs(40);

    auto finish = [&c]() {
        if (c.failures == 0)
            std::cout << "ravel-shell: verify-start-page OK (all checks passed)\n" << std::flush;
        else
            std::cerr << "ravel-shell: verify-start-page FAILED (" << c.failures << " check(s))\n" << std::flush;
        QCoreApplication::exit(c.failures == 0 ? 0 : 1);
    };
    if (qEnvironmentVariableIsSet(kRecentRowsOnlyEnv)) {
        checkRecentRows(c, window, tabs, config);
        finish();
        return;
    }

    // ---- 1. Zero-tab startup renders calm QML StartPage with zero WebContent ----
    {
        auto* startPage = findItem(content, QStringLiteral("startPageRoot"));
        auto* reloadBtn = findItem(content, QStringLiteral("reloadButton"));
        auto* urlPill = findItem(content, QStringLiteral("urlPill"));
        bool const ready = pumpUntil([&]() {
            return startPage && startPage->isVisible() && startPage->opacity() > 0.99;
        }, 1000);
        bool const stepOk = ready
            && tabs->rowCount() == 0
            && tabs->activeTabId() == -1
            && tabs->startPageState() == QStringLiteral("resting")
            && countLiveWebViews(tabs) == 0
            && (reloadBtn && !reloadBtn->isEnabled())
            && (urlPill && urlPill->property("startPageActive").toBool());
        c.step(QStringLiteral("1.zero-tab-startup"), stepOk,
            QStringLiteral("count=%1 active=%2 state=%3 liveViews=%4 reloadEnabled=%5 urlStartActive=%6")
                .arg(tabs->rowCount())
                .arg(tabs->activeTabId())
                .arg(tabs->startPageState())
                .arg(countLiveWebViews(tabs))
                .arg(reloadBtn ? reloadBtn->isEnabled() : true)
                .arg(urlPill ? urlPill->property("startPageActive").toBool() : false));
    }

    // ---- 2. Next-tab MRU rule (sleeping pinned/Essential never woken; collapsed folder skipped; MRU awake used; split sibling kept) ----
    {
        int const sleptPin = tabs->createTab(dataUrl(QStringLiteral("Slept Pin")), true);
        tabs->setTabPinned(sleptPin, true);
        int const sleptEss = tabs->createTab(dataUrl(QStringLiteral("Slept Ess")), false);
        tabs->setTabEssential(sleptEss, true);
        QString const folderId = tabs->createGroup(QStringLiteral("FoldedFolder"), false);
        int const awakeInsideFolder = tabs->createTabInGroup(folderId, dataUrl(QStringLiteral("Inside Folder")), false);
        tabs->toggleGroupExpanded(folderId);
        int const todayTab = tabs->createTab(dataUrl(QStringLiteral("Today")), true);
        tabs->unloadTab(sleptPin);
        tabs->unloadTab(sleptEss);
        pumpMs(40);

        tabs->closeTab(todayTab);
        bool const settledResting = pumpUntil([&]() {
            return tabs->activeTabId() == -1 && tabs->startPageState() == QStringLiteral("resting");
        }, 600);
        bool const noWakeOk = settledResting
            && !tabs->tabById(sleptPin)->isLoaded
            && !tabs->tabById(sleptEss)->isLoaded
            && tabs->activeTabId() != awakeInsideFolder;

        // MRU across awake ordinary, pinned, Essential tabs, and Split View sibling
        int const awakeOrdA = tabs->createTab(dataUrl(QStringLiteral("Awake A")), true);
        int const awakePinB = tabs->createTab(dataUrl(QStringLiteral("Awake Pin")), true);
        tabs->setTabPinned(awakePinB, true);
        int const awakeOrdC = tabs->createTab(dataUrl(QStringLiteral("Awake C")), true);
        tabs->activateTab(awakeOrdA);
        tabs->activateTab(awakePinB);
        tabs->activateTab(awakeOrdC);
        tabs->closeTab(awakeOrdC);
        bool const mruPickedPinned = (tabs->activeTabId() == awakePinB);

        int const splitRight = tabs->createSplitWithNewTab(awakeOrdA, dataUrl(QStringLiteral("Split Right")), true);
        tabs->closeTab(splitRight);
        bool const splitKeptSibling = (tabs->activeTabId() == awakeOrdA);

        tabs->activateTab(sleptEss); // explicitly wake Essential, make it MRU before awakeOrdA
        tabs->activateTab(awakeOrdA);
        tabs->closeTab(awakeOrdA);
        bool const mruPickedEssential = (tabs->activeTabId() == sleptEss);

        tabs->closeTab(awakePinB);
        tabs->closeTab(sleptPin);
        tabs->closeTab(sleptEss);
        tabs->closeGroup(folderId);
        tabs->clearClosedTabsForTesting();
        pumpMs(40);

        c.step(QStringLiteral("2.next-tab-mru-rule"), noWakeOk && mruPickedPinned && splitKeptSibling && mruPickedEssential,
            QStringLiteral("noWake=%1 mruPin=%2 split=%3 mruEss=%4")
                .arg(noWakeOk).arg(mruPickedPinned).arg(splitKeptSibling).arg(mruPickedEssential));
    }

    // ---- 3. Draft lifecycle (Ctrl+T twice -> 1 draft row -> Esc cancels -> promote/commit) ----
    {
        int const baseTab = tabs->createTab(dataUrl(QStringLiteral("Base Tab")), true);
        pumpMs(40);
        int const countBeforeDraft = tabs->rowCount();

        QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
        pumpMs(50);
        auto* draftRow = findItem(content, QStringLiteral("draftTabRow"));
        auto* searchInput = findItem(content, QStringLiteral("startPageSearchInput"));
        bool const draftShown = (tabs->startPageState() == QStringLiteral("draft"))
            && (tabs->rowCount() == countBeforeDraft)
            && draftRow && draftRow->isVisible()
            && searchInput && searchInput->hasActiveFocus()
            && searchInput->property("text").toString().isEmpty();

        QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
        pumpMs(30);
        bool const idempotentDraft = (tabs->rowCount() == countBeforeDraft)
            && (tabs->startPageState() == QStringLiteral("draft"))
            && searchInput && searchInput->hasActiveFocus();

        QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
        bool const cancelledBack = pumpUntil([&]() {
            auto* dr = findItem(content, QStringLiteral("draftTabRow"));
            return tabs->startPageState() == QStringLiteral("none")
                && tabs->activeTabId() == baseTab
                && (!dr || !dr->isVisible() || dr->property("pooled").toBool());
        }, 600);

        tabs->closeTab(baseTab);
        pumpUntil([&]() { return tabs->startPageState() == QStringLiteral("resting"); }, 400);
        tabs->promoteRestingToDraft();
        int const committed = tabs->commitDraft(QStringLiteral("https://example.org"));
        bool const committedOk = (committed > 0)
            && (tabs->activeTabId() == committed)
            && tabs->tabById(committed)->skipStartPage;
        tabs->finishStartPageHandoff();
        bool const handoffSettled = (tabs->startPageState() == QStringLiteral("none"));

        tabs->closeTab(committed);
        tabs->clearClosedTabsForTesting();
        pumpMs(40);

        c.step(QStringLiteral("3.draft-lifecycle"), draftShown && idempotentDraft && cancelledBack && committedOk && handoffSettled,
            QStringLiteral("draftShown=%1 idemp=%2 cancel=%3 commit=%4 settled=%5")
                .arg(draftShown).arg(idempotentDraft).arg(cancelledBack).arg(committedOk).arg(handoffSettled));
    }

    // ---- 4. Settings modes & live Start Page layouts / labels / custom shortcuts / Website / Search Box ----
    {
        int const ess = tabs->createTab(QStringLiteral("https://example.org"), false);
        tabs->setTabEssential(ess, true);
        int const tmpClosed = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        tabs->setTabUrlForTesting(tmpClosed, QStringLiteral("https://recent-layout.example/"));
        tabs->setTabPresentationForTesting(tmpClosed, QStringLiteral("Recently Closed Item"), QString());
        tabs->closeTab(tmpClosed);
        pumpUntil([&]() { return tabs->startPageState() == QStringLiteral("resting"); }, 400);

        auto* shortcutsRow = findItem(content, QStringLiteral("startPageShortcutsRow"));
        auto* recentBox = findItem(content, QStringLiteral("startPageRecentClosed"));

        config->setStartPageLayout(QStringLiteral("search-only"));
        bool const layoutSearchOnly = pumpUntil([&]() {
            return shortcutsRow && !shortcutsRow->isVisible() && recentBox && !recentBox->isVisible();
        }, 400);

        config->setStartPageLayout(QStringLiteral("search-and-shortcuts"));
        bool const layoutSearchShortcuts = pumpUntil([&]() {
            return shortcutsRow && shortcutsRow->isVisible() && recentBox && !recentBox->isVisible();
        }, 400);

        config->setStartPageLayout(QStringLiteral("full"));
        bool const layoutFull = pumpUntil([&]() {
            return shortcutsRow && shortcutsRow->isVisible() && recentBox && recentBox->isVisible();
        }, 400);

        config->setStartPageShortcutLabels(true);
        bool const labelsOn = pumpUntil([&]() {
            return shortcutsRow && shortcutsRow->height() >= 70.0;
        }, 400);
        config->setStartPageShortcutLabels(false);
        bool const labelsOff = pumpUntil([&]() {
            return shortcutsRow && shortcutsRow->height() <= 52.0;
        }, 400);

        QString const ws2 = tabs->createWorkspace(QStringLiteral("Secondary"));
        tabs->addStartPageShortcut(QStringLiteral("kagi.com"), QStringLiteral("Kagi"));
        config->setStartPageShortcuts(QStringLiteral("custom"));
        auto* addBtn = findItem(content, QStringLiteral("startPageAddShortcutBtn"));
        bool const customOk = pumpUntil([&]() {
            return addBtn && addBtn->isVisible()
                && tabs->startPageShortcutsForWorkspace().size() == 1
                && tabs->startPageShortcutsForWorkspace(ws2).isEmpty();
        }, 400);
        config->setStartPageShortcuts(QStringLiteral("both"));
        bool const bothOk = pumpUntil([&]() {
            return shortcutsRow && shortcutsRow->property("tileSlotCount").toInt() == 3;
        }, 400); // 1 ess + 1 custom + '+'
        tabs->removeStartPageShortcut(QStringLiteral("https://kagi.com"));
        tabs->deleteWorkspace(ws2);

        // Website mode
        config->setNewTabPage(QStringLiteral("website"));
        config->setNewTabUrl(QStringLiteral("kagi.com"));
        tabs->clearClosedTabsForTesting();
        int const tReal = tabs->createTab(dataUrl(QStringLiteral("Before Website")), true);
        tabs->beginDraft();
        int const draftWeb = tabs->activeTabId();
        bool const websiteDraftOk = draftWeb > 0 && tabs->tabById(draftWeb)->isDraftTab
            && tabs->tabById(draftWeb)->url.startsWith(QStringLiteral("https://kagi.com"));
        tabs->cancelDraft();
        bool const websiteCancelOk = (tabs->activeTabId() == tReal) && (tabs->closedTabCount() == 0);
        tabs->closeTab(tReal);
        int const closeOpensWebsite = tabs->activeTabId();
        bool const closeOpenedWebOk = closeOpensWebsite > 0 && tabs->tabById(closeOpensWebsite)->isDraftTab;
        tabs->closeTab(closeOpensWebsite);
        bool const closeWebsiteDraftResting = (tabs->activeTabId() == -1 && tabs->startPageState() == QStringLiteral("resting"));

        // Search Box mode
        config->setNewTabPage(QStringLiteral("search-box"));
        config->setNewTabUrl(QString());
        pumpMs(30);
        QObject* palette = rootObj->findChild<QObject*>(QStringLiteral("commandPalette"));
        QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
        bool const searchBoxOpened = pumpUntil([&]() {
            return palette && palette->property("isOpen").toBool()
                && palette->property("mode").toString() == QStringLiteral("address");
        }, 400);
        QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
        bool const searchBoxEscaped = pumpUntil([&]() {
            auto* hint = findItem(content, QStringLiteral("startPageSearchBoxHint"));
            return palette && !palette->property("isOpen").toBool() && hint && hint->isVisible();
        }, 400);
        int const tSearchClose = tabs->createTab(dataUrl(QStringLiteral("CloseForSearchBox")), true);
        tabs->closeTab(tSearchClose);
        bool const closeOpenedSearchBox = pumpUntil([&]() {
            return palette && palette->property("isOpen").toBool()
                && palette->property("mode").toString() == QStringLiteral("address");
        }, 400);
        QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
        pumpUntil([&]() { return palette && !palette->property("isOpen").toBool(); }, 400);

        config->setNewTabPage(QStringLiteral("start-page"));
        config->setStartPageLayout(QStringLiteral("full"));
        config->setStartPageShortcutLabels(false);
        config->setStartPageShortcuts(QStringLiteral("essentials"));
        tabs->closeTab(ess);
        tabs->clearClosedTabsForTesting();
        pumpMs(40);

        bool const ok4 = layoutSearchOnly && layoutSearchShortcuts && layoutFull
            && labelsOn && labelsOff && customOk && bothOk
            && websiteDraftOk && websiteCancelOk && closeOpenedWebOk && closeWebsiteDraftResting
            && searchBoxOpened && searchBoxEscaped && closeOpenedSearchBox;
        c.step(QStringLiteral("4.settings-modes-and-layouts"), ok4,
            QStringLiteral("layouts=%1/%2/%3 labels=%4/%5 custom=%6/%7 web=%8/%9/%10/%11 searchBox=%12/%13/%14")
                .arg(layoutSearchOnly).arg(layoutSearchShortcuts).arg(layoutFull)
                .arg(labelsOn).arg(labelsOff).arg(customOk).arg(bothOk)
                .arg(websiteDraftOk).arg(websiteCancelOk).arg(closeOpenedWebOk).arg(closeWebsiteDraftResting)
                .arg(searchBoxOpened).arg(searchBoxEscaped).arg(closeOpenedSearchBox));
    }

    // ---- 5. Edge cases (Peek, Automation, Private, Ctrl+Shift+T, Multi-Window, Zero-Chrome, Split Draft) ----
    {
        // Peek window empty uses compact StartPage without spawning WebContent, and reopening
        // Peek with no URL while a page is already loaded preserves that page.
        int const mainLiveBefore = countLiveWebViews(tabs);
        QMetaObject::invokeMethod(rootObj, "openPeekWindow", Q_ARG(QVariant, QString()), Q_ARG(QVariant, true));
        QObject* peekWin = rootObj->findChild<QObject*>(QStringLiteral("peekWindow"));
        auto* peekWinQuick = qobject_cast<QQuickWindow*>(peekWin);
        bool const peekEmptyOk = pumpUntil([&]() {
            if (!peekWinQuick || !peekWinQuick->isVisible())
                return false;
            auto* pStart = findItem(peekWinQuick->contentItem(), QStringLiteral("peekStartPage"));
            return pStart && pStart->isVisible() && pStart->property("compact").toBool();
        }, 600) && (countLiveWebViews(tabs) == mainLiveBefore);
        QMetaObject::invokeMethod(rootObj, "openPeekWindow", Q_ARG(QVariant, dataUrl(QStringLiteral("Peek Loaded"))), Q_ARG(QVariant, false));
        bool const peekLoadedPage = pumpUntil([&]() {
            if (!peekWinQuick)
                return false;
            auto* pView = findItem(peekWinQuick->contentItem(), QStringLiteral("peekWebView"));
            auto* pStart = findItem(peekWinQuick->contentItem(), QStringLiteral("peekStartPage"));
            return pView && (!pStart || !pStart->isVisible());
        }, 1200);
        QMetaObject::invokeMethod(rootObj, "openPeekWindow", Q_ARG(QVariant, QString()), Q_ARG(QVariant, true));
        pumpMs(40);
        auto* peekViewAfterReopen = peekWinQuick ? findItem(peekWinQuick->contentItem(), QStringLiteral("peekWebView")) : nullptr;
        auto* peekStartAfterReopen = peekWinQuick ? findItem(peekWinQuick->contentItem(), QStringLiteral("peekStartPage")) : nullptr;
        bool const peekPreserveOk = peekLoadedPage
            && peekViewAfterReopen != nullptr
            && (!peekStartAfterReopen || !peekStartAfterReopen->isVisible());
        bool const peekOk = peekEmptyOk && peekPreserveOk;
        QMetaObject::invokeMethod(rootObj, "dismissPeekWindow");
        pumpMs(40);

        // Palette "action:new-tab" triggers Draft Start Page without creating a blank real tab.
        int const countBeforePal = tabs->rowCount();
        QVariantMap const palNewRes = PaletteProvider::instance()->execute(QStringLiteral("action:new-tab"));
        bool const paletteNewTabOk = palNewRes.value(QStringLiteral("ok")).toBool()
            && pumpUntil([&]() { return tabs->startPageState() == QStringLiteral("draft"); }, 400)
            && tabs->rowCount() == countBeforePal;
        tabs->cancelDraft();
        pumpMs(30);

        // Ctrl+K -> "New Tab" in "Just the search box" mode reopens the palette in address mode
        // without executeIndex's closePalette() immediately cancelling the draft.
        QObject* palette = rootObj->findChild<QObject*>(QStringLiteral("commandPalette"));
        auto runPaletteSearchBoxNewTab = [&](QString const& motionMode) -> bool {
            if (!palette)
                return false;
            config->setNewTabPage(QStringLiteral("search-box"));
            config->setMotionMode(motionMode);
            pumpMs(30);
            int const rowsBefore = tabs->rowCount();
            QMetaObject::invokeMethod(rootObj, "openCommandPalette");
            if (!pumpUntil([&]() {
                    return palette->property("isOpen").toBool()
                        && palette->property("mode").toString() == QStringLiteral("command");
                },
                    400)) {
                return false;
            }
            QMetaObject::invokeMethod(palette, "setQueryText", Q_ARG(QVariant, QStringLiteral("New Tab")));
            pumpMs(20);
            QVariantList const results = palette->property("results").toList();
            int newTabIdx = -1;
            for (int i = 0; i < results.size(); ++i) {
                if (results.at(i).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("action:new-tab")) {
                    newTabIdx = i;
                    break;
                }
            }
            if (newTabIdx < 0)
                return false;
            QVariant execRet;
            QMetaObject::invokeMethod(palette, "executeIndex", Q_RETURN_ARG(QVariant, execRet), Q_ARG(QVariant, newTabIdx));
            if (!execRet.toBool())
                return false;
            if (!pumpUntil([&]() {
                    return palette->property("isOpen").toBool()
                        && palette->property("visible").toBool()
                        && palette->property("mode").toString() == QStringLiteral("address")
                        && tabs->startPageState() == QStringLiteral("draft");
                },
                    500)) {
                return false;
            }
            pumpMs(220);
            bool const stayedOpen = palette->property("isOpen").toBool()
                && palette->property("visible").toBool()
                && palette->property("mode").toString() == QStringLiteral("address")
                && tabs->startPageState() == QStringLiteral("draft")
                && tabs->rowCount() == rowsBefore;
            QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
            bool const closedClean = pumpUntil([&]() {
                return !palette->property("isOpen").toBool()
                    && !palette->property("visible").toBool()
                    && tabs->startPageState() != QStringLiteral("draft");
            },
                600);
            return stayedOpen && closedClean;
        };
        bool const paletteSearchBoxOk = runPaletteSearchBoxNewTab(QStringLiteral("off"))
            && runPaletteSearchBoxNewTab(QStringLiteral("full"));
        config->setMotionMode(QStringLiteral("off"));
        config->setNewTabPage(QStringLiteral("start-page"));
        pumpMs(30);

        // Automation Space: agent close stays quietResting without opening Search Box modal
        QString const autoWs = tabs->ensureAutomationSpace();
        int const pinAuto = tabs->createTabInWorkspace(autoWs, dataUrl(QStringLiteral("Auto Pin")), true);
        tabs->setTabPinned(pinAuto, true);
        tabs->unloadTab(pinAuto);
        config->setNewTabPage(QStringLiteral("search-box"));
        tabs->switchWorkspace(autoWs);
        int const agTab = tabs->createAgentTab(autoWs, dataUrl(QStringLiteral("Agent Live")));
        tabs->activateTab(agTab);
        bool const autoOk = tabs->closeTabFromAgent(agTab)
            && tabs->activeTabId() == -1
            && tabs->quietResting()
            && !tabs->tabById(pinAuto)->isLoaded
            && !(palette && palette->property("isOpen").toBool());
        tabs->closeTab(pinAuto);
        config->setNewTabPage(QStringLiteral("start-page"));
        tabs->switchWorkspace(QStringLiteral("default"));

        // Private Space hides Essentials / Recently Closed and labels "Private"
        QString const privWs = tabs->createWorkspace(QStringLiteral("Anon"));
        config->setSpaceLoginsMode(privWs, QStringLiteral("sandboxed"));
        int const privClose = tabs->createTabInWorkspace(privWs, dataUrl(QStringLiteral("Secret")), true);
        tabs->closeTab(privClose);
        tabs->switchWorkspace(privWs);
        pumpMs(40);
        auto* spRoot = findItem(content, QStringLiteral("startPageRoot"));
        auto* recBox = findItem(content, QStringLiteral("startPageRecentClosed"));
        bool const privateOk = spRoot && spRoot->property("isPrivate").toBool()
            && (!recBox || !recBox->isVisible());
        tabs->switchWorkspace(QStringLiteral("default"));
        tabs->deleteWorkspace(privWs);

        // Ctrl+Shift+T & clicking specific Recently Closed row
        tabs->clearClosedTabsForTesting();
        int const rc1 = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        tabs->setTabUrlForTesting(rc1, QStringLiteral("https://first-closed.example/"));
        int const rc2 = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        tabs->setTabUrlForTesting(rc2, QStringLiteral("https://second-closed.example/"));
        tabs->closeTab(rc1);
        tabs->closeTab(rc2);
        QVariantList const recent = tabs->closedTabsForWorkspace(QStringLiteral("default"), 4);
        int const olderIdx = recent.size() >= 2 ? recent.at(1).toMap().value(QStringLiteral("index")).toInt() : -1;
        int const reopenedOlder = tabs->reopenClosedTabAt(olderIdx);
        bool const reopenClickOk = (reopenedOlder > 0 && tabs->activeTabId() == reopenedOlder);
        tabs->closeTab(reopenedOlder);
        tabs->beginDraft();
        int const reopenedNewest = tabs->reopenLastClosedTab();
        bool const handoffStarted = (reopenedNewest > 0 && tabs->activeTabId() == reopenedNewest
            && (tabs->startPageState() == QStringLiteral("handoff") || tabs->startPageState() == QStringLiteral("none")));
        bool const ctrlShiftTOk = handoffStarted && pumpUntil([&]() {
            return tabs->startPageState() == QStringLiteral("none");
        }, 2200);
        tabs->closeTab(reopenedNewest);
        tabs->clearClosedTabsForTesting();

        // A folder closed with its tabs is one line under Recently closed: its name, how many tabs, and the
        // folder icon. Clicking it brings the folder back (RAV-268).
        QString const closedFolder = tabs->createGroup(QStringLiteral("Trip plans"), /*isPinned=*/true);
        for (char const* page : { "https://one.example/", "https://two.example/" }) {
            int const id = tabs->createTabInGroup(closedFolder, QStringLiteral("about:blank"), false);
            tabs->setTabUrlForTesting(id, QString::fromLatin1(page));
        }
        tabs->closeGroup(closedFolder);
        QQuickItem* folderIcon = nullptr;
        bool const folderLineOk = pumpUntil([&]() {
            folderIcon = findVisibleItem(content, QStringLiteral("recentClosedIcon"));
            auto* row = findVisibleItem(content, QStringLiteral("recentClosedRow_0"));
            return folderIcon && folderIcon->property("name").toString() == QStringLiteral("folder")
                && row && row->property("line").toString() == QStringLiteral("Trip plans, Folder of 2 tabs");
        }, 1000);
        QVariantMap const folderLine = tabs->closedTabsForWorkspace(QStringLiteral("default"), 1).value(0).toMap();
        int const folderBack = tabs->reopenClosedTabAt(folderLine.value(QStringLiteral("index"), -1).toInt());
        auto const* folderTab = tabs->tabById(folderBack);
        QString const folderBackId = folderTab ? folderTab->groupId : QString();
        bool const folderBackOk = tabs->groupById(folderBackId)
            && tabs->groupById(folderBackId)->name == QStringLiteral("Trip plans");
        tabs->closeGroup(folderBackId);
        tabs->clearClosedTabsForTesting();

        // Multi-window controller isolation
        int const tW1 = tabs->createTab(dataUrl(QStringLiteral("Win1")), true);
        int const tW2 = tabs->createTab(dataUrl(QStringLiteral("Win2")), false);
        StartPageController win2;
        win2.setWindowKey(QStringLiteral("verify-win2"));
        win2.setIsPrimaryWindow(false);
        win2.setTabManager(tabs);
        win2.setWindowActiveTabId(tW2);
        bool const multiWinOk = win2.closeWindowActiveTab(QStringLiteral("default"))
            && win2.windowActiveTabId() == -1
            && win2.startPageState() == QStringLiteral("resting")
            && tabs->activeTabId() == tW1;
        tabs->closeTab(tW1);
        tabs->clearClosedTabsForTesting();

        // Zero-Chrome Ctrl+T shows StartPage draft without opening zeroChromeCommandBar
        config->setChromeMode(QStringLiteral("none"));
        pumpMs(40);
        auto* zeroBar = findItem(content, QStringLiteral("zeroChromeCommandBar"));
        QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
        pumpMs(40);
        bool const zeroChromeOk = (tabs->startPageState() == QStringLiteral("draft"))
            && spRoot && spRoot->isVisible()
            && !(zeroBar && zeroBar->property("open").toBool());
        tabs->cancelDraft();
        config->setChromeMode(QStringLiteral("sidebar"));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        pumpMs(40);

        // Split-pane draft opens compact StartPage in right pane only, 0 WebContent until committed
        int const hostTab = tabs->createTab(dataUrl(QStringLiteral("Host Left")), true);
        int const splitDraft = tabs->createSplitWithNewTab(hostTab);
        bool const splitDraftOk = pumpUntil([&]() {
            auto* paneStart = findItem(content, QStringLiteral("splitDraftStartPage_%1").arg(splitDraft));
            return paneStart && paneStart->isVisible() && paneStart->property("compact").toBool();
        }, 600) && (tabs->webViewForTab(splitDraft) == nullptr);
        tabs->closeTab(splitDraft);
        tabs->closeTab(hostTab);
        tabs->clearClosedTabsForTesting();

        bool const ok5 = peekOk && paletteNewTabOk && paletteSearchBoxOk && autoOk && privateOk && reopenClickOk && ctrlShiftTOk && folderLineOk && folderBackOk
            && multiWinOk && zeroChromeOk && splitDraftOk;
        c.step(QStringLiteral("5.edge-cases"), ok5,
            QStringLiteral("peek=%1 palNew=%2 palSearchBox=%3 auto=%4 priv=%5 reopenAt=%6 ctrlShiftT=%7 multi=%8 zeroChrome=%9 splitDraft=%10 folderLine=%11 folderBack=%12")
                .arg(peekOk).arg(paletteNewTabOk).arg(paletteSearchBoxOk).arg(autoOk).arg(privateOk).arg(reopenClickOk).arg(ctrlShiftTOk)
                .arg(multiWinOk).arg(zeroChromeOk).arg(splitDraftOk).arg(folderLineOk).arg(folderBackOk));
    }

    // ---- 5b. RAV-314: what the rows of Recently closed show, and their highlight, at scale 1, 1.6 and 2 ----
    checkRecentRows(c, window, tabs, config);
    // At 1.6 a line of 1 px that isn't fitted to whole pixels is drawn 1 or 2 pixels thick, depending on the row.
    checkRecentRowsAtScale(c, QStringLiteral("1.6"));
    checkRecentRowsAtScale(c, QStringLiteral("2"));

    // ---- 6. RAV-83: Start page glass / border / radius / shadow parity with TabHoverPopover ----
    {
        auto* history = HistoryStore::instance();
        QString const prevTheme = config->themeMode();
        QString const prevShortcuts = config->startPageShortcuts();
        QString const prevLayout = config->startPageLayout();
        bool const prevHoverCards = config->tabHoverCards();
        bool const prevCollapsed = config->sidebarCollapsed();
        QString const prevSide = config->sidebarSide();
        window->resize(1280, 800);
        config->setChromeMode(QStringLiteral("sidebar"));
        config->setSidebarSide(QStringLiteral("left"));
        config->setSidebarCollapsed(false);
        config->setThemeMode(QStringLiteral("dark"));
        config->setMotionMode(QStringLiteral("off"));
        config->setTabHoverCards(true);
        config->setStartPageLayout(QStringLiteral("full"));
        config->setStartPageShortcuts(QStringLiteral("custom"));
        config->setNewTabPage(QStringLiteral("start-page"));
        pumpMs(60);

        if (history) {
            history->clearHistory();
            history->recordVisit(QStringLiteral("https://github.com/LadybirdBrowser/ladybird"), QStringLiteral("GitHub - Ladybird"));
            history->recordVisit(QStringLiteral("https://gitlab.com/"), QStringLiteral("GitLab"));
            history->recordVisit(QStringLiteral("https://nixos.org/"), QStringLiteral("NixOS"));
            history->recordVisit(QStringLiteral("https://gnu.org/"), QStringLiteral("GNU"));
        }

        int const tabForHover = tabs->createTab(QStringLiteral("about:blank"), false, -1, true);
        tabs->setTabUrlForTesting(tabForHover, QStringLiteral("https://wiki.archlinux.org/"));
        tabs->setTabPresentationForTesting(tabForHover, QStringLiteral("ArchWiki"), pngFavicon(QStringLiteral("#1793D1"), QStringLiteral("A")));
        tabs->setTabPinned(tabForHover, true);
        tabs->unloadTab(tabForHover);
        tabs->addStartPageShortcut(QStringLiteral("https://kagi.com/"), QStringLiteral("Kagi"));
        pumpUntil([&]() { return tabs->startPageState() == QStringLiteral("resting") && tabs->activeTabId() == -1; }, 600);
        pumpMs(60);

        auto* spRoot = findItem(content, QStringLiteral("startPageRoot"));
        auto* spSearchInput = spRoot ? findItem(spRoot, QStringLiteral("startPageSearchInput")) : nullptr;
        auto* spSuggestions = spRoot ? findItem(spRoot, QStringLiteral("startPageSuggestions")) : nullptr;
        auto* addPopup = spRoot ? spRoot->findChild<QObject*>(QStringLiteral("startPageAddShortcutPopup")) : nullptr;
        auto* ctxMenu = spRoot ? spRoot->findChild<QObject*>(QStringLiteral("startPageShortcutContextMenu")) : nullptr;
        auto* chromeHost = rootObj->property("chromeHost").value<QObject*>();
        auto* liveSidebar = chromeHost ? chromeHost->property("sidebarItem").value<QQuickItem*>() : nullptr;
        auto* tabHoverCard = liveSidebar ? liveSidebar->findChild<QObject*>(QStringLiteral("tabHoverPopover")) : nullptr;
        auto* sidebarList = liveSidebar ? liveSidebar->findChild<QQuickItem*>(QStringLiteral("sidebarList")) : nullptr;
        QVariant const prevWinActiveOverride = chromeHost ? chromeHost->property("windowActiveOverride") : QVariant();
        if (chromeHost)
            chromeHost->setProperty("windowActiveOverride", true);
        window->requestActivate();
        pumpMs(20);

        // Type FIRST so promoteRestingToDraft()'s structureChanged() settles before looking up the row & opening tabHoverCard.
        if (spSearchInput)
            spSearchInput->setProperty("text", QStringLiteral("g"));
        pumpUntil([&]() { return spSuggestions && spSuggestions->isVisible(); }, 800);
        pumpMs(80);
        auto const [rowVar, rowInvoked, tabRow, tabListItem, openInvoked, hoverOpened]
            = openHoverCard(window, sidebarList, tabHoverCard, tabForHover);
        QObject* tabListObj = tabListItem;
        QString hoverDiag;
        if (!hoverOpened) {
            QObject* listModelObj = sidebarList ? sidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")) : nullptr;
            int rowIdx = -99;
            if (listModelObj)
                QMetaObject::invokeMethod(listModelObj, "rowIndexForTab", Q_RETURN_ARG(int, rowIdx), Q_ARG(int, tabForHover));
            QQuickItem* directIt = nullptr;
            if (tabListObj)
                QMetaObject::invokeMethod(tabListObj, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, directIt), Q_ARG(int, 0));
            QQuickItem* ci = tabListObj ? tabListObj->property("contentItem").value<QQuickItem*>() : nullptr;
            int const ciCnt = ci ? ci->childItems().size() : -1;
            QString matchTab = QStringLiteral("none");
            if (ci) {
                for (QQuickItem* ch : ci->childItems()) {
                    if (ch && ch->property("tabId").isValid() && ch->property("tabId").toInt() == tabForHover) {
                        matchTab = QStringLiteral("y=%1,vis=%2,pooled=%3")
                                       .arg(ch->y(), 0, 'f', 1)
                                       .arg(ch->isVisible())
                                       .arg(ch->property("pooled").toBool());
                        break;
                    }
                }
            }
            hoverDiag = QStringLiteral(" [sl=%1 rowInv=%2 row=%3 rowType=%4 rowObj=%5 rowIdx=%6 lvCnt=%7 lv=(%8x%9 vis=%10 cy=%11 oy=%12 ch=%13) direct0=%14 ciCnt=%15 matchTab=%16 ch=%17 supp=%18 winAct=%19 extOv=%20 openCnt=%21 inv=%22]")
                            .arg(sidebarList != nullptr)
                            .arg(rowInvoked)
                            .arg(tabRow != nullptr)
                            .arg(QString::fromLatin1(rowVar.typeName() ? rowVar.typeName() : "null"))
                            .arg(rowVar.value<QObject*>() != nullptr)
                            .arg(rowIdx)
                            .arg(tabListObj ? tabListObj->property("count").toInt() : -1)
                            .arg(tabListItem ? tabListItem->width() : -1.0, 0, 'f', 0)
                            .arg(tabListItem ? tabListItem->height() : -1.0, 0, 'f', 0)
                            .arg(tabListItem ? tabListItem->isVisible() : false)
                            .arg(tabListObj ? tabListObj->property("contentY").toDouble() : -1.0, 0, 'f', 1)
                            .arg(tabListObj ? tabListObj->property("originY").toDouble() : -1.0, 0, 'f', 1)
                            .arg(tabListObj ? tabListObj->property("contentHeight").toDouble() : -1.0, 0, 'f', 1)
                            .arg(directIt != nullptr)
                            .arg(ciCnt)
                            .arg(matchTab)
                            .arg(chromeHost != nullptr)
                            .arg(tabHoverCard ? tabHoverCard->property("suppressed").toBool() : true)
                            .arg(chromeHost ? chromeHost->property("windowActive").toBool() : false)
                            .arg(chromeHost ? chromeHost->property("externalOverlayOpen").toBool() : false)
                            .arg(tabHoverCard ? tabHoverCard->property("openCount").toInt() : -1)
                            .arg(openInvoked);
        }
        pumpMs(60);

        auto* hoverBg = tabHoverCard ? tabHoverCard->property("glassBackground").value<QQuickItem*>() : nullptr;
        auto* hoverFrost = hoverBg ? findItem(hoverBg, QStringLiteral("glassBackgroundFrosted")) : nullptr;
        auto* hoverShadow = hoverBg ? findItem(hoverBg, QStringLiteral("glassBackgroundShadow")) : nullptr;
        auto* suggFrost = spRoot ? findItem(spRoot, QStringLiteral("startPageSuggestionsFrostedBackdrop")) : nullptr;
        auto* suggShadow = spRoot ? findItem(spRoot, QStringLiteral("startPageSuggestionsSoftShadow")) : nullptr;
        auto* searchFrost = spRoot ? findItem(spRoot, QStringLiteral("startPageSearchFrostedBackdrop")) : nullptr;
        auto* searchShadow = spRoot ? findItem(spRoot, QStringLiteral("startPageSearchSoftShadow")) : nullptr;
        auto* addFrost = findInPopup(addPopup, QStringLiteral("startPageAddShortcutFrostedBackdrop"));
        auto* addShadow = findInPopup(addPopup, QStringLiteral("startPageAddShortcutSoftShadow"));

        // GPU live blur & zero ShaderEffectSource recursion warnings (while all 3 cards are open).
        bool const isSoftware = !window->rendererInterface()
            || window->rendererInterface()->graphicsApi() == QSGRendererInterface::Software;
        bool gpuBlurOk = true;
        QString gpuDetail = QStringLiteral("software");
        if (!isSoftware && suggFrost && searchFrost && hoverFrost) {
            QStringList warnings;
            g_verifyShaderWarnings = &warnings;
            g_prevVerifyMsgHandler = qInstallMessageHandler(collectVerifyShaderWarnings);
            config->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/false);
            bool const blurLive = pumpUntil([&]() {
                return suggFrost->property("gpuBlurEnabled").toBool()
                    && searchFrost->property("gpuBlurEnabled").toBool()
                    && hoverFrost->property("gpuBlurEnabled").toBool();
            }, 2500);
            pumpMs(200);
            qInstallMessageHandler(g_prevVerifyMsgHandler);
            g_verifyShaderWarnings = nullptr;
            config->refreshPlatformCapabilities();
            gpuBlurOk = blurLive && warnings.isEmpty();
            gpuDetail = QStringLiteral("sugg=%1/search=%2/hover=%3 warns=%4%5")
                            .arg(suggFrost->property("gpuBlurEnabled").toBool())
                            .arg(searchFrost->property("gpuBlurEnabled").toBool())
                            .arg(hoverFrost->property("gpuBlurEnabled").toBool())
                            .arg(warnings.size())
                            .arg(warnings.isEmpty() ? QString() : QStringLiteral(":") + warnings.first());
        }

        auto frostMatches = [&](QQuickItem* f) -> bool {
            if (!f || !hoverFrost)
                return false;
            auto* src = f->property("sourceItem").value<QQuickItem*>();
            if (!src || isAncestorOrSelf(src, f))
                return false;
            return qAbs(f->property("radius").toDouble() - hoverFrost->property("radius").toDouble()) < 0.01
                && qAbs(f->property("borderWidth").toDouble() - hoverFrost->property("borderWidth").toDouble()) < 0.01
                && qAbs(f->property("blurScale").toDouble() - hoverFrost->property("blurScale").toDouble()) < 0.01
                && colorsNear(f->property("tintColor").value<QColor>(), hoverFrost->property("tintColor").value<QColor>())
                && colorsNear(f->property("opaqueFallbackColor").value<QColor>(), hoverFrost->property("opaqueFallbackColor").value<QColor>())
                && colorsNear(f->property("workspaceTint").value<QColor>(), hoverFrost->property("workspaceTint").value<QColor>());
        };
        auto shadowMatches = [&](QQuickItem* s) -> bool {
            if (!s || !hoverShadow)
                return false;
            return qAbs(s->property("radius").toDouble() - hoverShadow->property("radius").toDouble()) < 0.01
                && qAbs(s->property("blurSigma").toDouble() - hoverShadow->property("blurSigma").toDouble()) < 0.01
                && qAbs(s->property("spread").toDouble() - hoverShadow->property("spread").toDouble()) < 0.01
                && qAbs(s->property("offsetY").toDouble() - hoverShadow->property("offsetY").toDouble()) < 0.01;
        };

        bool const suggOrderOk = spRoot && spRoot->property("suggestions").toList().size() >= 2
            && spRoot->property("suggestions").toList().first().toMap().value(QStringLiteral("kind")).toString() == QStringLiteral("search");

        // Evaluate parity while tabHoverCard, suggestions, search box, and add-shortcut are all active
        // (inactive FrostedBackdrops drop Space-tint tracking for RAV-112).
        bool const suggOk = frostMatches(suggFrost) && shadowMatches(suggShadow);
        bool const searchOk = frostMatches(searchFrost) && shadowMatches(searchShadow);

        // Open add-shortcut popup to confirm its frosted surface matches as well.
        if (addPopup)
            QMetaObject::invokeMethod(addPopup, "open");
        pumpMs(40);
        bool const addOk = addPopup && frostMatches(addFrost) && shadowMatches(addShadow);
        if (addPopup)
            QMetaObject::invokeMethod(addPopup, "close");
        pumpMs(30);

        // Open context menu on a custom shortcut and check its PopoverCard backdrop source.
        bool ctxOk = false;
        if (ctxMenu && spRoot) {
            QVariantList items;
            QVariantMap rm;
            rm.insert(QStringLiteral("id"), QStringLiteral("remove"));
            rm.insert(QStringLiteral("label"), QStringLiteral("Remove"));
            rm.insert(QStringLiteral("icon"), QStringLiteral("close"));
            rm.insert(QStringLiteral("destructive"), true);
            items.append(rm);
            ctxMenu->setProperty("menuItems", items);
            QMetaObject::invokeMethod(ctxMenu, "openAt",
                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(spRoot))),
                Q_ARG(QVariant, 40.0), Q_ARG(QVariant, 40.0));
            pumpMs(40);
            auto* ctxBg = ctxMenu ? ctxMenu->property("glassBackground").value<QQuickItem*>() : nullptr;
            auto* ctxFrost = ctxBg ? findItem(ctxBg, QStringLiteral("glassBackgroundFrosted")) : nullptr;
            auto* ctxSrc = ctxFrost ? ctxFrost->property("sourceItem").value<QQuickItem*>() : nullptr;
            ctxOk = ctxFrost && ctxSrc && !isAncestorOrSelf(ctxSrc, ctxFrost);
            QMetaObject::invokeMethod(ctxMenu, "close");
            pumpMs(30);
        }

        // Empty query hides suggestions backdrop and deactivates live capture.
        if (tabHoverCard)
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        pumpMs(40);
        bool const suggIdleOff = suggFrost
            && !suggFrost->property("active").toBool()
            && !suggFrost->property("backdropLive").toBool();

        // Showing a real tab hides StartPage and deactivates all StartPage backdrops.
        int const realTab = tabs->createTab(dataUrl(QStringLiteral("Hide Start")), true);
        bool const spHidden = pumpUntil([&]() { return spRoot && !spRoot->isVisible(); }, 800);
        pumpMs(40);
        bool const allIdleOff = spHidden && suggIdleOff
            && searchFrost && !searchFrost->property("active").toBool() && !searchFrost->property("backdropLive").toBool()
            && (!addFrost || (!addFrost->property("active").toBool() && !addFrost->property("backdropLive").toBool()));
        tabs->closeTab(realTab);
        tabs->clearClosedTabsForTesting();
        pumpUntil([&]() { return tabs->startPageState() == QStringLiteral("resting"); }, 600);

        c.step(QStringLiteral("6.glass-popout-parity"),
            suggOk && searchOk && addOk && ctxOk && suggOrderOk && allIdleOff && hoverOpened && gpuBlurOk,
            QStringLiteral("sugg=%1 search=%2 add=%3 ctx=%4 order=%5 idleOff=%6 hoverOpen=%7%8 gpu=%9")
                .arg(suggOk).arg(searchOk).arg(addOk).arg(ctxOk).arg(suggOrderOk).arg(allIdleOff).arg(hoverOpened).arg(hoverDiag, gpuDetail));

        tabs->removeStartPageShortcut(QStringLiteral("https://kagi.com/"));
        tabs->closeTab(tabForHover);
        tabs->clearClosedTabsForTesting();
        if (history)
            history->clearHistory();
        config->setThemeMode(prevTheme);
        config->setStartPageShortcuts(prevShortcuts);
        config->setStartPageLayout(prevLayout);
        config->setTabHoverCards(prevHoverCards);
        config->setSidebarCollapsed(prevCollapsed);
        config->setSidebarSide(prevSide);
        if (chromeHost)
            chromeHost->setProperty("windowActiveOverride", prevWinActiveOverride);
        pumpMs(40);
    }

    // ---- 7. RAV-83: Background glow fades smoothly without 8-bit banding ----
    {
        QString const prevTheme = config->themeMode();
        QString const prevLayout = config->startPageLayout();
        QString const prevWsId = tabs->activeWorkspaceId();
        QString const wsName = tabs->activeWorkspaceName();
        QColor const prevAccent = tabs->workspaceAccentForId(prevWsId);

        config->setChromeMode(QStringLiteral("sidebar"));
        config->setSidebarSide(QStringLiteral("left"));
        config->setSidebarCollapsed(false);
        config->setMotionMode(QStringLiteral("off"));
        config->setStartPageLayout(QStringLiteral("search-only"));
        window->resize(1280, 800);
        pumpMs(60);

        auto* spRoot = findItem(content, QStringLiteral("startPageRoot"));
        QVector<QString> const themes { QStringLiteral("dark"), QStringLiteral("light") };
        QVector<QString> const accents {
            QStringLiteral("#7AA2F7"),
            QStringLiteral("#E06C75"),
            QStringLiteral("#9ECE6A"),
            QStringLiteral("#9D7CD8"),
            QStringLiteral("#F5B342"),
        };

        int worstPlateau = 0;
        double worstDev = 0.0;
        int combosMeasured = 0;
        QString worstDetail;
        for (QString const& th : themes) {
            config->setThemeMode(th);
            for (QString const& acc : accents) {
                tabs->updateWorkspace(prevWsId, wsName, QString(), QColor(acc));
                pumpMs(70);
                window->requestUpdate();
                pumpMs(70);
                QImage const img = window->grabWindow();
                BandingMetrics const bm = measureGlowBanding(img, sceneRectOf(spRoot), window->width());
                if (bm.rowsMeasured > 0)
                    ++combosMeasured;
                if (bm.maxPlateau > worstPlateau) {
                    worstPlateau = bm.maxPlateau;
                    worstDetail = QStringLiteral("%1/%2 plateau=%3 y=%4 x=%5..%6 rgb=(%7,%8,%9) dev=%10 span=%11 img=%12x%13 dpr=%14")
                                      .arg(th, acc).arg(bm.maxPlateau).arg(bm.worstY).arg(bm.worstX0).arg(bm.worstX1)
                                      .arg(qRed(bm.worstRgb)).arg(qGreen(bm.worstRgb)).arg(qBlue(bm.worstRgb))
                                      .arg(bm.maxLocalDev, 0, 'f', 2).arg(bm.maxChannelSpan)
                                      .arg(bm.imgW).arg(bm.imgH).arg(bm.dpr, 0, 'f', 2);
                }
                worstDev = std::max(worstDev, bm.maxLocalDev);
            }
        }
        bool const glowOk = combosMeasured == themes.size() * accents.size()
            && worstPlateau <= 20
            && worstDev <= 2.5;
        c.step(QStringLiteral("7.glow-no-banding"), glowOk,
            QStringLiteral("measured=%1/%2 worstPlateau=%3 maxDev=%4 (%5)")
                .arg(combosMeasured).arg(themes.size() * accents.size())
                .arg(worstPlateau).arg(worstDev, 0, 'f', 2).arg(worstDetail));

        tabs->updateWorkspace(prevWsId, wsName, QString(), prevAccent);
        config->setThemeMode(prevTheme);
        config->setStartPageLayout(prevLayout);
        pumpMs(40);
    }

    // ---- 8. RAV-83: Search-box-only New Tab matches Start Page search box position ----
    {
        QString const prevSide = config->sidebarSide();
        bool const prevCollapsed = config->sidebarCollapsed();
        QString const prevLayout = config->startPageLayout();
        QString const prevNewTab = config->newTabPage();
        window->resize(1280, 800);
        config->setChromeMode(QStringLiteral("sidebar"));
        config->setMotionMode(QStringLiteral("off"));
        config->setStartPageLayout(QStringLiteral("full"));

        auto* canvasItem = findItem(content, QStringLiteral("webCanvasFrame"));
        auto* palette = rootObj->findChild<QObject*>(QStringLiteral("commandPalette"));
        auto* spRoot = findItem(content, QStringLiteral("startPageRoot"));

        auto checkParity = [&](QString const& side, bool collapsed, QString* outDetail) -> bool {
            config->setSidebarSide(side);
            config->setSidebarCollapsed(collapsed);
            config->setNewTabPage(QStringLiteral("start-page"));
            pumpMs(60);
            QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
            pumpUntil([&]() { return spRoot && spRoot->isVisible() && tabs->startPageState() == QStringLiteral("draft"); }, 600);
            pumpMs(60);
            auto* spField = spRoot ? findItem(spRoot, QStringLiteral("startPageSearchField")) : nullptr;
            QRectF const spRect = sceneRectOf(spField);
            QRectF const canvasRect = sceneRectOf(canvasItem);
            tabs->cancelDraft();
            pumpMs(30);

            config->setNewTabPage(QStringLiteral("search-box"));
            pumpMs(40);
            QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
            pumpUntil([&]() {
                return palette && palette->property("isOpen").toBool()
                    && palette->property("mode").toString() == QStringLiteral("address");
            }, 600);
            pumpMs(60);
            auto* cpItem = palette ? palette->property("contentItem").value<QQuickItem*>() : nullptr;
            QRectF const cpRect = sceneRectOf(cpItem);
            qreal const dx = qAbs(cpRect.x() - spRect.x());
            qreal const dy = qAbs(cpRect.y() - spRect.y());
            qreal const dw = qAbs(cpRect.width() - spRect.width());
            qreal const cpCenterX = cpRect.x() + cpRect.width() * 0.5;
            qreal const canvasCenterX = canvasRect.x() + canvasRect.width() * 0.5;
            qreal const dcx = qAbs(cpCenterX - canvasCenterX);

            // Typing must not make the top edge jump upward.
            if (palette)
                QMetaObject::invokeMethod(palette, "setQueryText", Q_ARG(QVariant, QStringLiteral("git")));
            pumpMs(50);
            qreal const cpYTyped = sceneRectOf(cpItem).y();
            qreal const dyTyped = qAbs(cpYTyped - spRect.y());
            if (palette)
                QMetaObject::invokeMethod(palette, "closePalette");
            pumpMs(40);

            bool const ok = spField && cpItem
                && dx <= 1.0 && dy <= 1.0 && dw <= 1.0 && dcx <= 1.0 && dyTyped <= 1.0;
            if (outDetail) {
                *outDetail = QStringLiteral("%1/%2: sp=(%3,%4 %5) cp=(%6,%7 %8) dx=%9 dy=%10 dw=%11 dcx=%12 dyTyped=%13")
                                 .arg(side).arg(collapsed ? QStringLiteral("collapsed") : QStringLiteral("open"))
                                 .arg(spRect.x(), 0, 'f', 1).arg(spRect.y(), 0, 'f', 1).arg(spRect.width(), 0, 'f', 1)
                                 .arg(cpRect.x(), 0, 'f', 1).arg(cpRect.y(), 0, 'f', 1).arg(cpRect.width(), 0, 'f', 1)
                                 .arg(dx, 0, 'f', 1).arg(dy, 0, 'f', 1).arg(dw, 0, 'f', 1).arg(dcx, 0, 'f', 1).arg(dyTyped, 0, 'f', 1);
            }
            return ok;
        };

        QString dLeft, dRight, dCollapsed;
        bool const okLeft = checkParity(QStringLiteral("left"), false, &dLeft);
        bool const okRight = checkParity(QStringLiteral("right"), false, &dRight);
        bool const okCollapsed = checkParity(QStringLiteral("left"), true, &dCollapsed);

        // Command mode (Ctrl+K) still centers on the whole window.
        config->setSidebarSide(QStringLiteral("left"));
        config->setSidebarCollapsed(false);
        config->setNewTabPage(QStringLiteral("start-page"));
        pumpMs(40);
        QMetaObject::invokeMethod(rootObj, "openCommandPalette");
        pumpUntil([&]() {
            return palette && palette->property("isOpen").toBool()
                && palette->property("mode").toString() == QStringLiteral("command");
        }, 600);
        pumpMs(40);
        auto* cpCmdItem = palette ? palette->property("contentItem").value<QQuickItem*>() : nullptr;
        QRectF const cmdRect = sceneRectOf(cpCmdItem);
        bool const cmdCenteredOk = cpCmdItem && qAbs((cmdRect.x() + cmdRect.width() * 0.5) - window->width() * 0.5) <= 2.0;
        if (palette)
            QMetaObject::invokeMethod(palette, "closePalette");
        pumpMs(30);

        c.step(QStringLiteral("8.search-box-position-parity"),
            okLeft && okRight && okCollapsed && cmdCenteredOk,
            QStringLiteral("%1 | %2 | %3 | cmdCenter=%4").arg(dLeft, dRight, dCollapsed).arg(cmdCenteredOk));

        config->setSidebarSide(prevSide);
        config->setSidebarCollapsed(prevCollapsed);
        config->setStartPageLayout(prevLayout);
        config->setNewTabPage(prevNewTab);
        pumpMs(40);
    }

    // ---- 9. RAV-489: New Tab & Start Page typing while pointer stays on sidebar ----
    {
        QString const prevSide = config->sidebarSide();
        bool const prevCollapsed = config->sidebarCollapsed();
        QString const prevMotion = config->motionMode();
        QString const prevNewTab = config->newTabPage();
        QString const prevNewTabPos = config->newTabPosition();
        QString const prevShortcuts = config->startPageShortcuts();
        bool const prevHoverCards = config->tabHoverCards();

        auto* chromeHost = rootObj->property("chromeHost").value<QObject*>();
        auto* spRoot = findItem(content, QStringLiteral("startPageRoot"));
        auto* spSearchInput = spRoot ? findItem(spRoot, QStringLiteral("startPageSearchInput")) : nullptr;
        auto* palette = rootObj->findChild<QObject*>(QStringLiteral("commandPalette"));
        auto* paletteInput = palette ? findInPopup(palette, QStringLiteral("commandPaletteInput")) : nullptr;
        auto* historyPop = rootObj->findChild<QObject*>(QStringLiteral("historyPopover"));
        auto* historyInput = historyPop ? findInPopup(historyPop, QStringLiteral("historySearchInput")) : nullptr;
        QVariant const prevWinActiveOverride = chromeHost ? chromeHost->property("windowActiveOverride") : QVariant();

        window->resize(1280, 800);
        config->setChromeMode(QStringLiteral("sidebar"));
        config->setSidebarSide(QStringLiteral("left"));
        config->setSidebarCollapsed(false);
        config->setMotionMode(QStringLiteral("full"));
        config->setNewTabPage(QStringLiteral("start-page"));
        config->setNewTabPosition(QStringLiteral("bottom"));
        config->setTabHoverCards(true);
        if (chromeHost)
            chromeHost->setProperty("windowActiveOverride", true);
        window->requestActivate();
        pumpMs(60);

        auto sendMouse = [&](QEvent::Type type, QPointF at, Qt::MouseButton button = Qt::NoButton, Qt::MouseButtons held = Qt::NoButton) {
            QMouseEvent ev(type, at, window->mapToGlobal(at), button, held, Qt::NoModifier);
            QCoreApplication::sendEvent(window, &ev);
        };
        auto sendKey = [&](int key, Qt::KeyboardModifiers mods = Qt::NoModifier, QString const& text = QString()) {
            QKeyEvent down(QEvent::KeyPress, key, mods, text);
            QKeyEvent up(QEvent::KeyRelease, key, mods, text);
            QCoreApplication::sendEvent(window, &down);
            QCoreApplication::sendEvent(window, &up);
        };
        auto sendCtrlT = [&]() {
            sendKey(Qt::Key_T, Qt::ControlModifier, QStringLiteral("t"));
        };
        auto typeCharImmediate = [&](QChar ch) {
            int const key = Qt::Key_A + (ch.toUpper().unicode() - u'A');
            sendKey(key, Qt::NoModifier, QString(ch));
        };
        auto typeWord = [&](QString const& word) {
            for (QChar const ch : word)
                typeCharImmediate(ch);
            pumpMs(30);
        };
        auto focusDesc = [&]() -> QString {
            QQuickItem* af = window->activeFocusItem();
            if (!af)
                return QStringLiteral("<null>");
            return QStringLiteral("%1(%2)").arg(QString::fromLatin1(af->metaObject()->className()), af->objectName());
        };
        auto clickItem = [&](QQuickItem* item) -> QPointF {
            QPointF const pt = sceneRectOf(item).center();
            sendMouse(QEvent::MouseMove, pt);
            pumpMs(20);
            sendMouse(QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton);
            sendMouse(QEvent::MouseButtonRelease, pt, Qt::LeftButton, Qt::NoButton);
            return pt;
        };
        auto moveAway = [&]() {
            sendMouse(QEvent::MouseMove, QPointF(720.0, 520.0));
            pumpMs(25);
        };
        auto openFloatingPeek = [&]() -> bool {
            QMetaObject::invokeMethod(rootObj, "openSidebarPeek", Q_ARG(QVariant, false));
            bool const opened = pumpUntil([&]() {
                auto* sc = findItem(content, QStringLiteral("sidebarContainer"));
                return rootObj->property("sidebarPeeking").toBool()
                    && chromeHost && !chromeHost->property("peekAnimating").toBool()
                    && sc && sc->isVisible() && sceneRectOf(sc).left() >= 0.0;
            }, 1200);
            pumpMs(40);
            return opened;
        };

        // 9a. Docked sidebar: real click on "+ New Tab" (bottom inline), pointer stays on sidebar, immediate first key + rest.
        int const tab1 = tabs->createTab(dataUrl(QStringLiteral("Work Tab")), true);
        pumpUntil([&]() { return tabs->activeTabId() == tab1 && tabs->webViewForTab(tab1) != nullptr; }, 1200);
        pumpMs(60);
        auto* newTabInline = findVisibleItem(content, QStringLiteral("newTabRowInline"));
        QPointF inlinePt;
        if (newTabInline)
            inlinePt = clickItem(newTabInline);
        bool const focus9a = spSearchInput && spSearchInput->hasActiveFocus();
        typeCharImmediate(u'r');
        QString const first9a = spSearchInput ? spSearchInput->property("text").toString() : QString();
        typeWord(QStringLiteral("avel"));
        QString const typed9a = spSearchInput ? spSearchInput->property("text").toString() : QString();
        c.step(QStringLiteral("9a.docked-click-new-tab-bottom"),
            newTabInline != nullptr && focus9a && first9a == QStringLiteral("r") && typed9a == QStringLiteral("ravel"),
            QStringLiteral("btn=%1 focus=%2 af=%3 first='%4' typed='%5' at=(%6,%7)")
                .arg(newTabInline != nullptr).arg(focus9a).arg(focusDesc(), first9a, typed9a)
                .arg(inlinePt.x(), 0, 'f', 0).arg(inlinePt.y(), 0, 'f', 0));
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        tabs->cancelDraft();
        pumpMs(40);

        // 9b. Docked sidebar with newTabPosition="top": click newTabRowTop, keep pointer on sidebar, immediate typing.
        config->setNewTabPosition(QStringLiteral("top"));
        pumpMs(60);
        auto* newTabTop = findVisibleItem(content, QStringLiteral("newTabRowTop"));
        if (newTabTop)
            clickItem(newTabTop);
        bool const focus9b = spSearchInput && spSearchInput->hasActiveFocus();
        typeCharImmediate(u't');
        QString const first9b = spSearchInput ? spSearchInput->property("text").toString() : QString();
        typeWord(QStringLiteral("op"));
        QString const typed9b = spSearchInput ? spSearchInput->property("text").toString() : QString();
        c.step(QStringLiteral("9b.docked-click-new-tab-top"),
            newTabTop != nullptr && focus9b && first9b == QStringLiteral("t") && typed9b == QStringLiteral("top"),
            QStringLiteral("btn=%1 focus=%2 af=%3 first='%4' typed='%5'")
                .arg(newTabTop != nullptr).arg(focus9b).arg(focusDesc(), first9b, typed9b));
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        tabs->cancelDraft();
        config->setNewTabPosition(QStringLiteral("bottom"));
        pumpMs(40);

        // 9c. Docked sidebar: real Ctrl+T key event with pointer on an actual tab row in BOTH
        // positive arming and positive open hover-card preconditions; verify immediate first & subsequent keys
        // without moving pointer and card staying dismissed past dwell.
        auto* liveSidebar = chromeHost ? chromeHost->property("sidebarItem").value<QQuickItem*>() : nullptr;
        auto* sidebarList = liveSidebar ? liveSidebar->findChild<QQuickItem*>(QStringLiteral("sidebarList")) : nullptr;
        auto* tabHoverCard = liveSidebar ? liveSidebar->findChild<QObject*>(QStringLiteral("tabHoverPopover")) : nullptr;
        auto rowForTab = [&](int tid) -> QQuickItem* {
            if (!sidebarList)
                return nullptr;
            QVariant rv;
            QMetaObject::invokeMethod(sidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, rv), Q_ARG(QVariant, tid));
            return qobject_cast<QQuickItem*>(rv.value<QObject*>());
        };
        auto* tab1Row = rowForTab(tab1);
        bool armPreOk = false;
        bool armDraftOk = false;
        bool armFocusOk = false;
        QString armFirst, armTyped;
        bool armStayDismissed = false;
        bool openPreOk = false;
        bool openDraftOk = false;
        bool openFocusOk = false;
        QString openFirst, openTyped;
        bool openStayDismissed = false;

        if (tab1Row && tabHoverCard) {
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
            moveAway();
            QPointF const rowPt = sceneRectOf(tab1Row).center();
            sendMouse(QEvent::MouseMove, rowPt);
            armPreOk = pumpUntil([&]() {
                return tabHoverCard->property("stateName").toString() == QStringLiteral("arming")
                    && !tabHoverCard->property("visible").toBool();
            }, 300);

            sendCtrlT();
            armDraftOk = (tabs->startPageState() == QStringLiteral("draft"));
            armFocusOk = spSearchInput && spSearchInput->hasActiveFocus();
            typeCharImmediate(u'q');
            armFirst = spSearchInput ? spSearchInput->property("text").toString() : QString();
            typeWord(QStringLiteral("uick"));
            armTyped = spSearchInput ? spSearchInput->property("text").toString() : QString();
            pumpMs(500); // beyond 420ms dwell with pointer unchanged on tab1Row
            armStayDismissed = !tabHoverCard->property("visible").toBool()
                && tabHoverCard->property("stateName").toString() == QStringLiteral("idle");

            if (spSearchInput)
                spSearchInput->setProperty("text", QString());
            tabs->cancelDraft();
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
            pumpMs(40);

            // Real hover dwell until card opens naturally, then real Ctrl+T without moving pointer.
            moveAway();
            tab1Row = rowForTab(tab1);
            if (tab1Row) {
                QPointF const openPt = sceneRectOf(tab1Row).center();
                sendMouse(QEvent::MouseMove, openPt);
                openPreOk = pumpUntil([&]() {
                    return tabHoverCard->property("visible").toBool()
                        && tabHoverCard->property("stateName").toString() == QStringLiteral("open");
                }, 900);
                sendCtrlT();
                openDraftOk = (tabs->startPageState() == QStringLiteral("draft"));
                openFocusOk = spSearchInput && spSearchInput->hasActiveFocus();
                typeCharImmediate(u'o');
                openFirst = spSearchInput ? spSearchInput->property("text").toString() : QString();
                typeWord(QStringLiteral("pen"));
                openTyped = spSearchInput ? spSearchInput->property("text").toString() : QString();
                pumpMs(500);
                openStayDismissed = !tabHoverCard->property("visible").toBool()
                    && tabHoverCard->property("stateName").toString() == QStringLiteral("idle");
            }
        }
        bool const ok9c = tab1Row != nullptr
            && armPreOk && armDraftOk && armFocusOk
            && armFirst == QStringLiteral("q") && armTyped == QStringLiteral("quick") && armStayDismissed
            && openPreOk && openDraftOk && openFocusOk
            && openFirst == QStringLiteral("o") && openTyped == QStringLiteral("open") && openStayDismissed;
        c.step(QStringLiteral("9c.docked-ctrl-t-hover-arming-and-open"), ok9c,
            QStringLiteral("arm=(pre=%1 draft=%2 focus=%3 first='%4' typed='%5' dismissed=%6) open=(pre=%7 draft=%8 focus=%9 first='%10' typed='%11' dismissed=%12)")
                .arg(armPreOk).arg(armDraftOk).arg(armFocusOk).arg(armFirst, armTyped).arg(armStayDismissed)
                .arg(openPreOk).arg(openDraftOk).arg(openFocusOk).arg(openFirst, openTyped).arg(openStayDismissed));
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        tabs->cancelDraft();
        if (tabHoverCard)
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
        pumpMs(40);

        // 9d. Typing while a hover card is arming WITHOUT opening a new tab cancels the arming timer
        // past dwell, and moving onto a row again recovers ordinary hover preview.
        bool armCancelPre = false;
        bool armCancelledNow = false;
        bool armStayedCancelled = false;
        bool hoverRecovered = false;
        tab1Row = rowForTab(tab1);
        if (tab1Row && tabHoverCard) {
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
            moveAway();
            QPointF const rowPt = sceneRectOf(tab1Row).center();
            sendMouse(QEvent::MouseMove, rowPt);
            armCancelPre = pumpUntil([&]() {
                return tabHoverCard->property("stateName").toString() == QStringLiteral("arming")
                    && !tabHoverCard->property("visible").toBool();
            }, 300);
            typeCharImmediate(u'x');
            armCancelledNow = (tabHoverCard->property("stateName").toString() == QStringLiteral("idle"))
                && !tabHoverCard->property("visible").toBool();
            pumpMs(500);
            armStayedCancelled = (tabHoverCard->property("stateName").toString() == QStringLiteral("idle"))
                && !tabHoverCard->property("visible").toBool()
                && tabs->startPageState() == QStringLiteral("none");

            // Move off row and back onto row -> ordinary hover preview arms and opens after dwell.
            moveAway();
            sendMouse(QEvent::MouseMove, rowPt);
            bool const reArmed = pumpUntil([&]() {
                return tabHoverCard->property("stateName").toString() == QStringLiteral("arming");
            }, 300);
            bool const reOpened = pumpUntil([&]() {
                return tabHoverCard->property("visible").toBool()
                    && tabHoverCard->property("stateName").toString() == QStringLiteral("open");
            }, 900);
            hoverRecovered = reArmed && reOpened;
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
        }
        c.step(QStringLiteral("9d.arming-key-cancel-and-hover-recovery"),
            tab1Row != nullptr && armCancelPre && armCancelledNow && armStayedCancelled && hoverRecovered,
            QStringLiteral("pre=%1 cancelled=%2 stayed=%3 recovered=%4")
                .arg(armCancelPre).arg(armCancelledNow).arg(armStayedCancelled).arg(hoverRecovered));
        pumpMs(40);

        // 9e. Floating (collapsed peek) sidebar: assert peek actually opened, test real Ctrl+T
        // with an actual tab row under the pointer in BOTH arming AND already-open hover-card states
        // (checking immediate typing, both surfaces staying dismissed past 420ms dwell, and openCount
        // not bumping), plus clicking "+ New Tab" in floating sidebar.
        config->setSidebarCollapsed(true);
        pumpMs(260);
        bool const peekOpenedCtrlT = openFloatingPeek();
        bool floatArmPre = false;
        bool floatCtrlTDraft = false;
        bool floatCtrlTFocus = false;
        bool floatCtrlTDismissed = false;
        QString floatCtrlTFirst, floatCtrlTTyped;
        bool floatCtrlTStayed = false;
        auto* peekRow1 = rowForTab(tab1);
        auto* peekNeutral = findVisibleItem(content, QStringLiteral("newTabRowInline"));
        if (peekOpenedCtrlT && peekRow1 && tabHoverCard) {
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
            if (peekNeutral) {
                sendMouse(QEvent::MouseMove, sceneRectOf(peekNeutral).center());
                pumpMs(25);
            }
            QPointF const floatRowPt = sceneRectOf(peekRow1).center();
            sendMouse(QEvent::MouseMove, floatRowPt);
            floatArmPre = pumpUntil([&]() {
                return rootObj->property("sidebarPeeking").toBool()
                    && tabHoverCard->property("stateName").toString() == QStringLiteral("arming")
                    && !tabHoverCard->property("visible").toBool();
            }, 300);
            int const armOpenCountBefore = tabHoverCard->property("openCount").toInt();
            sendCtrlT();
            floatCtrlTDraft = (tabs->startPageState() == QStringLiteral("draft"));
            floatCtrlTFocus = spSearchInput && spSearchInput->hasActiveFocus();
            floatCtrlTDismissed = !rootObj->property("sidebarPeeking").toBool()
                && !tabHoverCard->property("visible").toBool();
            typeCharImmediate(u'f');
            floatCtrlTFirst = spSearchInput ? spSearchInput->property("text").toString() : QString();
            typeWord(QStringLiteral("loat"));
            floatCtrlTTyped = spSearchInput ? spSearchInput->property("text").toString() : QString();
            pumpMs(500);
            floatCtrlTStayed = !rootObj->property("sidebarPeeking").toBool()
                && !tabHoverCard->property("visible").toBool()
                && tabHoverCard->property("stateName").toString() == QStringLiteral("idle")
                && tabHoverCard->property("openCount").toInt() == armOpenCountBefore;
        }
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        tabs->cancelDraft();
        if (tabHoverCard)
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
        pumpUntil([&]() { return !chromeHost || !chromeHost->property("peekAnimating").toBool(); }, 600);
        pumpMs(40);

        // Reopen floating sidebar, move onto a real row, wait for positive peeking + visible + open card,
        // then send Ctrl+T without another pointer move and check openCount stays unchanged past dwell.
        bool const peekOpenedOpen = openFloatingPeek();
        bool floatOpenPre = false;
        bool floatOpenDraft = false;
        bool floatOpenFocus = false;
        bool floatOpenDismissed = false;
        QString floatOpenFirst, floatOpenTyped;
        bool floatOpenStayed = false;
        bool floatOpenCountStable = false;
        peekRow1 = rowForTab(tab1);
        peekNeutral = findVisibleItem(content, QStringLiteral("newTabRowInline"));
        if (peekOpenedOpen && peekRow1 && tabHoverCard) {
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
            if (peekNeutral) {
                sendMouse(QEvent::MouseMove, sceneRectOf(peekNeutral).center());
                pumpMs(25);
            }
            QPointF const floatOpenRowPt = sceneRectOf(peekRow1).center();
            sendMouse(QEvent::MouseMove, floatOpenRowPt);
            floatOpenPre = pumpUntil([&]() {
                return rootObj->property("sidebarPeeking").toBool()
                    && tabHoverCard->property("visible").toBool()
                    && tabHoverCard->property("stateName").toString() == QStringLiteral("open");
            }, 900);
            int const openCountBefore = tabHoverCard->property("openCount").toInt();
            sendCtrlT();
            floatOpenDraft = (tabs->startPageState() == QStringLiteral("draft"));
            floatOpenFocus = spSearchInput && spSearchInput->hasActiveFocus();
            floatOpenDismissed = !rootObj->property("sidebarPeeking").toBool()
                && !tabHoverCard->property("visible").toBool();
            typeCharImmediate(u'v');
            floatOpenFirst = spSearchInput ? spSearchInput->property("text").toString() : QString();
            typeWord(QStringLiteral("isible"));
            floatOpenTyped = spSearchInput ? spSearchInput->property("text").toString() : QString();
            pumpMs(500);
            floatOpenStayed = !rootObj->property("sidebarPeeking").toBool()
                && !tabHoverCard->property("visible").toBool()
                && tabHoverCard->property("stateName").toString() == QStringLiteral("idle");
            floatOpenCountStable = (tabHoverCard->property("openCount").toInt() == openCountBefore);
        }
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        tabs->cancelDraft();
        if (tabHoverCard)
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
        pumpUntil([&]() { return !chromeHost || !chromeHost->property("peekAnimating").toBool(); }, 600);
        pumpMs(40);

        bool const peekOpenedClick = openFloatingPeek();
        auto* peekNewTab = findVisibleItem(content, QStringLiteral("newTabRowInline"));
        if (peekOpenedClick && peekNewTab)
            clickItem(peekNewTab);
        bool const peekingAfterClick = rootObj->property("sidebarPeeking").toBool();
        bool const focusClick = spSearchInput && spSearchInput->hasActiveFocus();
        typeCharImmediate(u'p');
        QString const firstClick = spSearchInput ? spSearchInput->property("text").toString() : QString();
        typeWord(QStringLiteral("eek"));
        QString const typedClick = spSearchInput ? spSearchInput->property("text").toString() : QString();
        bool const ok9e = peekOpenedCtrlT && peekRow1 != nullptr
            && floatArmPre && floatCtrlTDraft && floatCtrlTFocus && floatCtrlTDismissed
            && floatCtrlTFirst == QStringLiteral("f") && floatCtrlTTyped == QStringLiteral("float") && floatCtrlTStayed
            && peekOpenedOpen && floatOpenPre && floatOpenDraft && floatOpenFocus && floatOpenDismissed
            && floatOpenFirst == QStringLiteral("v") && floatOpenTyped == QStringLiteral("visible")
            && floatOpenStayed && floatOpenCountStable
            && peekOpenedClick && peekNewTab != nullptr && !peekingAfterClick && focusClick
            && firstClick == QStringLiteral("p") && typedClick == QStringLiteral("peek");
        c.step(QStringLiteral("9e.floating-ctrl-t-hover-and-click-new-tab"), ok9e,
            QStringLiteral("arm=(opened=%1 pre=%2 draft=%3 focus=%4 dism=%5 first='%6' typed='%7' stayed=%8) open=(opened=%9 pre=%10 draft=%11 focus=%12 dism=%13 first='%14' typed='%15' stayed=%16 cntOk=%17) click=(opened=%18 btn=%19 peekAfter=%20 focus=%21 first='%22' typed='%23')")
                .arg(peekOpenedCtrlT).arg(floatArmPre).arg(floatCtrlTDraft).arg(floatCtrlTFocus)
                .arg(floatCtrlTDismissed).arg(floatCtrlTFirst, floatCtrlTTyped).arg(floatCtrlTStayed)
                .arg(peekOpenedOpen).arg(floatOpenPre).arg(floatOpenDraft).arg(floatOpenFocus)
                .arg(floatOpenDismissed).arg(floatOpenFirst, floatOpenTyped).arg(floatOpenStayed).arg(floatOpenCountStable)
                .arg(peekOpenedClick).arg(peekNewTab != nullptr).arg(peekingAfterClick)
                .arg(focusClick).arg(firstClick, typedClick));
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        tabs->cancelDraft();
        config->setSidebarCollapsed(false);
        pumpMs(80);

        // 9f. Closing the last tab from the sidebar (resting StartPage): pointer stays on sidebar, type immediately.
        QString const prevCloseBehavior = config->closeButtonBehavior();
        config->setCloseButtonBehavior(QStringLiteral("close"));
        pumpMs(280); // let docked sidebar expand settle before locating the tab row
        QQuickItem* tab1RowForClose = rowForTab(tab1);
        if (tab1RowForClose) {
            sendMouse(QEvent::MouseMove, sceneRectOf(tab1RowForClose).center());
            pumpMs(30);
            sendMouse(QEvent::MouseMove, sceneRectOf(tab1RowForClose).center() + QPointF(1, 0));
        }
        QQuickItem* closeMouse = nullptr;
        pumpUntil([&]() {
            closeMouse = findVisibleItem(content, QStringLiteral("tabCloseMouse_%1").arg(tab1));
            return closeMouse != nullptr;
        }, 600);
        if (closeMouse)
            clickItem(closeMouse);
        bool const enteredResting = pumpUntil([&]() {
            return tabs->startPageState() == QStringLiteral("resting") && tabs->activeTabId() == -1;
        }, 800);
        bool const focus9f = pumpUntil([&]() { return spSearchInput && spSearchInput->hasActiveFocus(); }, 600);
        typeWord(QStringLiteral("rest"));
        QString const typed9f = spSearchInput ? spSearchInput->property("text").toString() : QString();
        bool const promotedDraft = tabs->startPageState() == QStringLiteral("draft");
        c.step(QStringLiteral("9f.close-last-tab-resting-focus"),
            closeMouse != nullptr && enteredResting && focus9f && typed9f == QStringLiteral("rest") && promotedDraft,
            QStringLiteral("closeBtn=%1 resting=%2 focus=%3 af=%4 typed='%5' state=%6")
                .arg(closeMouse != nullptr).arg(enteredResting).arg(focus9f).arg(focusDesc(), typed9f, tabs->startPageState()));
        config->setCloseButtonBehavior(prevCloseBehavior);
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        tabs->cancelDraft();
        tabs->clearClosedTabsForTesting();
        pumpMs(40);

        // 9g. Search-box mode in collapsed peek sidebar: assert peek opened, click "+ New Tab", leave pointer on sidebar, type.
        config->setNewTabPage(QStringLiteral("search-box"));
        config->setSidebarCollapsed(true);
        pumpMs(260);
        bool const peekOpenedSb = openFloatingPeek();
        auto* peekNewTabSb = findVisibleItem(content, QStringLiteral("newTabRowInline"));
        if (peekOpenedSb && peekNewTabSb)
            clickItem(peekNewTabSb);
        bool const sbOpened = pumpUntil([&]() { return palette && palette->property("isOpen").toBool(); }, 800);
        pumpMs(160);
        bool const peekingAfterSb = rootObj->property("sidebarPeeking").toBool();
        typeWord(QStringLiteral("box"));
        QString const typed9g = paletteInput ? paletteInput->property("text").toString() : QString();
        c.step(QStringLiteral("9g.search-box-peek-click-new-tab"),
            peekOpenedSb && peekNewTabSb != nullptr && sbOpened && !peekingAfterSb && typed9g == QStringLiteral("box"),
            QStringLiteral("opened=%1 btn=%2 sbOpen=%3 peekingAfter=%4 af=%5 typed='%6'")
                .arg(peekOpenedSb).arg(peekNewTabSb != nullptr).arg(sbOpened).arg(peekingAfterSb).arg(focusDesc(), typed9g));
        if (palette)
            QMetaObject::invokeMethod(palette, "closePalette");
        pumpUntil([&]() { return !palette || !palette->property("visible").toBool(); }, 600);
        pumpMs(40);

        // 9h. Preserved focus flows: Escape from Command Palette returns focus to Start Page search,
        // and Ctrl+L (focusUrlBarAndReveal) on a real tab still focuses UrlPill without being stolen.
        config->setNewTabPage(QStringLiteral("start-page"));
        config->setSidebarCollapsed(false);
        pumpMs(80);
        QMetaObject::invokeMethod(rootObj, "openCommandPalette");
        bool const palOpened9h = pumpUntil([&]() {
            return palette && palette->property("isOpen").toBool() && palette->property("visible").toBool();
        }, 600);
        QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
        bool const palClosed9h = pumpUntil([&]() {
            return palette && !palette->property("isOpen").toBool() && !palette->property("visible").toBool();
        }, 800);
        bool const focusBackSp = pumpUntil([&]() { return spSearchInput && spSearchInput->hasActiveFocus(); }, 600);
        typeWord(QStringLiteral("back"));
        QString const typedBack = spSearchInput ? spSearchInput->property("text").toString() : QString();
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        tabs->cancelDraft();

        int const tabUrl = tabs->createTab(dataUrl(QStringLiteral("URL Focus Tab")), true);
        pumpUntil([&]() { return tabs->activeTabId() == tabUrl && tabs->webViewForTab(tabUrl) != nullptr; }, 1000);
        pumpMs(40);
        QMetaObject::invokeMethod(rootObj, "focusUrlBarAndReveal");
        pumpMs(60);
        auto* urlInput = findItem(content, QStringLiteral("urlInput"));
        bool const urlFocused = urlInput && urlInput->hasActiveFocus();
        tabs->closeTab(tabUrl);
        pumpUntil([&]() { return tabs->activeTabId() == -1 && tabs->startPageState() == QStringLiteral("resting"); }, 600);
        c.step(QStringLiteral("9h.preserved-palette-and-url-focus"),
            palOpened9h && palClosed9h && focusBackSp && typedBack == QStringLiteral("back") && urlFocused,
            QStringLiteral("palOpen=%1 palClosed=%2 focusBack=%3 typed='%4' urlFocused=%5")
                .arg(palOpened9h).arg(palClosed9h).arg(focusBackSp).arg(typedBack).arg(urlFocused));

        // 9i. RAV-489 review finding 1: Command Palette -> openHistoryPopover() mid-exit with motion enabled
        // must keep focus and all typed characters in History after the palette's full exit animation finishes,
        // leaving Start Page search text unchanged.
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        pumpMs(40);
        QMetaObject::invokeMethod(rootObj, "openCommandPalette");
        bool const palOpened9i = pumpUntil([&]() {
            return palette && palette->property("isOpen").toBool() && palette->property("visible").toBool();
        }, 600);
        QMetaObject::invokeMethod(rootObj, "openHistoryPopover");
        bool const histOpened9i = pumpUntil([&]() {
            return historyPop && historyPop->property("isOpen").toBool()
                && historyInput && historyInput->hasActiveFocus();
        }, 600);
        bool const palExited9i = pumpUntil([&]() {
            return palette && !palette->property("visible").toBool();
        }, 800);
        pumpMs(60); // let any Qt.callLater from palette onClosed settle
        typeWord(QStringLiteral("hist"));
        bool const histKeptFocus9i = historyPop && historyPop->property("isOpen").toBool()
            && historyInput && historyInput->hasActiveFocus();
        QString const histTyped9i = historyInput ? historyInput->property("text").toString() : QString();
        QString const spText9i = spSearchInput ? spSearchInput->property("text").toString() : QStringLiteral("<null>");
        c.step(QStringLiteral("9i.palette-to-history-mid-exit-focus"),
            palOpened9i && histOpened9i && palExited9i && histKeptFocus9i
                && histTyped9i == QStringLiteral("hist") && spText9i.isEmpty(),
            QStringLiteral("palOpen=%1 histOpen=%2 palExit=%3 histFocus=%4 histText='%5' spText='%6' af=%7")
                .arg(palOpened9i).arg(histOpened9i).arg(palExited9i).arg(histKeptFocus9i)
                .arg(histTyped9i, spText9i, focusDesc()));
        QMetaObject::invokeMethod(rootObj, "closeHistoryPopover");
        pumpUntil([&]() { return !historyPop || !historyPop->property("visible").toBool(); }, 800);
        pumpMs(40);

        // 9j. RAV-489 review finding 1: Non-modal outside press closing History into Start Page Add-shortcut
        // dialog during the fade must keep focus and all typed characters in Add-shortcut's URL field,
        // leaving Start Page search text unchanged.
        config->setStartPageShortcuts(QStringLiteral("custom"));
        if (auto* history = HistoryStore::instance())
            history->clearHistory();
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        pumpMs(60);
        auto* addBtn = findVisibleItem(content, QStringLiteral("startPageAddShortcutBtn"));
        auto* addPopup = spRoot ? spRoot->findChild<QObject*>(QStringLiteral("startPageAddShortcutPopup")) : nullptr;
        auto* addUrlInput = addPopup ? findInPopup(addPopup, QStringLiteral("startPageAddUrlInput")) : nullptr;
        QMetaObject::invokeMethod(rootObj, "openHistoryPopover");
        bool const histOpened9j = pumpUntil([&]() {
            return historyPop && historyPop->property("isOpen").toBool()
                && historyPop->property("visible").toBool();
        }, 600);
        pumpMs(180); // let History open transition settle so its scene rect is final
        auto* histContent = historyPop ? historyPop->property("contentItem").value<QQuickItem*>() : nullptr;
        QRectF const histRect = sceneRectOf(histContent);
        QPointF const addPt = addBtn ? sceneRectOf(addBtn).center() : QPointF();
        bool const clickOutsideHist = addBtn != nullptr && histContent != nullptr && !histRect.contains(addPt);
        if (clickOutsideHist)
            clickItem(addBtn);
        bool const addOpened9j = pumpUntil([&]() {
            return addPopup && addPopup->property("visible").toBool()
                && addUrlInput && addUrlInput->hasActiveFocus();
        }, 600);
        bool const histExited9j = pumpUntil([&]() {
            return historyPop && !historyPop->property("visible").toBool();
        }, 800);
        pumpMs(60); // let any Qt.callLater from History onClosed settle
        typeWord(QStringLiteral("kagi"));
        bool const addKeptFocus9j = addPopup && addPopup->property("visible").toBool()
            && addUrlInput && addUrlInput->hasActiveFocus();
        QString const addTyped9j = addUrlInput ? addUrlInput->property("text").toString() : QString();
        QString const spText9j = spSearchInput ? spSearchInput->property("text").toString() : QStringLiteral("<null>");
        c.step(QStringLiteral("9j.outside-press-history-to-add-shortcut-focus"),
            histOpened9j && clickOutsideHist && addOpened9j && histExited9j && addKeptFocus9j
                && addTyped9j == QStringLiteral("kagi") && spText9j.isEmpty(),
            QStringLiteral("histOpen=%1 outside=%2 addOpen=%3 histExit=%4 addFocus=%5 addText='%6' spText='%7' af=%8")
                .arg(histOpened9j).arg(clickOutsideHist).arg(addOpened9j).arg(histExited9j)
                .arg(addKeptFocus9j).arg(addTyped9j, spText9j, focusDesc()));
        if (addPopup)
            QMetaObject::invokeMethod(addPopup, "close");
        pumpMs(40);

        // 9k. RAV-489 + RAV-492 integration: explicit New Tab (Ctrl+T, live sidebar button, and repeated
        // draft request) with Space Organizer Board open must close the board, reveal and focus the
        // visible Start Page search bar for immediate typing, and never execute a pending boundary move.
        QString const orgPrivWs = tabs->createWorkspace(QStringLiteral("Org Private"));
        config->setSpaceLoginsMode(orgPrivWs, QStringLiteral("sandboxed"));
        int const orgTab = tabs->createTab(dataUrl(QStringLiteral("Organizer Tab")), true);
        pumpUntil([&]() { return tabs->activeTabId() == orgTab && tabs->webViewForTab(orgTab) != nullptr; }, 1200);
        pumpMs(60);

        auto openBoardWithFilter = [&](QQuickItem** outBoard, QQuickItem** outFilter) -> bool {
            if (chromeHost)
                QMetaObject::invokeMethod(chromeHost, "openOrganizer");
            bool const ok = pumpUntil([&]() {
                QQuickItem* b = findVisibleItem(content, QStringLiteral("spaceOrganizerBoard"));
                QQuickItem* f = b ? findVisibleItem(b, QStringLiteral("organizerFilter")) : nullptr;
                if (outBoard)
                    *outBoard = b;
                if (outFilter)
                    *outFilter = f;
                return chromeHost && chromeHost->property("organizerOpen").toBool() && b && f;
            }, 800);
            pumpMs(30);
            return ok;
        };
        auto armPendingMove = [&](QQuickItem* board) -> bool {
            if (!board)
                return false;
            QVariantMap const pre = tabs->checkMoveToWorkspace(QStringLiteral("tab"), QString::number(orgTab), orgPrivWs);
            if (!pre.value(QStringLiteral("needsConfirm")).toBool())
                return false;
            QMetaObject::invokeMethod(board, "askMove",
                Q_ARG(QVariant, QStringLiteral("tab")),
                Q_ARG(QVariant, QString::number(orgTab)),
                Q_ARG(QVariant, orgPrivWs),
                Q_ARG(QVariant, QVariantMap {}),
                Q_ARG(QVariant, pre));
            return pumpUntil([&]() { return !board->property("pending").isNull(); }, 400);
        };

        // 9k-1: Real Ctrl+T with board open, pending move armed, and organizerFilter focused.
        QQuickItem* board1 = nullptr;
        QQuickItem* filter1 = nullptr;
        bool const board1Open = openBoardWithFilter(&board1, &filter1);
        bool const pending1Armed = armPendingMove(board1);
        if (filter1)
            filter1->forceActiveFocus();
        bool const filter1Focused = pumpUntil([&]() { return filter1 && filter1->hasActiveFocus(); }, 400);
        sendCtrlT();
        bool const ctrlTClosedBoard = chromeHost && !chromeHost->property("organizerOpen").toBool()
            && findVisibleItem(content, QStringLiteral("spaceOrganizerBoard")) == nullptr;
        bool const ctrlTVisibleFocus = tabs->startPageState() == QStringLiteral("draft")
            && spRoot && spRoot->isVisible()
            && spSearchInput && spSearchInput->isVisible() && spSearchInput->hasActiveFocus();
        typeCharImmediate(u'b');
        QString const ctrlTFirst = spSearchInput ? spSearchInput->property("text").toString() : QString();
        typeWord(QStringLiteral("oard"));
        QString const ctrlTTyped = spSearchInput ? spSearchInput->property("text").toString() : QString();
        bool const noMove1 = tabs->tabById(orgTab) && tabs->tabById(orgTab)->workspaceId == QStringLiteral("default");
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        tabs->cancelDraft();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        pumpMs(40);

        // 9k-2: Live docked sidebar "+ New Tab" click with board open, pending move armed, and filter focused.
        QQuickItem* board2 = nullptr;
        QQuickItem* filter2 = nullptr;
        bool const board2Open = openBoardWithFilter(&board2, &filter2);
        bool const pending2Armed = armPendingMove(board2);
        if (filter2)
            filter2->forceActiveFocus();
        bool const filter2Focused = pumpUntil([&]() { return filter2 && filter2->hasActiveFocus(); }, 400);
        auto* sidebarNewTabBtn = findVisibleItem(content, QStringLiteral("newTabRowInline"));
        if (sidebarNewTabBtn)
            clickItem(sidebarNewTabBtn);
        bool const btnClosedBoard = chromeHost && !chromeHost->property("organizerOpen").toBool()
            && findVisibleItem(content, QStringLiteral("spaceOrganizerBoard")) == nullptr;
        bool const btnVisibleFocus = tabs->startPageState() == QStringLiteral("draft")
            && spRoot && spRoot->isVisible()
            && spSearchInput && spSearchInput->isVisible() && spSearchInput->hasActiveFocus();
        typeCharImmediate(u's');
        QString const btnFirst = spSearchInput ? spSearchInput->property("text").toString() : QString();
        typeWord(QStringLiteral("ide"));
        QString const btnTyped = spSearchInput ? spSearchInput->property("text").toString() : QString();
        bool const noMove2 = tabs->tabById(orgTab) && tabs->tabById(orgTab)->workspaceId == QStringLiteral("default");

        // 9k-3: Repeated draft path (onDraftFocusRequested) while already in draft with board reopened.
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        QQuickItem* board3 = nullptr;
        QQuickItem* filter3 = nullptr;
        bool const board3Open = openBoardWithFilter(&board3, &filter3);
        if (filter3)
            filter3->forceActiveFocus();
        bool const filter3Focused = pumpUntil([&]() { return filter3 && filter3->hasActiveFocus(); }, 400);
        tabs->beginDraft(); // already draft -> emits draftFocusRequested
        bool const repClosedBoard = chromeHost && !chromeHost->property("organizerOpen").toBool()
            && findVisibleItem(content, QStringLiteral("spaceOrganizerBoard")) == nullptr;
        bool const repVisibleFocus = spRoot && spRoot->isVisible()
            && spSearchInput && spSearchInput->isVisible() && spSearchInput->hasActiveFocus();
        typeCharImmediate(u'r');
        QString const repFirst = spSearchInput ? spSearchInput->property("text").toString() : QString();
        typeWord(QStringLiteral("ep"));
        QString const repTyped = spSearchInput ? spSearchInput->property("text").toString() : QString();

        bool const ok9k = board1Open && pending1Armed && filter1Focused && ctrlTClosedBoard && ctrlTVisibleFocus
            && ctrlTFirst == QStringLiteral("b") && ctrlTTyped == QStringLiteral("board") && noMove1
            && board2Open && pending2Armed && filter2Focused && sidebarNewTabBtn != nullptr && btnClosedBoard
            && btnVisibleFocus && btnFirst == QStringLiteral("s") && btnTyped == QStringLiteral("side") && noMove2
            && board3Open && filter3Focused && repClosedBoard && repVisibleFocus
            && repFirst == QStringLiteral("r") && repTyped == QStringLiteral("rep");
        c.step(QStringLiteral("9k.organizer-new-tab-reveals-start-page"), ok9k,
            QStringLiteral("ctrlT=(open=%1 pend=%2 filt=%3 closed=%4 visFoc=%5 '%6'/'%7' noMove=%8) btn=(open=%9 pend=%10 filt=%11 btn=%12 closed=%13 visFoc=%14 '%15'/'%16' noMove=%17) rep=(open=%18 filt=%19 closed=%20 visFoc=%21 '%22'/'%23')")
                .arg(board1Open).arg(pending1Armed).arg(filter1Focused).arg(ctrlTClosedBoard).arg(ctrlTVisibleFocus)
                .arg(ctrlTFirst, ctrlTTyped).arg(noMove1)
                .arg(board2Open).arg(pending2Armed).arg(filter2Focused).arg(sidebarNewTabBtn != nullptr)
                .arg(btnClosedBoard).arg(btnVisibleFocus).arg(btnFirst, btnTyped).arg(noMove2)
                .arg(board3Open).arg(filter3Focused).arg(repClosedBoard).arg(repVisibleFocus)
                .arg(repFirst, repTyped));

        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        tabs->cancelDraft();
        tabs->closeTab(orgTab);
        tabs->deleteWorkspace(orgPrivWs);
        tabs->clearClosedTabsForTesting();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        pumpUntil([&]() { return tabs->activeTabId() == -1 && tabs->startPageState() == QStringLiteral("resting"); }, 600);
        pumpMs(40);

        // 9l. RAV-489 + RAV-492 integration: delayed Command Palette dismissal while Space Organizer Board
        // owns focus (with resting Start Page underneath and full motion) must NOT dismiss the board
        // or steal typing from organizerFilter into the hidden Start Page search bar.
        if (spSearchInput)
            spSearchInput->setProperty("text", QString());
        QQuickItem* board9l = nullptr;
        QQuickItem* filter9l = nullptr;
        bool const boardOpen9l = openBoardWithFilter(&board9l, &filter9l);
        QMetaObject::invokeMethod(rootObj, "openCommandPalette");
        bool const palOpen9l = pumpUntil([&]() {
            return palette && palette->property("isOpen").toBool() && palette->property("visible").toBool();
        }, 600);
        QMetaObject::invokeMethod(palette, "closePalette");
        if (filter9l)
            filter9l->forceActiveFocus();
        bool const palExit9l = pumpUntil([&]() {
            return palette && !palette->property("visible").toBool();
        }, 800);
        pumpMs(60); // let any Qt.callLater from palette onClosed settle
        typeWord(QStringLiteral("filt"));
        bool const boardStayedOpen9l = chromeHost && chromeHost->property("organizerOpen").toBool()
            && findVisibleItem(content, QStringLiteral("spaceOrganizerBoard")) != nullptr;
        bool const filterKeptFocus9l = filter9l && filter9l->hasActiveFocus();
        QString const filterText9l = filter9l ? filter9l->property("text").toString() : QString();
        QString const spText9l = spSearchInput ? spSearchInput->property("text").toString() : QStringLiteral("<null>");
        c.step(QStringLiteral("9l.organizer-palette-dismiss-keeps-board-focus"),
            boardOpen9l && palOpen9l && palExit9l && boardStayedOpen9l && filterKeptFocus9l
                && filterText9l == QStringLiteral("filt") && spText9l.isEmpty(),
            QStringLiteral("boardOpen=%1 palOpen=%2 palExit=%3 stayedOpen=%4 filtFocus=%5 filtText='%6' spText='%7' af=%8")
                .arg(boardOpen9l).arg(palOpen9l).arg(palExit9l).arg(boardStayedOpen9l)
                .arg(filterKeptFocus9l).arg(filterText9l, spText9l, focusDesc()));
        if (chromeHost)
            QMetaObject::invokeMethod(chromeHost, "closeOrganizer", Q_ARG(QVariant, true));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        pumpMs(40);

        // Restore state
        config->setSidebarSide(prevSide);
        config->setSidebarCollapsed(prevCollapsed);
        config->setMotionMode(prevMotion);
        config->setNewTabPage(prevNewTab);
        config->setNewTabPosition(prevNewTabPos);
        config->setStartPageShortcuts(prevShortcuts);
        config->setTabHoverCards(prevHoverCards);
        if (chromeHost)
            chromeHost->setProperty("windowActiveOverride", prevWinActiveOverride);
        tabs->clearClosedTabsForTesting();
        pumpMs(40);
    }

    // ---- Budget check: start-page typing frame time (separate timing step per test-steps.sh) ----
    {
        auto* history = HistoryStore::instance();
        QString const prevLayout = config->startPageLayout();
        config->setChromeMode(QStringLiteral("sidebar"));
        config->setSidebarCollapsed(false);
        config->setMotionMode(QStringLiteral("off"));
        config->setStartPageLayout(QStringLiteral("full"));
        config->setNewTabPage(QStringLiteral("start-page"));
        window->resize(1280, 800);
        if (history) {
            history->clearHistory();
            history->recordVisit(QStringLiteral("https://github.com/LadybirdBrowser/ladybird"), QStringLiteral("GitHub"));
            history->recordVisit(QStringLiteral("https://nixos.org/manual/"), QStringLiteral("NixOS Manual"));
            history->recordVisit(QStringLiteral("https://search.nixos.org/"), QStringLiteral("NixOS Search"));
            history->recordVisit(QStringLiteral("https://wiki.archlinux.org/"), QStringLiteral("ArchWiki"));
        }
        pumpUntil([&]() { return tabs->startPageState() == QStringLiteral("resting") && tabs->activeTabId() == -1; }, 600);
        auto* spRoot = findItem(content, QStringLiteral("startPageRoot"));
        auto* spSearchInput = spRoot ? findItem(spRoot, QStringLiteral("startPageSearchInput")) : nullptr;
        QStringList const seq {
            QStringLiteral("g"), QStringLiteral("gi"), QStringLiteral("git"), QStringLiteral("gith"),
            QStringLiteral("githu"), QStringLiteral("github"), QStringLiteral("githu"), QStringLiteral("gith"),
            QStringLiteral("git"), QStringLiteral("gi"), QStringLiteral("g"), QStringLiteral(""),
            QStringLiteral("n"), QStringLiteral("ni"), QStringLiteral("nix"), QStringLiteral("nixo"),
            QStringLiteral("nixos"), QStringLiteral("")
        };
        if (spSearchInput) {
            spSearchInput->setProperty("text", QStringLiteral("g"));
            (void)window->grabWindow();
            spSearchInput->setProperty("text", QString());
            (void)window->grabWindow();
        }
        std::vector<double> samplesMs;
        samplesMs.reserve(seq.size() * 2);
        for (int run = 0; run < 2; ++run) {
            for (QString const& q : seq) {
                QElapsedTimer t;
                t.start();
                if (spSearchInput)
                    spSearchInput->setProperty("text", q);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                (void)window->grabWindow();
                samplesMs.push_back(t.nsecsElapsed() / 1e6);
            }
        }
        std::sort(samplesMs.begin(), samplesMs.end());
        auto pct = [&](double p) -> double {
            if (samplesMs.empty())
                return 0.0;
            size_t const idx = std::min(samplesMs.size() - 1, size_t(std::floor(p * (samplesMs.size() - 1))));
            return samplesMs[idx];
        };
        double const p50 = pct(0.50);
        double const p95 = pct(0.95);
        double const mx = samplesMs.empty() ? 0.0 : samplesMs.back();
        constexpr double kTypingP95LimitMs = 60.0;
        c.step(QStringLiteral("budget start-page-typing-p95"), p95 <= kTypingP95LimitMs,
            QStringLiteral("%1 samples, p50=%2ms p95=%3ms max=%4ms (limit p95 %5ms)")
                .arg(samplesMs.size())
                .arg(p50, 0, 'f', 2)
                .arg(p95, 0, 'f', 2)
                .arg(mx, 0, 'f', 2)
                .arg(kTypingP95LimitMs, 0, 'f', 1));
        if (history)
            history->clearHistory();
        config->setStartPageLayout(prevLayout);
        pumpMs(40);
    }

    // ---- Optional offscreen screenshots for visual inspection ($RAVEL_START_PAGE_SHOT_DIR) ----
    QString const shotDir = qEnvironmentVariable("RAVEL_START_PAGE_SHOT_DIR").trimmed();
    if (!shotDir.isEmpty()) {
        QDir().mkpath(shotDir);
        QString const prevWindowControls = config->windowControls();
        bool const isSoftware = !window->rendererInterface()
            || window->rendererInterface()->graphicsApi() == QSGRendererInterface::Software;
        if (!isSoftware)
            config->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/false);
        window->resize(1280, 800);
        config->setWindowControls(QStringLiteral("none"));
        config->setChromeMode(QStringLiteral("sidebar"));
        config->setThemeMode(QStringLiteral("dark"));
        config->setMotionMode(QStringLiteral("off"));
        config->setNewTabPage(QStringLiteral("start-page"));
        config->setStartPageShortcuts(QStringLiteral("essentials"));
        pumpMs(80);

        struct ShotEntry {
            QString url;
            QString title;
            QString color;
            QString letter;
        };
        QVector<int> essIds;
        for (ShotEntry const& e : {
                 ShotEntry { QStringLiteral("https://mail.proton.me/"), QStringLiteral("Proton Mail"), QStringLiteral("#6D4AFF"), QStringLiteral("M") },
                 ShotEntry { QStringLiteral("https://calendar.google.com/"), QStringLiteral("Calendar"), QStringLiteral("#4285F4"), QStringLiteral("C") },
                 ShotEntry { QStringLiteral("https://kagi.com/"), QStringLiteral("Kagi Search"), QStringLiteral("#FFB319"), QStringLiteral("K") },
                 ShotEntry { QStringLiteral("https://github.com/"), QStringLiteral("GitHub"), QStringLiteral("#2B3137"), QStringLiteral("G") },
                 ShotEntry { QStringLiteral("https://news.ycombinator.com/"), QStringLiteral("Hacker News"), QStringLiteral("#FF6600"), QStringLiteral("Y") },
                 ShotEntry { QStringLiteral("https://search.nixos.org/"), QStringLiteral("NixOS Search"), QStringLiteral("#5277C3"), QStringLiteral("N") },
             }) {
            int const id = tabs->createTab(QStringLiteral("about:blank"), false, -1, true);
            tabs->setTabUrlForTesting(id, e.url);
            tabs->setTabPresentationForTesting(id, e.title, pngFavicon(e.color, e.letter));
            tabs->setTabEssential(id, true);
            tabs->unloadTab(id);
            essIds.append(id);
        }

        // Seed 2 sidebar tabs (one Pinned sleeping, one Today awake) + 3 realistic Recently Closed items
        int const pinRowId = tabs->createTab(QStringLiteral("about:blank"), false, -1, true);
        tabs->setTabUrlForTesting(pinRowId, QStringLiteral("https://wiki.archlinux.org/"));
        tabs->setTabPresentationForTesting(pinRowId, QStringLiteral("ArchWiki"), pngFavicon(QStringLiteral("#1793D1"), QStringLiteral("A")));
        tabs->setTabPinned(pinRowId, true);
        tabs->unloadTab(pinRowId);

        int const r1 = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        tabs->setTabUrlForTesting(r1, QStringLiteral("https://nixos.org/manual/"));
        tabs->setTabPresentationForTesting(r1, QStringLiteral("NixOS Manual \u00B7 Flakes"), pngFavicon(QStringLiteral("#5277C3"), QStringLiteral("N")));
        tabs->closeTab(r1);
        int const r2 = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        tabs->setTabUrlForTesting(r2, QStringLiteral("https://ladybird.org/"));
        tabs->setTabPresentationForTesting(r2, QStringLiteral("Ladybird Browser"), pngFavicon(QStringLiteral("#4E9A06"), QStringLiteral("L")));
        tabs->closeTab(r2);
        int const r3 = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        tabs->setTabUrlForTesting(r3, QStringLiteral("https://docs.rs/"));
        tabs->setTabPresentationForTesting(r3, QStringLiteral("Docs.rs \u00B7 Rust Crates"), pngFavicon(QStringLiteral("#D86327"), QStringLiteral("R")));
        tabs->closeTab(r3);

        auto saveImg = [&](QImage const& img, QString const& filename) {
            bool const saved = !img.isNull() && img.save(QDir(shotDir).filePath(filename));
            std::cout << "screenshot: " << filename.toStdString() << " -> " << (saved ? "saved" : "failed") << "\n";
        };
        auto grabShot = [&](QString const& filename) {
            window->requestUpdate();
            pumpMs(90);
            saveImg(window->grabWindow(), filename);
        };

        // 1. close-last-tab.png (resting Start Page, full layout, labels off)
        config->setStartPageLayout(QStringLiteral("full"));
        config->setStartPageShortcutLabels(false);
        pumpMs(40);
        grabShot(QStringLiteral("close-last-tab.png"));

        // 2. layout-full.png (same clean full layout)
        grabShot(QStringLiteral("layout-full.png"));

        // 3. layout-search-and-shortcuts.png
        config->setStartPageLayout(QStringLiteral("search-and-shortcuts"));
        pumpMs(40);
        grabShot(QStringLiteral("layout-search-and-shortcuts.png"));

        // 4. labels-off.png
        config->setStartPageShortcutLabels(false);
        pumpMs(40);
        grabShot(QStringLiteral("labels-off.png"));

        // 5. labels-on.png
        config->setStartPageShortcutLabels(true);
        pumpMs(40);
        grabShot(QStringLiteral("labels-on.png"));

        // 6. layout-search-only.png
        config->setStartPageLayout(QStringLiteral("search-only"));
        config->setStartPageShortcutLabels(false);
        pumpMs(40);
        grabShot(QStringLiteral("layout-search-only.png"));

        // 7. new-tab-draft.png (faint DraftTabRow in sidebar + focused Start Page search)
        config->setStartPageLayout(QStringLiteral("full"));
        int const todayActive = tabs->createTab(dataUrl(QStringLiteral("The Linux Kernel Archives")), true, -1, true);
        pumpMs(100);
        tabs->setTabUrlForTesting(todayActive, QStringLiteral("https://kernel.org/"));
        tabs->setTabPresentationForTesting(todayActive, QStringLiteral("The Linux Kernel Archives"), pngFavicon(QStringLiteral("#2E7D32"), QStringLiteral("L")));
        pumpMs(40);
        QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
        pumpMs(60);
        grabShot(QStringLiteral("new-tab-draft.png"));
        tabs->cancelDraft();

        // 8. settings-start-page.png (Settings -> Tabs -> Start page group with "A website" and (i) popover open)
        config->setNewTabPage(QStringLiteral("website"));
        config->setNewTabUrl(QStringLiteral("https://kagi.com"));
        config->flushPendingWrites();
        tabs->openSettings(QStringLiteral("tabs#tabs_new_tab_page"));
        pumpUntil([&]() {
            return tabs->activeInternalPage() == QStringLiteral("settings")
                && findItem(content, QStringLiteral("settingsRow_tabs_new_tab_page")) != nullptr;
        }, 1200);
        pumpMs(140);
        if (auto* infoBtn = findVisibleItem(content, QStringLiteral("settingsInfoButton_tabs_new_tab_page"))) {
            QMetaObject::invokeMethod(infoBtn, "openPinned");
            pumpUntil([&]() { return infoBtn->property("tipOpen").toBool(); }, 400);
            pumpMs(80);
        }
        grabShot(QStringLiteral("settings-start-page.png"));
        if (auto* infoBtn = findVisibleItem(content, QStringLiteral("settingsInfoButton_tabs_new_tab_page")))
            QMetaObject::invokeMethod(infoBtn, "closeTip");

        // 9. RAV-83 side-by-side glass comparisons, zoomed glow crops, and mode-parity shots.
        {
            auto* history = HistoryStore::instance();
            if (history) {
                history->clearHistory();
                history->recordVisit(QStringLiteral("https://github.com/LadybirdBrowser/ladybird"), QStringLiteral("GitHub · Ladybird"));
                history->recordVisit(QStringLiteral("https://nixos.org/manual/"), QStringLiteral("NixOS Manual · Flakes"));
                history->recordVisit(QStringLiteral("https://search.nixos.org/"), QStringLiteral("NixOS Search"));
                history->recordVisit(QStringLiteral("https://docs.rs/"), QStringLiteral("Docs.rs · Rust Crates"));
            }
            config->setNewTabPage(QStringLiteral("start-page"));
            config->setStartPageLayout(QStringLiteral("full"));
            config->setStartPageShortcuts(QStringLiteral("essentials"));
            config->setTabHoverCards(true);
            tabs->closeTab(todayActive);
            if (tabs->activeTabId() >= 0)
                tabs->closeTab(tabs->activeTabId());
            pumpUntil([&]() { return tabs->activeTabId() == -1 && tabs->startPageState() == QStringLiteral("resting"); }, 800);

            auto* spRoot = findItem(content, QStringLiteral("startPageRoot"));
            auto* spSearchInput = spRoot ? findItem(spRoot, QStringLiteral("startPageSearchInput")) : nullptr;
            auto* chromeHost = rootObj->property("chromeHost").value<QObject*>();
            auto* liveSidebar = chromeHost ? chromeHost->property("sidebarItem").value<QQuickItem*>() : nullptr;
            auto* tabHoverCard = liveSidebar ? liveSidebar->findChild<QObject*>(QStringLiteral("tabHoverPopover")) : nullptr;
            QVariant const prevWinActiveOverride = chromeHost ? chromeHost->property("windowActiveOverride") : QVariant();
            if (chromeHost)
                chromeHost->setProperty("windowActiveOverride", true);
            window->requestActivate();
            pumpMs(20);
            auto* sidebarList = liveSidebar ? liveSidebar->findChild<QQuickItem*>(QStringLiteral("sidebarList")) : nullptr;

            auto captureCompare = [&](QString const& theme, QString const& file) {
                config->setThemeMode(theme);
                pumpMs(60);
                // Type first so promoteRestingToDraft()'s structureChanged() settles before looking up the row & opening tabHoverCard.
                if (spSearchInput)
                    spSearchInput->setProperty("text", QStringLiteral("ni"));
                pumpMs(100);
                openHoverCard(window, sidebarList, tabHoverCard, pinRowId);
                pumpMs(140);
                grabShot(file);
                if (tabHoverCard)
                    QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
                if (spSearchInput)
                    spSearchInput->setProperty("text", QString());
                pumpMs(40);
            };
            captureCompare(QStringLiteral("dark"), QStringLiteral("rav83-compare-dark.png"));
            captureCompare(QStringLiteral("light"), QStringLiteral("rav83-compare-light.png"));

            // Glow crops (1x + 4x nearest-neighbor) and 2x2 accent composite.
            config->setStartPageLayout(QStringLiteral("search-only"));
            config->setThemeMode(QStringLiteral("dark"));
            pumpMs(90);
            window->requestUpdate();
            pumpMs(90);
            QImage const glowDarkImg = window->grabWindow();
            QRectF const spScene = sceneRectOf(spRoot);
            saveImg(cropGlowPatch(glowDarkImg, spScene, window->width(), 1), QStringLiteral("rav83-glow-dark-crop.png"));
            saveImg(cropGlowPatch(glowDarkImg, spScene, window->width(), 4), QStringLiteral("rav83-glow-dark-crop-4x.png"));

            config->setThemeMode(QStringLiteral("light"));
            pumpMs(90);
            window->requestUpdate();
            pumpMs(90);
            saveImg(cropGlowPatch(window->grabWindow(), spScene, window->width(), 4), QStringLiteral("rav83-glow-light-crop-4x.png"));

            QString const wsId = tabs->activeWorkspaceId();
            QString const wsName = tabs->activeWorkspaceName();
            QColor const prevAccent = tabs->workspaceAccentForId(wsId);
            QVector<QString> const accentHexes {
                QStringLiteral("#7AA2F7"), QStringLiteral("#E06C75"),
                QStringLiteral("#9ECE6A"), QStringLiteral("#F5B342")
            };
            config->setThemeMode(QStringLiteral("dark"));
            QVector<QImage> tiles;
            for (QString const& hex : accentHexes) {
                tabs->updateWorkspace(wsId, wsName, QString(), QColor(hex));
                pumpMs(80);
                window->requestUpdate();
                pumpMs(80);
                tiles.append(cropGlowPatch(window->grabWindow(), spScene, window->width(), 2));
            }
            tabs->updateWorkspace(wsId, wsName, QString(), prevAccent);
            if (tiles.size() == 4 && !tiles[0].isNull()) {
                int const tw = tiles[0].width();
                int const th = tiles[0].height();
                QImage grid(tw * 2, th * 2, QImage::Format_ARGB32_Premultiplied);
                QPainter p(&grid);
                for (int i = 0; i < 4; ++i)
                    p.drawImage((i % 2) * tw, (i / 2) * th, tiles[i]);
                p.end();
                saveImg(grid, QStringLiteral("rav83-glow-accents.png"));
            }

            // Start-page vs search-box New Tab mode comparison shots.
            config->setStartPageLayout(QStringLiteral("full"));
            config->setThemeMode(QStringLiteral("dark"));
            config->setNewTabPage(QStringLiteral("start-page"));
            pumpMs(60);
            QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
            pumpMs(100);
            grabShot(QStringLiteral("rav83-mode-start-page.png"));
            tabs->cancelDraft();
            pumpMs(40);

            config->setNewTabPage(QStringLiteral("search-box"));
            pumpMs(60);
            QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
            pumpMs(100);
            grabShot(QStringLiteral("rav83-mode-search-box.png"));
            if (auto* palette = rootObj->findChild<QObject*>(QStringLiteral("commandPalette")))
                QMetaObject::invokeMethod(palette, "closePalette");
            if (history)
                history->clearHistory();
            if (chromeHost)
                chromeHost->setProperty("windowActiveOverride", prevWinActiveOverride);
            pumpMs(40);
        }

        if (!isSoftware)
            config->refreshPlatformCapabilities();
        config->setWindowControls(prevWindowControls);
        config->setNewTabPage(QStringLiteral("start-page"));
        config->setNewTabUrl(QString());
        tabs->closeTab(pinRowId);
        for (int eid : essIds)
            tabs->closeTab(eid);
        tabs->clearClosedTabsForTesting();
        pumpMs(40);
    }

    finish();
}

} // namespace Ravel
