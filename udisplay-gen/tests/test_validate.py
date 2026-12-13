"""Tests for YAML validation (schema + semantic)."""
import json
import pathlib

import pytest

import udisplay_gen.validate as validate_module
from udisplay_gen.validate import (
    load_schema, semantic_errors, schema_errors, validate,
    _yaml_line_map, parse_yaml, parse_yaml_text,
)

SCHEMA = load_schema()

REPO_ROOT = pathlib.Path(__file__).parent.parent.parent

VALID_MINIMAL = {
    "device": {"name": "test"},
    "widgets": {"a": {"type": "toggle", "label": "A"}},
}


def test_valid_minimal():
    assert validate(VALID_MINIMAL, SCHEMA) == []


def test_valid_all_types(full_vocab_yaml):
    import yaml as pyyaml
    from udisplay_gen.validate import parse_yaml
    doc = parse_yaml(full_vocab_yaml)
    assert validate(doc, SCHEMA) == []


def test_unknown_widget_type():
    doc = {
        "device": {"name": "x"},
        "widgets": {"w": {"type": "stats"}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors
    assert "stats" in errors[0]
    assert "Supported types" in errors[0]


def test_valid_type_unknown_property_gives_specific_error():
    """button is a valid type; color is not a valid button property."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"power_btn": {"type": "button", "label": "Power", "color": "#e05555"}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors
    # Must NOT say "unknown widget type button"
    assert not any("unknown widget type" in e for e in errors)
    # Must mention the bad property
    assert any("color" in e for e in errors)
    # Must mention additionalProperties or similar
    assert any("not allowed" in e or "Additional" in e for e in errors)


def test_valid_type_unknown_property_not_reported_as_type_error():
    """toggle with an unknown property should not say 'unknown widget type toggle'."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"sw": {"type": "toggle", "label": "Switch", "color": "red"}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors
    assert not any("unknown widget type" in e for e in errors)


def test_line_number_in_error():
    yaml_text = (
        "device:\n"
        "  name: x\n"
        "widgets:\n"
        "  power_btn:\n"
        "    type: button\n"
        "    label: Power\n"
        "    color: '#e05555'\n"
    )
    doc = {"device": {"name": "x"},
           "widgets": {"power_btn": {"type": "button", "label": "Power", "color": "#e05555"}}}
    errors = validate(doc, SCHEMA, yaml_text=yaml_text)
    assert errors
    assert any("line" in e for e in errors)


def test_line_number_unknown_type():
    yaml_text = (
        "device:\n"
        "  name: x\n"
        "widgets:\n"
        "  w:\n"
        "    type: stats\n"
    )
    doc = {"device": {"name": "x"}, "widgets": {"w": {"type": "stats"}}}
    errors = validate(doc, SCHEMA, yaml_text=yaml_text)
    assert errors
    assert any("line" in e for e in errors)
    assert any("stats" in e for e in errors)


def test_yaml_line_map_basic():
    yaml_text = (
        "device:\n"
        "  name: x\n"
        "widgets:\n"
        "  btn:\n"
        "    type: button\n"
    )
    lm = _yaml_line_map(yaml_text)
    assert lm["device"] == 1
    assert lm["device.name"] == 2
    assert lm["widgets"] == 3
    assert lm["widgets.btn"] == 4
    assert lm["widgets.btn.type"] == 5


def test_missing_device_name():
    doc = {"device": {}, "widgets": {"a": {"type": "toggle"}}}
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_slider_missing_min_max():
    doc = {"device": {"name": "x"}, "widgets": {"s": {"type": "slider"}}}
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_slider_min_gte_max():
    doc = {
        "device": {"name": "x"},
        "widgets": {"s": {"type": "slider", "min": 10, "max": 5}},
    }
    errors = semantic_errors(doc)
    assert errors
    assert "min" in errors[0] and "max" in errors[0]


def test_slider_min_equals_max():
    doc = {
        "device": {"name": "x"},
        "widgets": {"s": {"type": "slider", "min": 5, "max": 5}},
    }
    errors = semantic_errors(doc)
    assert errors


FLT32_MAX = 3.4028234663852886e38


@pytest.mark.parametrize("field, value", [
    ("min", float("nan")), ("max", float("inf")), ("min", float("-inf")),
    ("max", 3.5e38), ("min", -3.5e38), ("max", 10 ** 40),
    ("step", float("nan")), ("step", float("inf")),
])
def test_slider_number_outside_float32_rejected(field, value):
    """TODO-062: min/max/step travel as float32 SLIDER_CHANGE values, so
    each must be finite and within float32 range (the client's YamlParser
    rejects the same). NaN would otherwise pass min < max unnoticed."""
    widget = {"type": "slider", "min": 0, "max": 10, field: value}
    doc = {"device": {"name": "x"}, "widgets": {"s": widget}}
    assert semantic_errors(doc) == [
        f"  widgets.s: slider `{field}` ({value}) must be a finite number "
        f"within float32 range"
    ]


def test_slider_float32_extremes_accepted():
    doc = {"device": {"name": "x"}, "widgets": {"s": {
        "type": "slider", "min": -FLT32_MAX, "max": FLT32_MAX, "step": FLT32_MAX}}}
    assert semantic_errors(doc) == []


def test_slider_yaml_nan_and_inf_rejected():
    """The YAML spellings PyYAML reads as non-finite floats."""
    text = ("device: {name: x}\nwidgets:\n  s:\n    type: slider\n"
            "    min: .nan\n    max: .inf\n")
    errors = validate(parse_yaml_text(text), SCHEMA, yaml_text=text)
    assert any("slider `min` (nan)" in e for e in errors)
    assert any("slider `max` (inf)" in e for e in errors)


def test_dpad_missing_position():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "pad": {
                "type": "dpad",
                "widgets": {
                    "up": {"type": "button", "label": "Up", "position": "top"},
                    "dn": {"type": "button", "label": "Down"},  # missing position
                },
            }
        },
    }
    errors = semantic_errors(doc)
    assert errors
    assert "dpad" in errors[0]
    assert "dn" in errors[0]


