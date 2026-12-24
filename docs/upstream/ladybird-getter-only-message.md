# Upstream draft: the error for setting a getter-only property doesn't say so (RAV-339)

**Not filed yet.** Bird files it, with Ladybird's `bug_report.yml` form. Background: `docs/investigations/rav-339-hetzner-server-list.md`.

**Duplicate check: not done** (the investigation was not allowed online). Before filing, search the issues for `getter-only`,
`which has only a getter`, `Cannot set property` and `hetzner`, and run the test case on the newest build.

---

**Title:** LibJS: Error for setting a getter-only property doesn't mention the getter; breaks console.hetzner.com

### Summary

When strict mode code sets a property that has only a getter, the `TypeError` in Ladybird reads
`Cannot set property 'x' of [object Object]`. Other engines say that the property is getter-only or read-only, and
console.hetzner.com depends on that: its server list never loads in Ladybird.

### Operating system

Linux

### Distro/package (if Linux)

NixOS, Ladybird's libraries built from source, embedded in Ravel

### Architecture

x86_64

### Commit hash

c782d38f29d7943bede92d3d2aed36dff49ac18d

### Steps to reproduce

1. Open the reduced test case below.

### Expected behavior

PASS, and a message that says why the property can't be set. For the same code:

- Chromium 155: `Cannot set property address of #<Server> which has only a getter`
- Firefox 162: `setting getter-only property "x"` (seen with a property called `x`)

### Actual behavior

FAIL, with `TypeError: Cannot set property 'address' of [object Object]`.

The text of the message is up to the implementation, so this doesn't break the specification. But console.hetzner.com
copies objects by setting every enumerable property, and ignores the error for getter-only ones by looking at its message:

```js
return t instanceof TypeError && !!t.message && (t.message.indexOf(`getter`) >= 0
    || t.message.indexOf(`read-only`) >= 0 || t.message.indexOf(`readonly property`) >= 0)
```

In Ladybird it throws the error again. The list of servers stays a grey placeholder with "An unknown error has occurred",
and the page for load balancers says there are none. Seen with the site's own scripts and made-up API answers; with this
check changed to accept Ladybird's message, both lists load.

### URL for a reduced test case

N/A

### HTML/SVG/etc. source for a reduced test case

```html
<!DOCTYPE html>
<meta charset="utf-8">
<title>The error for setting a getter-only property doesn't say that it has only a getter</title>
<pre id="out"></pre>
<script>
"use strict";
class Server { get address() { return "192.0.2.10"; } }

let message = "(no error)";
try { new Server().address = "x"; } catch (e) { message = e.name + ": " + e.message; }

// The check console.hetzner.com makes before it ignores the error. It covers the wording of Chrome, Firefox and Safari.
const recognised = ["getter", "read-only", "readonly property"].some(words => message.includes(words));
document.getElementById("out").textContent = (recognised ? "PASS" : "FAIL") + "\n" + message;
</script>
```

### Log output and (if possible) backtrace

```text
TypeError: Cannot set property 'address' of [object Object]
```

### Additional notes

The message comes from `put_on_cache_miss()` in `Libraries/LibJS/Rust/src/bytecode/property_access.rs`, which uses
`ReferenceNullishSetProperty` whenever `[[Set]]` returns false on an object. The same text is used for frozen objects and
properties that aren't writable, where other engines also give the reason ("read only", "not extensible").
