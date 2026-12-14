#pragma once

#include "importer/ImportTypes.h"

#include <QDeadlineTimer>
#include <QString>
#include <QStringList>

namespace Ravel {

// Pure, thread-safe Chromium Preferences pinned_tabs extractor (§1.4).
// Reads only pinned_tabs[*].url; ignores every other preference key.
QStringList parseChromiumPinnedTabsPref(
    QString const& preferencesPath,
    ImportCounts* counts = nullptr,
    ImportProbeHook const& probeHook = {});

// Pure, thread-safe Chromium/Ardia/Helium/Brave/Chrome/Vivaldi/Edge/Thorium Bookmarks JSON parser (§1.7).
ImportTree parseChromiumBookmarks(
    ImportProfile const& profile,
    CancelToken const& cancel = {},
    QDeadlineTimer deadline = QDeadlineTimer(ImportLimits::kParseDeadlineMs),
    ImportProbeHook const& probeHook = {});

// Pure, thread-safe Firefox/Zen/Floorp/LibreWolf/Waterfox places.sqlite parser (§1.6).
// Snapshots places.sqlite (+ optional -wal) into a private QTemporaryDir first;
// never opens or locks the source database.
ImportTree parseFirefoxPlaces(
    ImportProfile const& profile,
    ImportEnv const& env,
    CancelToken const& cancel = {},
    QDeadlineTimer deadline = QDeadlineTimer(ImportLimits::kParseDeadlineMs),
    ImportProbeHook const& probeHook = {});

// Pure, thread-safe Netscape bookmarks.html parser (§1.8).
// Hand-written tokenizer; decodes HTML entities before URL validation; never invokes any HTML engine.
ImportTree parseNetscapeHtml(
    QString const& filePath,
    CancelToken const& cancel = {},
    QDeadlineTimer deadline = QDeadlineTimer(ImportLimits::kParseDeadlineMs),
    ImportProbeHook const& probeHook = {});

// Pure, thread-safe native Ardia GPUI session.json parser (RAV-46).
// Extracts Essentials (pin.as == "tile"), Pinned Folders & Pinned Tabs, and Open/Last-Window Tabs
// for the selected profileId, strictly read-only, bounded 32 MiB, FIFO/symlink safe.
ImportTree parseArdiaSession(
    ImportProfile const& profile,
    CancelToken const& cancel = {},
    QDeadlineTimer deadline = QDeadlineTimer(ImportLimits::kParseDeadlineMs),
    ImportProbeHook const& probeHook = {});

} // namespace Ravel