def test_dpad_zero_items_rejected():
    """Schema-level: dpadWidgetMap requires minProperties: 1 (mirrors
    button-group's own 2-item minimum discipline)."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"pad": {"type": "dpad", "widgets": {}}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_button_group_layout_dpad_rejected():
    """layout: dpad no longer exists on button-group — it's a separate
    `dpad` container type now (see the dpad-split design doc)."""
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "g": {
                "type": "button-group",
                "layout": "dpad",
                "items": {
                    "up": {"label": "Up"},
                    "dn": {"label": "Down"},
                },
            }
        },
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_button_widgets_key_led_accepted():
    doc = {
        "device": {"name": "x"},
        "widgets": {"b": {"type": "button", "widgets": {"c": {"type": "led"}}}},
    }
    assert validate(doc, SCHEMA) == []


def test_button_widgets_key_rgbled_accepted():
    doc = {
        "device": {"name": "x"},
        "widgets": {"b": {"type": "button", "widgets": {"c": {"type": "rgbled"}}}},
    }
    assert validate(doc, SCHEMA) == []


def test_button_widgets_key_display_accepted():
    doc = {
        "device": {"name": "x"},
        "widgets": {"b": {"type": "button", "widgets": {"c": {"type": "display"}}}},
    }
    assert validate(doc, SCHEMA) == []


def test_button_widgets_key_label_accepted():
    doc = {
        "device": {"name": "x"},
        "widgets": {"b": {"type": "button", "widgets": {"c": {"type": "label", "text": "Hi"}}}},
    }
    assert validate(doc, SCHEMA) == []


def test_button_widgets_key_multiple_children_accepted():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "b": {
                "type": "button",
                "widgets": {
                    "led1": {"type": "led"},
                    "led2": {"type": "led"},
                },
            }
        },
    }
    assert validate(doc, SCHEMA) == []


def test_button_toggle_child_rejected():
    """toggle has its own interactive control — excluded to avoid overlapping
    touch targets with the button's own tap handling."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"b": {"type": "button", "widgets": {"c": {"type": "toggle"}}}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_button_nested_button_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "b": {"type": "button", "widgets": {"c": {"type": "button", "label": "Inner"}}}
        },
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


# ── Increment 2: button face row/grid nesting ────────────────────────────

