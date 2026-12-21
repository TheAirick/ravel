#pragma once

#include <QByteArray>
#include <QString>

#include <atomic>
#include <cstdint>
#include <thread>

class QQmlApplicationEngine;

namespace Ravel {

// RAV-48 step 3: a tiny loopback HTTP server for --verify-resume. It runs on its own thread, so
// pages keep loading while the GUI thread waits. Routes: /resume-start, /resume-page (video,
// textarea, select, password, 6000 px tall), /resume-video.webm (100 s VP8, byte ranges),
// /resume-wake + /resume-wake.webm (RAV-30: a 640x360 video with sound on),
// /resume-plain, /resume-post-form + POST /resume-post-result (GET serves a page too, and isn't
// counted), /resume-drop (a file input), /resume-busy (a page that can block its own thread).
// fixtureAvailable() is false in builds without the fixture video (tests off).
class ResumeFixtureServer {
public:
    ResumeFixtureServer();
    ~ResumeFixtureServer();
    ResumeFixtureServer(ResumeFixtureServer const&) = delete;
    ResumeFixtureServer& operator=(ResumeFixtureServer const&) = delete;

    bool start(uint32_t bindHostOrder);
    void stop();
    uint16_t port() const { return m_port; }
    QString baseUrl() const;
    int postCount() const { return m_posts.load(); }
    int watchHitCount() const { return m_watchHits.load(); }
    static bool fixtureAvailable();

private:
    void runLoop();
    void handleClient(int fd);

    QByteArray m_video;
    QByteArray m_wakeVideo;
    uint32_t m_host { 0 };
    int m_listenFd { -1 };
    uint16_t m_port { 0 };
    std::atomic<bool> m_stop { false };
    std::atomic<int> m_posts { 0 };
    std::atomic<int> m_watchHits { 0 };
    std::thread m_thread;
};

// --verify-resume: smart resume end to end on local fixture pages. `baseA`, `baseB` and `baseC`
// are three loopback sites (their own renderers). Runs the restart check in two child shells.
void runSmartResumeVerify(QQmlApplicationEngine& engine, ResumeFixtureServer const& serverA, QString const& baseB, QString const& baseC);

// --verify-media-wake (RAV-161): YouTube-like fixture (autoplays, reads ?t=, pauses if seeked
// during its first second) across frozen, discarded-playing, and discarded-paused tab wakes.
void runMediaWakeVerify(QQmlApplicationEngine& engine, ResumeFixtureServer const& serverA, QString const& baseB);

// --verify-resume-restart=save|load: the two child shells of --verify-resume. They run with
// session persistence on, so they refuse to start unless every XDG directory is inside the
// throwaway directory named by RAVEL_VERIFY_RESUME_SANDBOX.
bool smartResumeRestartSandboxOk(QString* why);
void runSmartResumeRestartPhase(QQmlApplicationEngine& engine, QString const& phase, QString const& fixtureBase);

// --verify-resume-live=<url>: the same unload and restore on a real video page (needs network).
void runSmartResumeLive(QQmlApplicationEngine& engine, QString const& url, double seconds);

}
