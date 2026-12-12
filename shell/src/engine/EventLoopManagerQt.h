#pragma once

#include <AK/Array.h>
#include <AK/Badge.h>
#include <AK/Function.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/kmalloc.h>
#include <LibCore/EventLoopImplementation.h>
#include <LibCore/Handle.h>

#include <QEvent>
#include <QObject>

class QAbstractEventDispatcher;
class QEventLoop;
class QSocketNotifier;

namespace Ravel {

class EventLoopImplementationQt;

class EventLoopEventTarget final : public QObject {
    Q_OBJECT

public:
    AK_ALLOC_WITH_KMALLOC;

    bool event(QEvent* event) override;
};

class EventLoopManagerQt final : public Core::EventLoopManager {
public:
    AK_ALLOC_WITH_KMALLOC;

    EventLoopManagerQt();
    ~EventLoopManagerQt() override;

    NonnullOwnPtr<Core::EventLoopImplementation> make_implementation() override;

    intptr_t register_timer(Core::EventReceiver&, AK::Duration interval, bool should_reload) override;
    void unregister_timer(intptr_t timer_id) override;

    void register_notifier(Core::Notifier&) override;
    void unregister_notifier(Core::Notifier&) override;

    void did_post_event() override;
    static bool event_target_received_event(Badge<EventLoopEventTarget>, QEvent* event);

    int register_signal(int signal_number, Function<void(int)> handler) override;
    void unregister_signal(int handler_id) override;

    void install_main_loop_signal_notifier(Badge<EventLoopImplementationQt>);

private:
    static void handle_signal(int signal_number);

    NonnullOwnPtr<EventLoopEventTarget> m_main_thread_event_target;
    QSocketNotifier* m_signal_socket_notifier { nullptr };
    Array<Core::SocketHandle, 2> m_signal_sockets;
};

class EventLoopImplementationQt final : public Core::EventLoopImplementation {
public:
    static NonnullOwnPtr<EventLoopImplementationQt> create()
    {
        return adopt_own(*new EventLoopImplementationQt);
    }

    ~EventLoopImplementationQt() override;

    int exec() override;
    size_t pump(PumpMode mode) override;
    void quit(int code) override;
    void wake() override;
    bool was_exit_requested() const override;

    void set_main_loop();

private:
    friend class EventLoopManagerQt;

    EventLoopImplementationQt();
    bool is_main_loop() const { return m_main_loop; }

    NonnullOwnPtr<QEventLoop> m_event_loop;
    QAbstractEventDispatcher* m_event_dispatcher { nullptr };
    bool m_main_loop { false };
};

}
