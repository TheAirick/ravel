#include "EventLoopManagerQt.h"

#include <AK/HashMap.h>
#include <AK/Math.h>
#include <AK/Mutex.h>
#include <AK/RWLock.h>
#include <AK/RefCounted.h>
#include <AK/Singleton.h>
#include <AK/TemporaryChange.h>
#include <AK/ThreadID.h>
#include <AK/Time.h>
#include <LibCore/Event.h>
#include <LibCore/EventReceiver.h>
#include <LibCore/Notifier.h>
#include <LibCore/System.h>
#include <LibCore/ThreadEventQueue.h>

#include <QAbstractEventDispatcher>
#include <QCoreApplication>
#include <QEventLoop>
#include <QSocketNotifier>
#include <QThread>
#include <QTimer>

#include <cerrno>
#include <csignal>
#include <sys/socket.h>
#include <unistd.h>

template<>
constexpr bool AllocatedWithSystemAllocator<QEventLoop> = true;

template<>
constexpr bool AllocatedWithSystemAllocator<QSocketNotifier> = true;

template<>
constexpr bool AllocatedWithSystemAllocator<QObject> = true;

namespace Ravel {

namespace {

struct ThreadNotifierData;
thread_local OwnPtr<ThreadNotifierData> s_this_thread_data;
HashMap<AK::ThreadID, ThreadNotifierData*> s_thread_data;
RWLock s_thread_data_lock;

struct ThreadNotifierData {
    AK_ALLOC_WITH_KMALLOC;

    static ThreadNotifierData& the()
    {
        if (!s_this_thread_data) {
            s_this_thread_data = make<ThreadNotifierData>();
            RWLockLocker<RWLock::Mode::Write> locker(s_thread_data_lock);
            s_thread_data.set(AK::ThreadID::current(), s_this_thread_data.ptr());
        }
        return *s_this_thread_data;
    }

    static ThreadNotifierData* for_thread(AK::ThreadID thread_id)
    {
        RWLockLocker<RWLock::Mode::Read> locker(s_thread_data_lock);
        return s_thread_data.get(thread_id).value_or(nullptr);
    }

    ~ThreadNotifierData()
    {
        Core::ThreadEventQueue::destroy_current();
        RWLockLocker<RWLock::Mode::Write> locker(s_thread_data_lock);
        s_thread_data.remove(AK::ThreadID::current());
    }

    Mutex mutex;
    HashMap<Core::Notifier*, NonnullOwnPtr<QObject>> notifiers;
};

class ProcessEventQueueEvent final : public QEvent {
public:
    AK_ALLOC_WITH_KMALLOC;

    static QEvent::Type event_type()
    {
        static auto const type = static_cast<QEvent::Type>(QEvent::registerEventType());
        return type;
    }

    ProcessEventQueueEvent()
        : QEvent(event_type())
    {
    }
};

class SignalHandlerSet final : public RefCounted<SignalHandlerSet> {
    AK_MAKE_NONCOPYABLE(SignalHandlerSet);
    AK_MAKE_NONMOVABLE(SignalHandlerSet);

public:
    SignalHandlerSet(int signal_number, void (*handler)(int))
        : m_signal_number(signal_number)
    {
        struct sigaction action {};
        action.sa_handler = handler;
        ::sigemptyset(&action.sa_mask);
        action.sa_flags = SA_RESTART;
        m_installed = ::sigaction(signal_number, &action, &m_original_handler) == 0;
    }

    ~SignalHandlerSet()
    {
        if (m_installed)
            (void)::sigaction(m_signal_number, &m_original_handler, nullptr);
    }

    void dispatch()
    {
        TemporaryChange change(m_dispatching, true);
        for (auto& entry : m_handlers)
            entry.value(m_signal_number);

        if (!m_pending.is_empty()) {
            for (auto& entry : m_pending) {
                if (entry.value) {
                    auto result = m_handlers.set(entry.key, move(entry.value));
                    VERIFY(result == AK::HashSetResult::InsertedNewEntry);
                } else {
                    m_handlers.remove(entry.key);
                }
            }
            m_pending.clear();
        }
    }

    int add(int id, Function<void(int)>&& handler)
    {
        if (m_dispatching)
            m_pending.set(id, move(handler));
        else
            m_handlers.set(id, move(handler));
        return id;
    }

    bool remove(int handler_id)
    {
        VERIFY(handler_id != 0);
        if (m_dispatching) {
            if (m_handlers.contains(handler_id)) {
                m_pending.set(handler_id, {});
                return true;
            }
            if (auto it = m_pending.find(handler_id); it != m_pending.end()) {
                if (!it->value)
                    return false;
                it->value = nullptr;
                return true;
            }
            return false;
        }
        return m_handlers.remove(handler_id);
    }

    bool is_empty() const
    {
        if (m_dispatching) {
            for (auto const& entry : m_pending) {
                if (entry.value)
                    return false;
            }
        }
        return m_handlers.is_empty();
    }

