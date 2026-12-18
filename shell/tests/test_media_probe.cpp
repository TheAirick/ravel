#include "media/MediaProbeScript.h"

#include <QCoreApplication>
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
    %1
    %2
})();
)JS")
                               .arg(Ravel::media_filter_helpers_js(), testBody);
    return engine.evaluate(script);
}

void test_light_dom_video_skips_star_walk()
{
    QJSEngine engine;
    auto const res = eval_case(engine, QStringLiteral(R"JS(
        const lightVideo = { id: 'main-video', tagName: 'VIDEO' };
        const shadowVideo = { id: 'shadow-video', tagName: 'VIDEO' };
        const shadowRoot = makeRoot('shadow1', [shadowVideo], [shadowVideo], counters);
        const shadowHost = { tagName: 'YTD-COMPONENT', shadowRoot };
        document = makeRoot('doc', [lightVideo], [lightVideo, shadowHost], counters);

        const found = __ravelCollectMedia('video, audio', 64);
        return {
            ids: found.map(e => e.id).join(','),
            starWalks: counters.starWalks,
        };
    )JS"));
    check(!res.isError(), "light-DOM video script evaluated without error", res.toString());
    check(res.property(QStringLiteral("ids")).toString() == QStringLiteral("main-video"),
        "light-DOM video is returned",
        res.property(QStringLiteral("ids")).toString());
    check(res.property(QStringLiteral("starWalks")).toInt() == 0,
        "light-DOM video early-outs and skips document.querySelectorAll('*')",
        QStringLiteral("starWalks=%1").arg(res.property(QStringLiteral("starWalks")).toInt()));
}

void test_light_dom_audio_skips_star_walk()
{
    QJSEngine engine;
    auto const res = eval_case(engine, QStringLiteral(R"JS(
        const lightAudio = { id: 'podcast-audio', tagName: 'AUDIO' };
        document = makeRoot('doc', [lightAudio], [lightAudio], counters);

        const found = __ravelCollectMedia('video, audio', 64);
        return {
            ids: found.map(e => e.id).join(','),
            starWalks: counters.starWalks,
        };
    )JS"));
    check(!res.isError(), "light-DOM audio script evaluated without error", res.toString());
    check(res.property(QStringLiteral("ids")).toString() == QStringLiteral("podcast-audio"),
        "light-DOM audio is returned");
    check(res.property(QStringLiteral("starWalks")).toInt() == 0,
        "light-DOM audio early-outs and skips document.querySelectorAll('*')",
        QStringLiteral("starWalks=%1").arg(res.property(QStringLiteral("starWalks")).toInt()));
}

void test_shadow_dom_depth1_found_when_no_light_dom_media()
{
    QJSEngine engine;
    auto const res = eval_case(engine, QStringLiteral(R"JS(
        const shadowVideo = { id: 'shadow-v1', tagName: 'VIDEO' };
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
        const deepAudio = { id: 'deep-a2', tagName: 'AUDIO' };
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
            { id: 'v1', tagName: 'VIDEO' },
            { id: 'v2', tagName: 'VIDEO' },
            { id: 'v3', tagName: 'VIDEO' },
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

    test_light_dom_video_skips_star_walk();
    test_light_dom_audio_skips_star_walk();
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
