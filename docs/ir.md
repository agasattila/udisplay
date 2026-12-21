# uDisplay UI IR Specification

**IR version:** 1
**Status:** Normative. `udisplay-gen` (encoder) and the Qt client (decoder) MUST
implement this document. The schema is [`ir.cddl`](ir.cddl).

---

## Purpose

The UI IR is the binary form of a uDisplay UI definition. `udisplay-gen` validates
the YAML and encodes it as IR. The IR is the blob the device serves during
bootstrap (`docs/protocol.md`) and the input of the Merkle scheme (`docs/merkle.md`).
The client decodes the IR and never sees the YAML.

The IR is a compact declarative representation of the YAML, not a serialized client
model:

- It carries only the attributes written in the YAML.
- The client owns the defaults (§5), style resolution and the style cascade.
- Everything the UI needs is in the regular IR. Information that only design mode
  needs is in an optional debug section (§7) that only `udisplay-gen serve` adds.

Any discrepancy between this document and an implementation is a bug in the
implementation, not in this document.

---

## 1. Blob

```
blob = zlib( CBOR( 55799( ir-root ) ) )
```

- **CBOR** (RFC 8949) with deterministic encoding (§8).
- **The magic** is the CBOR self-describe tag 55799, bytes `d9 d9 f7`, wrapping the
  top-level map. Anything else is rejected before decoding.
- **Compression** is zlib (RFC 1950) at level 6.

---

## 2. Top level

| Key | Content | Present |
|---|---|---|
| 0 | `ir_version`, unsigned integer, `1` | always, and always the first key |
| 1 | Device map (below) | always |
| 2 | Stylesheets (§6) | if the YAML declares any stylesheet |
| 3 | Top-level nodes (§3), in YAML declaration order, at least one | always |
| 4 | Debug section (§7) | only in blobs `udisplay-gen serve` builds |

**Device map:**

| Key | Content | Present |
|---|---|---|
| 0 | `device.name` | always |
| 1 | `device.version` | if written |
| 2 | `device.description` | if written |

`ir_version` is the only extension mechanism. Within one version, unknown keys, codes,
types or values are errors.

---

## 3. Nodes

Every widget of the YAML tree is one node, containers and decorations included.

| `NodeKey` | Content | Present |
|---|---|---|
| 0 | `WidgetCode` | always |
| 1 | Wire ID, 0x10–0xFF (`docs/protocol.md`, Widget ID Assignment) | always |
| 2 | Children array, at least one node, in YAML declaration order | always on section, row, grid, dpad and button-group; on a button only if it has face widgets; never on any other widget |
| 3 | Fields map, `FieldCode` → value (§4) | if any attribute is written |

**`WidgetCode`:**

| Code | Widget | Code | Widget |
|---:|---|---:|---|
| 0 | display | 8 | dropdown |
| 1 | led | 9 | label |
| 2 | rgbled | 10 | separator |
| 3 | button | 11 | section |
| 4 | button-group | 12 | row |
| 5 | slider | 13 | grid |
| 6 | toggle | 14 | dpad |
| 7 | text | 15 | button-group item |

**Hierarchy:**

- A button's children are its face widgets: display, led, rgbled, label, and rows and
  grids that contain only these.
- A dpad's children are buttons, and each of them has a `position`.
- A button-group's children are button-group items, at least two. Items appear nowhere
  else.
- Dropdown options are not nodes. They are the `items` field of the dropdown.

YAML keys are not in the regular IR. The node tree replaces the key path, and the
debug section (§7) carries the keys for design mode. `namespace` only affects
generated firmware names and is not encoded. `debug_state` is never part of the IR:
`serve` sends it as STATE_UPDATE.

---

## 4. Fields

The fields map holds exactly the attributes written in the YAML (§5). **R** marks a
required field; every other field is optional. The last column is the client default
for `ir_version` 1, used when the field is absent.

