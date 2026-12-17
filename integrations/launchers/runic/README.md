# Runic Palette (RunicOS)

Runic Palette talks to Ravel directly, so there is no recipe and nothing to connect; its
integration waits on Rune. The protocol it uses:

- Socket: `$XDG_RUNTIME_DIR/ravel/palette.sock` (directory mode 0700, same user only). Bound while
  `[palette] enabled = true`; every request is refused with `palette_disabled` once it is off.
- One JSON object per line, one request per connection:
  - list: `{"version":1,"id":1,"command":{"type":"palette_list","query":"git","kind":"all","limit":40}}`
    (`kind`: all, tabs, spaces, actions, archive, history; `limit` 1-200)
  - open: `{"version":1,"id":2,"command":{"type":"palette_exec","item_id":"tab:3"}}`
- Answers: `{"version":1,"id":1,"result":{"status":"ok","payload":{"type":"palette_items","items":[{"id":"tab:3","kind":"tab","title":"…","subtitle":"github.com","workspace":"Personal","workspace_accent":"#7AA2F7","favicon":"","shortcut":"","badges":["Active"],"score":812}]}}}`
  or `{"…","result":{"status":"error","code":"palette_disabled","message":"…"}}`.
- Titles and addresses only, cleaned of control and bidi characters; nothing from Sandboxed
  Spaces. The same calls from a shell: `ravel --json palette list --query git`,
  `ravel palette exec tab:3` (exit 3: Ravel not running; 4: launcher search off).
