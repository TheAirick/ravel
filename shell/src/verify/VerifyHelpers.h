#pragma once

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QObject>
#include <QQuickItem>
#include <QString>
#include <QThread>

#include <iostream>
#include <memory>

namespace Ravel {

// Shared header-only helpers for built-in --verify-* harnesses.

template <typename Pred>
inline bool verifyWaitUntil(Pred&& pred, int timeoutMs, int sleepMs = 10, int maxEventMs = 15)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, maxEventMs);
        if (pred())
            return true;
        if (sleepMs > 0)
            QThread::msleep(static_cast<unsigned long>(sleepMs));
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, maxEventMs);
    return static_cast<bool>(pred());
}

inline void verifyWaitMs(int ms, int sleepMs = 8, int maxEventMs = 10)
{
    QElapsedTimer t;
    t.start();
    do {
        QCoreApplication::processEvents(QEventLoop::AllEvents, maxEventMs);
        if (ms > 0 && sleepMs > 0)
            QThread::msleep(static_cast<unsigned long>(sleepMs));
    } while (t.elapsed() < ms);
    if (ms > 0)
        QCoreApplication::processEvents(QEventLoop::AllEvents, maxEventMs);
}

inline QQuickItem* findVisualItem(QQuickItem* root, QString const& objectName)
{
    if (!root)
        return nullptr;
    if (root->objectName() == objectName)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* found = findVisualItem(child, objectName))
            return found;
    }
    return nullptr;
}

inline QQuickItem* findVisualObject(QObject* root, QString const& objectName)
{
    if (!root)
        return nullptr;
    if (root->objectName() == objectName) {
        if (auto* qi = qobject_cast<QQuickItem*>(root))
            return qi;
    }
    if (auto* qi = qobject_cast<QQuickItem*>(root)) {
        for (QQuickItem* child : qi->childItems()) {
            if (auto* found = findVisualObject(child, objectName))
                return found;
        }
    }
    for (QObject* child : root->children()) {
        if (auto* found = findVisualObject(child, objectName))
            return found;
    }
    return nullptr;
}

template <typename WebView>
inline QString verifyEvalJsSync(WebView* view, QString const& script, int timeoutMs = 4000, bool* completed = nullptr)
{
    if (completed)
        *completed = false;
    if (!view)
        return {};
    auto done = std::make_shared<bool>(false);
    auto out = std::make_shared<QString>();
    view->evaluateJavaScript(script, [done, out](QString const& res) {
        *out = res;
        *done = true;
    });
    verifyWaitUntil([done]() { return *done; }, timeoutMs);
    if (completed)
        *completed = *done;
    return *out;
}

inline void reportVerifyStep(
    char const* gate,
    QString const& name,
    bool ok,
    QString const& detail,
    int& failures,
    int* passed = nullptr,
    char const* sep = " — ")
{
    std::cout << "ravel-shell: " << gate << " [" << name.toStdString() << "] "
              << (ok ? "PASS" : "FAIL");
    if (!detail.isEmpty()) {
        if (sep && sep[0] == '(')
            std::cout << " (" << detail.toStdString() << ')';
        else
            std::cout << (sep ? sep : " — ") << detail.toStdString();
    }
    std::cout << '\n' << std::flush;
    if (ok) {
        if (passed)
            ++(*passed);
    } else {
        ++failures;
    }
}

} // namespace Ravel
