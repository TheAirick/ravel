#include "media/HyprlandPipPlacement.h"

#include "engine/GlassBridge.h"

#include <QCoreApplication>
#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QRunnable>
#include <QScreen>
#include <QThreadPool>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace Ravel {

namespace {

bool is_user_owned_unix_socket(QString const& path)
{
    if (path.isEmpty())
        return false;
    QByteArray const encoded = path.toLocal8Bit();
    struct stat st {};
    if (::lstat(encoded.constData(), &st) != 0)
        return false;
    return S_ISSOCK(st.st_mode) && st.st_uid == ::geteuid();
}

int remaining_ms(std::chrono::steady_clock::time_point deadline)
{
    auto const now = std::chrono::steady_clock::now();
    if (now >= deadline)
        return 0;
    return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
}

}

HyprlandPipPlacement::HyprlandPipPlacement(QObject* parent)
    : QObject(parent)
{
    m_pollTimer.setSingleShot(true);
    m_pollTimer.setInterval(kPollIntervalMs);
    connect(&m_pollTimer, &QTimer::timeout, this, &HyprlandPipPlacement::pollOnce);

    m_captureDebounceTimer.setSingleShot(true);
    m_captureDebounceTimer.setInterval(120);
    connect(&m_captureDebounceTimer, &QTimer::timeout, this, &HyprlandPipPlacement::captureGeometryAsync);
}

HyprlandPipPlacement::~HyprlandPipPlacement()
{
    invalidateCurrentShow();
    if (m_alive)
        m_alive->store(false, std::memory_order_release);
    m_pollTimer.stop();
    m_captureDebounceTimer.stop();
}

void HyprlandPipPlacement::invalidateCurrentShow()
{
    if (m_showToken) {
        m_showToken->store(false, std::memory_order_release);
        m_showToken.reset();
    }
    ++m_showGeneration;
}

bool HyprlandPipPlacement::isDisabledByEnvironment()
{
    QByteArray const raw = qgetenv("RAVEL_DISABLE_HYPRLAND_PIP_IPC").trimmed().toLower();
    if (raw.isEmpty() || raw == "0" || raw == "false" || raw == "no" || raw == "off")
        return false;
    return true;
}

bool HyprlandPipPlacement::resolveHyprlandIpcEnabled(
    bool waylandPlatform,
    bool offscreen,
    bool hasValidSocket,
    bool disabledByEnv)
{
    return waylandPlatform && !offscreen && hasValidSocket && !disabledByEnv;
}

QString HyprlandPipPlacement::resolveHyprlandSocketPath()
{
    if (isDisabledByEnvironment())
        return {};
    if (!GlassBridge::isWaylandPlatform() || GlassBridge::isOffscreenPlatform())
        return {};

    QString const sig = qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE").trimmed();
    if (sig.isEmpty()
        || sig.contains(QLatin1Char('/'))
        || sig.contains(QLatin1Char('\\'))
        || sig.contains(QStringLiteral(".."))) {
        return {};
    }

    QString const runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    if (!runtimeDir.isEmpty()) {
        QString const candidate = QDir(runtimeDir).filePath(
            QStringLiteral("hypr/%1/.socket.sock").arg(sig));
        if (is_user_owned_unix_socket(candidate))
            return candidate;
    }

    QString const fallback = QStringLiteral("/tmp/hypr/%1/.socket.sock").arg(sig);
    if (is_user_owned_unix_socket(fallback))
        return fallback;

    return {};
}

bool HyprlandPipPlacement::isHyprlandAvailable()
{
    return !resolveHyprlandSocketPath().isEmpty();
}

QSize HyprlandPipPlacement::maxSizeForScreen(QSize const& screenSize)
{
    int const maxW = screenSize.width() > 0
        ? std::clamp(qRound(screenSize.width() * 0.75), kMinWidth, kMaxWidthCap)
        : kMaxWidthCap;
    int const maxH = screenSize.height() > 0
        ? std::clamp(qRound(screenSize.height() * 0.75), kMinHeight, kMaxHeightCap)
        : kMaxHeightCap;
    return QSize(maxW, maxH);
}

QSize HyprlandPipPlacement::clampSizeForScreen(QSize const& desiredSize, QSize const& screenSize)
{
    QSize const maxSize = maxSizeForScreen(screenSize);
    int const w = std::clamp(desiredSize.width(), kMinWidth, maxSize.width());
    int const h = std::clamp(desiredSize.height(), kMinHeight, maxSize.height());
    return QSize(w, h);
}

