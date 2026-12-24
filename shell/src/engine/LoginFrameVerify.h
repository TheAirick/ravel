#pragma once

#include <QString>

#include <functional>

class QObject;
class QQuickItem;
class QQuickWindow;

namespace Ravel {

class CredentialManager;
class RavelConfig;
class TabManager;

// RAV-316, part of `--verify-autofill`: login boxes in every place a site can put one, on pages of its own https
// server (www.bank.localhost, secure.bank.localhost and another site). Replaces the password manager with a fake
// one that knows only made-up logins, and leaves it in place.
struct LoginFrameVerify {
    TabManager& tabs;
    CredentialManager& credentials;
    RavelConfig& config;
    QQuickWindow& window;
    QObject& popup;
    QObject& toast;
    std::function<void(QString const& name, bool ok, QString const& detail)> report;

    // The made-up passwords, to look for where they must not be.
    static QStringList secrets();
    void run();
};

} // namespace Ravel
