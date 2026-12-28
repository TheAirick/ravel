#pragma once

#include <QJsonArray>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>

Q_MOC_INCLUDE("model/TabManager.h")

namespace Ravel {

class RavelConfig;
class RavelWebViewItem;
class TabManager;

// Built-in Vim link hints controller (`f` click/focus, `Shift+F` open link in
// background tab, `Esc` dismiss) (RAV-12).
//
// Coordinates deterministic prefix-free hint labels, live prefix filtering,
// safe URL validation for background tabs, and automatic dismissal on navigation,
// tab/workspace switch, or overlay open.
class VimHintController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool active READ isActive NOTIFY hintsChanged)
    Q_PROPERTY(bool backgroundMode READ backgroundMode NOTIFY hintsChanged)
    Q_PROPERTY(int targetTabId READ targetTabId NOTIFY hintsChanged)
    Q_PROPERTY(QString typedPrefix READ typedPrefix NOTIFY hintsChanged)
    Q_PROPERTY(QVariantList visibleHints READ visibleHints NOTIFY hintsChanged)
    Q_PROPERTY(int totalHintCount READ totalHintCount NOTIFY hintsChanged)

public:
    static constexpr int kMaxHintTargets = 250;
    static constexpr int kMaxRawTargetScan = 1000;

    struct HintTarget {
        int domIndex { -1 };
        QString label;
        qreal x { 0.0 };
        qreal y { 0.0 };
        qreal width { 0.0 };
        qreal height { 0.0 };
        QString href;
        bool isEditable { false };
    };

    explicit VimHintController(QObject* parent);
    ~VimHintController() override = default;

    static VimHintController* instance();
    static VimHintController* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    // Deterministic, prefix-free, unique hint label generator for 1..N elements.
    // Invalid hintChars safely fall back to "asdfghjkl".
    static QStringList generateHintLabels(int count, QString const& hintChars);

    // Single-roundtrip JS probe checking editable activeElement (including open shadow roots,
    // iframes/frames/objects/embeds, and designMode) and collecting visible viewport targets.
    // When backgroundMode is true, collects ONLY navigable http:// and https:// a[href] links.
    static QString buildCollectHintsScript(quint64 generation, bool backgroundMode = false);
    // Parses, validates, and hard-caps raw targets at kMaxHintTargets (250) in C++.
    static QVector<HintTarget> parseAndCapTargets(
        QJsonArray const& rawTargets,
        bool backgroundMode,
        QString const& alphabet,
        double zoomLevel = 1.0,
        qreal itemWidth = 0.0,
        qreal itemHeight = 0.0);
    // Activates (clicks or focuses) a collected target by generation + index.
    static QString buildActivateHintScript(quint64 generation, int index);
    static QString buildClearHintsScript();

    bool isActive() const { return m_active; }
    bool backgroundMode() const { return m_backgroundMode; }
    int targetTabId() const { return m_targetTabId; }
    QString typedPrefix() const { return m_typedPrefix; }
    QVariantList visibleHints() const;
    int totalHintCount() const { return static_cast<int>(m_targets.size()); }

    bool isActiveForView(RavelWebViewItem const* view) const;

    Q_INVOKABLE void bindTabManager(Ravel::TabManager* tabManager);
    Q_INVOKABLE void dismiss();

    void startHintsForView(
        RavelWebViewItem* view,
        bool backgroundMode,
        QJsonArray const& rawTargets,
        quint64 probeGeneration);

    bool handleKeyWhileActive(int qtKey, Qt::KeyboardModifiers modifiers, QString const& text);

    void setConfigForTesting(RavelConfig* config);
    void clearTestingOverrides();

signals:
    void hintsChanged();
    void hintRejectedToast(QString const& message);

private:
    RavelConfig* effectiveConfig() const;
    void connectConfigSignals();
    void resetState(bool clearPageHints);
    void activateTarget(HintTarget const& target);

    bool m_active { false };
    bool m_backgroundMode { false };
    int m_targetTabId { -1 };
    quint64 m_probeGeneration { 0 };
    QString m_activeAlphabet;
    QString m_typedPrefix;
    QVector<HintTarget> m_targets;

    QPointer<RavelWebViewItem> m_targetView;
    QPointer<TabManager> m_tabManager;
    QPointer<RavelConfig> m_configOverride;
    QMetaObject::Connection m_configConn;
    QMetaObject::Connection m_viewNavConn;
    QMetaObject::Connection m_viewDestroyConn;
};

}