QVector<HyprlandPipPlacement::HyprMonitor> HyprlandPipPlacement::parseMonitorsJson(QByteArray const& jsonBytes)
{
    QVector<HyprMonitor> result;
    if (jsonBytes.trimmed().isEmpty())
        return result;

    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray())
        return result;

    QJsonArray const arr = doc.array();
    result.reserve(arr.size());
    for (QJsonValue const& val : arr) {
        if (!val.isObject())
            continue;
        QJsonObject const obj = val.toObject();
        if (obj.value(QStringLiteral("disabled")).toBool(false))
            continue;

        int rawW = obj.value(QStringLiteral("width")).toInt(0);
        int rawH = obj.value(QStringLiteral("height")).toInt(0);
        if (rawW <= 0 || rawH <= 0)
            continue;

        double scale = obj.value(QStringLiteral("scale")).toDouble(1.0);
        if (!std::isfinite(scale) || scale <= 0.0)
            scale = 1.0;

        int const transform = obj.value(QStringLiteral("transform")).toInt(0);
        if ((transform & 1) != 0)
            std::swap(rawW, rawH);

        int const logicalW = std::max(1, qRound(static_cast<double>(rawW) / scale));
        int const logicalH = std::max(1, qRound(static_cast<double>(rawH) / scale));

        HyprMonitor mon;
        mon.name = obj.value(QStringLiteral("name")).toString();
        mon.x = obj.value(QStringLiteral("x")).toInt(0);
        mon.y = obj.value(QStringLiteral("y")).toInt(0);
        mon.width = logicalW;
        mon.height = logicalH;
        mon.focused = obj.value(QStringLiteral("focused")).toBool(false);
        mon.disabled = false;

        QJsonArray const reserved = obj.value(QStringLiteral("reserved")).toArray();
        if (reserved.size() >= 4) {
            mon.reservedLeft = std::max(0, reserved.at(0).toInt(0));
            mon.reservedTop = std::max(0, reserved.at(1).toInt(0));
            mon.reservedRight = std::max(0, reserved.at(2).toInt(0));
            mon.reservedBottom = std::max(0, reserved.at(3).toInt(0));
        }

        result.append(mon);
    }
    return result;
}

std::optional<HyprlandPipPlacement::HyprClient> HyprlandPipPlacement::findPipClientInJson(
    QByteArray const& jsonBytes,
    qint64 expectedPid,
    QString const& expectedTitle)
{
    if (jsonBytes.trimmed().isEmpty() || expectedPid <= 0 || expectedTitle.isEmpty())
        return std::nullopt;

    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray())
        return std::nullopt;

    for (QJsonValue const& val : doc.array()) {
        if (!val.isObject())
            continue;
        QJsonObject const obj = val.toObject();
        qint64 const pid = obj.value(QStringLiteral("pid")).toVariant().toLongLong();
        if (pid != expectedPid)
            continue;
        QString const title = obj.value(QStringLiteral("title")).toString();
        if (title != expectedTitle)
            continue;
        bool const mapped = obj.value(QStringLiteral("mapped")).toBool(false);
        bool const hidden = obj.value(QStringLiteral("hidden")).toBool(false);
        if (!mapped || hidden)
            continue;

        QString const address = obj.value(QStringLiteral("address")).toString().trimmed();
        if (!isValidHyprlandAddress(address))
            continue;

        QJsonArray const atArr = obj.value(QStringLiteral("at")).toArray();
        QJsonArray const sizeArr = obj.value(QStringLiteral("size")).toArray();
        if (atArr.size() < 2 || sizeArr.size() < 2)
            continue;

        HyprClient client;
        client.address = address;
        client.title = title;
        client.pid = pid;
        client.x = atArr.at(0).toInt(0);
        client.y = atArr.at(1).toInt(0);
        client.width = sizeArr.at(0).toInt(0);
        client.height = sizeArr.at(1).toInt(0);
        client.mapped = mapped;
        client.hidden = hidden;
        client.floating = obj.value(QStringLiteral("floating")).toBool(false);
        client.pinned = obj.value(QStringLiteral("pinned")).toBool(false);
        return client;
    }

    return std::nullopt;
}

