#pragma once

// RAV-59: LibWebView calls that changed between Ladybird pins, written so the shell builds against the
// current pin and the next one. Each helper names the pin it can go with; drop it once main's pin is past it.

#include <QClipboard>
#include <QGuiApplication>
#include <QString>

namespace Ravel::EngineCompat {

// Off Wayland (offscreen, X11, no dma-buf protocols) the Compositor must send CPU-shared frames. Engines up to
// 2026-12-12 also take an application-wide notice; from 2026-12-16 the notice is gone and each view's
// set_presents_from_cpu_memory(), which RavelWebViewItem sets, is all the Compositor goes by.
template<typename App>
void notifyGpuPresentationUnavailable(App& app)
{
    if constexpr (requires { app.notify_compositor_gpu_presentation_unavailable(); })
        app.notify_compositor_gpu_presentation_unavailable();
}

// Cut: engines up to 2026-12-12 hand the cut text back for the shell to put on the clipboard; from 2026-12-16 the
// page runs the cut itself and writes the clipboard through Application::insert_clipboard_item(), which
// RavelWebApplication sends to the Qt clipboard.
template<typename View>
void cutSelection(View& view)
{
    if constexpr (requires { view.cut_selection(); }) {
        view.cut_selection();
    } else {
        auto promise = view.cut_selected_text();
        promise->when_resolved([](auto const& text) {
            if (text.is_empty())
                return;
            if (auto* clipboard = QGuiApplication::clipboard())
                clipboard->setText(QString::fromUtf8(text.characters(), static_cast<qsizetype>(text.length())), QClipboard::Clipboard);
        });
    }
}

}