def test_button_widgets_key_row_accepted():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "b": {
                "type": "button",
                "widgets": {"face": {"type": "row", "widgets": {"c": {"type": "led"}}}},
            }
        },
    }
    assert validate(doc, SCHEMA) == []


def test_button_widgets_key_grid_accepted():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "b": {
                "type": "button",
                "widgets": {
                    "face": {
                        "type": "grid",
                        "columns": 1,
                        "widgets": {
                            "lbl": {"type": "label", "text": "Hi"},
                            "led": {"type": "led"},
                        },
                    }
                },
            }
        },
    }
    assert validate(doc, SCHEMA) == []


def test_button_grid_child_toggle_rejected():
    """The excluded-type restriction applies to a container's OWN children,
    not just the button's direct children."""
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "b": {
                "type": "button",
                "widgets": {
                    "face": {"type": "grid", "columns": 1, "widgets": {"c": {"type": "toggle"}}}
                },
            }
        },
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_button_row_grandchild_slider_rejected():
    """The restriction is recursive, not depth-1 only — a slider two levels
    deep (button -> row -> grid -> slider) must still be rejected."""
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "b": {
                "type": "button",
                "widgets": {
                    "face": {
                        "type": "row",
                        "widgets": {
                            "inner": {
                                "type": "grid",
                                "columns": 1,
                                "widgets": {
                                    "bad": {"type": "slider", "min": 0, "max": 10}
                                },
                            }
                        },
                    }
                },
            }
        },
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_button_row_grandchild_led_accepted():
    """The recursive restriction accepts allowed types at every depth, not
    just depth 1 — a led three levels deep (button -> row -> grid -> led)
    must validate cleanly."""
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "b": {
                "type": "button",
                "widgets": {
                    "face": {
                        "type": "row",
                        "widgets": {
                            "inner": {
                                "type": "grid",
                                "columns": 1,
                                "widgets": {"deep_led": {"type": "led"}},
                            }
                        },
                    }
                },
            }
        },
    }
    assert validate(doc, SCHEMA) == []


def test_button_old_children_key_rejected():
    """The legacy `children:` key is no longer valid — renamed to `widgets:`."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"b": {"type": "button", "children": {"c": {"type": "led"}}}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_camelcase_name_rejected():
    doc = {"device": {"name": "x"}, "widgets": {"MyWidget": {"type": "toggle"}}}
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_empty_widget_map_rejected():
    doc = {"device": {"name": "x"}, "widgets": {}}
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_button_group_single_item_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {"g": {"type": "button-group", "items": {"a": {"label": "A"}}}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_display_style_invalid():
    doc = {
        "device": {"name": "x"},
        "widgets": {"d": {"type": "display", "displayStyle": "xlarge"}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


# ── TODO-020: LED color property ──────────────────────────────────────────────

def test_led_color_valid():
    doc = {
        "device": {"name": "x"},
        "widgets": {"status": {"type": "led", "label": "Status", "color": "#ff0000"}},
    }
    assert validate(doc, SCHEMA) == []


def test_led_color_invalid_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {"status": {"type": "led", "label": "Status", "color": "red"}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_led_no_color_valid():
    doc = {
        "device": {"name": "x"},
        "widgets": {"status": {"type": "led", "label": "Status"}},
    }
    assert validate(doc, SCHEMA) == []


# ── TODO-021: rgbled widget ───────────────────────────────────────────────────

def test_rgbled_valid():
    doc = {
        "device": {"name": "x"},
        "widgets": {"rgb": {"type": "rgbled", "label": "Status"}},
    }
    assert validate(doc, SCHEMA) == []


def test_rgbled_no_label_valid():
    doc = {
        "device": {"name": "x"},
        "widgets": {"rgb": {"type": "rgbled"}},
    }
    assert validate(doc, SCHEMA) == []


# ── TODO-017: dropdown widget ─────────────────────────────────────────────────

def test_dropdown_valid(dropdown_yaml):
    from udisplay_gen.validate import parse_yaml
    doc = parse_yaml(dropdown_yaml)
    assert validate(doc, SCHEMA) == []


def test_dropdown_valid_inline():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "mode": {
                "type": "dropdown",
                "label": "Mode",
                "items": {"a": "Alpha", "b": "Beta"},
            }
        },
    }
    assert validate(doc, SCHEMA) == []


def test_dropdown_missing_items_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {"mode": {"type": "dropdown", "label": "Mode"}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_dropdown_single_item_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "mode": {"type": "dropdown", "label": "Mode", "items": {"only": "One"}}
        },
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


@pytest.mark.parametrize("n_items, ok", [(256, True), (257, False)])
def test_dropdown_item_count_fits_uint8_index(n_items, ok):
    """Selection indices are 0..N-1 sent as uint8 (#48); nested in a
    section to cover the recursive walk."""
    items = {f"i{n}": f"Item {n}" for n in range(n_items)}
    doc = {
        "device": {"name": "x"},
        "widgets": {"net": {"type": "section", "widgets": {
            "mode": {"type": "dropdown", "items": items},
        }}},
    }
    errors = validate(doc, SCHEMA)
    if ok:
        assert errors == []
    else:
        assert len(errors) == 1
        assert "widgets.net.mode: dropdown has 257 items; at most 256" in errors[0]


# ── TODO-018: label and separator decoration types ────────────────────────────

def test_label_valid(decorations_yaml):
    from udisplay_gen.validate import parse_yaml
    doc = parse_yaml(decorations_yaml)
    assert validate(doc, SCHEMA) == []


def test_label_valid_inline():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "hdr": {"type": "label", "text": "Network", "labelStyle": "heading"},
        },
    }
    assert validate(doc, SCHEMA) == []


def test_label_missing_text_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {"hdr": {"type": "label"}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_label_invalid_style_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {"hdr": {"type": "label", "text": "Hi", "labelStyle": "xlarge"}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


# ── Unify widget style handling (docs/designs/unify-widget-style-handling.md) ──

def test_style_unknown_stylesheet_name_rejected():
    """style: on a widget must name a stylesheet actually declared in the
    top-level style: block — not expressible in JSON Schema alone, this is
    semantic_errors()'s job."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"d": {"type": "display", "style": "alarm"}},
    }
    errors = validate(doc, SCHEMA)
    assert errors
    assert any("alarm" in e for e in errors)


