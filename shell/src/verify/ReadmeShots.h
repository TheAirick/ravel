#pragma once

#include <QString>

class QQmlApplicationEngine;

namespace Ravel {

// RAV-139: --readme-shots <dir>. Not a gate: it stages a tasteful demo profile in the --verify-*
// sandbox (Spaces Personal, Work and Reading with their colours, Essentials with a stack, Pinned
// tabs, a folder and Today tabs), loads real public pages, and saves raw window grabs (with the
// window's alpha, so the glass can sit on a wallpaper later) plus manifest.json to <dir>.
// scripts/readme-shots.sh runs it offscreen at 2x and composites the README images from them.
// Window buttons are hidden and Automation stays off, so no AI chrome shows.
// $RAVEL_README_SHOTS_ONLY (comma list of shot names) limits which shots are taken;
// $RAVEL_README_SHOTS_OFFLINE=1 uses styled local pages instead of live sites (pipeline checks only).
// $RAVEL_README_SHOTS_GLASS sets the glass opacity used in the shots (default: Ravel's own).
void runReadmeShots(QQmlApplicationEngine& engine, QString const& outDir);

}