| Code | Field | Value | Used by | Default when absent |
|---:|---|---|---|---|
| 0 | `label` | text | all except label, separator, row, grid and dpad; **R** on button-group items | empty |
| 1 | `enabled` | bool | every widget | true |
| 2 | `visible` | bool | every widget | true |
| 3 | `mode` | 0 ro, 1 rw | text | ro |
| 4 | `style` | stylesheet index (§6) | every widget except rows and grids on a button face | inherited from the nearest styled ancestor, else the active stylesheet |
| 5 | `flex` | unsigned integer ≥ 1 | all except button-group items | automatic width |
| 6 | `align` | 0 left, 1 right, 2 center | all except button-group items | the parent row's or grid's `align`; else left |
| 7 | `unit` | text | display, slider | empty |
| 8 | `format` | text | display | `%.2f` |
| 9 | `displayStyle` | 0 default, 1 large | display | default |
| 10 | `color` | `#rrggbb` | led | `#00d4aa` |
| 11 | `shape` | 0 rect, 1 circle, 2 square | button | rect |
| 12 | `position` | 0 top, 1 right, 2 bottom, 3 left, 4 center | button; **R** on a button inside a dpad | none |
| 13 | `min` | float | slider **R** | — |
| 14 | `max` | float | slider **R** | — |
| 15 | `step` | float | slider | 1 |
| 16 | `placeholder` | text | text | empty |
| 17 | `maxlength` | 1–255 | text | 255 |
| 18 | `items` | array of 2–256 option labels, in index order | dropdown **R** | — |
| 19 | `text` | text | label **R**; text (initial text) | empty |
| 20 | `labelStyle` | 0 heading, 1 body, 2 caption | label | body |
| 21 | `textAlign` | 0 left, 1 right, 2 center, 3 justify | label | left |
| 22 | `collapsible` | bool | section | false |
| 23 | `columns` | unsigned integer ≥ 1 | grid **R** | — |
| 24 | `layout` | 0 grid | button-group | grid |

A widget may carry only the fields listed for its type. Enumerated values are encoded
as the unsigned integers in the table. Colors and other text values are UTF-8 strings, exactly as written in the YAML.

### 4.1 System properties (fields 1–4)

Fields 1–4 have the same numbers as the runtime properties `ENABLED`, `VISIBLE`,
`MODE` and `STYLE` of SET_PROPERTY (`docs/protocol.md`, Standard Properties).

- The field is the property's **initial value**. RESET_PROPERTY returns the property to
  it, or to the default in §4 when the YAML doesn't set the attribute. A reconnect
  starts every widget from these values again.
- `enabled: false` and `visible: false` on a container apply to its whole subtree, the
  same as at runtime. Being disabled or hidden by an ancestor does not change a
  child's own value.
- `mode` is an ordinary runtime property. The client accepts a `text_submit` only while
  the field is `rw`.

### 4.2 Text widget initial text

Field 19 on a `text` widget is the text shown until the first STATE_UPDATE for it,
and again after a reconnect. It is no longer than the widget's `maxlength`, counted
the same way `maxlength` counts. Under `serve`, a `debug_state` STATE_UPDATE replaces
it after bootstrap.

### 4.3 Floats

`min`, `max` and `step` are IEEE 754 float32 values (§8). They must be finite, with
`max > min` and `step > 0`, checked after rounding to float32. No other field in
`ir_version` 1 holds a float. NaN and ±Inf are valid CBOR values; finite-only is a
rule of these fields, not of the CBOR layer.

---

## 5. Defaults and compatibility

- **The encoder writes an attribute exactly when it is written in the YAML**, even
  when its value equals the default. It never compares against defaults.
- **The client owns the defaults.** It starts each widget from the defaults of the
  blob's `ir_version` and applies the fields it receives.
- **Every default is fixed for its `ir_version`, appearance included.** A client
  release alone never changes one. Changing one needs a new `ir_version`, and the
  client keeps the old defaults for older blobs.
- **A new attribute** gets a new `FieldCode` and a new `ir_version`. Its default must
  reproduce the behavior from before the attribute existed, so older blobs look and
  act the same.

The defaults of `ir_version` 1 are the last column of §4, the LED color `#00d4aa`, and
these built-in token colors:

| Code | Token | Color | Code | Token | Color |
|---:|---|---|---:|---|---|
| 0 | `background` | `#0d0d1a` | 8 | `button` | `#00d4aa` |
| 1 | `surface` | `#1a1a2e` | 9 | `button_text` | `#0d0d1a` |
| 2 | `text` | `#c0c0c0` | 10 | `led_on` | `#ffffff` |
| 3 | `text_muted` | `#888888` | 11 | `led_off` | `transparent` |
| 4 | `text_heading` | `#e0e0e0` | 12 | `led_border` | `#ffffff` |
| 5 | `border` | `#1e1e3a` | 13 | `success` | `#00d4aa` |
| 6 | `line` | `#1e1e3a` | 14 | `warning` | `#f5a623` |
| 7 | `accent` | `#00d4aa` | 15 | `error` | `#e05555` |

The code column is the `TokenCode` used in stylesheets (§6).

---

## 6. Stylesheets

- Key 2 is an array of token maps, `TokenCode` → color. A map holds only the tokens
  written in the YAML. Stylesheet names are not in the regular IR.
- **The array position is the stylesheet index**, which the `style` field and the
  runtime STYLE property use.
- **Index 0 is always `default`.** When key 2 is present, entry 0 is always stored,
  as an empty map if the YAML declares no `default`. When key 2 is absent, only
  index 0 exists, with the built-in tokens.
- Entries 1 and up are the named stylesheets, sorted by name.
- The client resolves each stylesheet as built-in defaults (§5), then `default`, then
  the stylesheet's own tokens. The cascade then applies per widget, through the
  `style` field.