def test_style_declared_stylesheet_name_accepted():
    doc = {
        "device": {"name": "x"},
        "style": {"alarm": {"accent": "#ff0000"}},
        "widgets": {"d": {"type": "display", "style": "alarm"}},
    }
    assert validate(doc, SCHEMA) == []


def test_style_implicit_default_accepted():
    """"default" is always implicitly declared, even with no style: block at
    all — matches the client's own parseStyles() behavior."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"d": {"type": "display", "style": "default"}},
    }
    assert validate(doc, SCHEMA) == []


def test_style_on_row_accepted():
    """Container-level style cascading (docs/designs/container-style-cascading.md):
    row/grid/dpad now accept style: as a cascade root, even though they still
    render no chrome of their own."""
    doc = {
        "device": {"name": "x"},
        "style": {"alarm": {"accent": "#ff0000"}},
        "widgets": {"r": {"type": "row", "style": "alarm",
                           "widgets": {"a": {"type": "toggle"}}}},
    }
    assert validate(doc, SCHEMA) == []


def test_style_on_grid_accepted():
    """Same acceptance as row, exercised separately: the C++ client and this
    JSON schema are two independently maintained implementations
    ("mirrors udisplay-client's YamlParser.cpp exactly" per schema.json's
    own comments) — a client-side loop test covering all 3 types does not
    exercise the schema.json entries at all, so each needs its own
    dedicated schema-level test."""
    doc = {
        "device": {"name": "x"},
        "style": {"alarm": {"accent": "#ff0000"}},
        "widgets": {"g": {"type": "grid", "columns": 1, "style": "alarm",
                           "widgets": {"a": {"type": "toggle"}}}},
    }
    assert validate(doc, SCHEMA) == []


def test_style_on_dpad_accepted():
    doc = {
        "device": {"name": "x"},
        "style": {"alarm": {"accent": "#ff0000"}},
        "widgets": {"d": {"type": "dpad", "style": "alarm",
                           "widgets": {"u": {"type": "button", "position": "top"}}}},
    }
    assert validate(doc, SCHEMA) == []


def test_style_unknown_stylesheet_name_on_newly_accepting_types_rejected():
    """The unknown-stylesheet-name check is a shared code path
    (_check_style_ref(), called from the same top-of-loop site for every
    widget type), so risk is low — but row/grid/dpad/button only gained
    style: acceptance in this feature, and the existing unknown-name test
    only covers the pre-existing `display` type. Exercise the combination
    directly rather than trusting the shared path by inference alone."""
    for wtype, extra in (
        ("row", {"widgets": {"a": {"type": "toggle"}}}),
        ("grid", {"columns": 1, "widgets": {"a": {"type": "toggle"}}}),
        ("dpad", {"widgets": {"u": {"type": "button", "position": "top"}}}),
        ("button", {}),
    ):
        doc = {
            "device": {"name": "x"},
            "widgets": {"w": {"type": wtype, "style": "nope", **extra}},
        }
        errors = validate(doc, SCHEMA)
        assert errors, wtype
        assert any("nope" in e for e in errors), wtype


def test_style_on_button_accepted():
    """`button` was the last type style: was rejected on — lifted for the
    same reason row/grid/dpad's rejection was lifted (docs/designs/
    container-style-cascading.md, Revision): a transparent frame becomes a
    valid cascade root once cascading exists. Per Revision 2, the style
    also colors the button's own face chrome."""
    doc = {
        "device": {"name": "x"},
        "style": {"alarm": {"accent": "#ff0000"}},
        "widgets": {"b": {"type": "button", "style": "alarm"}},
    }
    assert validate(doc, SCHEMA) == []


