#pragma once

#include <QString>

namespace Ravel {

// RAV-195: Ravel's own text is set in Inter, which few systems have installed. Ravel carries it, so
// the text looks the same everywhere. Only this process sees the font: web pages are drawn by other
// processes, with the system's fonts.
//
// Its family is named "Ravel Inter" (shell/fonts/README.md): with two fonts called "Inter", Qt takes
// some weights from the one the person installed and some from ours.

inline constexpr char const* kBundledUiFontFamily = "Ravel Inter";

// Adds the bundled Inter files to this process, once. Call it after QGuiApplication is made and
// before any text is laid out, so the first frame already has the right font. False (with one line
// on stderr) if a file can't be used.
bool loadBundledUiFont();

// The family to draw Ravel's text in for the user's [theme] font_family. Their choice wins whenever
// the system can give them that font, or one it names as a stand-in for it. A font that isn't
// there, or none set, gives the bundled Inter, not whichever font the system happens to fall back to (often a fixed-width one).
// Call loadBundledUiFont() first. The answer is the name of a real font, never "sans-serif".
QString resolveUiFontFamily(QString const& configured);

}
