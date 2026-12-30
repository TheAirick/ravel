#pragma once

#include <QQmlNetworkAccessManagerFactory>

namespace Ravel {

class ShellNetworkBlockFactory final : public QQmlNetworkAccessManagerFactory {
public:
    QNetworkAccessManager* create(QObject* parent) override;
};

}