def test_style_on_button_face_child_accepted():
    doc = {
        "device": {"name": "x"},
        "style": {"alarm": {"accent": "#ff0000"}},
        "widgets": {"b": {"type": "button", "style": "alarm",
                           "widgets": {"lbl": {"type": "label", "text": "hi"}}}},
    }
    assert validate(doc, SCHEMA) == []


def test_style_on_button_face_child_unknown_stylesheet_rejected():
    """Closes a pre-existing gap: _semantic_errors_in_map() never recursed
    into button/button-group before (neither was in CONTAINER_TYPES), so a
    face child's unknown style: name went unvalidated regardless of button's
    own style: acceptance."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"b": {"type": "button",
                           "widgets": {"lbl": {"type": "label", "text": "hi",
                                                "style": "nope"}}}},
    }
    errors = validate(doc, SCHEMA)
    assert errors
    assert any("nope" in e for e in errors)


def test_style_on_button_group_item_accepted():
    doc = {
        "device": {"name": "x"},
        "style": {"alarm": {"accent": "#ff0000"}},
        "widgets": {"g": {"type": "button-group",
                           "items": {"a": {"label": "A", "style": "alarm"},
                                     "b": {"label": "B"}}}},
    }
    assert validate(doc, SCHEMA) == []


def test_style_on_button_group_item_unknown_stylesheet_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {"g": {"type": "button-group",
                           "items": {"a": {"label": "A", "style": "nope"},
                                     "b": {"label": "B"}}}},
    }
    errors = validate(doc, SCHEMA)
    assert errors
    assert any("nope" in e for e in errors)


def test_style_two_buttons_same_face_child_name_accepted():
    """Widget identity is compound-path-based (widget_ids.py's assign(),
    YamlParser.cpp's collectPathsRecursive()): "btn_a.icon" != "btn_b.icon".
    The button branch's fresh LOCAL seen_names set must not reject this as
    a false global duplicate — the mistake outside-voice review caught in
    the original plan sketch."""
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "btn_a": {"type": "button", "widgets": {"icon": {"type": "label", "text": "A"}}},
            "btn_b": {"type": "button", "widgets": {"icon": {"type": "label", "text": "B"}}},
        },
    }
    assert validate(doc, SCHEMA) == []


def test_style_on_section_accepted():
    doc = {
        "device": {"name": "x"},
        "style": {"alarm": {"accent": "#ff0000"}},
        "widgets": {"s": {"type": "section", "style": "alarm",
                           "widgets": {"a": {"type": "toggle"}}}},
    }
    assert validate(doc, SCHEMA) == []


def test_separator_valid():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "div1": {"type": "separator"},
            "a": {"type": "toggle", "label": "A"},
        },
    }
    assert validate(doc, SCHEMA) == []


def test_separator_extra_fields_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {"div": {"type": "separator", "label": "nope"}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


# ── TODO-009: layout containers (section, row, grid) ─────────────────────────

def test_section_valid(layout_yaml):
    from udisplay_gen.validate import parse_yaml
    doc = parse_yaml(layout_yaml)
    assert validate(doc, SCHEMA) == []


def test_section_valid_inline():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "grp": {
                "type": "section",
                "label": "Sensors",
                "collapsible": True,
                "widgets": {"volt": {"type": "display", "label": "V"}},
            }
        },
    }
    assert validate(doc, SCHEMA) == []


def test_section_missing_widgets_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {"grp": {"type": "section"}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_row_valid_inline():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "r": {
                "type": "row",
                "widgets": {
                    "relay": {"type": "toggle", "label": "Relay", "flex": 2},
                    "btn": {"type": "button", "label": "Reset"},
                },
            }
        },
    }
    assert validate(doc, SCHEMA) == []


def test_grid_valid_inline():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "g": {
                "type": "grid",
                "columns": 2,
                "widgets": {
                    "a": {"type": "toggle", "label": "A"},
                    "b": {"type": "toggle", "label": "B"},
                },
            }
        },
    }
    assert validate(doc, SCHEMA) == []


def test_grid_columns_one_valid():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "g": {
                "type": "grid",
                "columns": 1,
                "widgets": {"a": {"type": "toggle", "label": "A"}},
            }
        },
    }
    assert validate(doc, SCHEMA) == []


def test_grid_columns_zero_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "g": {
                "type": "grid",
                "columns": 0,
                "widgets": {"a": {"type": "toggle", "label": "A"}},
            }
        },
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_grid_missing_columns_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "g": {
                "type": "grid",
                "widgets": {"a": {"type": "toggle", "label": "A"}},
            }
        },
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_flex_on_widget_valid():
    doc = {
        "device": {"name": "x"},
        "widgets": {"a": {"type": "toggle", "label": "A", "flex": 3}},
    }
    assert validate(doc, SCHEMA) == []


def test_flex_zero_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {"a": {"type": "toggle", "label": "A", "flex": 0}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_align_on_row_child_valid():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "r": {
                "type": "row",
                "align": "center",
                "widgets": {"a": {"type": "toggle", "label": "A", "align": "right"}},
            }
        },
    }
    assert validate(doc, SCHEMA) == []


def test_align_invalid_value_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "r": {
                "type": "row",
                "widgets": {"a": {"type": "toggle", "label": "A", "align": "sideways"}},
            }
        },
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_label_text_align_accepts_justify():
    """label's textAlign accepts a 4th value (justify) that align does not."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"a": {"type": "label", "text": "Hi", "textAlign": "justify"}},
    }
    assert validate(doc, SCHEMA) == []


