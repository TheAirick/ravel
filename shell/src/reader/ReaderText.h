#pragma once

#include <QColor>
#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QVariantList>

namespace Ravel {

// QML singleton exposing C++ StyledText markup formatting, distro-agnostic font family
// resolution, WCAG link contrast adjustment, and click-time URL re-validation for Reader Mode.
class ReaderText : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    explicit ReaderText(QObject* parent = nullptr);
    ~ReaderText() override = default;

    static ReaderText* instance();
    static ReaderText* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    Q_INVOKABLE QString markup(QVariantList const& runs, QString const& codeHex) const;
    Q_INVOKABLE QString resolveFamily(QString const& kind, QString const& uiFamily = QString()) const;
    Q_INVOKABLE QColor readableInk(QColor const& accent, QColor const& bg) const;
    Q_INVOKABLE QString hostForUrl(QString const& url) const;
    Q_INVOKABLE QString linkPreviewText(QString const& url) const;
    Q_INVOKABLE QString safeLink(QString const& url) const;
};

}
