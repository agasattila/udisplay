# uDisplay YAML Widget Reference

**Version:** 1.2
**Status:** Normative for the YAML authoring format.
**Schema:** `udisplay.schema.json` (repo root) — the JSON schema is the machine-authoritative
source. (`udisplay-gen/udisplay_gen/schema/udisplay.schema.json` is a symlink to this file,
not a separate copy.) Any discrepancy between this document and the schema is a bug in this
document.

---

## Design Principles

The v1 widget set was designed around three constraints:

**1. Device-authoritative state.** The client never assumes a state change succeeded.
Every interactive widget waits for a STATE_UPDATE from the device before updating its
visual state. This prevents the client and device from diverging on embedded targets
where operations can fail silently (clamped values, hardware faults, rejected inputs).

**2. One event kind per interaction type** (with a scoped exception for buttons). Each widget
type produces one event kind: SLIDER_CHANGE, TOGGLE_CHANGE, or TEXT_SUBMIT. `button` and
`button-group` items are the sole exception — they produce three events per interaction
(BUTTON_PRESS on finger-down, BUTTON_RELEASE on finger-up, BUTTON_CLICK on complete tap
within bounds). This supports continuous-control use cases (D-PAD → motor start/stop)
while keeping all other widget types single-event. There are no hover states or
partial-input events.

**3. Flat widget ID space.** All widgets — including children, group items, containers
and decorations — share a single 8-bit ID namespace (`0x10`–`0xFF`, max 240). There is no hierarchy in the
protocol. The YAML nesting (button → face children, button-group → items) is an authoring
convenience; on the wire every widget is identified by its flat ID.

### What was excluded from v1 and why

| Excluded from base v1 | Reason |
|---|---|
| Client-side computed values | Out of scope for v1. The v2 MVVM reactive datamodel is the right place — a QuickJS shim in v1 would be superseded immediately. |
| Continuous input events | Text fields submit once on confirm, not on every keystroke. Sliders submit on release. Reduces event volume to what firmware can handle. |

---

## YAML Format

A uDisplay YAML file has two required top-level sections, plus an optional `style:`
block:

```yaml
device:
  name: "My Device"          # required
  version: "1.0"             # optional — informational, not parsed by client
  description: "..."         # optional — shown in Qt client detail view

style:                       # optional — see "Global Stylesheet" below
  default:
    accent: "#00d4aa"

widgets:
  widget_name:               # snake_case key → C macro suffix
    type: toggle             # discriminator field — required on every widget
    label: "Enable"          # most widgets accept a label
    # ...type-specific attributes...
```

### `device` block

| Field | Type | Required | Max length | Notes |
|---|---|---|---|---|
| `name` | string | yes | 64 chars | Shown in Qt client discovery list |
| `version` | string | no | 32 chars | Informational — not parsed by client |
| `description` | string | no | 255 chars | Shown in client detail view |
| `capabilities` | array of strings | no | — | List of capability tokens required by this definition. The client rejects connection with "Device requires app update" if any token is unrecognised. Omit for base v1 widgets only. Known values: `dropdown`, `label`, `layout-v2`. |

### YAML keys

Every mapping key in the document must be a plain string, the same for
`udisplay-gen validate` and the client:

- No key may need quoting. A key that YAML 1.1 would read as something
  other than a string is rejected, **quoted or not**: booleans (`yes`, `no`,
  `on`, `off`, `true`, `false` in any of their spellings), numbers (`10`,
  `0x10`, `1.5`), dates (`2026-01-01`) and null (`~`, `null`, empty).
  `"off":`, `'off':` and `!!str off:` are all rejected; pick another name,
  such as `disabled: "Off"`. Quoting a key that already reads as a string
  (`"lamp":`) is allowed but changes nothing.
- YAML merge keys (`<<: *defaults`) are not supported; write the keys out.
- A key may appear only once per mapping.
- Aliases, sequences and mappings can't be keys.

Both tools report the first offending key by line and column, as the only
error.

### `widgets` block

- Keys must be **lowercase snake_case** identifiers matching `^[a-z][a-z0-9_]*$`
  (the whole key: no uppercase, `-`, `.`, non-ASCII letters, or a trailing
  newline in a quoted key). The same rule covers every name map: nested
  `widgets:` maps, button-group and dropdown `items:`, and theme names under
  `style:`. `udisplay-gen validate` and the client both reject any other
  name, by line and column: validate lists the first 20 bad names in
  document order and counts the rest (`and N more bad names`); the client
  reports the first as its error and lists the same lines in its
  diagnostics. A name longer than 64 characters is shown cut short
  (its first 64 characters in quotes, then `...`), and backslashes, quotes and invisible or control
  characters in it are escaped (`\\`, `\'`, `\n`, `\x01`, `\u202e`)
- At least one widget is required
- Maximum **240 widgets** per device (IDs `0x10`–`0xFF`), containers,
  decorations and button-group items included. `udisplay-gen validate` and
  the client both reject a 241st widget, naming it (in declaration order,
  parents before their children)
- Maximum nesting depth of **10**: the number of keys in a widget's path, so
  a top-level widget is at depth 1, a widget inside a top-level row at
  depth 2, and a button-group item one deeper than its group. Every
  `widgets:` map counts (section, row, grid, dpad, button face), whether or
  not the container sets `namespace: true`. `udisplay-gen validate` and the
  client both reject anything deeper, naming the first widget past the limit
- Widgets are rendered top-to-bottom in declaration order (v1 layout)
- Widget IDs are assigned alphabetically by key path — not by YAML order

**ID assignment example:**

```yaml
widgets:
  temp_display:   # → WIDGET_ID_TEMP_DISPLAY = 0x1Au  (alphabetical: t)
  rate_slider:    # → WIDGET_ID_RATE_SLIDER  = 0x17u  (alphabetical: r)
  enable_toggle:  # → WIDGET_ID_ENABLE_TOGGLE = 0x10u  (alphabetical: e)
```

On the wire, every child widget is identified by the chain of keys from the top level
(`section.row.leaf`), sorted into the same alphabetical ID space. Generated firmware
names are shorter: a `section`, `row` or `grid` adds its key to its children's names
only with `namespace: true`, while a `dpad`, a `button-group` and a button face always
do. A slider `rate` in a plain row is `WIDGET_ID_RATE` / `ui.rate`, wherever the row
sits; in a section `advanced` with `namespace: true` it is `WIDGET_ID_ADVANCED_RATE` /
`ui.advanced.rate`; a button LED is `power_btn.power_led`; a button-group item is
`mode_sel.fast`.

**Every widget gets an ID** (protocol 0x05+) — containers (`section`, `row`, `grid`,
`dpad`) and decorations (`label`, `separator`) too — so firmware can change any
widget's runtime properties (`ENABLED`, `VISIBLE`, ...) with `udisplay_set_property()`.
Names must be unique within each naming scope (the top level, or one namespace):
two `temp` widgets in two plain rows are a validation error. Set `namespace: true` on
the containers that separate them (`boiler.temp` and `tank.temp`), or rename one.
Moving a widget between plain containers is a layout-only change: no firmware code
changes.

### Validation

```bash
udisplay-gen validate my_device.yaml   # exits 0 on success, non-zero with errors
```

---

## Widget Type Summary