QPoint HyprlandPipPlacement::resolveTargetPosition(
    QVector<HyprMonitor> const& monitors,
    QSize const& pipSize,
    bool hasSavedHyprlandGlobal,
    QPoint const& savedPos)
{
    if (monitors.isEmpty()) {
        if (hasSavedHyprlandGlobal)
            return savedPos;
        return QPoint(kDefaultCornerInset, kDefaultCornerInset);
    }

    HyprMonitor const* focusedMon = &monitors.first();
    for (HyprMonitor const& mon : monitors) {
        if (mon.focused) {
            focusedMon = &mon;
            break;
        }
    }

    if (hasSavedHyprlandGlobal) {
        QPoint const center(savedPos.x() + pipSize.width() / 2, savedPos.y() + pipSize.height() / 2);
        HyprMonitor const* matchedMon = nullptr;
        for (HyprMonitor const& mon : monitors) {
            if (mon.fullRect().contains(center) || mon.fullRect().contains(savedPos)) {
                matchedMon = &mon;
                break;
            }
        }

        if (matchedMon) {
            QRect const wa = matchedMon->workAreaRect();
            int const minX = wa.left();
            int const minY = wa.top();
            int const maxX = std::max(minX, wa.left() + wa.width() - pipSize.width());
            int const maxY = std::max(minY, wa.top() + wa.height() - pipSize.height());
            return QPoint(std::clamp(savedPos.x(), minX, maxX), std::clamp(savedPos.y(), minY, maxY));
        }

        // Saved monitor was unplugged or rearranged: clamp safely onto the active monitor's work area.
        QRect const wa = focusedMon->workAreaRect();
        int const minX = wa.left() + kEdgeMargin;
        int const minY = wa.top() + kEdgeMargin;
        int const maxX = std::max(minX, wa.left() + wa.width() - pipSize.width() - kEdgeMargin);
        int const maxY = std::max(minY, wa.top() + wa.height() - pipSize.height() - kEdgeMargin);
        return QPoint(std::clamp(savedPos.x(), minX, maxX), std::clamp(savedPos.y(), minY, maxY));
    }

    // Default bottom-right of the active monitor's work area with 24px inset.
    QRect const wa = focusedMon->workAreaRect();
    int const minX = wa.left() + kEdgeMargin;
    int const minY = wa.top() + kEdgeMargin;
    int const maxX = std::max(minX, wa.left() + wa.width() - pipSize.width() - kEdgeMargin);
    int const maxY = std::max(minY, wa.top() + wa.height() - pipSize.height() - kEdgeMargin);
    int const rawX = wa.left() + wa.width() - pipSize.width() - kDefaultCornerInset;
    int const rawY = wa.top() + wa.height() - pipSize.height() - kDefaultCornerInset;
    return QPoint(std::clamp(rawX, minX, maxX), std::clamp(rawY, minY, maxY));
}

bool HyprlandPipPlacement::isValidHyprlandAddress(QString const& address)
{
    if (!address.startsWith(QStringLiteral("0x")) || address.size() < 3 || address.size() > 34)
        return false;
    for (int i = 2; i < address.size(); ++i) {
        QChar const c = address.at(i);
        bool const hex = (c >= QLatin1Char('0') && c <= QLatin1Char('9'))
            || (c >= QLatin1Char('a') && c <= QLatin1Char('f'))
            || (c >= QLatin1Char('A') && c <= QLatin1Char('F'));
        if (!hex)
            return false;
    }
    return true;
}

QByteArray HyprlandPipPlacement::buildPlacementBatchCommand(
    HyprClient const& client,
    QPoint const& targetPos,
    QSize const& targetSize)
{
    if (!isValidHyprlandAddress(client.address))
        return {};

    QStringList commands;
    if (!client.floating)
        commands.append(QStringLiteral("dispatch setfloating address:%1").arg(client.address));
    if (!client.pinned)
        commands.append(QStringLiteral("dispatch pin address:%1").arg(client.address));
    commands.append(QStringLiteral("dispatch resizewindowpixel exact %1 %2,address:%3")
                        .arg(targetSize.width())
                        .arg(targetSize.height())
                        .arg(client.address));
    commands.append(QStringLiteral("dispatch movewindowpixel exact %1 %2,address:%3")
                        .arg(targetPos.x())
                        .arg(targetPos.y())
                        .arg(client.address));

    return QStringLiteral("[[BATCH]]%1").arg(commands.join(QLatin1Char(';'))).toUtf8();
}

