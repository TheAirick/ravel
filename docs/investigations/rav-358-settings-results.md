# RAV-358 · Editing Settings search results

Search uses the same row as the section. Each section inherits its row definitions
from a Settings…Rows component. Search creates a set of definitions for each
matching group and instantiates only the matching rows and any custom field its
selector can reveal. For example, searching for a sleep setting does not create
the memory viewer or the tabs table.

To add a setting, put its SettingsRow in the section's definitions as a Component
named `row_<index id>`. Use that delegate in the card and add the usual
SettingsIndex entry. Keep the control's enablement, validation, actions, captions
and restart notices on the row. Set `showHelpInSearch` for important instructions
or privacy notices. The search view supplies the title, match marks, breadcrumb
and separate Show in section button.

## Results that come and go

A setting can add or remove results while it is being changed. Turning assistants
on adds results for each Space, above the switch itself. Within one search, rows
are kept by index id, so only the results that changed are made or removed. The
page scrolls with the row in use: the pressed one, else the one with the keyboard,
else the highlighted one. It stops following when the person scrolls or moves to
another result. A new search makes all its rows again.

The same goes for a change that keeps the list and only makes some results taller
or shorter, such as a confirmation that closes or Access set to Off. Each result
reports its new height before the results below it move, so the page still knows
where the row in use was (`holdForNewHeight`). A new search, Back and a resized
window also give rows new heights; these don't count as a change.

The results can end too soon for the page to scroll that far. It then makes room
below them (`heldRoom`), so the switch stays under the pointer. In a window taller
than the results, that includes the space they leave empty. The room shrinks
as the person scrolls up (after a wheel turn or flick ends, not during it), is never there on a section, and comes back with Back
when the results are still the same.

Until the person picks a result with the pointer, the arrows or Tab, the first
one stays highlighted. With assistants off, the other assistants settings are
disabled, so Tab passes them by. If one of them had the keyboard, the page gets it.

One limit is left: when results above go away and the page is already at its top,
the row moves up, because there is nothing left to scroll.

Adding a Space makes the controls of every Space again, because the Spaces list is
reset. If one of them had the keyboard, its replacement gets it back.

## Coverage at the time of this change

| Section | Fixed settings | Live settings |
| --- | ---: | --- |
| General | 11 | |
| Appearance | 15 | |
| Tabs | 15 | |
| Performance | 9 | |
| Passwords & Autofill | 4 | |
| Privacy | 4 | |
| Site Boosts | 2 | One switch per discovered site |
| Media | 8 | |
| Fallback Browser | 4 | |
| Shortcuts | 3 | Built-in and custom right-click actions |
| Automation | 3 | Access, public web, logins and allowed websites per Space |

The 78 fixed settings include 32 switches, 18 segmented choices, 15 dropdowns,
3 sliders, 2 swatch pickers, 4 text fields, 3 lists and the app icon picker.
Some rows are conditional. A hidden child keeps its hint and arrow. Its editor
appears when the controlling setting allows it. A disabled setting keeps its
disabled control. Login changes that need confirmation keep the warning and
confirmation buttons with the choice.

Import, rule management and testing, creating a boost, opening folders or links,
copying information, and signing out agents stay in their sections. So do status
and reference entries such as shortcut key combinations, licenses and crash
details. A hint for a feature outside Settings has no section button.

## Verification

The settings gate sends mouse and key events directly to the offscreen window.
It checks editing and navigation separately, including saves, a conflicting file
edit, recovery, conditional controls, keyboard menu dismissal and narrow layout.
The existing search sweep still checks navigation and focus for every indexed
destination. Set RAVEL_SETTINGS_SHOT_DIR when running the gate to capture the
light and dark search views and the narrow switch. Step
19a.changing-results flips the assistants switches with the keyboard and the
pointer and checks place, focus, highlight and Back. Step
19a.changing-results-tall repeats the main checks in a 1400 px view, taller than
the results. Both also open and cancel the Private logins confirmation and set
Access to Off with the pointer and the keyboard, while there is room below the
results, and check that the edited row does not move, the wheel still scrolls and
Back returns to the same place. Step 19a.hint-characters checks that a refused entry clears once the
saved letters are typed again.
