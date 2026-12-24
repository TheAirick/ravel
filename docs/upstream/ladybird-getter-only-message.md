# Upstream: the error for setting a getter-only property doesn't say so (RAV-339)

**Already reported, no new report needed:** https://github.com/LadybirdBrowser/ladybird/issues/15593 (open;
https://github.com/LadybirdBrowser/ladybird/issues/17793 was closed as its duplicate). Two people saw
`Cannot set property 'allPrivateIpsString' of [object Object]` there on the real console.hetzner.com. Neither had the
cause; Bird posts the explanation below on 15593. Background: `docs/investigations/rav-339-hetzner-server-list.md`. Until
Ladybird has its own fix, Ravel carries `pins/ladybird-patches/0002-getter-only-message.patch`.

---

When strict mode code sets a property that has only a getter, the `TypeError` in Ladybird reads
`Cannot set property 'x' of [object Object]`. For the same code, other browsers name the reason:

- Chromium 155: `Cannot set property address of #<Server> which has only a getter`
- Firefox 162: `setting getter-only property "x"` (seen with a property called `x`)

The text of the message is up to the implementation, so this doesn't break the specification. But console.hetzner.com
copies objects by setting every enumerable property, and ignores the error for getter-only ones by looking at its message:

```js
return t instanceof TypeError && !!t.message && (t.message.indexOf(`getter`) >= 0
    || t.message.indexOf(`read-only`) >= 0 || t.message.indexOf(`readonly property`) >= 0)
```

In Ladybird it throws the error again. The list of servers stays a grey placeholder with "An unknown error has occurred",
and the page for load balancers says there are none. Seen with the site's own scripts and made-up API answers; with this
check changed to accept Ladybird's message, both lists load.

Reduced test case (FAIL in Ladybird `c782d38f29d7943bede92d3d2aed36dff49ac18d`, PASS in Chromium):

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

The message comes from `put_on_cache_miss()` in `Libraries/LibJS/Rust/src/bytecode/property_access.rs`, which uses
`ReferenceNullishSetProperty` whenever `[[Set]]` returns false on an object. The same text is used for frozen objects and
properties that aren't writable, where other browsers also give the reason ("read only", "not extensible").