- The client selects stylesheets by index only. Names appear only in the debug
  section (§7), for display in design mode.

---

## 7. Debug section

`udisplay-gen serve` adds key 4. Production blobs never carry it. Its presence is the
design-mode flag.

| Key | Content | Present |
|---|---|---|
| 0 | Wire ID → the widget's own YAML key | always |
| 1 | Dropdown wire ID → option keys, in index order | if there are dropdowns |
| 2 | Stylesheet index → stylesheet name, for indexes 1 and up | if there are named stylesheets |

- The client rebuilds a key path such as `status.flow` by joining the keys along the
  node tree. Without the section, keys, option keys and stylesheet names are empty.
- The section holds no `debug_state` values and nothing derived from comments,
  whitespace or source positions. Editing only those does not change the Merkle root.
- Debug strings are exempt from the 255-byte string limit.

---

## 8. Encoding

- **Deterministic CBOR** (RFC 8949 §4.2.1): shortest integer and length forms,
  definite lengths, map keys sorted bytewise. The encoder always produces it, so
  the same YAML always gives the same bytes. The decoder does not require sorted keys
  or shortest forms, with one exception: key 0 (`ir_version`) comes first.
- **The version is checked first.** The magic and `ir_version` keep their place in
  every future version. The decoder reads them before validating anything else, so a
  blob newer than the client always gives "update the app", never "malformed". A
  client decodes every `ir_version` up to its own.
- **Map keys** are unsigned integers everywhere.
- **Floats** are float32, written as f16 when that is exact, else f32. f64 is
  rejected. `step: 0.1` arrives as the float32 nearest 0.1 (`fa 3d cc cc cd`). The
  decoder widens f16 to float32.
- **Strings** are at most 255 UTF-8 bytes. Debug strings are exempt.
- **Compression** is zlib level 6. Builds are reproducible for a given zlib
  implementation; another deflate implementation may produce different bytes, but
  firmware and blob always come from the same build.

---

## 9. Limits

| Limit | Value |
|---|---:|
| Compressed blob | 65,536 bytes |
| Chunks | 256 |
| Decompressed IR | 1,048,576 bytes, enforced while inflating |
| Widget nesting depth | 10 |
| Widgets | 240 (wire IDs 0x10–0xFF) |
| String | 255 UTF-8 bytes |
| CBOR container nesting | 32 |

- The client checks the chunk count in the HANDSHAKE, before it allocates or requests
  anything.
- `udisplay-gen` enforces every limit at build time.
- The deepest valid IR, a dropdown at widget depth 10, uses 23 nested CBOR containers.

---

## 10. Validation

The decoder validates in two layers. A blob that fails either is rejected as a whole,
and a cached blob that fails is evicted. `udisplay-gen` applies the same rules at
build time, so a valid YAML document never produces an invalid blob.

**Layer 1, CBOR.** It knows nothing about widgets.

- The magic is present, the CBOR is well-formed, and nothing follows the top-level
  item.
- Only these types occur: unsigned integer, text string, array, map, bool, f16 and
  f32. No tag follows the magic.
- Lengths are definite, map keys are unique, and strings are valid UTF-8.
- No declared length exceeds the remaining input. The decompressed size and CBOR
  nesting limits hold.

**Layer 2, IR.**

- `ir_version` is supported.
- Widget, field and token codes are known.
- Each widget has its required fields and only the fields its type accepts.
- Types and value ranges are correct: enum ranges, the 255-byte string limit and color
  formats. The slider rules of §4.3 hold. A text widget's initial `text` is no longer
  than its `maxlength`.
- Wire IDs are unique and in range. Style indexes exist. Debug wire IDs exist and
  refer to widgets of the right type.
- The number of dropdown option keys equals the number of labels. The debug
  stylesheet names cover exactly indexes 1 and up.
- The hierarchy of §3 holds, and the widget-count and depth limits hold.

The CDDL schema covers most of layer 2. Unique wire IDs, existing style indexes, the
debug cross-references, float width, the slider rules, the `maxlength` check, and the
depth and widget-count limits are checked in code.

---

## 11. Example

```yaml
device:
  name: "Pump"
  version: "1.2"
  description: "Basement pump"
style:
  default:
    background: "#101010"
  dark:
    accent: "#ff8800"
widgets:
  status:
    type: section
    label: "Status"
    widgets:
      flow:
        type: display
        label: "Flow"
        unit: "l/min"
        format: "%.2f"        # equals the default, but written: so it is encoded
      rate:
        type: slider
        label: "Rate"
        min: 0
        max: 10
        step: 0.5
        style: dark
        enabled: false        # initial value of the ENABLED property
      mode:
        type: dropdown
        label: "Mode"
        items:
          auto: "Auto"
          manual: "Manual"
        debug_state: auto     # not in the IR
      ssid:
        type: text
        mode: rw
        text: "pump-01"       # initial text
```