| Type | Interactive | Device→client | Client→device | Setter (C) | Handler |
|---|---|---|---|---|---|
| `display` | no | float (STATE_UPDATE) | — | `set_X(udisplay_t* ctx, float v)` | — |
| `led` | no | bool (STATE_UPDATE) | — | `set_X(udisplay_t* ctx, uint8_t v)` | — |
| `rgbled` | no | int32 0x00RRGGBB (STATE_UPDATE) | — | `set_X(udisplay_t* ctx, int32_t rgb)` | — |
| `button` | yes | — | BUTTON_PRESS / BUTTON_RELEASE / BUTTON_CLICK events | — | `on_X_press()`, `on_X_release()`, `on_X_click()` |
| `button-group` | yes | uint8 selected item ID, 0 = none (STATE_UPDATE) | — (events come from the items) | `set_X(udisplay_t* ctx, uint8_t item_id)`, `clear_X(udisplay_t* ctx)` | — |
| `button-group-item` | yes (child) | — | BUTTON_PRESS / BUTTON_RELEASE / BUTTON_CLICK events | — | `on_X_press()`, `on_X_release()`, `on_X_click()` |
| `slider` | yes | float echo (STATE_UPDATE) | SLIDER_CHANGE event | `set_X(udisplay_t* ctx, float v)` | `on_X_change(float value)` |
| `toggle` | yes | bool echo (STATE_UPDATE) | TOGGLE_CHANGE event | `set_X(udisplay_t* ctx, uint8_t v)` | `on_X_change(uint8_t state)` |
| `text` (ro) | no | string (STATE_UPDATE) | — | `set_X(udisplay_t* ctx, const char* s, uint8_t n)` | — |
| `text` (rw) | yes | string echo (STATE_UPDATE) | TEXT_SUBMIT event | `set_X(udisplay_t* ctx, const char* s, uint8_t n)` | `on_X_submit(const char* str, uint8_t len)` |
| `dropdown` | yes | uint8 index (STATE_UPDATE) | SELECTION_CHANGE event | `set_X(udisplay_t* ctx, uint8_t index)` | `on_X_change(uint8_t index)` |
| `label` | no | — | — | — | — |
| `separator` | no | — | — | — | — |
| `section` | no (container) | — | — | — | — |
| `row` | no (container) | — | — | — | — |
| `grid` | no (container) | — | — | — | — |
| `dpad` | no (container) | — | — | — | — |

---

## Widget Types

---

### `display`

Numeric read-only display. Renders the latest float value pushed by the device.
No user interaction — the client never sends events for this widget type.

```
Device ──STATE_UPDATE(float)──► Client renders value
```

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"display"` | yes | — | |
| `label` | string | no | — | Shown above or beside the value. Max 32 chars. |
| `unit` | string | no | — | Unit suffix (e.g. `"V"`, `"°C"`, `"Hz"`). Max 16 chars. |
| `format` | string | no | `"%.2f"` | printf-style format applied to the raw float before display. Max 32 chars. |
| `displayStyle` | `"default"` \| `"large"` | no | `"default"` | `"large"` renders as a full-width hero block with 32px bold value — for primary instrument readings. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). This widget renders with that theme's colors instead of the app-wide active theme. |

**Example:**

```yaml
temp_display:
  type: display
  label: "Temperature"
  unit: "°C"
  format: "%.1f"
  displayStyle: large
```

**Generated C API:**

```c
#include "libudisplay/udisplay.h"
#include "udisplay_ui.h"

extern udisplay_t g_ctx; /* one instance per live connection — see libudisplay/udisplay.h */

void someUpdateFunction(float temp) {
    set_temp_display(&g_ctx, temp);
}

// No handler — output only
```

**Generated C++ API:**

`udisplay-gen build --lang cpp` emits `udisplay_ui.hpp` instead of `.h`/`.c`. Every
widget becomes a member of a generated `udisplay_ui::UDisplay` class, named after its
YAML key, instead of a set of free functions — construct one `UDisplay` instance and
call through it. Handlers differ by build flag: the default build (`--lang cpp`)
stores them as raw function pointers; adding `--modern` switches every handler to
`std::function<...>` instead, which is what makes lambda handlers possible (see
`button` below). Setters are unaffected by that flag — identical in both variants.
The default build compiles as C++98; `--modern` requires C++11. The two variants
also spell the `button-group` / `dropdown` enum *types* differently — see
[C++ API: default vs `--modern`](#c-api-default-vs---modern).

```cpp
#include "libudisplay/udisplay.h"
#include "udisplay_ui.hpp"

using namespace udisplay_ui;

static UDisplay ui;

void someUpdateFunction(float temp) {
    ui.temp_display.set(temp);
}

// No handler — output only
```

---

### `led`

Boolean indicator. Renders as a colored dot with an optional label. Can be used
standalone or as a child of a `button` (rendered inline on the button face).

State is always **device-authoritative**: the client never flips the LED optimistically.
It stays in its last known state until a STATE_UPDATE arrives.

```
Device ──STATE_UPDATE(bool)──► Client renders dot ON/OFF
```

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"led"` | yes | — | |
| `label` | string | no | — | Shown beside the dot (standalone) or on the button face (child). Max 32 chars. |
| `color` | string (hex) | no | `#00d4aa` | Active/on color of the dot. Must be `#rrggbb`. Off-state is always `#2a2a4a`. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). |

**Example (standalone):**

```yaml
status_led:
  type: led
  label: "Active"
```

**Example (as button child — see `button` section):**

```yaml
power_btn:
  type: button
  label: "Power"
  widgets:
    power_led:
      type: led
      label: "PWR"
```

**Generated C API:**

```c
#include "libudisplay/udisplay.h"
#include "udisplay_ui.h"

extern udisplay_t g_ctx;

void someUpdateFunction(uint8_t active) {
    set_status_led(&g_ctx, active);                  // standalone
    set_power_btn_power_led(&g_ctx, active);          // child LED — see `button` below
}

// No handler — output only
```

**Generated C++ API:**

```cpp
#include "libudisplay/udisplay.h"
#include "udisplay_ui.hpp"

using namespace udisplay_ui;

static UDisplay ui;

void someUpdateFunction(bool active) {
    ui.status_led.set(active);                // standalone
    ui.power_btn.power_led.set(active);        // child LED — see `button` below
}

// No handler — output only
```

---

### `rgbled`

Full-colour RGB indicator. Renders as a filled dot whose colour is set by the device at
runtime. Use this for hardware RGB LEDs (WS2812, SK6812, etc.) where the device pushes
an arbitrary colour rather than a simple on/off state.

State is **device-authoritative**: the client never changes the dot colour without a
STATE_UPDATE.

```
Device ──STATE_UPDATE(int32 0x00RRGGBB)──► Client renders dot in that colour
```

Value `0` (black) renders the dot as off (`#2a2a4a`). Alpha is ignored — only the
low 24 bits (R, G, B) are used.

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"rgbled"` | yes | — | |
| `label` | string | no | — | Shown beside the dot. Max 32 chars. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). |

**Example:**

```yaml
status_rgb:
  type: rgbled
  label: "Status"
```

**Generated C API:**

```c
#include "libudisplay/udisplay.h"
#include "udisplay_ui.h"

extern udisplay_t g_ctx;

void someUpdateFunction(int32_t rgb) {
    set_status_rgb(&g_ctx, rgb);   // 0x00RRGGBB packed, 0 = off
}

// No handler — output only
```

**Generated C++ API:**

```cpp
#include "libudisplay/udisplay.h"
#include "udisplay_ui.hpp"

using namespace udisplay_ui;

static UDisplay ui;

void someUpdateFunction(uint32_t rgb) {
    ui.status_rgb.set(rgb);   // 0x00RRGGBB packed, 0 = off
}

// No handler — output only
```

---

### `button`

Momentary push button. Sends three events to the device per interaction.
No optimistic state change — the device drives any resulting state via STATE_UPDATE.

Supports child widgets rendered inline, at compact scale, on the button face,
declared under `widgets:` — the same key every other container widget (`row`/`grid`)
uses. Accepts any number of `led`, `rgbled`, `display`, or `label` children, plus a
nested `row` or `grid` of those same types (for multi-widget or vertical face
layouts) — the client renders the face via one embedded `RowWidget`, reusing the
same recursive `WidgetDelegate`/`RowWidget`/`GridWidget` machinery top-level `row`/
`grid` already use. The restriction applies recursively: a nested `row`/`grid`'s own
`widgets:` are just as restricted, at every depth. Interactive controls
(`toggle`, `slider`, `text`, `dropdown`, `button`, `button-group`) are never allowed
anywhere in a button's face — schema-enforced (`udisplay-gen validate` rejects them)
— because they'd create a second, overlapping touch target on top of the button's
own `MouseArea`. `section` face nesting is out of scope, tracked separately.

```
User presses     ──BUTTON_PRESS(0x06)──► Device        on_X_press()   ← start motion
User releases    ──BUTTON_RELEASE(0x07)─► Device        on_X_release() ← stop motion
  (within bounds)─BUTTON_CLICK(0x01)──► Device        on_X_click()   ← optional confirm
