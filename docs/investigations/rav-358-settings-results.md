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
light and dark search views and the narrow switch.