def test_label_align_does_not_accept_justify():
    """label's align is the same 3-value row/grid-position enum as every other
    widget (left/right/center) — justify is textAlign-only (text alignment),
    not a valid row-position value."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"a": {"type": "label", "text": "Hi", "align": "justify"}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_row_align_does_not_accept_justify():
    """row/grid's align is the 3-value enum (left/right/center) — justify
    is textAlign-only (text alignment), not a valid row-position value."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"r": {"type": "row", "align": "justify", "widgets": {"a": {"type": "toggle", "label": "A"}}}},
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


def test_label_align_and_text_align_together():
    """label can set both align (row/grid position) and textAlign (text
    alignment within the label) simultaneously — they are independent."""
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "r": {
                "type": "row",
                "widgets": {
                    "a": {
                        "type": "label",
                        "text": "Hi",
                        "align": "right",
                        "textAlign": "justify",
                    }
                },
            }
        },
    }
    assert validate(doc, SCHEMA) == []


# ── Semantic: generated names are unique per naming scope ───────────────────────────────────────
# A section/row/grid is transparent to generated names unless it sets
# `namespace: true` (widget_ids.py), so keys must be unique per naming scope.

def test_leaf_name_reused_inside_a_section_rejected():
    """A top-level `relay` and a `relay` in transparent section `grp` would
    both be WIDGET_ID_RELAY / ui.relay."""
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "relay": {"type": "toggle", "label": "Relay"},
            "grp": {
                "type": "section",
                "widgets": {"relay": {"type": "toggle", "label": "Relay2"}},
            },
        },
    }
    errs = semantic_errors(doc)
    assert errs == [
        "  widgets.relay, widgets.grp.relay: all named 'relay' in the generated "
        "firmware API; rename one, or set `namespace: true` on a section/row/grid "
        "that separates them"
    ]