QByteArray HyprlandPipPlacement::buildPlacementLuaEvalCommand(
    HyprClient const& client,
    QPoint const& targetPos,
    QSize const& targetSize)
{
    if (!isValidHyprlandAddress(client.address))
        return {};

    QString const winArg = QStringLiteral("address:%1").arg(client.address);
    QStringList stmts;
    if (!client.floating)
        stmts.append(QStringLiteral("hl.dispatch(hl.dsp.window.float({action=\"set\",window=\"%1\"}))").arg(winArg));
    if (!client.pinned)
        stmts.append(QStringLiteral("hl.dispatch(hl.dsp.window.pin({window=\"%1\"}))").arg(winArg));
    stmts.append(QStringLiteral("hl.dispatch(hl.dsp.window.resize({x=%1,y=%2,relative=false,window=\"%3\"}))")
                     .arg(targetSize.width())
                     .arg(targetSize.height())
                     .arg(winArg));
    stmts.append(QStringLiteral("hl.dispatch(hl.dsp.window.move({x=%1,y=%2,relative=false,window=\"%3\"}))")
                     .arg(targetPos.x())
                     .arg(targetPos.y())
                     .arg(winArg));

    return QStringLiteral("eval %1").arg(stmts.join(QLatin1Char(';'))).toUtf8();
}

bool HyprlandPipPlacement::responseRequiresLuaDispatch(QByteArray const& response)
{
    return response.contains("hl.dispatch")
        || response.contains("dispatch in lua")
        || response.startsWith("error:");
}

bool HyprlandPipPlacement::isPlacementCommandAccepted(QByteArray const& response, bool isLuaEval)
{
    QByteArray const trimmed = response.trimmed();
    if (trimmed.isEmpty() || responseRequiresLuaDispatch(trimmed))
        return false;

    QList<QByteArray> const lines = trimmed.split('\n');
    bool sawLine = false;
    for (QByteArray const& rawLine : lines) {
        QByteArray const line = rawLine.trimmed().toLower();
        if (line.isEmpty())
            continue;
        sawLine = true;
        if (!isLuaEval) {
            if (line != "ok")
                return false;
        } else {
            if (line.startsWith("error")
                || line.contains("error:")
                || line.contains("invalid")
                || line.contains("unknown")
                || line.contains("failed")) {
                return false;
            }
        }
    }
    return sawLine;
}

bool HyprlandPipPlacement::clientMatchesTarget(
    HyprClient const& client,
    QString const& expectedAddress,
    QRect const& expectedRect)
{
    if (!expectedAddress.isEmpty() && client.address != expectedAddress)
        return false;
    if (!client.mapped || client.hidden || !client.floating || !client.pinned)
        return false;
    constexpr int kPositionTolerancePx = 4;
    constexpr int kSizeTolerancePx = 2;
    return std::abs(client.x - expectedRect.x()) <= kPositionTolerancePx
        && std::abs(client.y - expectedRect.y()) <= kPositionTolerancePx
        && std::abs(client.width - expectedRect.width()) <= kSizeTolerancePx
        && std::abs(client.height - expectedRect.height()) <= kSizeTolerancePx;
}

