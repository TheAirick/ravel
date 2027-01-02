# Launcher recipes

Use your own Linux launcher to search and switch Ravel's tabs, Spaces and actions. Each recipe is
a few plain-text files (shell, Lua, Python, desktop entries); together they are about 20 KB, with
no compiled code. Ravel doesn't bundle or depend on any launcher. Nothing is installed until you
ask:

```sh
ravel launchers status              # which launchers are installed / connected
ravel launchers connect fuzzel      # write that one recipe into Fuzzel's place
ravel launchers disconnect fuzzel   # remove exactly what connect wrote
```

What a launcher can do: list tabs, Spaces, archived tabs, history and actions (titles and
addresses only), and switch to or open them. It never reads pages. Sandboxed Spaces never show
up. The switch is Settings > General > Command Palette > "Let your desktop launcher search
Ravel" (`palette.enabled = true` in `config.toml`). It is off by default. Choosing a launcher in
Welcome turns it on too. It is separate from local automation (agents).

| Launcher | How it plugs in | What `connect` writes |
|---|---|---|
| [Walker](walker/) (Omarchy) | Elephant Lua menu (Walker's provider system) | `~/.config/elephant/menus/ravel.lua` |
| [Rofi](rofi/) (X11 and Wayland) | script mode (`rofi -show ravel`), or dmenu mode | `ravel-rofi` + desktop entry |
| [Fuzzel](fuzzel/) | dmenu mode | `ravel-fuzzel` + desktop entry |
| [Wofi](wofi/) | dmenu mode | `ravel-wofi` + desktop entry |
| [Vicinae](vicinae/) | script command + dmenu mode | `ravel-vicinae`, `~/.local/share/vicinae/scripts/ravel-tabs.sh` |
| [KRunner](krunner/) | D-Bus runner `org.kde.krunner1` | `ravel-krunner`, `krunner/dbusplugins/ravel.desktop`, D-Bus service file |
| [Ulauncher](ulauncher/) | Python extension (API 2) | `~/.local/share/ulauncher/extensions/com.ravelbrowser.tabs/` |
| [Tofi](tofi/) | dmenu mode | `ravel-tofi` + desktop entry |
| [bemenu](bemenu/) | dmenu mode | `ravel-bemenu` + desktop entry |
| [Anyrun](anyrun/) | its bundled stdin plugin (`libstdin.so`) | `ravel-anyrun` + desktop entry |
| [Runic Palette](runic/) | reads `palette.sock` itself | nothing |

Scripts go to `~/.local/share/ravel/launchers/` (`$XDG_DATA_HOME`). The dmenu-style launchers all
share [`dmenu/ravel-dmenu`](dmenu/ravel-dmenu); each has a one-line wrapper. A desktop entry
"Ravel Tabs (Fuzzel)", "Ravel Tabs (Wofi)" and so on lets you open it from the launcher's own app
list without setting up a key.

## Safe to connect and disconnect

- Every file `connect` writes has a header line, `… Installed by: ravel launchers connect <name>
  [ravel:<hash>]`; the hash covers the rest of the file.
- `connect` is idempotent. If a file is already there and isn't Ravel's untouched file (your own
  file, or Ravel's file you edited), it is first moved aside to `<file>.before-ravel-<time>` (or
  `<file>.ravel-edited-<time>`). Nothing is overwritten unsaved.
- A file that is a symlink, or a folder Ravel can't write, is managed elsewhere (Home Manager,
  stow). `connect` then changes nothing, exits with an error, and prints the file to add to your
  own config (with the Home Manager line for it). Once your config holds exactly that file, `status`
  shows the launcher as connected; `disconnect` never removes a link.
- Folder names with spaces or quotes are quoted the way each file format needs. A folder whose name
  a D-Bus service file can't hold (a quote or backslash, for KRunner) is refused with a plain
  message.
- `disconnect` removes only Ravel's own untouched files, keeps a file you edited as
  `<file>.ravel-edited-<time>`, never touches anything else, and puts back a file `connect` moved
  aside. The shared `ravel-dmenu` stays while another connected launcher uses it.
- Without the `ravel` command: copy the files by hand (fill in `@LAUNCHERS_DIR@`), or set
  `RAVEL_BIN` for a `ravel` that isn't on `PATH`.

## When Ravel isn't there

The recipes show a plain message in the launcher instead of an empty list:
"Ravel isn't running. Open Ravel, then search again." or "Launcher search is off in Ravel. …".
`ravel palette list` exits 3 when Ravel isn't running, 4 when the switch is off, and 5 when Ravel
doesn't answer within 3 seconds ("Ravel didn't answer. It may be busy; try again in a moment.").

Dmenu-style launchers and Rofi list the 200 most relevant items (Ravel's cap per request), then
every Space and action; launchers that pass what you type to Ravel (Walker, KRunner, Ulauncher)
search all tabs.

Test results on real launchers: [docs/investigations/rav-60-launchers.md](../../docs/investigations/rav-60-launchers.md).