def test_leaf_name_reused_inside_a_namespaced_section_valid():
    """With `namespace: true` they are `relay` and `grp.relay`."""
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "relay": {"type": "toggle", "label": "Relay"},
            "grp": {
                "type": "section", "namespace": True,
                "widgets": {"relay": {"type": "toggle", "label": "Relay2"}},
            },
        },
    }
    assert semantic_errors(doc) == []


def test_same_leaf_name_in_two_sections_rejected():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "sec_a": {
                "type": "section",
                "widgets": {"volt": {"type": "display", "label": "V"}},
            },
            "sec_b": {
                "type": "section",
                "widgets": {"volt": {"type": "display", "label": "V2"}},
            },
        },
    }
    errs = semantic_errors(doc)
    assert len(errs) == 1 and "widgets.sec_a.volt, widgets.sec_b.volt" in errs[0]


def test_same_leaf_name_in_two_namespaced_sections_valid():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "sec_a": {
                "type": "section", "namespace": True,
                "widgets": {"volt": {"type": "display", "label": "V"}},
            },
            "sec_b": {
                "type": "row", "namespace": True,
                "widgets": {"volt": {"type": "display", "label": "V2"}},
            },
        },
    }
    assert semantic_errors(doc) == []


def test_two_transparent_containers_with_the_same_key_rejected():
    """A transparent container is addressable (ui.controls.set_visible), so
    its own key takes a name in its scope too."""
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "a": {"type": "section", "namespace": True, "widgets": {
                "controls": {"type": "row", "widgets": {"x": {"type": "led"}}}}},
            "controls": {"type": "grid", "columns": 1,
                         "widgets": {"y": {"type": "led"}}},
            "b": {"type": "section", "widgets": {
                "controls": {"type": "row", "widgets": {"z": {"type": "led"}}}}},
        },
    }
    errs = semantic_errors(doc)
    assert len(errs) == 1
    assert "widgets.controls, widgets.b.controls" in errs[0]


def test_compound_widget_children_are_always_namespaced():
    """dpad buttons, button-group items and face children reuse keys freely."""
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "nav_a": {"type": "dpad", "widgets": {
                "up": {"type": "button", "position": "top"}}},
            "nav_b": {"type": "dpad", "widgets": {
                "up": {"type": "button", "position": "top"}}},
            "g1": {"type": "button-group", "items": {"idle": {"label": "Idle"}}},
            "g2": {"type": "button-group", "items": {"idle": {"label": "Idle"}}},
            "b1": {"type": "button", "widgets": {"icon": {"type": "led"}}},
            "b2": {"type": "button", "widgets": {"icon": {"type": "led"}}},
        },
    }
    assert semantic_errors(doc) == []


def test_unique_leaf_names_across_containers_valid():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "sec_a": {
                "type": "section",
                "widgets": {"volt": {"type": "display", "label": "V"}},
            },
            "sec_b": {
                "type": "section",
                "widgets": {"temp": {"type": "display", "label": "T"}},
            },
        },
    }
    assert semantic_errors(doc) == []


# ── TODO-026: global style: block ─────────────────────────────────────────────