User cancels     ──BUTTON_RELEASE(0x07)─► Device        on_X_release() ← emergency stop
```

Firmware wires up only the handlers it needs. Unused handlers stay NULL and are silently skipped.

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"button"` | yes | — | |
| `label` | string | no | — | Text on the button face. Max 32 chars. |
| `shape` | `"rect"` \| `"circle"` \| `"square"` | no | `"rect"` | `"circle"` for icon/action buttons; `"square"` for gamepad-style layouts. |
| `widgets` | object | no | — | Named child widgets — `led`, `rgbled`, `display`, `label`, or a nested `row`/`grid` of those (see note above). Every child (at any depth) gets a `parent.child` ID path; `led`/`rgbled`/`display` children also get a setter. `label` children get an ID but no setter (same as a standalone `label`); a nested `row`/`grid` gets its own `parent.<row>` ID and, like any `row`/`grid`, adds its key to its children's names only with `namespace: true` (the button itself always does: `parent.<child>`). |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). Colors the button's own face (fill/label via the theme's `button`/`button_text` tokens) and cascades to face children with no `style:` of their own (see [Container-level style cascading](#per-widget-style-reference)). |

Button color is **not** a free-form per-widget attribute. It comes from the
`button` / `button_text` tokens of the button's *effective* theme (see
[Global Stylesheet](#global-stylesheet) below): its own `style:`, else the nearest
styled ancestor's, else the app-wide active theme. An earlier revision of this
schema had a per-button `color:` hex attribute; it was removed when the global
stylesheet feature shipped — to recolor a button, point its `style:` (or an
ancestor's) at a named theme instead:

```yaml
delete_btn:
  type: button
  label: "Delete"
  style: warning        # button face uses warning's button/button_text
  widgets:
    text:
      type: label
      text: "Delete"    # inherits warning; set style: here to override
```

`udisplay-gen validate` is the hard gate for excluded interactive types — the client
itself parses device-supplied YAML directly, with no runtime schema validation, so it
stays permissive: an excluded type found anywhere in a button's face (at any depth)
emits a Warning diagnostic but still parses and renders, as defense in depth for
firmware YAML that bypasses `validate` entirely.

**Example (flat face — most common case):**

```yaml
power_btn:
  type: button
  label: "Power"
  shape: circle
  widgets:
    power_led:
      type: led
      label: "PWR"
```

In the generated header this produces:
- `WIDGET_ID_POWER_BTN` — the button
- `WIDGET_ID_POWER_BTN_POWER_LED` — the LED child
- `set_power_btn_power_led(udisplay_t* ctx, uint8_t v)` — setter for the LED
- `on_power_btn_press`, `on_power_btn_release`, `on_power_btn_click` — handler fields in `udisplay_ui_handlers_t`

**Example (nested face — vertical layout via a single `grid` child):**

```yaml
power_btn:
  type: button
  label: "Power"
  widgets:
    face:
      type: grid
      columns: 1
      widgets:
        power_label:
          type: label
          text: "PWR"
          labelStyle: caption
        power_led:
          type: led
```

The button is a namespace for its face; `face` (the grid container) is transparent
like any `row`/`grid` without `namespace: true`. The generated header produces
`WIDGET_ID_POWER_BTN_POWER_LED` and `set_power_btn_power_led(udisplay_t* ctx, uint8_t v)`
(C++: `ui.power_btn.power_led.set(...)`). `face` itself gets `WIDGET_ID_POWER_BTN_FACE`,
and `power_label` gets `WIDGET_ID_POWER_BTN_POWER_LABEL` (ID only, no setter — same
as any standalone `label`).

**Generated C API:**

No setter — the device does not push state to buttons. All three handlers
(`on_X_press`, `on_X_release`, `on_X_click`) are fields on `udisplay_ui_handlers_t`;
wire up only the ones you need:

```c
#include "libudisplay/udisplay.h"
#include "udisplay_ui.h"

static udisplay_t g_ctx;
static int g_power_on = 0;

static void handle_power_btn(void)
{
    g_power_on = !g_power_on;
    set_power_btn_power_led(&g_ctx, (uint8_t)g_power_on);
}

static const udisplay_ui_handlers_t g_handlers = {
    // ...
    .on_power_btn_press = handle_power_btn,
    // ...
};
```

**Generated C++ API:**

A button with no `widgets:` face is a plain `ButtonWidget` member; a button that
declares a face (like `power_btn` above) gets a derived class of `ButtonWidget` with one
member per face child, nested the same way as the generated names
(`ui.power_btn.power_led` and `ui.power_btn.face` for the grid example above). Lambda
handlers require `--lang cpp --modern` — the plain `--lang cpp` build stores handlers
as raw function pointers, which a capturing lambda can't convert to.

```cpp
#include "libudisplay/udisplay.h"
#include "udisplay_ui.hpp"

using namespace udisplay_ui;

static UDisplay ui;

static int g_power_on = 0;

int main(/* ... */) {

    /* Lambda event handlers — the defining feature of the --modern variant */
    ui.power_btn.on_press = []() {
        g_power_on = !g_power_on;
        ui.power_btn.power_led.set((bool)g_power_on);
    };

}
```

---

### `button-group`

Exclusive-select button group: at most one item is selected at a time.
Renders as a wrapping grid. For a directional pad, use the [`dpad`](#dpad)
container type instead. dpad has no selection/setter, so it doesn't belong
here (a `button-group`'s only reason to exist as a distinct widget type,
versus placing several `button`s in a grid, is its exclusive-select
semantics).

Selection is **device-authoritative** (Design Principle 1). Pressing an item
sends that item's ordinary BUTTON_PRESS / BUTTON_RELEASE / BUTTON_CLICK events
with the **item's** widget ID. It does *not* select the item. The firmware
decides whether to accept the selection and, if it does, calls the group's
generated setter. The setter sends a STATE_UPDATE on the **group's** widget ID
whose `uint8` value is the selected item's widget ID. Only then does the client
move the selection ring. A rejected press simply never gets a STATE_UPDATE, so
the previous selection stays visible.

```
Client                                      Device (firmware)
  │ user taps "Turbo"                          │
  ├──EVENT(mode_sel.turbo, button_press)──────►│ on_mode_sel_turbo_press()
  │   (no local selection change)              │   accept? ── no ──► nothing sent,
  │                                            │   │yes               old selection stays
  │                                            │ set_mode_sel(ctx, WIDGET_ID_MODE_SEL_TURBO)
  │◄──STATE_UPDATE(mode_sel, uint8=turbo id)───┤
  │ ring moves to "Turbo"                      │
  │                                            │ clear_mode_sel(ctx)
  │◄──STATE_UPDATE(mode_sel, uint8=0)──────────┤
  │ no item selected                           │
```

No item is selected until the device sends the first STATE_UPDATE, so push the
initial selection from your client-ready callback. `0` means "no selection".
IDs `0x00`–`0x0F` are reserved, so `0` can never be a real item. `set` and
`clear` are reserved item names (they are methods on the generated C++ and
Python group objects), so `udisplay-gen validate` rejects them.

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"button-group"` | yes | — | |
| `label` | string | no | — | Optional group label shown above the group. Max 32 chars. |
| `layout` | `"grid"` | no | `"grid"` | Items laid out in a wrapping grid. Only `"grid"` is supported. |
| `items` | object | yes | — | Named items; minimum 2. Each item gets its own widget ID. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). Colors this group's own chrome (item fill, border, label), and cascades to its items (see [Container-level style cascading](#per-widget-style-reference)). |

**`button-group-item` sub-attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `label` | string | yes | — | Text on the item button. Max 32 chars. |
| `style` | string | no | — | References a named theme from the top-level `style:` block. Overrides the group's cascaded/explicit style for this item only — explicit item style always wins, matching every other widget's resolution order (see [Container-level style cascading](#per-widget-style-reference)). |

**Example:**

```yaml
mode_sel:
  type: button-group
  label: "Mode"
  layout: grid
  items:
    fast:
      label: "Fast"
    slow:
      label: "Slow"
    turbo:
      label: "Turbo"
```

**Generated C API:**

`set_<group>(ctx, item_id)` selects an item and `clear_<group>(ctx)` deselects
all. The symbolic item values are the items' own widget-ID macros
(`WIDGET_ID_<GROUP>_<ITEM>`), so firmware never hardcodes a number. Each item
also gets three handlers; wire up only the ones you need:

```c
#include "libudisplay/udisplay.h"
#include "udisplay_ui.h"

static udisplay_t g_ctx;
static int g_rate_multiplier = 1;
static int g_turbo_allowed = 1;   /* e.g. cleared on over-temperature */

static void handle_fast_press(void)
{
    g_rate_multiplier = 2;
    set_mode_sel(&g_ctx, WIDGET_ID_MODE_SEL_FAST);    /* confirm selection */
}

static void handle_slow_press(void)
{
    g_rate_multiplier = 1;
    set_mode_sel(&g_ctx, WIDGET_ID_MODE_SEL_SLOW);
}

static void handle_turbo_press(void)
{
    if (!g_turbo_allowed) return;                     /* rejected: no STATE_UPDATE,
                                                         the old item stays selected */
    g_rate_multiplier = 4;
    set_mode_sel(&g_ctx, WIDGET_ID_MODE_SEL_TURBO);
}

static void handle_client_ready(void)
{
    set_mode_sel(&g_ctx, WIDGET_ID_MODE_SEL_SLOW);    /* initial selection */
}

static const udisplay_ui_handlers_t g_handlers = {
    .on_client_ready         = handle_client_ready,
    // ...
    .on_mode_sel_fast_press  = handle_fast_press,
    .on_mode_sel_slow_press  = handle_slow_press,
    .on_mode_sel_turbo_press = handle_turbo_press,
    // ...
};

/* Elsewhere: drop the selection entirely */
/*   clear_mode_sel(&g_ctx);                 */
```

**Generated C++ API:**

The group gets its own derived class holding one `ButtonItem` member per item,
plus an `Item` enum (the values are the items' widget IDs) and
`set()` / `clear()`. The enumerators are `ModeSelWidget::Item::fast` in both
variants; the enum *type* is `ModeSelWidget::Item::Value` in the default (C++98)
build and `ModeSelWidget::Item` with `--modern` (see
[C++ API: default vs `--modern`](#c-api-default-vs---modern)).

Default build (`--lang cpp`), function-pointer handlers:

```cpp
#include "libudisplay/udisplay.h"
#include "udisplay_ui.hpp"

using namespace udisplay_ui;

static UDisplay ui;

static ModeSelWidget::Item::Value g_mode = ModeSelWidget::Item::slow;

static void select_mode(ModeSelWidget::Item::Value item)
{
    g_mode = item;
    ui.mode_sel.set(g_mode);   // confirm selection
}

static void on_ready()   { ui.mode_sel.set(g_mode); }
static void on_fast()    { select_mode(ModeSelWidget::Item::fast); }
static void on_slow()    { select_mode(ModeSelWidget::Item::slow); }

int main(/* ... */) {
    ui.on_client_ready        = on_ready;
    ui.mode_sel.fast.on_press = on_fast;
    ui.mode_sel.slow.on_press = on_slow;

    // ui.mode_sel.clear();   // no item selected
}
```

With `--modern`, lambda handlers (see `button` above for why they need it):

```cpp
#include "libudisplay/udisplay.h"
#include "udisplay_ui.hpp"

using namespace udisplay_ui;

static UDisplay ui;

static int g_rate_multiplier = 1;

int main(/* ... */) {
    ui.on_client_ready = []() { ui.mode_sel.set(ModeSelWidget::Item::slow); };

    ui.mode_sel.fast.on_press  = []() { g_rate_multiplier = 2; ui.mode_sel.set(ModeSelWidget::Item::fast); };
    ui.mode_sel.slow.on_press  = []() { g_rate_multiplier = 1; ui.mode_sel.set(ModeSelWidget::Item::slow); };
    ui.mode_sel.turbo.on_press = []() { g_rate_multiplier = 4; ui.mode_sel.set(ModeSelWidget::Item::turbo); };

    // ui.mode_sel.clear();   // no item selected
}
```

**Generated MicroPython API:**

`set()` takes the item attribute itself (or its `WIDGET_ID_*` constant);
`clear()` deselects all.

```python
import ui

u = ui.UI(send=my_send)

def on_fast():
    u.mode_sel.set(u.mode_sel.fast)     # confirm selection

u.mode_sel.fast.on_press = on_fast
u.on_client_ready = lambda: u.mode_sel.set(u.mode_sel.slow)   # initial selection
# u.mode_sel.clear()                    # no item selected
```

---

### `slider`

Numeric read-write slider. The client sends a SLIDER_CHANGE event when the user
releases the slider handle. The device responds with STATE_UPDATE to confirm the
accepted value — which may differ if the device clamps or quantizes the input.
The runtime drops a SLIDER_CHANGE whose value is NaN or ±Inf, or whose payload
is shorter than a float32, before it reaches `on_X_change`, so handlers only
ever see finite floats that were actually sent. Range is not checked
on the device side, so a handler that depends on `min`/`max` should still clamp:
any peer can send any finite value.

```
Client drag+release ──SLIDER_CHANGE(float)──► Device
Device ──────────────STATE_UPDATE(float)────► Client (echo/clamped value)
```

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"slider"` | yes | — | |
| `label` | string | no | — | Shown above the slider. Max 32 chars. |
| `min` | number | yes | — | Minimum value (inclusive). |
| `max` | number | yes | — | Maximum value (inclusive). Must be > `min`. |
| `step` | number | no | `1` | Step increment. Must be positive. |
| `unit` | string | no | — | Unit suffix beside the current value. Max 16 chars. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). |

**Example:**

```yaml
rate_slider:
  type: slider
  label: "Sample Rate"
  min: 0.1
  max: 10.0
  step: 0.1
  unit: "Hz"
```

**Generated C API:**

Clamp, update state, and echo the accepted value back:

```c
#include "libudisplay/udisplay.h"
#include "udisplay_ui.h"

static udisplay_t g_ctx;
static float g_rate_hz = 1.0f;

static void handle_rate_slider(float v)
{
    if (v < 0.1f) v = 0.1f;
    if (v > 10.0f) v = 10.0f;
    g_rate_hz = v;
    set_rate_slider(&g_ctx, g_rate_hz);   // echo accepted value
}

static const udisplay_ui_handlers_t g_handlers = {
    // ...
    .on_rate_slider_change = handle_rate_slider,
    // ...
};
```

**Generated C++ API:**

```cpp
#include "libudisplay/udisplay.h"
#include "udisplay_ui.hpp"

using namespace udisplay_ui;

static UDisplay ui;
static float g_rate_hz = 1.0f;

int main(/* ... */) {
    ui.rate_slider.on_change = [](float v) {
        if (v < 0.1f) v = 0.1f;
        if (v > 10.0f) v = 10.0f;
        g_rate_hz = v;
        ui.rate_slider.set(g_rate_hz);   // echo accepted value
    };
}
```

Lambda handlers require `--lang cpp --modern` (see `button` above for why).

---

### `toggle`

Boolean read-write toggle switch. The client sends a TOGGLE_CHANGE event on user
interaction. The device confirms the new state via STATE_UPDATE. No optimistic flip —
the widget stays in its current visual state until the device confirms.

```
Client tap ──TOGGLE_CHANGE(bool)──► Device
Device ──────STATE_UPDATE(bool)───► Client (confirmed state)
```

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"toggle"` | yes | — | |
| `label` | string | no | — | Shown beside the toggle. Max 32 chars. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). |

**Example:**

```yaml
enable_toggle:
  type: toggle
  label: "Enabled"
```

**Generated C API:**

Update state, then echo the confirmed state back:

```c
#include "libudisplay/udisplay.h"
#include "udisplay_ui.h"

static udisplay_t g_ctx;
static int g_enabled = 0;

static void handle_enable_toggle(uint8_t state)
{
    g_enabled = state;
    set_enable_toggle(&g_ctx, (uint8_t)g_enabled);   // echo confirmed state
}

static const udisplay_ui_handlers_t g_handlers = {
    // ...
    .on_enable_toggle_change = handle_enable_toggle,
    // ...
};
```

**Generated C++ API:**

```cpp
#include "libudisplay/udisplay.h"
#include "udisplay_ui.hpp"

using namespace udisplay_ui;

static UDisplay ui;
static int g_enabled = 0;

int main(/* ... */) {
    ui.enable_toggle.on_change = [](bool state) {
        g_enabled = state;
        ui.enable_toggle.set((bool)g_enabled);   // echo confirmed state
    };
}
```

Lambda handlers require `--lang cpp --modern` (see `button` above for why).

---

### `text`

String widget. Has two modes controlled by the `mode` attribute:

- **`ro`** (default) — display-only. Renders a device-pushed string. The client never
  sends events. The device pushes updates via STATE_UPDATE.
- **`rw`** — editable text field. The client sends a TEXT_SUBMIT event when the user
  confirms input (keyboard Done key or submit button) — **not** on every keystroke.
  The device may echo the accepted string back via STATE_UPDATE.

Both modes have a setter (the device can push text to display). Only `rw` mode has a handler.

```
ro: Device ──STATE_UPDATE(string)──► Client renders string

rw: Client submit ──TEXT_SUBMIT(string)──► Device
    Device ─────────STATE_UPDATE(string)──► Client (optional echo)
```

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"text"` | yes | — | |
| `label` | string | no | — | Shown above the field. Max 32 chars. |
| `mode` | `"ro"` \| `"rw"` | no | `"ro"` | `"ro"` = display-only; `"rw"` = editable. |
| `placeholder` | string | no | — | Placeholder in empty field (`rw` only). Max 64 chars. |
| `maxlength` | integer | no | `255` | Max chars user can enter (`rw` only). Range 1–255. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). |

**Example (read-write):**

```yaml
ssid_input:
  type: text
  label: "Target SSID"
  mode: rw
  placeholder: "Enter SSID"
  maxlength: 64
```

**Example (read-only):**

```yaml
status_display:
  type: text
  label: "Status"
  # mode: ro is the default — can be omitted
```

**Generated C API:**

```c
#include "libudisplay/udisplay.h"
#include "udisplay_ui.h"

extern udisplay_t g_ctx;

// Setter — push a string to display (both modes)
void someUpdateFunction(const char* status) {
    set_status_display(&g_ctx, status, (uint8_t)strlen(status));
}

// Handler — called when the user submits text (rw only)
static void handle_ssid_input(const char* str, uint8_t len)
{
    // ... store the submitted SSID ...
    set_ssid_input(&g_ctx, str, len);   // optional echo
}

static const udisplay_ui_handlers_t g_handlers = {
    // ...
    .on_ssid_input_submit = handle_ssid_input,
    // ...
};
// (no handler for ro mode)
```

**Generated C++ API:**

```cpp
#include "libudisplay/udisplay.h"
#include "udisplay_ui.hpp"

using namespace udisplay_ui;

static UDisplay ui;

// Setter — push a string to display (both modes)
void someUpdateFunction(const std::string& status) {
    ui.status_display.set(status.c_str(), (uint8_t)status.size());
}

int main(/* ... */) {
    // Handler — called when the user submits text (rw only)
    ui.ssid_input.on_submit = [](const char* str, uint8_t len) {
        // ... store the submitted SSID ...
        ui.ssid_input.set(str, len);   // optional echo
    };
    // (no handler for ro mode)
}
```

Lambda handlers require `--lang cpp --modern` (see `button` above for why).

---

### `dropdown`

Compact exclusive-select widget. Renders as a collapsed label+chevron row, expands to
a scrollable list when tapped. Covers the "too many items for a button-group" case.

The device pushes the current selection via STATE_UPDATE (VAL_UINT8, 0-based index).
The client sends a SELECTION_CHANGE event when the user picks a new item.

```
Client picks item ──SELECTION_CHANGE(index)──► Device
Device ──────────────STATE_UPDATE(index)─────► Client (confirmed selection)
```

**Capability token:** `dropdown` — reserved for future use, see
[capabilities field](#capabilities-field). Omit `capabilities:` for now; the widget
works without it.

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"dropdown"` | yes | — | |
| `label` | string | no | — | Shown above the collapsed row. Max 32 chars. |
| `items` | object | yes | — | Ordered map of `key: "Display Label"` pairs. Minimum 2 items. Keys must be lowercase snake_case. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). |

Items are listed as key/value pairs where the value is the display label:

```yaml
items:
  sta:   "Station"
  ap:    "Access Point"
  apsta: "AP + Station"
  disabled: "Off"
```

An item can't be called `off` (or `on`, `yes`, `no`, ...), even quoted: YAML
1.1 reads it as a boolean (see [YAML keys](#yaml-keys)). Name it after what it
means and put the word in the label instead.

The selection index is 0-based in YAML declaration order (`sta`=0, `ap`=1, `apsta`=2, `disabled`=3).
Items do **not** get individual widget IDs — only the dropdown itself gets one.

**Example:**

```yaml
wifi_mode:
  type: dropdown
  label: "Wi-Fi Mode"
  items:
    sta:   "Station"
    ap:    "Access Point"
    apsta: "AP + Station"
    disabled: "Off"
```

**Generated C API:**

Per-item index constants (`WIFI_MODE_STA`, `WIFI_MODE_AP`, ...) let you avoid
hardcoding indices on either side:

```c
#include "libudisplay/udisplay.h"
#include "udisplay_ui.h"

static udisplay_t g_ctx;
static uint8_t g_wifi_mode = WIFI_MODE_STA;

static void handle_wifi_mode(uint8_t index)
{
    g_wifi_mode = index;
    set_wifi_mode(&g_ctx, g_wifi_mode);   // echo confirmed selection
}

static const udisplay_ui_handlers_t g_handlers = {
    // ...
    .on_wifi_mode_change = handle_wifi_mode,
    // ...
};
```

**Generated C++ API:**

Dropdowns get their own derived class with an `Option` enum instead of the C
API's `#define` index constants. As with `button-group`, the enumerators are
`WifiModeWidget::Option::sta` in both variants, while the enum *type* is
`WifiModeWidget::Option::Value` in the default (C++98) build and
`WifiModeWidget::Option` with `--modern`. A selection index outside the item list
(only possible from a misbehaving client) is ignored, like an event for an unknown
widget ID: `on_change` is not called.

An item named after a C++ keyword gets a trailing underscore in C++ only: an item
`default` is `Option::default_` (likewise `auto_`, `delete_`, `new_`, ...), while
the C and MicroPython constants keep the plain name (`THEME_SEL_DEFAULT` in C). Two items
that end up with the same enumerator (`default` next to `default_`) are a build
error. Widget names, button-group items included, can't be C++ keywords at all:
they are also members of the generated classes.

Default build (`--lang cpp`):

```cpp
#include "libudisplay/udisplay.h"
#include "udisplay_ui.hpp"

using namespace udisplay_ui;

static UDisplay ui;
static WifiModeWidget::Option::Value g_wifi_mode = WifiModeWidget::Option::sta;

static void handle_wifi_mode(WifiModeWidget::Option::Value selection)
{
    g_wifi_mode = selection;
    ui.wifi_mode.set(g_wifi_mode);   // echo confirmed selection
}

int main(/* ... */) {
    ui.wifi_mode.on_change = handle_wifi_mode;
}
```

With `--modern` (lambda handlers):

```cpp
#include "libudisplay/udisplay.h"
#include "udisplay_ui.hpp"

using namespace udisplay_ui;

static UDisplay ui;
static WifiModeWidget::Option g_wifi_mode = WifiModeWidget::Option::sta;

int main(/* ... */) {
    ui.wifi_mode.on_change = [](WifiModeWidget::Option selection) {
        g_wifi_mode = selection;
        ui.wifi_mode.set(g_wifi_mode);   // echo confirmed selection
    };
}
```

---

### `label`

Static text decoration. Renders a heading, body, or caption text block. Content is
set in YAML at compile time and never updated via STATE_UPDATE. Gets a widget ID
(`WIDGET_ID_<NAME>`) so firmware can SET_PROPERTY it (e.g. `VISIBLE`), but no setter
and no handler.

**Capability token:** `label` — reserved for future use, see
[capabilities field](#capabilities-field). Omit `capabilities:` for now; the widget
works without it.

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"label"` | yes | — | |
| `text` | string | yes | — | The static text to render. Max 255 chars. |
| `labelStyle` | `"heading"` \| `"body"` \| `"caption"` | no | `"body"` | `heading` = bold, larger. `caption` = small, muted. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). This widget renders with that theme's colors instead of the app-wide active theme. |
| `flex` | integer | no | — | Layout weight when used as a row/grid child. Same semantics as any other widget's `flex` — see [`row`](#row). |
| `align` | `"left"` \| `"right"` \| `"center"` | no | — | Position within a row/grid cell when used as a child. Same semantics as any other widget's `align` — see [`row`](#row). Not text alignment; use `textAlign` for that. |
| `textAlign` | `"left"` \| `"right"` \| `"center"` \| `"justify"` | no | `"left"` | Text alignment within the label itself. |

**Example:**

```yaml
network_section_label:
  type: label
  text: "Network Settings"
  labelStyle: heading
```

**Generated C API:** `WIDGET_ID_<NAME>` only (for `udisplay_set_property()`); no setter,
no handler — a label has no value and sends no events.

**Generated C++ API:** a plain `Widget <name>;` member with `set_property()` /
`reset_property()` / `id()`.

---

### `separator`

Horizontal visual divider. No value, no events. Gets a widget ID (`WIDGET_ID_<NAME>`)
for SET_PROPERTY, but no setter and no handler.

**Capability token:** `label` — reserved for future use, see
[capabilities field](#capabilities-field). Omit `capabilities:` for now; the widget
works without it.

**Attributes:**

| Attribute | Type | Required | Notes |
|---|---|---|---|
| `type` | `"separator"` | yes | |
| `style` | string | no | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). |

**Example:**

```yaml
divider_1:
  type: separator
```

**Generated C API:** `WIDGET_ID_<NAME>` only (for `udisplay_set_property()`).

**Generated C++ API:** a plain `Widget <name>;` member with `set_property()` /
`reset_property()` / `id()`.

---

### `section`

Named collapsible group container. Renders a header bar with an optional label, with
children displayed vertically below it (collapsible by the user if `collapsible: true`).

With `namespace: true` the section name is a **namespace** for its children's
generated names: a child named `rate` inside a section named `advanced` is
`WIDGET_ID_ADVANCED_RATE` / `ui.advanced.rate`, so two such sections can each have a
`rate`. Without it (the default) the section is transparent: the child is
`WIDGET_ID_RATE` / `ui.rate`, and moving it in or out of the section changes no
firmware code. Either way the section itself gets its own ID, `WIDGET_ID_ADVANCED`.

**Capability token:** `layout-v2` — reserved for future use, see
[capabilities field](#capabilities-field). Omit `capabilities:` for now; the widget
works without it.

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"section"` | yes | — | |
| `label` | string | no | — | Section header label. Max 64 chars. |
| `collapsible` | boolean | no | `false` | Whether the user can collapse the section. |
| `widgets` | object | yes | — | Named child widgets. Same format as the top-level `widgets:` block. |
| `namespace` | boolean | no | `false` | Prefix the children's generated firmware names with the section's key (see above). No effect on wire IDs. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). Colors this section's own header/border, and cascades to children that have no `style:` of their own (see [Container-level style cascading](#per-widget-style-reference)). |

**Example:**

```yaml
advanced:
  type: section
  label: "Advanced"
  collapsible: true
  namespace: true
  widgets:
    rate_slider:
      type: slider
      label: "Rate"
      min: 0.1
      max: 10.0
```

**Generated C API:** `WIDGET_ID_ADVANCED` for the section itself (use it with
`udisplay_set_property()` — e.g. `VISIBLE=0` hides the section with everything in it;
`ENABLED=0` disables its whole subtree). No setter or handler. Children get their own API entries.

In the generated header this produces:
- `WIDGET_ID_ADVANCED` (the section)
- `WIDGET_ID_ADVANCED_RATE_SLIDER`
- `set_advanced_rate_slider(udisplay_t* ctx, float v)` and
  `on_advanced_rate_slider_change(float value)`

**Generated C++ API:** an `AdvancedWidget advanced;` member (a generated `Widget`
subclass: `advanced.set_property(...)`, `advanced.reset_property(...)`, `advanced.id()`)
holding the children as its own members: `ui.advanced.rate_slider.set(2.5f)`. Without
`namespace: true` (or with no children) the section is a plain `Widget` member
(`ui.advanced.set_property(...)`) and its children are members of the enclosing scope
(`ui.rate_slider`). MicroPython nests the same way (`ui.advanced.rate_slider.set(2.5)`).

---

### `row`

Horizontal layout container. Children are rendered side-by-side left-to-right.
Gets its own widget ID (for SET_PROPERTY). Transparent to its children's generated
names unless it sets `namespace: true` (same rule as [`section`](#section)).

Each child can declare a `flex: N` integer weight (N ≥ 1). Children with `flex` fill
remaining horizontal space proportionally. Children without `flex` use their implicit
width — each widget type computes this from its own content (label text width, control's
natural size, etc.), not a fixed fallback.

**Capability token:** `layout-v2` — reserved for future use, see
[capabilities field](#capabilities-field). Omit `capabilities:` for now; the widget
works without it.

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"row"` | yes | — | |
| `widgets` | object | yes | — | Named child widgets. |
| `namespace` | boolean | no | `false` | Prefix the children's generated firmware names with the row's key. No effect on wire IDs. |
| `align` | string | no | `"left"` | Default content alignment (`"left"`\|`"right"`\|`"center"`) for children that don't stretch to fill their space. A child's own `align` (below) overrides this for that one child. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). A `row` renders no chrome of its own, so this only matters as a cascade root: children with no `style:` of their own inherit it (see [Container-level style cascading](#per-widget-style-reference)). |

**Child flex/align:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `flex` | integer | no | — | Layout weight ≥ 1. Omit for auto-width. `flex: 2` = twice the width of a `flex: 1` sibling. |
| `align` | string | no | — | `"left"`\|`"right"`\|`"center"`. Overrides the row's own `align` for this one child. Omit to inherit the row's default. |

This applies uniformly to every child type, including `label` — a label's `align` positions it within the row/grid cell like any other widget. A label's own text alignment is a separate attribute, `textAlign` (see [`label`](#label)), independent of its row/grid `align`.

**Example:**

```yaml
controls_row:
  type: row
  widgets:
    enable_toggle:
      type: toggle
      label: "Enable"
      flex: 1
    rate_slider:
      type: slider
      label: "Rate"
      min: 0.0
      max: 10.0
      flex: 2
```

`rate_slider` takes twice the horizontal space of `enable_toggle`.

**Generated C API:** `WIDGET_ID_<NAME>` for the row itself (SET_PROPERTY only — no
setter, no handler). Children get their own API entries.

**Generated C++ API:** a plain `Widget` member for the row (`ui.<row>.set_property(...)`),
with its children as members of the enclosing scope (`ui.<child>`). With
`namespace: true` it is a generated `Widget` subclass holding the children
(`ui.<row>.<child>`), same as [`section`](#section).

---

### `grid`

Grid layout container. Children are placed left-to-right, wrapping to a new row every
`columns` items. Gets its own widget ID (for SET_PROPERTY). Transparent to its
children's generated names unless it sets `namespace: true` (same rule as
[`section`](#section)).

**Capability token:** `layout-v2` — reserved for future use, see
[capabilities field](#capabilities-field). Omit `capabilities:` for now; the widget
works without it.

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"grid"` | yes | — | |
| `columns` | integer | yes | — | Number of columns. Minimum 1 — `columns: 1` renders as a single-column (ColumnWidget-style) layout. |
| `widgets` | object | yes | — | Named child widgets. Auto-flow left-to-right, top-to-bottom. |
| `namespace` | boolean | no | `false` | Prefix the children's generated firmware names with the grid's key. No effect on wire IDs. |
| `align` | string | no | `"left"` | Default content alignment (`"left"`\|`"right"`\|`"center"`) for children that don't stretch to fill their cell. A child's own `align` overrides this for that one child. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). A `grid` renders no chrome of its own, so this only matters as a cascade root: children with no `style:` of their own inherit it (see [Container-level style cascading](#per-widget-style-reference)). |

Children accept the same `flex`/`align` attributes as in `row` (optional). A `flex`
ratio is only shared among children in the same virtual column (`index % columns`) —
a grid's columns are sized independently, so a high-flex item in one column can't
claim space from another column.

**Example:**

```yaml
button_grid:
  type: grid
  columns: 2
  widgets:
    btn_a:
      type: button
      label: "A"
    btn_b:
      type: button
      label: "B"
    btn_c:
      type: button
      label: "C"
    btn_d:
      type: button
      label: "D"
```

**Generated C API:** `WIDGET_ID_<NAME>` for the grid itself (SET_PROPERTY only — no
setter, no handler). Children get their own API entries.

**Generated C++ API:** a plain `Widget` member for the grid (`ui.<grid>.set_property(...)`),
with its children as members of the enclosing scope (`ui.<child>`). With
`namespace: true` it is a generated `Widget` subclass holding the children
(`ui.<grid>.<child>`), same as [`section`](#section).

---

### `dpad`

Directional pad container. Classic 5-position directional pad (cross shape). Gets its
own widget ID (for SET_PROPERTY — e.g. disable the whole pad). A dpad is always a
namespace for its buttons' generated names (`ui.<dpad>.<button>`,
`WIDGET_ID_<DPAD>_<BUTTON>`), so two dpads can both have an `up` button. It takes no
`namespace:` flag.

Unlike `button-group`, a dpad has no group-level state, selection, or setter — it's
structurally a container, not a stateful items-group (see
[`button-group`](#button-group)'s note on the distinction). Each child is an ordinary
[`button`](#button) widget carrying its own `position`, and sends its own independent
BUTTON_PRESS/BUTTON_RELEASE/BUTTON_CLICK events, exactly as if it were a standalone
button. All 5 cells render identically regardless of position — there's no special
styling for `center`.

**Capability token:** `layout-v2` — reserved for future use, see
[capabilities field](#capabilities-field). Omit `capabilities:` for now; the widget
works without it.

**Attributes:**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `type` | `"dpad"` | yes | — | |
| `widgets` | object | yes | — | Named `button` children; minimum 1. Each must declare a `position`. |
| `style` | string | no | — | References a named theme from the top-level `style:` block (see [Global Stylesheet](#global-stylesheet)). A `dpad` renders no chrome of its own, so this only matters as a cascade root: children with no `style:` of their own inherit it (see [Container-level style cascading](#per-widget-style-reference)). |

**Child `button` attributes (in addition to [`button`](#button)'s own):**

| Attribute | Type | Required | Default | Notes |
|---|---|---|---|---|
| `position` | `"top"` \| `"right"` \| `"bottom"` \| `"left"` \| `"center"` | yes | — | Placement within the dpad's cross layout. |

**Example:**

```yaml
direction:
  type: dpad
  widgets:
    up:
      type: button
      label: "▲"
      position: top
    down:
      type: button
      label: "▼"
      position: bottom
    left:
      type: button
      label: "◄"
      position: left
    right:
      type: button
      label: "►"
      position: right
    ok:
      type: button
      label: "OK"
      position: center
```

**Generated C API:** `WIDGET_ID_<NAME>` for the dpad itself (SET_PROPERTY only). Each
child button gets its own API entries, same as a standalone [`button`](#button).

**Generated C++ API:** a generated `Widget` subclass member for the dpad, with the
child buttons as its members (`ui.<dpad>.<button>.on_click = ...`), like a
[`section`](#section) with `namespace: true`.

---

## C++ API: default vs `--modern`

`--lang cpp` generates one of two variants of `udisplay_ui.hpp`:

| | Default (`--lang cpp`) | `--modern` |
|---|---|---|
| Language level | C++98 (also compiles unchanged as C++11/17/20) | C++11 or newer |
| Handlers | function pointers | `std::function` (lambdas with captures) |
| Needs `<functional>` | no | yes |
| `button-group` enum type | `ModeSelWidget::Item::Value` | `ModeSelWidget::Item` (`enum class`) |
| `dropdown` enum type | `WifiModeWidget::Option::Value` | `WifiModeWidget::Option` (`enum class`) |
| Enumerators | `ModeSelWidget::Item::fast` | `ModeSelWidget::Item::fast` |
| Non-copyable `UDisplay` | private copy operations | `= delete` |

The default variant is for toolchains without full C++11 support (ARM
Compiler 5, older IAR, GCC < 4.7) or without a C++ standard library (where
`<functional>` is missing, e.g. AVR). C++98 has no `enum class`, so the default
variant nests a plain enum in a struct, `struct Item { enum Value { ... }; };`:
the struct keeps the enumerators scoped (`Item::fast` does not collide with the
`ButtonItem` member `ui.mode_sel.fast`), and the enum is named so `set()` and
handlers keep a typed parameter. `--modern` keeps `enum class` for its stronger
type safety, which is why the type spelling differs between the variants.

**Migrating default-variant code written before C++98 support.** Only code that
names an enum *type* changes; enumerator values, `set()` calls and handler
assignments compile as before:

```diff
-static ModeSelWidget::Item g_mode = ModeSelWidget::Item::slow;
+static ModeSelWidget::Item::Value g_mode = ModeSelWidget::Item::slow;

-static void select_mode(ModeSelWidget::Item item, float multiplier)
+static void select_mode(ModeSelWidget::Item::Value item, float multiplier)

-static void on_wifi(WifiModeWidget::Option selection) { ... }
+static void on_wifi(WifiModeWidget::Option::Value selection) { ... }
```

Code that keeps the old spelling fails to compile (`conversion from
'ModeSelWidget::Item::Value' to non-scalar type 'ModeSelWidget::Item'`); it never
misbehaves silently. Switching a project between the variants needs the same
edit in the other direction.

**Differences from `enum class`.** Compared with the `--modern` enum, the default
variant's enum:

- **converts implicitly to `int`**: `ModeSelWidget::Item::fast + 1` and
  `if (g_mode)` compile. Comparing enumerators of two *different* widgets compiles
  too; GCC and Clang warn (`-Wenum-compare`). Passing a raw integer or another
  widget's enumerator to `set()` is still a compile error.
- **has no fixed underlying type**: `sizeof(ModeSelWidget::Item::Value)` is
  usually `sizeof(int)`, not 1. The wire format is unaffected (`set()` sends a
  `uint8_t`); a RAM-tight sketch can store the value in a `uint8_t` and
  `static_cast` it back.
- **leaves `Item` / `Option` as an empty struct**: it is a scope, not a value
  type. `ModeSelWidget::Item x;` compiles but is meaningless.
- works as before for `switch` (including `-Wswitch` coverage warnings), `==` /
  `!=`, function parameters and overload resolution.

The default variant includes `<stdint.h>`, which C++98 does not standardize but
every supported toolchain ships.

## capabilities field

`device.capabilities` is a reserved field with no current usage. It exists in the schema
for a planned future feature: gating widget types behind a minimum client version, so an
older client can refuse a definition it can't render instead of misbehaving silently.

That gate is not wired up yet — the client's list of recognised tokens is currently empty,
so declaring **any** capability string today causes the client to reject the connection
with "Device requires app update", regardless of which token you use. Omit `capabilities:`
entirely for every widget set today, including `dropdown`, `label`, `separator`, `section`,
`row`, and `grid` — none of them require it to function.

```yaml
device:
  name: "My Device"
  # capabilities: [...]   # do not use yet — see note above
```

Note: the `style:` block below is unrelated to `capabilities` and is safe to use with
any widget set, including base v1 definitions.

---

## Global Stylesheet

An optional top-level `style:` block defines one or more named color themes for the
whole UI. This replaced per-widget color attributes (e.g. the button's old `color:`
field) with a single place to theme a device.

```yaml
style:
  default:
    accent: "#00d4aa"
    button: "#00d4aa"
  warning:
    accent: "#f5a623"
    button: "#f5a623"

widgets:
  # ...
```

### Structure

- `style:` maps **theme names** (lowercase snake_case) to a set of color tokens.
- The `default` theme is the base every other theme cascades from: a named theme
  only needs to override the tokens it wants to change — anything it omits inherits
  from `default`, and anything `default` itself omits falls back to the client's
  built-in dark-UI defaults (see table below).
- The client renders whichever theme is currently **active**. On connect the active
  theme is always `"default"`. Omit `style:` entirely to use the built-in defaults
  unmodified.

### Color tokens

Each token accepts a CSS hex color (`#rgb`, `#rrggbb`, `#rrggbbaa`) or the keyword
`transparent`. An invalid value is silently ignored (falls back to the inherited /
default color) rather than failing validation — the schema is the authoritative
source for the current token list.

| Token | Used for | Built-in default |
|---|---|---|
| `background` | App / page background | `#0d0d1a` |
| `surface` | Card / panel surface (sliders, text fields, toggles, dropdown, section, button-group) | `#1a1a2e` |
| `text` | Body text | `#c0c0c0` |
| `text_muted` | Secondary / placeholder text | `#888888` |
| `text_heading` | Heading / prominent text (labels, dropdown selection) | `#e0e0e0` |
| `border` | Widget / component border (text field, toggle) | `#1e1e3a` |
| `line` | Horizontal separator line / bottom rule (used by most widgets) | `#1e1e3a` |
| `accent` | Primary accent color (values, sliders, LED on-state fallback) | `#00d4aa` |
| `button` | Button background | `#00d4aa` |
| `button_text` | Button label text | `#0d0d1a` |
| `led_on` | Button-face LED dot fill when on *(reserved — not yet consumed by any widget)* | `#ffffff` |
| `led_off` | Button-face LED dot fill when off *(reserved)* | `transparent` |
| `led_border` | Button-face LED dot border *(reserved)* | `#ffffff` |
| `success` | Success / positive indicator *(reserved)* | `#00d4aa` |
| `warning` | Warning / caution indicator *(reserved)* | `#f5a623` |
| `error` | Error / danger indicator *(reserved)* | `#e05555` |

A standalone `led` widget's own `color` attribute (see the `led` section above)
still overrides the `accent` token for that one widget — the stylesheet only
supplies the fallback when `color` is omitted.

### Switching themes

The Qt client exposes `controller.activeStyle` (the resolved color map for the
current theme), `controller.availableStyles` (theme names declared in the YAML),
and `controller.setActiveStyle(name)` to switch. As of this writing theme
switching is **client-side only** — there is no protocol message for the device
to trigger a theme change. A device YAML can declare
multiple themes today, but only client-initiated switching (e.g. a future
settings UI) can select anything other than `default`.

### Per-widget style reference

Every widget type accepts an optional `style:` property naming one of the
themes declared in the top-level `style:` block:

```yaml
style:
  default:
    accent: "#00d4aa"
  alarm:
    accent: "#e05555"

widgets:
  fault_display:
    type: display
    label: "Fault Code"
    style: alarm      # always renders with the "alarm" theme's colors
  status_display:
    type: display
    label: "Status"   # no style: — follows the app-wide active theme
```

`fault_display` always renders with `alarm`'s colors, regardless of which theme
is currently active app-wide. `status_display` has no explicit `style:`, so it
follows `controller.activeStyle` like any widget did before this feature —
switching the active theme changes it live, but never affects `fault_display`.

`style:` must name a theme actually declared in the `style:` block (or the
implicit `"default"`, which always exists even with no `style:` block at all) —
`udisplay-gen validate` rejects an unknown name, and the client rejects it at
parse time too. This is a different property from `display`'s `displayStyle` or
`label`'s `labelStyle` (see their own sections above) — those pick a *rendering
variant*, this picks a *color theme*; the two are independent and can be
combined freely.

#### Container-level style cascading

A `style:` on a container (`row`, `grid`, `dpad`, `section`, `button-group`, or
`button`) also cascades to descendant widgets that have no `style:` of their
own, at any nesting depth (up to the maximum nesting depth of 10, see
[`widgets` block](#widgets-block)).
Resolution order for any given widget is: **its own explicit `style:`, else
the nearest styled ancestor's `style:`, else the app-wide active theme.**

```yaml
style:
  default:
    accent: "#00d4aa"
  alarm:
    accent: "#e05555"
  night:
    accent: "#111111"

widgets:
  alarm_panel:
    type: section
    label: "Alarms"
    style: alarm        # cascade root
    widgets:
      fault_display:
        type: display   # inherits "alarm" — no style: of its own
      severity_row:
        type: row       # unstyled row, just a layout container
        widgets:
          severity_display:
            type: display
            style: night  # explicit style wins over the "alarm" ancestor
  status_display:
    type: display        # outside alarm_panel — follows the app-wide active theme
```

A widget's effective style is used both for its **own** rendering and as
the style its descendants inherit. `row`/`grid`/`dpad` render no chrome of
their own, so for them `style:` matters only as a cascade root. `button`,
`section`, and `button-group` color their own chrome with it too — a
button's face (and each button-group item's / dpad button's face) uses its
effective theme's `button`/`button_text` tokens.

**Behavior change:** before this feature, an unstyled child of a styled
`section`/`button-group` followed the app-wide active theme. It now inherits
the container's style instead — no YAML edit required to see the new
appearance on an existing device file that already set `style:` on one of
those two container types. `style:` on `button`/`button-group` items is new
acceptance — both were previously rejected outright with a parse-time
diagnostic. Button faces (standalone, button-group items, and dpad buttons)
now also follow their *effective* theme's `button`/`button_text` tokens: a
button inside a styled container picks up that container's button colors,
where it previously always used the app-wide active theme's. A named theme
that omits `button`/`button_text` fills them in from `default` (like every
other token), not from whichever theme is currently active.
