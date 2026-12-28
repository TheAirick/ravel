#pragma once

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QQuickItem>
#include <QQuickWindow>
#include <QThread>

#include <functional>
#include <initializer_list>
#include <iostream>
#include <memory>

namespace Ravel::VerifySupport {

struct Checks {
    int failures { 0 };
    QString prefix;
    QString gate;

    void step(QString const& name, bool ok, QString const& detail = QString())
    {
        QString const result = ok ? QStringLiteral("PASS") : QStringLiteral("FAIL");
        QString const suffix = detail.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(detail);
        QString const line = gate.isEmpty()
            ? prefix + result + QLatin1Char(' ') + name + suffix
            : QStringLiteral("ravel-shell: verify-%1 [%2] %3%4").arg(gate, name, result, suffix);
        if (!ok)
            ++failures;
        (ok ? std::cout : std::cerr) << line.toStdString() << "\n" << std::flush;
    }
};

inline bool pumpUntil(std::function<bool()> const& pred, int timeoutMs)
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

// Lifecycle checks use shorter event slices and no final drain.
inline void pumpMs(int ms)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
}

struct Harness : Checks {
    static bool pumpUntil(std::function<bool()> const& pred, int timeoutMs)
    {
        return VerifySupport::pumpUntil(pred, timeoutMs);
    }

    static QString evalJs(RavelWebViewItem* view, QString const& script, int timeoutMs = 3000)
    {
        if (!view)
            return {};
        auto done = std::make_shared<bool>(false);
        auto out = std::make_shared<QString>();
        view->evaluateJavaScript(script, [done, out](QString const& res) {
            *out = res;
            *done = true;
        });
        pumpUntil([&]() { return *done; }, timeoutMs);
        return *out;
    }
};

struct EngineHarness : Harness {
    explicit EngineHarness(QString const& gateName)
    {
        gate = gateName;
    }

    static void pumpMs(int ms)
    {
        pumpUntil([] { return false; }, ms);
    }
};

inline QQuickItem* findItem(QQuickItem* root, QString const& objectName, bool visibleOnly = false)
{
    if (!root || (visibleOnly && !root->isVisible()))
        return nullptr;
    if (root->objectName() == objectName)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* hit = findItem(child, objectName, visibleOnly))
            return hit;
    }
    return nullptr;
}

inline QQuickItem* findVisibleItem(QQuickItem* root, QString const& name)
{
    return findItem(root, name, true);
}

inline void shootThemes(QQuickWindow* window, RavelConfig* config, QString const& shotDir, QString const& name,
    std::initializer_list<QString> modes, int settleMs, int restoreMs)
{
    if (shotDir.isEmpty())
        return;
    QDir().mkpath(shotDir);
    for (QString const& mode : modes) {
        config->setThemeMode(mode);
        EngineHarness::pumpMs(settleMs);
        window->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("%1-%2.png").arg(name, mode)));
    }
    config->setThemeMode(QStringLiteral("dark"));
    EngineHarness::pumpMs(restoreMs);
}

} // namespace Ravel::VerifySupport
