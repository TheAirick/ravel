#pragma once

#include <optional>

class QGuiApplication;

namespace Ravel {

// RAV-201: developer-only ways to look at, measure and check the welcome ribbon by itself. They read
// and write nothing of the user's, start no web engine, and are not listed in --help.
//   --ribbon-test                 a window to step through it by hand
//   --ribbon-bench[=WxH,WxH]      times it without showing a window (needs OpenGL)
//   --ribbon-shots=DIR[,WxH[,scale]]  saves the pictures that are compared with the mockup
//   --verify-ribbon               the automated check
std::optional<int> runRibbonTestScreen(QGuiApplication& app, int argc, char** argv);

}
