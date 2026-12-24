# RAV-316: "No login or password field found" on pages that show a login box

## Cause

The search for a login box, and the script that fills it, only ever ran in the page's top document
(`run_javascript` and `js_console_input` go nowhere else). A login box in a frame was never looked at,
even one of the same origin. Proven with local pages: `--verify-autofill` steps 10 to 18, run on the
code before the fix (the rows marked * were not run on it).

| Login box | Before | Now |
| --- | --- | --- |
| directly in the page, made late, after a timed sign-out and a redirect | fills | fills |
| each field in a shadow root of its own, next to a normal input | not found | fills |
| frame of the same origin, or of another host of the same site, also nested | not found | fills |
| fields of the page that never show, real box in a late frame (chase.com) | not found | fills |
| newsletter field in the page, login box in a frame | username went into the newsletter field | fills the login box |
| slept tab, box directly in the page * | fills, by reading | fills |
| slept tab, box in a frame | not found | fills |
| frame of another site, or inside one | "not found" | refused, names the site |
| sandboxed frame with no origin of its own, `srcdoc`, `data:`, `blob:` frame | "not found" | refused, says so |
| plain http frame | "not found" | refused, says so |
| login saved for a sibling host | "No saved logins" | still not offered, says for which host it is saved |
| box in a frame that is hidden, see-through, covered, cut off or scrolled away * | "not found", by reading | left alone, says so |
| first step of a sign-in in the page, next to a frame with username and password * | fills the page, by reading | fills the page |
| page too busy to answer, field locked until clicked | "not found" | says so |

**Chase (very likely, not seen on the owner's own page).** The public home page has username and
password inputs that are never displayed, and the sign-in box on `secure.chase.com` is sent with
`frame-ancestors https://www.chase.com`: it is made to be shown in a frame there.

**Capital One (not proven).** The public home page has a normal box directly in the page, which
Ravel finds. The likeliest reason is that the login is saved for the sign-in host
(`verified.capitalone.com`), and `CredentialMatcher::hostsMatch()` never offers a login on a sibling
host. Asking by hand now says for which address the login is saved. It gives no advice to add the
page's address to it: strangers can have a host of their own on the same site (company names under
okta.com), and there such advice would help a fake page.

## How it works now

- The engine keeps every frame of a page, with its document's origin, in Ravel's own process
  (`CanonicalTraversable`). `CredentialMatcher::judgeFrame()` decides from that, never from what a
  page says: https (or a local http page), an origin of its own that matches the document's URL, and
  the same registrable domain as the page (public suffix list). Every frame around it must pass too.
- Scripts run in exactly the one document that was judged, through the engine's
  `inject_extension_content`, in a world of their own that the page cannot see. If the frame shows
  another document by then, the engine runs nothing. No engine patch.
- A sandboxed frame that keeps its origin (`allow-same-origin`) is judged like any other frame.
- The person has to see the box. A frame doesn't know whether the page around it shows it, so every
  document around it is asked (`askWhetherInSight()`): is the frame what one hits at the field's place,
  and is nothing around it see-through. The engine names frames to Ravel, not to scripts, so the frame
  is told by its place; two frames in one place count as unseen until the person clicks in one.
- Asked by hand, the order is: the field that has the focus, a login box in the page itself, one in a
  frame. A lone email field, or a box of the page that isn't in sight, comes after those.
- A search answers with a `fieldToken` naming the frame and its document. Filling judges that frame,
  asks again whether the box is in sight, judges once more, and the script checks the origin itself. "Filled login" waits for the page's answer.
- Frames that may not be filled are asked one thing, only by hand and only when nothing else was
  found: is there a login box. That gives the reason shown.

One search asks 32 frames of the site at most, and the one with the focus always. If that wasn't all of
them, the text says to click the field.

Not covered: something drawn over a frame that lets clicks through (`pointer-events: none`) isn't
noticed as a cover, and a frame that is turned or skewed counts as unseen.

An engine bump that changes these calls fails to compile, or fails `--verify-autofill`.
