#include "config/RavelConfig.h"
#include "model/TabManager.h"
#include "media/MprisService.h"
#include "media/MediaSeconds.h"
#include <limits>
#include "media/MediaController.h"
#include "media/MediaProbeScript.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QImage>
#include <QJSEngine>
#include <QJSValue>
#include <QString>

#include <iostream>

namespace {

int g_failed = 0;

void check(bool condition, char const* name, QString const& detail = {})
{
    if (condition) {
        std::cout << "PASS " << name << '\n';
        return;
    }
    ++g_failed;
    std::cerr << "FAIL " << name;
    if (!detail.isEmpty())
        std::cerr << " (" << detail.toStdString() << ')';
    std::cerr << '\n';
}

QJSValue eval_case(QJSEngine& engine, QString const& testBody)
{
    QString const script = QStringLiteral(R"JS(
(() => {
    const makeRoot = (name, mediaList, allList, counters) => ({
        querySelectorAll(sel) {
            counters.calls.push(name + ':' + sel);
            if (sel === '*') {
                counters.starWalks += 1;
                return allList;
            }
            const tags = sel.split(',').map(s => s.trim().toUpperCase());
            return mediaList.filter(el => tags.includes(el.tagName));
        }
    });
    const counters = { starWalks: 0, calls: [] };
    let document = null;
    const window = {};
    %1
    %2
})();
)JS")
                               .arg(Ravel::media_filter_helpers_js(), testBody);
    return engine.evaluate(script);
}

void test_playing_light_dom_video_skips_star_walk()
{
    QJSEngine engine;
    auto const res = eval_case(engine, QStringLiteral(R"JS(
        const lightVideo = { id: 'main-video', tagName: 'VIDEO', paused: false, ended: false, muted: false, volume: 1 };
        const shadowHost = { tagName: 'YTD-COMPONENT', shadowRoot: makeRoot('shadow1', [], [], counters) };
        document = makeRoot('doc', [lightVideo], [lightVideo, shadowHost], counters);

        const found = __ravelCollectMedia('video, audio', 64);
        return {
            ids: found.map(e => e.id).join(','),
            starWalks: counters.starWalks,
        };
    )JS"));
    check(!res.isError(), "playing light-DOM video script evaluated without error", res.toString());
    check(res.property(QStringLiteral("ids")).toString() == QStringLiteral("main-video"),
        "playing light-DOM video is returned",
        res.property(QStringLiteral("ids")).toString());
    check(res.property(QStringLiteral("starWalks")).toInt() == 0,
        "playing light-DOM video early-outs and skips document.querySelectorAll('*')",
        QStringLiteral("starWalks=%1").arg(res.property(QStringLiteral("starWalks")).toInt()));
}

void test_playing_light_dom_audio_skips_star_walk()
{
    QJSEngine engine;
    auto const res = eval_case(engine, QStringLiteral(R"JS(
        const lightAudio = { id: 'podcast-audio', tagName: 'AUDIO', paused: false, ended: false, muted: false, volume: 1 };
        document = makeRoot('doc', [lightAudio], [lightAudio], counters);

        const found = __ravelCollectMedia('video, audio', 64);
        return {
            ids: found.map(e => e.id).join(','),
            starWalks: counters.starWalks,
        };
    )JS"));
    check(!res.isError(), "playing light-DOM audio script evaluated without error", res.toString());
    check(res.property(QStringLiteral("ids")).toString() == QStringLiteral("podcast-audio"),
        "playing light-DOM audio is returned");
    check(res.property(QStringLiteral("starWalks")).toInt() == 0,
        "playing light-DOM audio early-outs and skips document.querySelectorAll('*')",
        QStringLiteral("starWalks=%1").arg(res.property(QStringLiteral("starWalks")).toInt()));
}

void test_probed_and_pip_light_dom_media_skip_star_walk()
{
    QJSEngine engine;
    auto const res = eval_case(engine, QStringLiteral(R"JS(
        // A paused light-DOM video that is already the probed media (e.g. user paused YouTube) still early-outs.
        const probedVideo = { id: 'probed-v', tagName: 'VIDEO', paused: true, ended: false, isConnected: true };
        window.__ravelProbedMedia = { deref: () => probedVideo };
        document = makeRoot('doc', [probedVideo], [probedVideo], counters);
        const foundProbed = __ravelCollectMedia('video, audio', 64);
        const walksAfterProbed = counters.starWalks;

        // A paused, muted PiP-tagged light-DOM video also early-outs.
        window.__ravelProbedMedia = null;
        const pipVideo = {
            id: 'pip-v',
            tagName: 'VIDEO',
            paused: true,
            ended: false,
            muted: true,
            getAttribute: (k) => (k === 'data-ravel-pip-video' ? '1' : null),
        };
        document = makeRoot('doc2', [pipVideo], [pipVideo], counters);
        const foundPip = __ravelCollectMedia('video, audio', 64);
        return {
            probedIds: foundProbed.map(e => e.id).join(','),
            walksAfterProbed,
            pipIds: foundPip.map(e => e.id).join(','),
            totalWalks: counters.starWalks,
        };
    )JS"));
    check(!res.isError(), "probed/PiP light-DOM script evaluated without error", res.toString());
    check(res.property(QStringLiteral("probedIds")).toString() == QStringLiteral("probed-v")
            && res.property(QStringLiteral("walksAfterProbed")).toInt() == 0,
        "currently probed paused light-DOM video early-outs with 0 star walks");
    check(res.property(QStringLiteral("pipIds")).toString() == QStringLiteral("pip-v")
            && res.property(QStringLiteral("totalWalks")).toInt() == 0,
        "PiP-tagged light-DOM video early-outs with 0 star walks");
}

void test_paused_light_dom_decoy_does_not_hide_playing_shadow_video()
{
    QJSEngine engine;
    auto const res = eval_case(engine, QStringLiteral(R"JS(
        const decoyAudio = { id: 'decoy-audio', tagName: 'AUDIO', paused: true, ended: false, muted: false, volume: 1 };
        const shadowVideo = { id: 'shadow-player', tagName: 'VIDEO', paused: false, ended: false, muted: false, volume: 1 };
        const shadowRoot = makeRoot('shadow1', [shadowVideo], [shadowVideo], counters);
        const host = { tagName: 'SHREDDIT-PLAYER', shadowRoot };
        document = makeRoot('doc', [decoyAudio], [decoyAudio, host], counters);

        const found = __ravelCollectMedia('video, audio', 64);
        return {
            ids: found.map(e => e.id).join(','),
            starWalks: counters.starWalks,
        };
    )JS"));
    check(!res.isError(), "paused decoy + playing shadow video script evaluated without error", res.toString());
    check(res.property(QStringLiteral("ids")).toString() == QStringLiteral("decoy-audio,shadow-player"),
        "paused light-DOM decoy does not hide playing shadow-DOM video (both returned)",
        res.property(QStringLiteral("ids")).toString());
    check(res.property(QStringLiteral("starWalks")).toInt() > 0,
        "paused light-DOM decoy falls through to shadow-DOM walk");
}

void test_muted_light_dom_ad_does_not_hide_pip_shadow_video()
{
    QJSEngine engine;
    auto const res = eval_case(engine, QStringLiteral(R"JS(
        const adVideo = { id: 'muted-ad', tagName: 'VIDEO', paused: false, ended: false, muted: true, volume: 0 };
        const pipShadowVideo = {
            id: 'pip-shadow-video',
            tagName: 'VIDEO',
            paused: true,
            ended: false,
            getAttribute: (k) => (k === 'data-ravel-pip-video' ? '1' : null),
        };
        const shadowRoot = makeRoot('shadow1', [pipShadowVideo], [pipShadowVideo], counters);
        const host = { tagName: 'MUX-PLAYER', shadowRoot };
        document = makeRoot('doc', [adVideo], [adVideo, host], counters);

        const found = __ravelCollectMedia('video', 64);
        return {
            ids: found.map(e => e.id).join(','),
            starWalks: counters.starWalks,
        };
    )JS"));
    check(!res.isError(), "muted light-DOM ad + PiP shadow video script evaluated without error", res.toString());
    check(res.property(QStringLiteral("ids")).toString() == QStringLiteral("muted-ad,pip-shadow-video"),
        "muted light-DOM ad does not hide PiP-tagged shadow-DOM video (both returned)",
        res.property(QStringLiteral("ids")).toString());
    check(res.property(QStringLiteral("starWalks")).toInt() > 0,
        "muted light-DOM ad falls through to shadow-DOM walk");
}

void test_shadow_dom_depth1_found_when_no_light_dom_media()
{
    QJSEngine engine;
    auto const res = eval_case(engine, QStringLiteral(R"JS(
        const shadowVideo = { id: 'shadow-v1', tagName: 'VIDEO', paused: false, ended: false };
        const shadowRoot = makeRoot('shadow1', [shadowVideo], [shadowVideo], counters);
        const host = { tagName: 'CUSTOM-PLAYER', shadowRoot };
        document = makeRoot('doc', [], [host], counters);

        const found = __ravelCollectMedia('video, audio', 64);
        return {
            ids: found.map(e => e.id).join(','),
            starWalks: counters.starWalks,
        };
    )JS"));
    check(!res.isError(), "depth-1 shadow DOM script evaluated without error", res.toString());
    check(res.property(QStringLiteral("ids")).toString() == QStringLiteral("shadow-v1"),
        "depth-1 shadow-DOM video is found when light DOM has no media",
        res.property(QStringLiteral("ids")).toString());
}

void test_shadow_dom_depth2_found_and_no_depth2_star_walk()
{
    QJSEngine engine;
    auto const res = eval_case(engine, QStringLiteral(R"JS(
        const deepAudio = { id: 'deep-a2', tagName: 'AUDIO', paused: false, ended: false };
        const shadow2 = makeRoot('shadow2', [deepAudio], [deepAudio], counters);
        const innerHost = { tagName: 'INNER-HOST', shadowRoot: shadow2 };
        const shadow1 = makeRoot('shadow1', [], [innerHost], counters);
        const outerHost = { tagName: 'OUTER-HOST', shadowRoot: shadow1 };
        document = makeRoot('doc', [], [outerHost], counters);

        const found = __ravelCollectMedia('video, audio', 64);
        return {
            ids: found.map(e => e.id).join(','),
            hasShadow2Star: counters.calls.includes('shadow2:*'),
        };
    )JS"));
    check(!res.isError(), "depth-2 shadow DOM script evaluated without error", res.toString());
    check(res.property(QStringLiteral("ids")).toString() == QStringLiteral("deep-a2"),
        "depth-2 nested shadow-DOM audio is found when light DOM and depth-1 have no media",
        res.property(QStringLiteral("ids")).toString());
    check(!res.property(QStringLiteral("hasShadow2Star")).toBool(),
        "depth-2 shadow root does not wastefully run querySelectorAll('*')");
}

void test_max_count_and_empty_document()
{
    QJSEngine engine;
    auto const res = eval_case(engine, QStringLiteral(R"JS(
        const vids = [
            { id: 'v1', tagName: 'VIDEO', paused: false, ended: false },
            { id: 'v2', tagName: 'VIDEO', paused: true, ended: false },
            { id: 'v3', tagName: 'VIDEO', paused: true, ended: false },
        ];
        document = makeRoot('doc', vids, vids, counters);
        const capped = __ravelCollectMedia('video, audio', 2);

        document = makeRoot('empty', [], [], counters);
        const none = __ravelCollectMedia('video, audio', 64);
        return {
            cappedIds: capped.map(e => e.id).join(','),
            noneLen: none.length,
        };
    )JS"));
    check(!res.isError(), "maxCount/empty script evaluated without error", res.toString());
    check(res.property(QStringLiteral("cappedIds")).toString() == QStringLiteral("v1,v2"),
        "maxCount caps returned elements in light DOM");
    check(res.property(QStringLiteral("noneLen")).toInt() == 0,
        "empty document returns 0 elements cleanly");
}

}

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);

    auto normalized = [](QString const& url) {
        return Ravel::MediaController::normalizeArtworkUrl(url, QStringLiteral("https://www.youtube.com/watch?v=12345678901"));
    };
    for (auto* denied : { "file:///etc/hosts", "http://127.0.0.1/art", "http://169.254.169.254/art",
             "https://user:pass@example.test/art", "https://cdn.example.test/art.png", "qrc:/icon", "javascript:alert(1)",
             "relative.png", "data:image/svg+xml;base64,PHN2Zy8+", "data:image/png;base64,iVBORw0KGgo=" })
        check(normalized(QString::fromLatin1(denied)).isEmpty(), denied);
    auto png = [](int width) {
        QImage image(width, 512, QImage::Format_ARGB32);
        image.fill(Qt::green);
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(bytes.toBase64());
    };
    auto const valid = png(512);
    check(normalized(valid) == valid && normalized(png(513)).isEmpty()
            && normalized(valid + QString(350000, QLatin1Char('A'))).isEmpty(), "PNG artwork dimensions and byte cap");

    {
        Ravel::RavelConfig config(false);
        Ravel::TabManager tabs;
        tabs.setConfigForTesting(&config);
        int const id = tabs.createTab(QStringLiteral("https://media.test/song"));
        Ravel::MediaController media;
        media.setConfigForTesting(&config);
        media.setTabManager(&tabs);
        Ravel::MprisService service;
        service.setConfigForTesting(&config);
        service.setMediaController(&media);
        QString const label = QStringLiteral("track\nartist\t") + QString(500, 'x');
        QVariantMap state {
            { "title", label }, { "artist", label }, { "canSeek", false }, { "isPlaying", true },
            { "playedMs", Ravel::MediaController::kMinPlayedMs }, { "durationSec", 1e100 }, { "positionSec", 1e100 }
        };
        media.setMediaStateForTesting(id, state);
        auto const meta = service.metadata();
        constexpr qlonglong year = 31'536'000'000'000LL;
        check(meta.value("mpris:length").toLongLong() == year && service.positionMicroseconds() == year
                && !Ravel::boundedMediaSeconds(std::numeric_limits<double>::infinity())
                && !Ravel::boundedMediaSeconds(std::numeric_limits<double>::quiet_NaN()), "MPRIS bounded times");
        auto const title = meta.value("xesam:title").toString();
        check(!title.isEmpty() && title.size() <= 256 && title == title.simplified()
                && meta.value("xesam:artist").toStringList() == QStringList { title }, "MPRIS single-line metadata");
        state["positionSec"] = 10.0;
        media.setMediaStateForTesting(id, state);
        service.handleSeek(1000000);
        check(!service.canSeek() && service.positionMicroseconds() == 10000000, "MPRIS ignores unsupported Seek");
        service.handleSetPosition(service.currentTrackIdPath(), 5000000);
        check(service.positionMicroseconds() == 10000000, "MPRIS ignores unsupported SetPosition");
    }

    test_playing_light_dom_video_skips_star_walk();
    test_playing_light_dom_audio_skips_star_walk();
    test_probed_and_pip_light_dom_media_skip_star_walk();
    test_paused_light_dom_decoy_does_not_hide_playing_shadow_video();
    test_muted_light_dom_ad_does_not_hide_pip_shadow_video();
    test_shadow_dom_depth1_found_when_no_light_dom_media();
    test_shadow_dom_depth2_found_and_no_depth2_star_walk();
    test_max_count_and_empty_document();

    if (g_failed != 0) {
        std::cerr << "ravel-media-probe-tests: FAILED (" << g_failed << " check(s) failed)\n";
        return 1;
    }
    std::cout << "ravel-media-probe-tests: PASS\n";
    return 0;
}
