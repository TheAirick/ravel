# RAV-56 screenshots

Headless (`QT_QPA_PLATFORM=offscreen`) captures from `ravel-shell --verify-crash`. Set
`RAVEL_CRASH_SHOT_DIR` to get the crash and hang shots, `RAVEL_POPOVER_SHOT_DIR` for the dark-mode
popovers. The offscreen software renderer draws card shadows as a flat slab (SoftShadow's software
fallback); on a GPU they are the usual soft shadow.

## Crash card and hang notice (bugs 2 and 5)

| | Light | Dark |
|---|---|---|
| A page's renderer crashed | `crash-card-light.png` | `crash-card-dark.png` |
| A page ended for its memory use | `crash-card-memory-light.png` | `crash-card-memory-dark.png` |
| A visible page stopped answering for 8 s | `hang-notice-light.png` | `hang-notice-dark.png` |

The crash card covers the dead page (there is nothing to read behind it). The hang notice leaves
the frozen page visible behind a light scrim, since its last frame is still useful.

## Dark-mode popovers (bug 8)

`dark-*-before.png` were taken before `Theme.darkMode` became `Theme.dark`, `dark-*-after.png`
after, all in dark mode over a bright page. Before the fix every dark-mode branch silently used
the light-mode value. After it, the command palette, find bar and history popover use their
slightly lower dark-mode opacity (0.82–0.86 instead of 0.90–0.92); behind the frosted backdrop
they stay solid and readable, so their values were kept as designed. The onboarding scrim gets
its intended darker dark-mode value (0.48 instead of 0.28), which sets the wizard off the page
better.