QByteArray HyprlandPipPlacement::sendIpcCommand(
    QString const& socketPath,
    QByteArray const& command,
    int timeoutMs)
{
    if (socketPath.isEmpty() || command.isEmpty() || timeoutMs <= 0)
        return {};

    QByteArray const pathUtf8 = socketPath.toLocal8Bit();
    if (static_cast<size_t>(pathUtf8.size()) >= sizeof(sockaddr_un::sun_path))
        return {};

    int const fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return {};

    auto closeFd = [fd]() { ::close(fd); };
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);

    sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, pathUtf8.constData(), static_cast<size_t>(pathUtf8.size()) + 1);

    int const connRes = ::connect(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr));
    if (connRes != 0) {
        if (errno != EINPROGRESS) {
            closeFd();
            return {};
        }
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        int const pr = ::poll(&pfd, 1, remaining_ms(deadline));
        if (pr <= 0) {
            closeFd();
            return {};
        }
        int soErr = 0;
        socklen_t soLen = sizeof(soErr);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &soLen) != 0 || soErr != 0) {
            closeFd();
            return {};
        }
    }

    qsizetype sent = 0;
    while (sent < command.size()) {
        int const rem = remaining_ms(deadline);
        if (rem <= 0) {
            closeFd();
            return {};
        }
        ssize_t const n = ::send(
            fd,
            command.constData() + sent,
            static_cast<size_t>(command.size() - sent),
            MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<qsizetype>(n);
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            struct pollfd pfd {};
            pfd.fd = fd;
            pfd.events = POLLOUT;
            if (::poll(&pfd, 1, rem) <= 0) {
                closeFd();
                return {};
            }
            continue;
        }
        closeFd();
        return {};
    }

    constexpr qsizetype kMaxResponseBytes = 4 * 1024 * 1024;
    QByteArray response;
    char buf[8192];
    while (response.size() < kMaxResponseBytes) {
        int const rem = remaining_ms(deadline);
        if (rem <= 0)
            break;
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLIN;
        int const pr = ::poll(&pfd, 1, rem);
        if (pr <= 0)
            break;
        ssize_t const n = ::recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            qsizetype const room = kMaxResponseBytes - response.size();
            response.append(buf, static_cast<qsizetype>(std::min<ssize_t>(n, room)));
            continue;
        }
        if (n == 0)
            break;
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
            continue;
        break;
    }

    closeFd();
    return response;
}

void HyprlandPipPlacement::setTargetWindow(QWindow* window)
{
    if (m_targetWindow == window)
        return;
    if (m_screenChangedConn) {
        disconnect(m_screenChangedConn);
        m_screenChangedConn = {};
    }
    m_targetWindow = window;
    if (m_targetWindow) {
        m_screenChangedConn = connect(
            m_targetWindow.data(),
            &QWindow::screenChanged,
            this,
            [this](QScreen*) { emit screenBoundsChanged(); });
    }
    emit targetWindowChanged();
    emit screenBoundsChanged();
}

void HyprlandPipPlacement::setGeometryStore(PipGeometryStore* store)
{
    if (m_geometryStore == store)
        return;
    m_geometryStore = store;
    emit geometryStoreChanged();
}

bool HyprlandPipPlacement::waylandPlatform() const
{
    return m_simulateWaylandForTesting || GlassBridge::isWaylandPlatform();
}

QString HyprlandPipPlacement::effectiveSocketPath() const
{
    if (isDisabledByEnvironment())
        return {};
    if (!m_socketPathOverride.isEmpty())
        return is_user_owned_unix_socket(m_socketPathOverride) ? m_socketPathOverride : QString();
    return resolveHyprlandSocketPath();
}

bool HyprlandPipPlacement::hyprlandActive() const
{
    return !effectiveSocketPath().isEmpty();
}

QString HyprlandPipPlacement::expectedWindowTitle() const
{
    if (m_targetWindow && !m_targetWindow->title().trimmed().isEmpty())
        return m_targetWindow->title();
    return QString::fromUtf8(kDefaultPipTitle);
}

qint64 HyprlandPipPlacement::expectedPid() const
{
    if (m_expectedPidOverride > 0)
        return m_expectedPidOverride;
    return QCoreApplication::applicationPid();
}

QSize HyprlandPipPlacement::currentScreenSize() const
{
    if (m_targetWindow && m_targetWindow->screen()) {
        QSize const full = m_targetWindow->screen()->size();
        if (full.isValid() && !full.isEmpty())
            return full;
    }
    if (auto* primary = QGuiApplication::primaryScreen()) {
        QSize const full = primary->size();
        if (full.isValid() && !full.isEmpty())
            return full;
    }
    return QSize(1920, 1080);
}