    int signal_number() const { return m_signal_number; }

private:
    int m_signal_number { 0 };
    struct sigaction m_original_handler {};
    bool m_installed { false };
    HashMap<int, Function<void(int)>> m_handlers;
    HashMap<int, Function<void(int)>> m_pending;
    bool m_dispatching { false };
};

struct SignalRegistry {
    AK_ALLOC_WITH_KMALLOC;

    HashMap<int, NonnullRefPtr<SignalHandlerSet>> by_signal;
    int next_id { 0 };
};

Singleton<SignalRegistry> s_signal_registry;

void dispatch_unix_signal(int signal_number)
{
    auto& registry = *s_signal_registry.ptr();
    auto it = registry.by_signal.find(signal_number);
    if (it != registry.by_signal.end()) {
        auto handlers = it->value;
        handlers->dispatch();
    }
}

void fire_timer(Core::EventReceiver& receiver, u64 timer_generation)
{
    Core::TimerEvent event { timer_generation };
    receiver.dispatch_event(event);
}

void activate_notifier(Core::Notifier& notifier)
{
    Core::NotifierActivationEvent event;
    notifier.dispatch_event(event);
}

}

bool EventLoopEventTarget::event(QEvent* event)
{
    return EventLoopManagerQt::event_target_received_event({}, event);
}

EventLoopImplementationQt::EventLoopImplementationQt()
    : m_event_loop(make<QEventLoop>())
    , m_event_dispatcher(QAbstractEventDispatcher::instance())
{
    VERIFY(m_event_dispatcher);
}

EventLoopImplementationQt::~EventLoopImplementationQt() = default;

int EventLoopImplementationQt::exec()
{
    if (auto exit_code = exit_code_if_requested(); exit_code.has_value())
        return exit_code.release_value();

    if (is_main_loop())
        return QCoreApplication::exec();

    for (;;) {
        pump(PumpMode::WaitForEvents);
        if (auto exit_code = exit_code_if_requested(); exit_code.has_value())
            return exit_code.release_value();
    }
}

size_t EventLoopImplementationQt::pump(PumpMode mode)
{
    auto& queue = Core::ThreadEventQueue::current();
    auto processed = queue.process();
    // A pending Ladybird-side event (e.g. a deferred promise continuation from a fetch that
    // completed on this thread) must not be left behind a Qt wait: when the queue has work,
    // drain what is available instead of sleeping, so the loop never starves with work queued.
    auto const qt_mode = (mode == PumpMode::WaitForEvents && !queue.has_pending_events())
        ? QEventLoop::WaitForMoreEvents
        : QEventLoop::AllEvents;
    if (is_main_loop())
        QCoreApplication::processEvents(qt_mode);
    else
        m_event_loop->processEvents(qt_mode);
    processed += queue.process();
    // Anything the Qt handling itself queued gets one bounded extra pass, not an unbounded spin.
    if (queue.has_pending_events())
        processed += queue.process();
    return processed;
}

void EventLoopImplementationQt::quit(int code)
{
    request_exit(code);
    if (!is_main_loop())
        return;

    auto* application = QCoreApplication::instance();
    if (!application)
        return;

    if (QThread::currentThread() == application->thread()) {
        QCoreApplication::exit(code);
        return;
    }

    QMetaObject::invokeMethod(
        application,
        [code] { QCoreApplication::exit(code); },
        Qt::QueuedConnection);
}

void EventLoopImplementationQt::wake()
{
    // A posted Ladybird event must wake the loop regardless of which loop posted it: the
    // main loop's Qt wait otherwise sleeps past queued work with no Qt event to end it.
    if (m_event_dispatcher)
        m_event_dispatcher->wakeUp();
}

bool EventLoopImplementationQt::was_exit_requested() const
{
    if (Core::EventLoopImplementation::was_exit_requested())
        return true;
    return is_main_loop() && QCoreApplication::closingDown();
}

void EventLoopImplementationQt::set_main_loop()
{
    m_main_loop = true;
    auto& manager = static_cast<EventLoopManagerQt&>(Core::EventLoopManager::the());
    manager.install_main_loop_signal_notifier({});
}

EventLoopManagerQt::EventLoopManagerQt()
    : m_main_thread_event_target(make<EventLoopEventTarget>())
{
}

EventLoopManagerQt::~EventLoopManagerQt()
{
    delete m_signal_socket_notifier;
    m_signal_socket_notifier = nullptr;
}

NonnullOwnPtr<Core::EventLoopImplementation> EventLoopManagerQt::make_implementation()
{
    return EventLoopImplementationQt::create();
}

intptr_t EventLoopManagerQt::register_timer(Core::EventReceiver& object, AK::Duration interval, bool should_reload)
{
    auto* timer = new QTimer;
    timer->setTimerType(Qt::PreciseTimer);
    timer->setInterval(AK::clamp_to<int>(interval.to_ceiled_milliseconds()));
    timer->setSingleShot(!should_reload);
    auto weak_object = object.make_weak_ptr();
    QObject::connect(timer, &QTimer::timeout, [weak_object = move(weak_object), timer_generation = object.timer_generation()] {
        if (auto strong = weak_object.strong_ref())
            fire_timer(*strong, timer_generation);
    });
    timer->start();
    return bit_cast<intptr_t>(timer);
}

void EventLoopManagerQt::unregister_timer(intptr_t timer_id)
{
    auto* timer = bit_cast<QTimer*>(timer_id);
    delete timer;
}

void EventLoopManagerQt::register_notifier(Core::Notifier& notifier)
{
    QSocketNotifier::Type qt_type = QSocketNotifier::Read;
    switch (notifier.type()) {
    case Core::Notifier::Type::Read:
        qt_type = QSocketNotifier::Read;
        break;
    case Core::Notifier::Type::Write:
        qt_type = QSocketNotifier::Write;
        break;
    default:
        VERIFY_NOT_REACHED();
    }

    auto socket_notifier = make<QSocketNotifier>(notifier.fd(), qt_type);
    QObject::connect(socket_notifier.ptr(), &QSocketNotifier::activated, [weak_notifier = notifier.make_weak_ptr()] {
        if (auto strong = weak_notifier.strong_ref())
            activate_notifier(static_cast<Core::Notifier&>(*strong));
    });

    {
        auto& data = ThreadNotifierData::the();
        MutexLocker locker(data.mutex);
        data.notifiers.set(&notifier, move(socket_notifier));
    }
    notifier.set_owner_thread(AK::ThreadID::current());
}

void EventLoopManagerQt::unregister_notifier(Core::Notifier& notifier)
{
    auto* data = ThreadNotifierData::for_thread(notifier.owner_thread());
    if (!data)
        return;

    MutexLocker locker(data->mutex);
    auto removed = data->notifiers.take(&notifier);
    if (!removed.has_value())
        return;

    auto qt_notifier = removed.release_value();
    if (QThread::currentThread() != qt_notifier->thread()) {
        auto* raw_ptr = qt_notifier.ptr();
        QMetaObject::invokeMethod(
            raw_ptr,
            [qt_notifier = move(qt_notifier)] { },
            Qt::QueuedConnection);
    }
}

void EventLoopManagerQt::did_post_event()
{
    QCoreApplication::postEvent(m_main_thread_event_target.ptr(), new ProcessEventQueueEvent());
}

bool EventLoopManagerQt::event_target_received_event(Badge<EventLoopEventTarget>, QEvent* event)
{
    if (event->type() == ProcessEventQueueEvent::event_type()) {
        Core::ThreadEventQueue::current().process();
        return true;
    }
    return false;
}

void EventLoopManagerQt::handle_signal(int signal_number)
{
    int const saved = errno;
    auto& manager = static_cast<EventLoopManagerQt&>(Core::EventLoopManager::the());
    if (manager.m_signal_sockets[1].is_valid()) {
        [[maybe_unused]] auto written = ::write(manager.m_signal_sockets[1].native(), &signal_number, sizeof(signal_number));
    }
    errno = saved;
}

int EventLoopManagerQt::register_signal(int signal_number, Function<void(int)> handler)
{
    VERIFY(signal_number != 0);
    auto& registry = *s_signal_registry.ptr();
    int const id = ++registry.next_id;
    auto it = registry.by_signal.find(signal_number);
    if (it == registry.by_signal.end()) {
        auto set = adopt_ref(*new SignalHandlerSet(signal_number, EventLoopManagerQt::handle_signal));
        set->add(id, move(handler));
        registry.by_signal.set(signal_number, move(set));
        return id;
    }
    return it->value->add(id, move(handler));
}

void EventLoopManagerQt::unregister_signal(int handler_id)
{
    VERIFY(handler_id != 0);
    auto& registry = *s_signal_registry.ptr();
    int signal_to_remove = 0;
    for (auto& entry : registry.by_signal) {
        if (entry.value->remove(handler_id)) {
            if (entry.value->is_empty())
                signal_to_remove = entry.value->signal_number();
            break;
        }
    }
    if (signal_to_remove != 0)
        registry.by_signal.remove(signal_to_remove);
}

void EventLoopManagerQt::install_main_loop_signal_notifier(Badge<EventLoopImplementationQt>)
{
    if (m_signal_socket_notifier)
        return;

    m_signal_sockets = MUST(Core::System::socketpair(AF_LOCAL, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    m_signal_socket_notifier = new QSocketNotifier(static_cast<qintptr>(m_signal_sockets[0].native()), QSocketNotifier::Read);
    QObject::connect(m_signal_socket_notifier, &QSocketNotifier::activated, [this] {
        int signal_number = 0;
        ssize_t nread = 0;
        do {
            errno = 0;
            nread = ::read(m_signal_sockets[0].native(), &signal_number, sizeof(signal_number));
            if (nread >= 0)
                break;
        } while (errno == EINTR);
        if (nread == static_cast<ssize_t>(sizeof(signal_number)))
            dispatch_unix_signal(signal_number);
    });
    m_signal_socket_notifier->setEnabled(true);
}

}