In CBOR diagnostic notation (`_1` marks a half-precision float):

```
55799({                                         / d9 d9 f7: the magic /
  0: 1,                                         / ir_version /
  1: {0: "Pump", 1: "1.2", 2: "Basement pump"}, / name, version, description /
  2: [                                          / stylesheets /
    {0: "#101010"},                             / 0: default, background only /
    {7: "#ff8800"}                              / 1: "dark", accent only /
  ],
  3: [
    {0: 11, 1: 16,                              / section, wire ID 0x10 /
     2: [
       {0: 0, 1: 17, 3: {0: "Flow", 7: "l/min", 8: "%.2f"}},
       {0: 5, 1: 19, 3: {0: "Rate", 1: false, 4: 1,       / enabled false, style 1 /
                         13: 0.0_1, 14: 10.0_1, 15: 0.5_1}},
       {0: 8, 1: 18, 3: {0: "Mode", 18: ["Auto", "Manual"]}},
       {0: 7, 1: 20, 3: {3: 1, 19: "pump-01"}}            / mode rw, initial text /
     ],
     3: {0: "Status"}}
  ],
  4: {                                          / debug: only in blobs serve builds /
    0: {16: "status", 17: "flow", 18: "mode", 19: "rate", 20: "ssid"},
    1: {18: ["auto", "manual"]},
    2: {1: "dark"}
  }
})
```

Wire IDs follow `docs/protocol.md` (sorted key paths), so `mode` (0x12) comes before
`rate` (0x13) although it is declared after it.

Without the debug section the CBOR is 175 bytes, 177 after zlib; the YAML is 776
bytes, 369 after zlib. With the debug section it is 235 bytes, 219 after zlib.

```
d9 d9 f7 a4 00 01 01 a3 00 64 50 75 6d 70 01 63 31 2e 32 02 6d 42 61 73
65 6d 65 6e 74 20 70 75 6d 70 02 82 a1 00 67 23 31 30 31 30 31 30 a1 07
67 23 66 66 38 38 30 30 03 81 a4 00 0b 01 10 02 84 a3 00 00 01 11 03 a3
00 64 46 6c 6f 77 07 65 6c 2f 6d 69 6e 08 64 25 2e 32 66 a3 00 05 01 13
03 a6 00 64 52 61 74 65 01 f4 04 01 0d f9 00 00 0e f9 49 00 0f f9 38 00
a3 00 08 01 12 03 a2 00 64 4d 6f 64 65 12 82 64 41 75 74 6f 66 4d 61 6e
75 61 6c a3 00 07 01 14 03 a2 03 01 13 67 70 75 6d 70 2d 30 31 03 a1 00
66 53 74 61 74 75 73
```

---

## 12. Design decisions

Recorded from the #85 review ([revision 1][r1], [revision 2][r2],
[revision 3][r3], [approval][ok]).

- **Integer keys.** Measured on the demos and a 220-widget document: string keys made
  the blob larger than today's zlib-compressed YAML in every case; integer keys made
  it smaller.
- **Sparse, not explicit.** Only written attributes are encoded, and the client owns
  the defaults. This keeps the IR a declaration of the YAML rather than a snapshot of
  the client model, and makes every default part of the `ir_version` contract.
- **Size** (bytes after zlib level 6, raw CBOR in parentheses):

  | Input | YAML | zlib(YAML) | IR | vs zlib(YAML) | IR with debug section |
  |---|---:|---:|---:|---:|---:|
  | demo01 | 1931 | 664 | 459 (555) | −31% | 631 (816) |
  | demo04 | 1937 | 678 | 475 (570) | −30% | 645 (831) |
  | demo05 | 745 | 297 | 182 (195) | −39% | 253 (278) |
  | synthetic, 220 widgets | 17160 | 1906 | 1467 (4822) | −23% | 2338 (6704) |

  demo02 and demo03 are near-copies of demo01; demos 06 and 07 have no YAML.
- **FieldCodes 1–4 equal the property IDs**, so one table serves the IR and
  SET_PROPERTY.
- **CDDL validator:** `zcbor`, as a `udisplay-gen` dev dependency (#87). It accepts
  f64 where the schema says f16 or f32 and doesn't support `.regexp`, so float width
  and color formats have their own tests.

[r1]: https://github.com/agasattila/udisplay/issues/85#issuecomment-7743857680
[r2]: https://github.com/agasattila/udisplay/issues/85#issuecomment-7890477036
[r3]: https://github.com/agasattila/udisplay/issues/85#issuecomment-7894393845
[ok]: https://github.com/agasattila/udisplay/issues/85#issuecomment-7925464870