void HyprlandPipPlacement::onPipShown(
    int desiredWidth,
    int desiredHeight,
    bool hasSavedGlobalPos,
    int savedX,
    int savedY,
    bool externallyDocked,
    QRect const& externalRect)
{
    m_externallyDocked = externallyDocked;
    invalidateCurrentShow();
    m_showToken = std::make_shared<std::atomic<bool>>(true);
    m_pollTimer.stop();
    m_captureDebounceTimer.stop();
    m_cancelledByUserInteraction = false;
    m_pollQueryInFlight = false;
    m_placementDispatchInFlight = false;
    m_pollElapsedMs = 0;

    bool const prevApplied = m_placementApplied;
    m_placementApplied = false;
    m_placedRect = QRect();
    m_hadSavedGlobalOnShow = hasSavedGlobalPos;
    if (prevApplied)
        emit placementAppliedChanged();

    if (externallyDocked && !externalRect.isValid())
        return; // The external manager owns both size and position.
    m_pendingDesiredSize = externallyDocked ? externalRect.size()
                                           : clampSizeForScreen(QSize(desiredWidth, desiredHeight), currentScreenSize());
    m_pendingHasSavedGlobal = hasSavedGlobalPos;
    m_pendingSavedPos = externallyDocked ? externalRect.topLeft() : QPoint(savedX, savedY);

    if (!hyprlandActive())
        return;

    // Poll briefly starting at 20ms (then every 40ms up to 600ms) for Hyprland to map our xdg_toplevel.
    m_pollTimer.start(20);
}

void HyprlandPipPlacement::onPipHidden()
{
    invalidateCurrentShow();
    m_pollTimer.stop();
    m_captureDebounceTimer.stop();
    m_cancelledByUserInteraction = true;
    m_pollQueryInFlight = false;
    m_placementDispatchInFlight = false;
    bool const hadState = m_placementApplied;
    m_placementApplied = false;
    m_placedRect = QRect();
    if (hadState)
        emit placementAppliedChanged();
}

void HyprlandPipPlacement::notifyUserInteractionStarted()
{
    if (!m_cancelledByUserInteraction) {
        m_cancelledByUserInteraction = true;
        invalidateCurrentShow();
        m_pollTimer.stop();
        m_pollQueryInFlight = false;
        m_placementDispatchInFlight = false;
    }
}

void HyprlandPipPlacement::scheduleGeometryCapture()
{
    if (m_externallyDocked || !hyprlandActive() || !m_targetWindow || !m_targetWindow->isVisible())
        return;
    m_captureDebounceTimer.start();
}

void HyprlandPipPlacement::pollOnce()
{
    if (m_cancelledByUserInteraction || m_pollQueryInFlight || !m_targetWindow || !m_targetWindow->isVisible())
        return;

    QString const sock = effectiveSocketPath();
    if (sock.isEmpty())
        return;

    m_pollQueryInFlight = true;
    quint64 const generation = m_showGeneration;
    auto alive = m_alive;
    auto showToken = m_showToken;
    QPointer<HyprlandPipPlacement> safeSelf(this);

    QThreadPool::globalInstance()->start(QRunnable::create([sock, generation, alive, showToken, safeSelf]() {
        if (!alive || !alive->load(std::memory_order_acquire)
            || !showToken || !showToken->load(std::memory_order_acquire))
            return;
        QByteArray const clientsJson = sendIpcCommand(sock, QByteArrayLiteral("j/clients"), kSocketTimeoutMs);
        if (!alive->load(std::memory_order_acquire) || !showToken->load(std::memory_order_acquire))
            return;
        QByteArray const monitorsJson = sendIpcCommand(sock, QByteArrayLiteral("j/monitors"), kSocketTimeoutMs);
        if (!alive->load(std::memory_order_acquire) || !showToken->load(std::memory_order_acquire))
            return;
        if (auto* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [safeSelf, generation, clientsJson, monitorsJson]() {
                    if (safeSelf)
                        safeSelf->handlePollResponse(generation, clientsJson, monitorsJson);
                },
                Qt::QueuedConnection);
        }
    }));
}

