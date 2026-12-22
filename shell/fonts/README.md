# Ravel Inter

Ravel's own text (tabs, menus, settings) is drawn in Inter 4.1. These files are inside the Ravel
program, so it looks the same on every system, with or without Inter installed. Web pages never see
them.

They are the static files from `extras/ttf/` in the official
[Inter 4.1 release](https://github.com/rsms/inter/releases/download/v4.1/Inter-4.1.zip), only the
weights Ravel uses (about 2.5 MB). The letters are unchanged; `rename-inter.py` only names the family
"Ravel Inter", so that it never mixes with another version of Inter the person has installed.
`src/config/UiFont.cpp` loads them.

Licence: SIL Open Font License 1.1, in `Inter-LICENSE.txt` (installed with Ravel, and shown in
Settings → About → Licenses).
