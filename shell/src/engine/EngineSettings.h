#pragma once

#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <LibWebView/Settings.h>

// RAV-383: Ladybird's settings that Ravel changes and that have no setter in every engine Ravel builds with.
//
// Ladybird moved its settings to Rust on December 25, 2026 (7ccabfdcd) and dropped the C++ setters that only its own
// settings page used, among them those that keep crash reports, update checks and filter list downloads off. Both
// engines take and give the settings as the JSON of Settings.json, under the same names, so Ravel uses that. The
// `if constexpr` branches without serialized() are for engines before that change; drop them once no pin needs them.
//
// A name that the engine doesn't know is ignored, not refused. So whoever changes something here also checks what the
// engine made of it, with a getter (enforce_zero_telemetry_defaults) or in a test (test_engine_settings.cpp).
namespace Ravel::EngineSettings {

namespace Detail {

template<typename Settings>
JsonObject read(Settings const& settings)
{
    if constexpr (requires { settings.serialized(); }) {
        auto const text = settings.serialized();
        return MUST(JsonValue::from_string(text.view())).as_object();
    } else {
        return settings.serialize_json().as_object();
    }
}

template<typename Settings>
void change(Settings& settings, JsonObject const& changes)
{
    if constexpr (requires { settings.serialized(); }) {
        auto const text = changes.serialized();
        settings.apply_changes(text.bytes_as_string_view());
    } else {
        auto json = read(settings);
        Settings::apply_changes(json, changes);
        settings.replace_with_json(json, Settings::PersistChange::Yes);
    }
}

template<typename Settings>
void replace_unsaved(Settings& settings, JsonObject const& json)
{
    if constexpr (requires { settings.serialized(); }) {
        // Made for a copy of settings that another process owns: it takes them over and writes nothing. The 0 is the
        // last change of ours which that process confirmed; there are none, as Ravel never calls take_changes_for_hub().
        auto const text = json.serialized();
        settings.follow_hub(text.bytes_as_string_view(), 0);
    } else {
        settings.replace_with_json(json, Settings::PersistChange::No);
    }
}

template<typename Settings>
void use_dns_server(Settings& settings, WebView::DNSSettings const& server)
{
    if constexpr (requires { settings.set_dns_settings_of_command_line(server); })
        settings.set_dns_settings_of_command_line(server);
    else
        settings.set_dns_settings(server, /*override_by_command_line=*/true);
}

inline bool has(JsonObject const& settings, JsonObject const& members)
{
    bool has_all = true;
    members.for_each_member([&](String const& key, JsonValue const& value) {
        auto const current = settings.get(key);
        if (!current.has_value())
            has_all = false;
        else if (value.is_object() && current->is_object())
            has_all = has_all && has(current->as_object(), value.as_object());
        else
            has_all = has_all && current->equals(value);
    });
    return has_all;
}

}

// The settings as Settings.json has them.
inline JsonObject read(WebView::Settings const& settings)
{
    return Detail::read(settings);
}

// Changes the members that `changes` names, also within objects, and saves the settings, like Ladybird's own setters.
// Does nothing when they have these values already.
inline void change(WebView::Settings& settings, JsonObject const& changes)
{
    if (!Detail::has(Detail::read(settings), changes))
        Detail::change(settings, changes);
}

// Uses `json` as all of the settings, without saving them. What it leaves out goes back to Ladybird's default.
inline void replace_unsaved(WebView::Settings& settings, JsonObject const& json)
{
    Detail::replace_unsaved(settings, json);
}

// Looks names up at `server`, as --dns-server does, without saving that.
inline void use_dns_server(WebView::Settings& settings, WebView::DNSSettings const& server)
{
    Detail::use_dns_server(settings, server);
}

}
