# RAV-60 launcher matrix: run 20261216-104839

Commit 570191c; Ravel 8902f23vk0issw758gv4smf9jjidsbfs-ravel-0.1.0; nixpkgs aa994752b268.
- nixpkgs: nixpkgs aa99475 (on Ubuntu 24.04)
- fedora: Fedora Linux 45 (Container Image)
- ubuntu: Ubuntu 24.04.5 LTS
- arch: Arch Linux

| Launcher | Distro | Package | Result | List time (500 tabs) | Checks | Notes |
|---|---|---|---|---|---|---|
| walker | nixpkgs | walker 2.17.2, elephant 2.22.0 | PASS | 66 ms | 10/10 |  |
| rofi-script | arch | rofi 2.1.2-1 | PASS | 158 ms | 10/10 |  |
| rofi-script | fedora | rofi 2.1.2-1.fc45 | PASS | 150 ms | 10/10 |  |
| rofi-script | ubuntu | rofi 1.7.5-0.1build2 | PASS | 136 ms | 10/10 |  |
| rofi-script | nixpkgs | rofi 2.1.2 | PASS | 46 ms | 10/10 |  |
| rofi-dmenu | arch | rofi 2.1.2-1 | PASS | 59 ms | 9/9 |  |
| rofi-dmenu | fedora | rofi 2.1.2-1.fc45 | PASS | 40 ms | 9/9 |  |
| rofi-dmenu | ubuntu | rofi 1.7.5-0.1build2 | PASS | 34 ms | 9/9 |  |
| rofi-dmenu | nixpkgs | rofi 2.1.2 | PASS | 33 ms | 9/9 |  |
| fuzzel | arch | fuzzel 1.15.0-5 | PASS | 58 ms | 10/10 |  |
| fuzzel | fedora | fuzzel 1.15.0-1.fc45 | PASS | 40 ms | 10/10 |  |
| fuzzel | ubuntu | fuzzel 1.9.2-1build2 | PASS | 34 ms | 10/10 |  |
| fuzzel | nixpkgs | fuzzel 1.15.0 | PASS | 32 ms | 10/10 |  |
| wofi | arch | wofi 1.5.3-1 | PASS | 58 ms | 10/10 |  |
| wofi | fedora | wofi 1.5.3-3.fc45 | PASS | 40 ms | 10/10 |  |
| wofi | ubuntu | wofi 1.4.1-1build2 | PASS | 34 ms | 10/10 |  |
| wofi | nixpkgs | wofi 1.5.3 | PASS | 32 ms | 10/10 |  |
| vicinae | nixpkgs | vicinae 0.31.0 | PASS | 32 ms | 10/10 |  |
| krunner | arch | org.kde.krunner1 over D-Bus (no Plasma) | PASS | 92 ms | 10/10 |  |
| krunner | fedora | org.kde.krunner1 over D-Bus (no Plasma) | PASS | 95 ms | 10/10 |  |
| krunner | ubuntu | org.kde.krunner1 over D-Bus (no Plasma) | PASS | 85 ms | 10/10 |  |
| krunner | nixpkgs | org.kde.krunner1 over D-Bus (no Plasma) | PASS | 12 ms | 10/10 |  |
| ulauncher | arch | - | SKIP | - | - | ulauncher isn't packaged for Arch Linux |
| ulauncher | fedora | ulauncher 5.16.3-1.fc45 | PASS | 8 ms | 10/10 |  |
| ulauncher | ubuntu | - | SKIP | - | - | ulauncher isn't packaged for Ubuntu 24.04.5 LTS |
| ulauncher | nixpkgs | ulauncher 5.16.3 | PASS | 8 ms | 10/10 |  |
| tofi | arch | - | SKIP | - | - | tofi isn't packaged for Arch Linux |
| tofi | fedora | - | SKIP | - | - | tofi isn't packaged for Fedora Linux 45 (Container Image) |
| tofi | ubuntu | tofi 0.9.1-2build2 | PASS | 33 ms | 10/10 |  |
| tofi | nixpkgs | tofi 0.9.1 | PASS | 32 ms | 10/10 |  |
| bemenu | arch | bemenu 0.6.23-1 | PASS | 59 ms | 10/10 |  |
| bemenu | fedora | bemenu 0.6.23-6.fc45 | PASS | 40 ms | 10/10 |  |
| bemenu | ubuntu | bemenu 0.6.15+dfsg-1build2 | PASS | 34 ms | 10/10 |  |
| bemenu | nixpkgs | bemenu 0.6.23 | PASS | 32 ms | 10/10 |  |
| anyrun | nixpkgs | anyrun 26.10.0 | PASS | 32 ms | 10/10 |  |

Totals: 31 PASS, 4 SKIP.

Ravel side:
- cli-speed: PASS. ravel palette list --dmenu --limit 200 with 517 tabs: median 9 ms, max 9 ms
- sandboxed-exec: PASS. palette exec of a Sandboxed tab is refused

Checks per launcher: connect, list, switch, space, hidden, clean, speed, switch-off, not-running, disconnect.

Spot VM: e2-standard-4 for 14 min, about $0.012.
