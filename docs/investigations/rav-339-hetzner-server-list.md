# RAV-339: the server list on console.hetzner.com never loads

## Cause (proven on a local copy)

The list arrives, but Hetzner's script stops while storing it, because of the words in one of Ladybird's error messages.

- Hetzner's server object has a property that can only be read (`allPrivateIpsString`). Each time a server is put in
  the page's store, the script copies every property, tries to set that one too, and gets a `TypeError`. It expects
  that, and ignores the error if the message contains `getter`, `read-only` or `readonly property`
  (`chunk-CcModRfQ.js`, `x._update()` and `q()`; site version `control-panel_26.22.0`).
- Ladybird says `Cannot set property 'allPrivateIpsString' of [object Object]`: none of those words. The script throws
  the error again, the list is never handed to the page, and the page's general error handler shows "An unknown error
  has occurred". The grey row is a placeholder, drawn from the project's server count.
- Throwing a `TypeError` is right, and the standard doesn't say what the message is. So this is not a broken rule in
  Ladybird, but a difference from every other browser that a real site depends on.

| Hetzner's own page, pretend answers with one server | Result |
| --- | --- |
| Ravel nightly 13 (the owner's build, `aedd21c`) | grey row, "An unknown error has occurred" |
| the same, with only the site's check changed to accept Ladybird's words | server listed, no error |
| Chromium 155, Firefox 162, nothing changed | server listed, no error |

The projects overview has no such property, so it loads. Load balancers have the same one: that page shows the same
error and says "You don't have any Load Balancers yet" when there is one (tested the same way). The list of a project's
members has a similar property (`id`); not tested. The page of a single server uses the same object; not tested, the
local copy lacks a file for it.

**The real page fails the same way.** Two people reported it to Ladybird with this same error, word for word, from the real
signed-in page: [issue 15593](https://github.com/LadybirdBrowser/ladybird/issues/15593) (open) and
[17793](https://github.com/LadybirdBrowser/ladybird/issues/17793) (closed as its duplicate). Neither had the cause. The owner's
own page was not looked at, but what they saw matches in each detail, and it doesn't depend on the account: any project
with a server fails, each time. So a reload doesn't help.

Not new: the Ravel of Dec 16 has the same message, and so does Ladybird of Dec 24 (`ef58971a`).

## Ruled out

- **Connection, name lookup, IPv6, firewall, Hetzner being down.** The page has other texts for these: "A connection
  problem has occurred, please check your internet connectivity" (no answer) and "Unavailable" (503). From this PC all
  seven public hosts answer over IPv4; there is no IPv6 route, so IPv6 fails at once instead of hanging. The clock is right.
- **WebSocket and EventSource** (live updates): opened and used in the local run. Workers, locks, IndexedDB and streams
  aren't used for the list. Dates are formatted by a script library.
- **Content blocker.** 20 addresses from the scripts went through the real filter of nightly 13, in a sandbox with no
  network. All that the list needs pass. Only the address for Hetzner's own error reports (`sentry.hetzner.com`) is
  blocked (EasyPrivacy, `/?sentry_key=`), which the page doesn't need. The WebSocket address was only compared with the
  lists as text: no rule fits.
- **Anything else of ours.** Ravel changes no request headers, addresses or user agent text. The download hook runs only
  for downloads. Cookies were only tried in an ordinary Space.
- **The muted icon is unrelated.** A tab shows it when it is muted, also when it is silent. Someone muted it, or an
  assistant opened it: those tabs start muted (`TabManagerAgent.cpp`, `TabManagerSession.cpp`).

## Fix

Ladybird's message should say that the property has only a getter. That is for Ladybird to fix; our explanation for issue
15593 is in `docs/upstream/ladybird-getter-only-message.md`.

Until then Ravel carries `pins/ladybird-patches/0002-getter-only-message.patch`. It changes the words of one error, and only
where a write to an object has already failed and strict mode code gets the `TypeError`:

- `put_on_cache_miss()` (`Libraries/LibJS/Rust/src/bytecode/property_access.rs`) looks the property up again, through the
  object and its prototypes. If it finds an accessor without a setter, the message ends in ` which has only a getter`, as
  in Chrome. In every other case the message stays as it was (frozen objects, read-only values, ...).
- The lookup only reads storage. It stops at proxies and other special objects, so no page code can run, and it makes no
  functions. A write that works, or fails outside strict mode, never gets there.
- The other place in that file with the same message is for `undefined` and `null`, which have no getters: left alone.
  Private names (`#x`) have a message of their own. Numbered properties (`object[0]`) keep the old message.

`tests/ladybird-regressions/getter-only-message/run.sh` is the test, in the cloud test and for the nightly: 35 cases.
Built on Ladybird `ef58971a` (Dec 24), whose own message is still the old one:

| | Test | Copy of Hetzner's page, nothing changed |
| --- | --- | --- |
| without the patch | 16 of 35 fail (nightly 13: the same 16) | "An unknown error has occurred", no server |
| with the patch | all pass (Chromium 155: all pass) | the server and the load balancer are listed, no error |

We don't run Ladybird's own tests; three of them expect the old text for
a property with only a getter (`RegExp.legacy.js`, `svg-href.txt`, `track-members.txt`).

Hetzner could also fix it, by looking whether the property has a setter instead of reading the message.

## Running it again

`rav-339-hetzner-server-list/` has the pretend server (`mock.py`), the page's reporter (`hook.js`) and two runners. Each
runs in a network of its own that has only loopback, with a throwaway profile. Hetzner's files are not in the repository:
save the sign-in page's public files as `/tmp/rav339-site/{index.html,en.json,styles-*.css,js/*.js}`.

```sh
cd docs/investigations/rav-339-hetzner-server-list
./run.sh asis <ravel-shell> http://localhost:8701/projects/111/servers 12
VARIANT=tolerant ./run.sh tolerant <ravel-shell> http://localhost:8701/projects/111/servers 12
./browser.sh chromium chromium http://localhost:8701/projects/111/servers 12
grep STATE /tmp/rav339-runs/*/log
```

`getter-only-message.html` is the reduced test case: FAIL in Ravel, PASS in Chromium.