def test_style_block_valid_all_tokens():
    """A named theme with all 16 known tokens must pass schema validation."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"a": {"type": "toggle", "label": "A"}},
        "style": {
            "default": {
                "background": "#0d0d1a",
                "surface": "#1a1a2e",
                "text": "#c0c0c0",
                "text_muted": "#888888",
                "text_heading": "#e0e0e0",
                "border": "#1e1e3a",
                "line": "#1e1e3a",
                "accent": "#00d4aa",
                "button": "#00d4aa",
                "button_text": "#0d0d1a",
                "led_on": "#ffffff",
                "led_off": "transparent",
                "led_border": "#ffffff",
                "success": "#00d4aa",
                "warning": "#f5a623",
                "error": "#e05555",
            }
        },
    }
    assert validate(doc, SCHEMA) == []


def test_style_block_unknown_token_rejected():
    """An unknown token name inside a named theme must be rejected (additionalProperties: false)."""
    doc = {
        "device": {"name": "x"},
        "widgets": {"a": {"type": "toggle", "label": "A"}},
        "style": {
            "default": {"backgrnd": "#0d0d1a"},  # typo: backgrnd instead of background
        },
    }
    errors = schema_errors(doc, SCHEMA)
    assert errors


# --- Schema file location (TODO-035: root udisplay.schema.json is canonical, the
# bundled copy under udisplay_gen/schema/ is a symlink to it, not a hand copy) ---

def test_schema_is_symlink_to_root():
    """Regression guard: if a future change replaces the symlink with a hand copy
    again, this must fail loudly instead of letting the two files silently drift."""
    assert validate_module._BUNDLED_SCHEMA.is_symlink()
    assert (
        validate_module._BUNDLED_SCHEMA.resolve()
        == (REPO_ROOT / "udisplay.schema.json").resolve()
    )


def test_load_schema_happy_path():
    schema = load_schema()
    assert schema["$id"] == "udisplay.schema.json"
    assert "displayWidget" in schema["$defs"]


def test_load_schema_friendly_error_on_corrupt_file(tmp_path, monkeypatch):
    """On Windows, a Git checkout without core.symlinks=true replaces the symlink
    with a plain-text placeholder file. Simulate that and check the error names
    the actual cause instead of a bare JSONDecodeError."""
    placeholder = tmp_path / "udisplay.schema.json"
    placeholder.write_text("../../../udisplay.schema.json")
    monkeypatch.setattr(validate_module, "_BUNDLED_SCHEMA", placeholder)

    with pytest.raises(json.JSONDecodeError) as exc_info:
        load_schema()
    assert "core.symlinks" in str(exc_info.value)


def test_debug_state_validates_against_root_schema():
    """Regression test for TODO-035's content merge: debug_state (used by
    udisplay-client's design-mode preview) must validate against the schema
    SCHEMA now resolves to (the root file, via the symlink).

    Previously depended on udisplay-client/debug.yaml, an external sample
    file with no test-suite ownership -- it was deleted (2026-09-10,
    "Remove debug.yaml") without updating this test, silently breaking
    coverage for a feature (design-mode preview) that is still very much
    alive in udisplay-client (DeviceController::startDesignMode(),
    WidgetDef.h's debug-mode preview value). Inlined so this test owns its
    own fixture and can't be broken by an unrelated file deletion again."""
    doc = parse_yaml_text(
        "device:\n"
        "  name: debug state fixture\n"
        "widgets:\n"
        "  volt:\n"
        "    type: display\n"
        "    label: Voltage\n"
        "    debug_state: 3.3\n"
        "  power_led:\n"
        "    type: led\n"
        "    debug_state: true\n"
        "  status_rgb:\n"
        "    type: rgbled\n"
        "    debug_state: 65280\n"
    )
    assert schema_errors(doc, SCHEMA) == []


@pytest.mark.parametrize("reserved", ["set", "clear"])
def test_button_group_reserved_item_key_rejected(reserved):
    """`set`/`clear` are the generated group's own methods (C++ and Python) —
    an item with that key would collide with them in every backend, so the
    validator rejects it once for all of them."""
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "g": {
                "type": "button-group",
                "items": {reserved: {"label": "A"}, "b": {"label": "B"}},
            }
        },
    }
    assert schema_errors(doc, SCHEMA) == []
    errors = semantic_errors(doc)
    assert any(f"g.{reserved}" in e and "reserved" in e for e in errors)


def test_button_group_non_reserved_item_keys_accepted():
    doc = {
        "device": {"name": "x"},
        "widgets": {
            "g": {
                "type": "button-group",
                "items": {"setup": {"label": "A"}, "clearance": {"label": "B"}},
            }
        },
    }
    assert validate(doc, SCHEMA) == []