void HyprlandPipPlacement::handlePollResponse(
    quint64 generation,
    QByteArray const& clientsJson,
    QByteArray const& monitorsJson)
{
    m_pollQueryInFlight = false;
    if (generation != m_showGeneration || m_cancelledByUserInteraction || !m_targetWindow || !m_targetWindow->isVisible())
        return;

    auto const clientOpt = findPipClientInJson(clientsJson, expectedPid(), expectedWindowTitle());
    if (!clientOpt.has_value()) {
        m_pollElapsedMs += kPollIntervalMs;
        if (m_pollElapsedMs < kMaxPollDurationMs)
            m_pollTimer.start(kPollIntervalMs);
        return;
    }

    QVector<HyprMonitor> const monitors = parseMonitorsJson(monitorsJson);
    QSize targetSize = m_pendingDesiredSize;
    if (!m_externallyDocked && !monitors.isEmpty()) {
        HyprMonitor const* refMon = &monitors.first();
        for (HyprMonitor const& mon : monitors) {
            if (mon.focused) {
                refMon = &mon;
                break;
            }
        }
        targetSize = clampSizeForScreen(m_pendingDesiredSize, QSize(refMon->width, refMon->height));
    }

    QPoint const targetPos = m_externallyDocked ? m_pendingSavedPos
        : resolveTargetPosition(monitors, targetSize, m_pendingHasSavedGlobal, m_pendingSavedPos);

    QByteArray const batchCmd = buildPlacementBatchCommand(*clientOpt, targetPos, targetSize);
    QByteArray const luaCmd = buildPlacementLuaEvalCommand(*clientOpt, targetPos, targetSize);
    if (batchCmd.isEmpty() || luaCmd.isEmpty())
        return;

    QString const sock = effectiveSocketPath();
    if (sock.isEmpty())
        return;

    m_placementDispatchInFlight = true;
    QRect const expectedRect(targetPos, targetSize);
    QString const targetAddress = clientOpt->address;
    qint64 const pid = expectedPid();
    QString const title = expectedWindowTitle();
    bool const isOverrideSocket = !m_socketPathOverride.isEmpty();
    auto alive = m_alive;
    auto showToken = m_showToken;
    QPointer<HyprlandPipPlacement> safeSelf(this);

    QThreadPool::globalInstance()->start(QRunnable::create(
        [sock, batchCmd, luaCmd, isOverrideSocket, alive, showToken, safeSelf, generation, expectedRect, targetAddress, pid, title]() {
            auto stillActive = [&]() {
                return alive && alive->load(std::memory_order_acquire)
                    && showToken && showToken->load(std::memory_order_acquire);
            };
            if (!stillActive())
                return;

            static std::atomic<bool> s_preferLuaDispatch { false };
            bool usedLua = false;
            QByteArray resp;
            if (!isOverrideSocket && s_preferLuaDispatch.load(std::memory_order_acquire)) {
                usedLua = true;
                resp = sendIpcCommand(sock, luaCmd, kSocketTimeoutMs);
            } else {
                resp = sendIpcCommand(sock, batchCmd, kSocketTimeoutMs);
                if (!stillActive())
                    return;
                if (responseRequiresLuaDispatch(resp)) {
                    if (!isOverrideSocket)
                        s_preferLuaDispatch.store(true, std::memory_order_release);
                    usedLua = true;
                    resp = sendIpcCommand(sock, luaCmd, kSocketTimeoutMs);
                }
            }
            if (!stillActive())
                return;

            bool verifiedOk = false;
            QRect appliedRect;
            if (isPlacementCommandAccepted(resp, usedLua)) {
                constexpr int kMaxVerifyAttempts = 3;
                constexpr int kVerifyRetryDelayMs = 15;
                for (int attempt = 0; attempt < kMaxVerifyAttempts && stillActive(); ++attempt) {
                    if (attempt > 0)
                        ::poll(nullptr, 0, kVerifyRetryDelayMs);
                    if (!stillActive())
                        return;
                    QByteArray const verifyJson = sendIpcCommand(sock, QByteArrayLiteral("j/clients"), kSocketTimeoutMs);
                    if (!stillActive())
                        return;
                    auto const verified = findPipClientInJson(verifyJson, pid, title);
                    if (verified.has_value() && clientMatchesTarget(*verified, targetAddress, expectedRect)) {
                        appliedRect = QRect(verified->x, verified->y, verified->width, verified->height);
                        verifiedOk = true;
                        break;
                    }
                }
            }
            if (!stillActive())
                return;

            if (auto* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [safeSelf, generation, verifiedOk, appliedRect]() {
                        if (safeSelf)
                            safeSelf->handlePlacementApplied(generation, verifiedOk, appliedRect);
                    },
                    Qt::QueuedConnection);
            }
        }));
}

void HyprlandPipPlacement::handlePlacementApplied(quint64 generation, bool ok, QRect const& appliedRect)
{
    if (generation != m_showGeneration)
        return;
    m_placementDispatchInFlight = false;
    if (!ok || m_cancelledByUserInteraction || !m_targetWindow || !m_targetWindow->isVisible())
        return;
    m_placedRect = appliedRect;
    m_placementApplied = true;
    emit placementAppliedChanged();
}

