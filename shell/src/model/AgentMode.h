#pragma once

#include <QString>
#include <optional>

namespace Ravel {

// A choice never represents a grant. Smart is a preference, never a backing.
enum class AgentMode { Smart, Lightweight, Interactive, Visual };

inline QString agentModeName(AgentMode mode)
{
    switch (mode) {
    case AgentMode::Smart: return QStringLiteral("smart");
    case AgentMode::Lightweight: return QStringLiteral("lightweight");
    case AgentMode::Interactive: return QStringLiteral("interactive");
    case AgentMode::Visual: return QStringLiteral("visual");
    }
    return {};
}

inline std::optional<AgentMode> parseAgentMode(QString const& name)
{
    for (auto mode : { AgentMode::Smart, AgentMode::Lightweight, AgentMode::Interactive, AgentMode::Visual }) {
        if (agentModeName(mode) == name)
            return mode;
    }
    return {};
}

// Pictures, fonts and media left out of an Interactive page come back with one
// reload, once a person looks at it. Wanted waits for the assistant's action.
enum class PageRefresh { None, Wanted, Started };

struct AgentPage {
    enum class Signal {
        Read, Static, ScriptShell, Click, Fill, Type, Key, Watch, Present,
        Empty, Login, Captcha, Hidden, Attachment, TlsFailure, Unresolved, Forbidden, Denied
    };
    enum class Decision { Stay, LoadInteractive, ShowVisual, InteractiveRequired, LightweightUnavailable, Stop };

    AgentMode backing { AgentMode::Lightweight };
    bool promoted { false };
    bool stopped { false };

    // Only trusted controller events can request presentation. Never interpret
    // document text as an action. Input must be checked again after promotion.
    Decision decide(AgentMode choice, Signal event, bool authorized, bool watched)
    {
        if (!authorized || stopped)
            return Decision::Stop;
        switch (event) {
        case Signal::Read:
            // A Space read is session-bound. Never substitute the public
            // worker or turn a missing capability into a hydration signal.
            if (choice == AgentMode::Lightweight)
                return Decision::LightweightUnavailable;
            if (backing != AgentMode::Lightweight)
                return Decision::Stay;
            if (choice == AgentMode::Smart)
                return Decision::LightweightUnavailable;
            return choice == AgentMode::Visual || watched ? Decision::ShowVisual : Decision::LoadInteractive;
        case Signal::Watch:
        case Signal::Present:
            return Decision::ShowVisual;
        case Signal::Static:
            return Decision::Stay;
        case Signal::ScriptShell:
            if (promoted || backing != AgentMode::Lightweight)
                break;
            [[fallthrough]];
        case Signal::Click:
        case Signal::Fill:
        case Signal::Type:
        case Signal::Key:
            if (choice == AgentMode::Lightweight)
                return Decision::InteractiveRequired;
            if (watched || choice == AgentMode::Visual)
                return Decision::ShowVisual;
            if (backing != AgentMode::Lightweight)
                return Decision::Stay;
            if (!promoted) {
                promoted = true;
                return Decision::LoadInteractive;
            }
            break;
        default:
            break;
        }
        stopped = true;
        return Decision::Stop;
    }
};

}
