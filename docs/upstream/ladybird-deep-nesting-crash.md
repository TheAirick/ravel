# Upstream draft: deeply nested elements crash the renderer (RAV-57 C2)

**Posted as [#18751](https://github.com/LadybirdBrowser/ladybird/issues/18751) on 2026-12-16.** The
issue below follows Ladybird's `bug_report.yml` fields (`.github/ISSUE_TEMPLATE/bug_report.yml`). The
nightly's smoke tracks it with the `known-upstream-innertext-60000` sentinel, which reports the crash
as `KNOWN-BUG` and turns `PASS` once upstream fixes it.

## Status (2026-12-16)

- **The crash RAV-57 C2 found (layout) is fixed upstream** and needs no report: on
  `4cf925a8d40b` (master of 2026-12-16, the pin the RAV-59 nightly moves to) every deep page that
  crashed on `518646bc0c14` loads. See "The layout crash" below for the record.
- **Checking the fix turned up a second crash that is still on master: `innerText` on a deep DOM.**
  That is the issue below, posted as #18751. Rechecked against master at 15 commits past `4cf925a8d40b`
  (`git log` of 2026-12-16): no commit touches `inner_text.rs` or nesting depth.
- No Ravel patch (`pins/ladybird-patches/0001`): the layout crash goes away with the bump itself,
  and the `innerText` crash needs a page script to build more than 50,000 levels, which no real
  site does. The fix (walking the tree without recursion, or skipping subtrees that can't be
  rendered) is upstream's call.

## Duplicate check

Searched on 2026-12-16 with `gh search issues --repo LadybirdBrowser/ladybird`:

- for the layout crash: `nesting`, `deeply nested`, `stack overflow`, `stack exhaustion`,
  `stack overflow layout`, `nested elements`, `nested div crash`, `nested tables crash`,
  `layout recursion`, `SIGSEGV layout`, `deep DOM`;
- for the `innerText` crash: `innerText stack overflow`, `innerText crash`, `innerText deep`,
  `innerText recursion`, `innerText nested`, `deeply nested innerText`,
  `rendered_text_collection_steps`.

No open or closed issue reports either crash. The nearest ones are different bugs:

- [#14106](https://github.com/LadybirdBrowser/ladybird/issues/14106) innerText leaves out the text of
  `<option>` elements (closed; output, not a crash)
- [#10367](https://github.com/LadybirdBrowser/ladybird/issues/10367) Stack overflow in intrinsic
  width layout with fit-content/min-content/max-content (closed; one element, not deep nesting)
- [#4261](https://github.com/LadybirdBrowser/ladybird/issues/4261) Stack overflow in grid layout with
  `max-height: max-content` (closed)
- [#16807](https://github.com/LadybirdBrowser/ladybird/issues/16807) `Reflect.has` on a deep prototype
  chain (closed; LibJS)
- [#5049](https://github.com/LadybirdBrowser/ladybird/issues/5049) `structuredClone()` with deeply
  nested structures (closed; LibJS)

---

## Issue to post

**Title:** Renderer crashes (stack overflow) reading `innerText` of a DOM nested about 55,000 levels deep

### Summary

Reading `innerText` of an element above a chain of about 55,000 or more nested elements crashes the
renderer (`ladybird-render`) with SIGSEGV. The stack is `rendered_text_collection_steps` calling
itself once per DOM level. Since the HTML parser now stops nesting at 512 levels (`bf319a396d`), only
script can build a tree this deep, but any page script can. Headless text mode crashes the same way
on such a page, because it reads the page's text.

### Operating system

Linux

### Distro/package (if Linux)

NixOS 26.11, Ladybird built from source with Nix (nixpkgs' `ladybird` recipe pointed at the commit
below).

### Architecture

x86_64

### Commit hash

`4cf925a8d40b68d0589fe225e4d5ba93374ef47c` (master, 2026-12-16)

### Steps to reproduce

1. Save the test case below as `deep-innertext.html`.
2. Run `ladybird --headless=text --temporary-profile file:///path/to/deep-innertext.html`, or open
   the file in a browser window.

### Expected behavior

The page shows `deep innerText length 5` (with 50,000 levels instead of 60,000, it does).

### Actual behavior

The renderer dies with SIGSEGV within a few seconds, on the `innerText` line. In headless text mode
nothing is printed and the run doesn't end (the renderer is restarted, loads the page, and crashes
again); in a window the tab shows the crash page.

Measured with the test case at different depths (`--headless=text`, 20 s each):

| Depth | Result |
| --- | --- |
| 20,000 / 40,000 / 45,000 / 50,000 | OK: `deep innerText length 5` |
| 55,000 / 60,000 | crash (SIGSEGV), no output |

### URL for a reduced test case

N/A

### HTML/SVG/etc. source for a reduced test case

```html
<!DOCTYPE html>
<p id="out">start</p>
<script>
const root = document.createElement("div");
document.body.appendChild(root);
let node = root;
for (let i = 0; i < 60000; i++)
    node = node.appendChild(document.createElement("div"));
node.textContent = "leaf";
const length = document.body.innerText.length; // the renderer crashes here
root.remove();
document.getElementById("out").textContent = "deep innerText length " + length;
</script>
```

(`root.remove()` takes the deep tree away again before headless text mode reads the page, so the
crash shown is the page's own `innerText` call.)

### Log output and (if possible) backtrace

```shell
$ ladybird --headless=text --temporary-profile file:///tmp/deep-innertext.html
(no output; killed after 20 s)

$ coredumpctl info <pid of ladybird-render>
        Signal: 11 (SEGV)
  Command Line: .../libexec/ladybird-render --headless --enable-http-memory-cache --crash-report-fd 47
Stack trace of the crashing thread (the main thread):
#0  syscall (libc.so.6)
#1  Core::handle_fatal_signal_with_reason (liblagom-core.so.0)
#2  Core::CrashHandler::handle_fatal_signal (liblagom-core.so.0)
#3  __restore_rt (libc.so.6)
#4  Web::HTML::HTMLElement::rust_rendered_text_box(void const*, Web::DOM::Node*, Web::HTML::RustFFI::RenderedTextBox*) (liblagom-web.so.0 + 0x6bac38)
#5  libweb_rust::html::inner_text::rendered_text_collection_steps (liblagom-web.so.0 + 0x24aca4d)
#6  libweb_rust::html::inner_text::rendered_text_collection_steps (liblagom-web.so.0 + 0x24acab6)
#7  libweb_rust::html::inner_text::rendered_text_collection_steps (liblagom-web.so.0 + 0x24acab6)
... (the same frame repeats to the end of the trace)
```

In `Libraries/LibWeb/Rust/src/html/inner_text.rs`, `rendered_text_collection_steps` runs step 1
(recurse into every child) before step 3 ("if node is not being rendered, return items"), so the
depth of the recursion is the depth of the DOM, even below the point where `44cdcf52ba` stops giving
elements boxes (600 element boxes deep).

### Screenshots or screen recordings

None.

### Build flags or config settings

Release build, `LADYBIRD_BASELINE_CPU_TARGET=ON`, `LADYBIRD_ENABLE_LTO=OFF` (nixpkgs recipe).

---

## The layout crash (RAV-57 C2): fixed upstream, for the record

On `518646bc0c1478e015cda0a8218e570f20b9a789` (2026-12-12, Ravel's pin before RAV-59), a page with
about 8,100 or more nested `<div>` elements (or about 2,000 nested tables) crashed `ladybird-render`
with a stack overflow in block layout, on a worker thread:

```text
#0  libweb_rust::layout::sizing_context::SizingContext::should_treat_inline_size_as_auto
#1  libweb_rust::layout::sizing_context::SizingContext::transferred_inline_size_limits_of_any_box
#2  libweb_rust::layout::sizing_context::SizingContext::transferred_inline_size_limits
#3  libweb_rust::layout::block_formatting_context::BlockFormattingContext::resolve_root_inline_metrics_and_content_size
#4  ...::compute_in_flow_box_placement
#5  ...::place_in_flow_box_past_floats
#6  ...::lay_out_unplaced_block_level_box
#7  ...::layout_block_level_box
#8  ...::layout_block_level_children
... (the last three frames repeat)
```

A one-line reproducer: `document.write("<div>".repeat(10000) + "deep" + "</div>".repeat(10000))`.

Upstream fixed it without an issue, in two commits on `master` (both 2026-12-14, by Tim Ledbetter,
also backported to `release/2026.51`):

- `bf319a396d` "LibWeb: Limit how deep the HTML parser nests elements": past 512 open elements, the
  parser inserts new elements into the parent instead (as Blink does at 512).
- `44cdcf52ba` "LibWeb: Limit how deep boxes of elements nest in the layout tree": the children of a
  box 600 element boxes deep get no boxes, so layout, painting and hit testing recurse a bounded
  number of levels.

`tests/ladybird-regressions/deep-nesting/run-plain-ladybird.sh` (pages from `make-cases.py`), plain
`ladybird --headless=text`, 60 s per page. OK means the text came back. EMPTY means the page loaded
and the run ended cleanly, but the text sits below the 600-box limit, so it isn't laid out and isn't
in the dump.

| Page | Depth | `518646bc0c14` (2026-12-12) | `4cf925a8d40b` (2026-12-16) |
| --- | --- | --- | --- |
| nested `<div>` | 3,000 / 5,000 / 8,000 | OK | OK |
| nested `<div>` | about 8,100 (between 8,085 and 8,125) | crash | OK |
| nested `<div>` | 10,000 / 20,000 | crash | OK (3 s / 4 s) |
| nested `<div>` | 100,000 | crash | OK (26 s) |
| nested `<span>` | 100,000 | no result in 25 s | OK (47 s) |
| nested `<table><tr><td>` | 3,000 | crash | OK |
| `<div>`s nested by script after load | 5,000 | OK | EMPTY |
| `<div>`s nested by script after load | 20,000 | crash | EMPTY |
| `<div>`s nested by script after load | 100,000 | crash / no result | crash: the `innerText` bug above |
| `cloneNode`-built nesting by script | 20,000 | crash | EMPTY |
