#pragma once

#include <QQmlAbstractUrlInterceptor>
#include <QQmlNetworkAccessManagerFactory>

class QQmlEngine;

namespace Ravel {

class ShellNetworkBlockFactory final : public QObject, public QQmlNetworkAccessManagerFactory,
                                       public QQmlAbstractUrlInterceptor {
public:
    explicit ShellNetworkBlockFactory(QQmlEngine* engine = nullptr);
    QUrl intercept(QUrl const& url, DataType type) override;
    QNetworkAccessManager* create(QObject* parent) override;
};

}