void HyprlandPipPlacement::captureGeometryAsync()
{
    if (m_externallyDocked || m_captureInFlight || !m_targetWindow || !m_targetWindow->isVisible())
        return;
    QString const sock = effectiveSocketPath();
    if (sock.isEmpty())
        return;

    m_captureInFlight = true;
    quint64 const generation = m_showGeneration;
    qint64 const pid = expectedPid();
    QString const title = expectedWindowTitle();
    auto alive = m_alive;
    QPointer<HyprlandPipPlacement> safeSelf(this);

    QThreadPool::globalInstance()->start(QRunnable::create([sock, pid, title, alive, safeSelf, generation]() {
        if (!alive || !alive->load(std::memory_order_acquire))
            return;
        QByteArray const clientsJson = sendIpcCommand(sock, QByteArrayLiteral("j/clients"), kSocketTimeoutMs);
        auto const clientOpt = findPipClientInJson(clientsJson, pid, title);
        if (!alive->load(std::memory_order_acquire))
            return;
        if (auto* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [safeSelf, clientOpt, generation]() {
                    if (!safeSelf)
                        return;
                    safeSelf->m_captureInFlight = false;
                    if (generation == safeSelf->m_showGeneration && clientOpt.has_value()
                        && safeSelf->m_targetWindow && safeSelf->m_targetWindow->isVisible())
                        safeSelf->applyCapturedClient(*clientOpt, false);
                },
                Qt::QueuedConnection);
        }
    }));
}

bool HyprlandPipPlacement::captureGeometryBeforeHide(bool saveImmediately)
{
    m_captureDebounceTimer.stop();
    if (m_externallyDocked || !m_targetWindow || !m_targetWindow->isVisible())
        return false;
    QString const sock = effectiveSocketPath();
    if (sock.isEmpty())
        return false;

    QByteArray const clientsJson = sendIpcCommand(sock, QByteArrayLiteral("j/clients"), kSyncCaptureTimeoutMs);
    auto const clientOpt = findPipClientInJson(clientsJson, expectedPid(), expectedWindowTitle());
    if (!clientOpt.has_value())
        return false;

    applyCapturedClient(*clientOpt, saveImmediately);
    return true;
}

void HyprlandPipPlacement::applyCapturedClient(HyprClient const& client, bool saveImmediately)
{
    int const w = client.width >= kMinWidth ? client.width : (m_targetWindow ? m_targetWindow->width() : PipGeometryStore::kDefaultWidth);
    int const h = client.height >= kMinHeight ? client.height : (m_targetWindow ? m_targetWindow->height() : PipGeometryStore::kDefaultHeight);
    if (w < kMinWidth || h < kMinHeight)
        return;

    bool const movedFromInitialPlacement = m_placedRect.isValid()
        ? (std::abs(client.x - m_placedRect.x()) > 2 || std::abs(client.y - m_placedRect.y()) > 2)
        : m_cancelledByUserInteraction;
    bool const alreadySavedGlobal = m_hadSavedGlobalOnShow
        || (m_geometryStore && m_geometryStore->hasHyprlandGlobalPosition());
    bool const shouldRecordPos = alreadySavedGlobal || movedFromInitialPlacement;

    if (m_geometryStore) {
        if (shouldRecordPos) {
            m_geometryStore->recordGeometry(
                client.x,
                client.y,
                w,
                h,
                true,
                QString::fromLatin1(PipGeometryStore::kPositionSpaceHyprlandGlobal));
        } else {
            m_geometryStore->recordGeometry(0, 0, w, h, false, QString());
        }
        if (saveImmediately && m_geometryStore->persistenceEnabled())
            m_geometryStore->saveNow();
    }
}

void HyprlandPipPlacement::setSocketPathOverrideForTesting(QString const& socketPath)
{
    if (m_socketPathOverride == socketPath)
        return;
    m_socketPathOverride = socketPath;
    emit hyprlandActiveChanged();
}

void HyprlandPipPlacement::setSimulateWaylandForTesting(bool simulated)
{
    if (m_simulateWaylandForTesting == simulated)
        return;
    m_simulateWaylandForTesting = simulated;
    emit hyprlandActiveChanged();
}

void HyprlandPipPlacement::setExpectedPidForTesting(qint64 pid)
{
    m_expectedPidOverride = pid;
}

}
