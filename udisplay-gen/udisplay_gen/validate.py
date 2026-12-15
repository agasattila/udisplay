# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 Attila Agas

"""
YAML validation for uDisplay definitions.
Schema validation (JSON Schema) + semantic checks not expressible in schema.
"""
from __future__ import annotations

import heapq
import json
import re
import pathlib

import jsonschema
import yaml

# Bundled schema — a symlink to the repo-root udisplay.schema.json (the canonical
# copy). Real installs (pip install .) get a dereferenced regular file; editable
# installs and the dev checkout read straight through the symlink.
_BUNDLED_SCHEMA = pathlib.Path(__file__).parent / "schema" / "udisplay.schema.json"

# Supported types listed in validation errors (kept in sync with schema oneOf)
SUPPORTED_TYPES = [
    "display", "led", "rgbled", "button", "button-group", "slider", "toggle", "text",
    "dropdown", "label", "separator",
    "section", "row", "grid", "dpad",
]

# The container type set is shared with ID assignment (TODO-007).
from .widget_ids import (  # noqa: E402
    CONTAINER_TYPES, describe_name_collision, name_path_collisions,
    widget_limit_error,
)

# button-group item keys that would collide with the generated group's own
# set()/clear() methods (C++ class members, Python attributes)
BUTTON_GROUP_RESERVED_ITEM_KEYS = {"set", "clear"}


# A dropdown selection is its item's 0-based position (0..N-1), sent as a
# uint8 -- so at most 256 items are addressable. The generated C++ dispatch
# range-checks the index against N before casting it to the enum.
MAX_DROPDOWN_ITEMS = 256


def load_schema() -> dict:
    with _BUNDLED_SCHEMA.open() as f:
        try:
            return json.load(f)
        except json.JSONDecodeError as e:
            raise json.JSONDecodeError(
                f"{_BUNDLED_SCHEMA} did not parse as JSON ({e.msg}). If this file "
                "is a Git-for-Windows checkout, symlinks may have been checked out "
                "as plain text placeholders instead of real links — run "
                "`git config core.symlinks true` and re-clone/checkout.",
                e.doc, e.pos,
            ) from e


def parse_yaml(path: str | pathlib.Path) -> dict:
    with open(path) as f:
        return yaml.safe_load(f)


def parse_yaml_text(text: str) -> dict:
    return yaml.safe_load(text)


# What a plain mapping key that YAML 1.1 doesn't read as a string reads as
# instead (PyYAML's implicit resolvers). The `<<` merge key and null get
# their own messages.
_KEY_KINDS = {
    "tag:yaml.org,2002:bool": "a boolean",
    "tag:yaml.org,2002:int": "an integer",
    "tag:yaml.org,2002:float": "a float",
    "tag:yaml.org,2002:timestamp": "a timestamp",
    "tag:yaml.org,2002:value": "a value key",
}
_STR_TAG = "tag:yaml.org,2002:str"


def mapping_key_error(yaml_text: str) -> str | None:
    """The error text for the first mapping key, in document order, that
    isn't a plain string, or None if every key is one. udisplay-client's
    YamlParser.cpp mappingKeyError() rejects the same keys with the same
    text, verbatim, so both tools derive identical widget paths:

    - a YAML 1.1 implicit non-string (`yes`, `off`, `0x10`, `1.5`,
      `2026-01-01`; PyYAML converts these, yaml-cpp keeps the text), so a
      widget `yes:` would be WIDGET_ID_TRUE. Quoting it, single-quoting it
      or tagging it `!!str` doesn't help (issue #70): a key must be a string
      however it is written, so no key ever needs quoting.
    - a null key (empty, `~`, `null`, quoted or not)
    - a `<<` merge key (PyYAML merges, yaml-cpp 0.8 doesn't), quoted or not
    - an alias, mapping or sequence used as a key, or a key with any
      explicit tag other than `!!str`
    - the same key twice in one mapping (PyYAML keeps the last, yaml-cpp
      the first)

    Scans the event stream, so it visits every node once, never expands an
    alias and never recurses."""
    def error(mark, problem: str) -> str:
        return f"line {mark.line + 1}, column {mark.column + 1}: {problem}"

    def key_error(event, keys: set) -> str | None:
        mark = event.start_mark
        if isinstance(event, yaml.AliasEvent):
            return error(mark, "mapping key is an alias; keys must be strings")
        if not isinstance(event, yaml.ScalarEvent):
            return error(mark, "mapping key is a mapping or sequence; keys must be strings")
        value = event.value
        if event.tag not in (None, "!", _STR_TAG):
            return error(mark, f"mapping key '{value}' has an explicit non-string tag; "
                               f"keys must be strings")
        # How the key would read written plain, whatever its quoting or tag.
        # A trailing newline (only a quoted key can have one) never reads
        # as anything else: PyYAML's resolver regexes end in `$`, which
        # also matches before a final "\n", but the client's anchored
        # QRegularExpressions don't.
        tag = (_STR_TAG if value.endswith("\n")
               else _resolver.resolve(yaml.ScalarNode, value, (True, False)))
        if tag == "tag:yaml.org,2002:null":
            return error(mark, "mapping key is null (empty, ~ or null); "
                               "keys must be strings")
        if tag == "tag:yaml.org,2002:merge":
            return error(mark, "YAML merge keys (<<) are not supported; "
                               "write the keys out")
        if tag != _STR_TAG:
            return error(mark, f"mapping key '{value}' reads as {_KEY_KINDS[tag]} "
                               f"in YAML 1.1, not a string; rename it "
                               f"(quoting is not enough)")
        if value in keys:
            return error(mark, f"duplicate mapping key '{value}'")
        keys.add(value)
        return None

    # One frame per open collection: a mapping's keys so far and whether
    # its next node is a key, or None for a sequence.
    stack: list = []

    def node_done() -> None:
        if stack and stack[-1] is not None:
            stack[-1][1] = not stack[-1][1]

    for event in yaml.parse(yaml_text):
        if isinstance(event, (yaml.MappingEndEvent, yaml.SequenceEndEvent)):
            stack.pop()
            node_done()
            continue
        if not isinstance(event, yaml.NodeEvent):
            continue
        frame = stack[-1] if stack else None
        if frame is not None and frame[1]:
            problem = key_error(event, frame[0])
            if problem:
                return problem
        if isinstance(event, yaml.MappingStartEvent):
            stack.append([set(), True])
        elif isinstance(event, yaml.SequenceStartEvent):
            stack.append(None)
        else:
            node_done()
    return None


_resolver = yaml.resolver.Resolver()


ROOT_NOT_MAPPING_ERROR = "YAML root is not a mapping"

# The maps whose keys are names (a widget's, an item's, a theme's): what each
# must map those names to, for map_shape_error()'s message.
_NAME_MAPS = {
    "widgets": "widget names to widgets",
    "items": "item names to items",
    "style": "theme names to themes",
}
# The widget types whose `items:` is a map of item names.
_ITEM_MAP_TYPES = ("button-group", "dropdown")


def map_shape_error(yaml_text: str) -> str | None:
    """The error text for the first name map, in document order, whose value
    isn't a mapping (a list, a scalar or empty), or None if there is none
    (issue #79). udisplay-client's YamlParser.cpp mapShapeError() reports
    the same text, verbatim. The name maps are the top-level `widgets:` and
    `style:`, every widget's `widgets:`, and a button-group's or dropdown's
    `items:`; the line and column are those of the key, so an empty value
    has a position too.

    Run it on a document known to have a mapping root, plain string keys
    (mapping_key_error()) and no widget past MAX_NESTING_DEPTH or
    MAX_WIDGETS (widget_limit_error()): it follows the same edges as the
    limit walk, plus dropdown items, and visits every widget an alias
    expands to."""
    def value(mapping: yaml.MappingNode, field: str, found: list):
        for key, val in mapping.value:
            if key.value == field:
                if isinstance(val, yaml.MappingNode):
                    return val
                found.append((key.start_mark.line, key.start_mark.column,
                              field))
                return None
        return None

    root = yaml.compose(yaml_text, Loader=yaml.SafeLoader)
    if not isinstance(root, yaml.MappingNode):
        return None
    found: list = []
    value(root, "style", found)
    stack = [value(root, "widgets", found)]
    while stack:
        widgets = stack.pop()
        if widgets is None:
            continue
        for _, widget in widgets.value:
            if not isinstance(widget, yaml.MappingNode):
                continue
            wtype = next((v.value for k, v in widget.value
                          if k.value == "type"
                          and isinstance(v, yaml.ScalarNode)), None)
            stack.append(value(widget, "widgets", found))
            if wtype in _ITEM_MAP_TYPES:
                value(widget, "items", found)
    if not found:
        return None
    line, column, field = min(found)
    return (f"line {line + 1}, column {column + 1}: '{field}' must be a "
            f"mapping of {_NAME_MAPS[field]}")


# What propertyNames in udisplay.schema.json allows for every name map: a
# lowercase snake_case identifier. ASCII only ([a-z] on a str is), and
# fullmatch, not the schema's `^...$` through re.search: `$` also matches
# before a final "\n", so "lamp\n" would pass (issue #75).
_NAME_RE = re.compile(r"[a-z][a-z0-9_]*")

# button-group and dropdown are the widget types whose `items:` keys are
# names (button-group items get widget IDs, dropdown items get enumerators).
_ITEM_NAME_TYPES = ("button-group", "dropdown")


# At most this many name errors are listed; the rest are counted in one
# closing "and N more bad names" line (YamlParser.cpp kMaxNameErrors). A
# document can hold ~100k bad names (entries that aren't maps never count
# toward MAX_WIDGETS).
MAX_NAME_ERRORS = 20

# A name longer than this many code points is shown cut short
# (YamlParser.cpp kMaxShownNameLength).
MAX_SHOWN_NAME_LENGTH = 64

# Characters a name error escapes as \uHHHH (\UHHHHHHHH past U+FFFF)
# although they're printable in YAML: C1 controls, and the format, line
# separator and bidirectional controls that would hide or reorder text in
# the message, plus lone surrogates (a "\ud800" escape). A fixed list, not
# Unicode's Cf category, so that this and YamlParser.cpp isInvisible()
# agree without a Unicode table.
_INVISIBLE = (
    (0x0080, 0x009F), (0x00AD, 0x00AD), (0x061C, 0x061C),
    (0x180E, 0x180E), (0x200B, 0x200F), (0x2028, 0x202E),
    (0x2060, 0x2064), (0x2066, 0x206F), (0xFEFF, 0xFEFF),
    (0xFFF9, 0xFFFB), (0xE0001, 0xE0001), (0xE0020, 0xE007F),
    (0xD800, 0xDFFF),
)


def _shown_name(name: str) -> tuple[str, bool]:
    """A name as name errors and their paths print it, and whether it was
    cut short: backslash and quote escaped as \\\\ and \\', \\n and \\t,
    other ASCII controls as \\xHH, _INVISIBLE characters as \\uHHHH, so
    every shown name reads back as exactly one name and a "lamp\\n" key
    doesn't split the message. Only the first MAX_SHOWN_NAME_LENGTH code
    points are shown. YamlParser.cpp shownName() writes the same text."""
    out = []
    for c in name[:MAX_SHOWN_NAME_LENGTH]:
        cp = ord(c)
        if c in "\\'":
            out.append("\\" + c)
        elif c == "\n":
            out.append("\\n")
        elif c == "\t":
            out.append("\\t")
        elif cp < 0x20 or cp == 0x7F:
            out.append(f"\\x{cp:02x}")
        elif any(lo <= cp <= hi for lo, hi in _INVISIBLE):
            out.append(f"\\U{cp:08x}" if cp > 0xFFFF else f"\\u{cp:04x}")
        else:
            out.append(c)
    return "".join(out), len(name) > MAX_SHOWN_NAME_LENGTH


def _quoted_name(name: str) -> str:
    """`name` quoted for a message: 'name', or 'first 64 code points'...
    when cut short. Quotes inside are escaped, so the dots after the
    closing quote can't be part of the name."""
    shown, cut = _shown_name(name)
    return f"'{shown}'" + ("..." if cut else "")


def _path_segment(name: str) -> str:
    """`name` as one segment of an error's widget path: shown the same
    way, a cut one ending in "..."."""
    shown, cut = _shown_name(name)
    return shown + ("..." if cut else "")


def name_error_details(yaml_text: str) -> tuple[list[tuple[str, str, str]], int]:
    """The first MAX_NAME_ERRORS names that aren't lowercase snake_case
    identifiers (`^[a-z][a-z0-9_]*$`), in document order, as
    (message, owner, field), and how many more there were (issue #75).
    owner is the path of the widget whose map holds the name ("" at top
    level, segments shown as names are), field the map: "widgets", "items"
    or "style". udisplay-client's YamlParser.cpp nameErrors() reports the
    same messages, verbatim, under the same owner and field.

    Names are the keys of the schema's six name maps: every `widgets:` map
    (top level, row/grid/section, button face, dpad), the `items:` of a
    button-group or dropdown, and the theme names under the top-level
    `style:`. Follows the same edges as widget_limit_error() (every
    `widgets:` map of a widget that is a mapping, whatever its type), so
    run it only after that check passed: the recursion is then at most
    MAX_NESTING_DEPTH deep. A map an alias repeats is checked once, so its
    names are reported once and the walk is linear in the document's
    size. Only the listed names are worded."""
    root = yaml.compose(yaml_text)
    if not isinstance(root, yaml.MappingNode):
        return [], 0
    # (line, column, kind, key node, owner, field): ordered by position,
    # then kind (a map aliased both as `widgets` and as `items`).
    found: list[tuple[int, int, str, yaml.Node, str, str]] = []
    # An alias is the same node object: each map is checked (and walked)
    # once, so a map aliased many times costs once, not once per alias.
    seen: set[tuple[int, str]] = set()

    def value_of(node: yaml.MappingNode, key: str):
        for key_node, value_node in node.value:
            if key_node.value == key:
                return value_node
        return None

    def check(node, kind: str, owner: str, field: str) -> list:
        """Checks the keys of mapping `node`; returns its (key, value)
        pairs, or [] if it isn't a mapping or was already checked."""
        if not isinstance(node, yaml.MappingNode) or (id(node), kind) in seen:
            return []
        seen.add((id(node), kind))
        for key_node, _ in node.value:
            if not _NAME_RE.fullmatch(key_node.value):
                mark = key_node.start_mark
                found.append((mark.line, mark.column, kind, key_node, owner, field))
        return node.value

    def walk_widgets(node, prefix: str) -> None:
        for key_node, widget in check(node, "widget", prefix, "widgets"):
            if not isinstance(widget, yaml.MappingNode):
                continue
            segment = _path_segment(key_node.value)
            path = f"{prefix}.{segment}" if prefix else segment
            walk_widgets(value_of(widget, "widgets"), path)
            type_node = value_of(widget, "type")
            if (isinstance(type_node, yaml.ScalarNode)
                    and type_node.value in _ITEM_NAME_TYPES):
                check(value_of(widget, "items"), "item", path, "items")

    walk_widgets(value_of(root, "widgets"), "")
    check(value_of(root, "style"), "theme", "", "style")
    listed = heapq.nsmallest(MAX_NAME_ERRORS, found, key=lambda f: f[:3])
    details = [
        (f"line {line + 1}, column {column + 1}: {kind} name "
         f"{_quoted_name(key_node.value)} must be lowercase snake_case: a letter "
         f"a-z, then letters a-z, digits or underscores", owner, field)
        for line, column, kind, key_node, owner, field in listed
    ]
    return details, len(found) - len(listed)


def name_errors(yaml_text: str) -> list[str]:
    """The error text for the first MAX_NAME_ERRORS names that aren't
    lowercase snake_case identifiers, in document order, then
    "and N more bad names" if there were more; [] if every name is one.
    See name_error_details()."""
    details, omitted = name_error_details(yaml_text)
    errors = [message for message, _, _ in details]
    if omitted:
        errors.append(f"and {omitted} more bad name{'' if omitted == 1 else 's'}")
    return errors


def _yaml_line_map(yaml_text: str) -> dict[str, int]:
    """Build a map from dot-paths to 1-based line numbers using YAML's CST."""
    def walk(node: yaml.Node, prefix: str) -> dict[str, int]:
        out: dict[str, int] = {}
        if isinstance(node, yaml.MappingNode):
            for key_node, value_node in node.value:
                key = key_node.value
                path = f"{prefix}.{key}" if prefix else key
                out[path] = key_node.start_mark.line + 1
                out.update(walk(value_node, path))
        elif isinstance(node, yaml.SequenceNode):
            for i, item_node in enumerate(node.value):
                path = f"{prefix}[{i}]"
                out[path] = item_node.start_mark.line + 1
                out.update(walk(item_node, path))
        return out

    root = yaml.compose(yaml_text)
    return walk(root, "") if root else {}


def _find_matching_branch_errors(oneOf_error: jsonschema.ValidationError,
                                 type_value: str) -> list[jsonschema.ValidationError]:
    """
    From a oneOf ValidationError, return sub-errors from the branch whose schema
    has properties.type.const == type_value. Returns [] if not found.
    """
    for ctx_err in oneOf_error.context:
        schema = ctx_err.schema
        type_const = (schema.get("properties") or {}).get("type", {}).get("const")
        if type_const == type_value:
            return list(ctx_err.context) if ctx_err.context else [ctx_err]
    return []


def _end_anchored(pattern: str) -> str:
    """`pattern` with a final `$` made `\\Z`. Every schema pattern is written
    `^...$`, which in JSON Schema's ECMA-262 dialect matches the whole
    string; in Python's re, `$` also matches before a final "\\n", so
    "lamp\\n" or "#ff0000\\n" would pass (issue #75)."""
    if pattern.endswith("$") and not pattern.endswith("\\$"):
        return pattern[:-1] + r"\Z"
    return pattern


def _pattern(validator, pattern: str, instance, schema):
    """jsonschema's `pattern` keyword, with _end_anchored() patterns."""
    if validator.is_type(instance, "string") and not re.search(
            _end_anchored(pattern), instance):
        yield jsonschema.ValidationError(f"{instance!r} does not match {pattern!r}")


_Validator = jsonschema.validators.extend(jsonschema.Draft7Validator,
                                          {"pattern": _pattern})


def schema_errors(doc: dict, schema: dict,
                  line_map: dict[str, int] | None = None) -> list[str]:
    """
    Run JSON Schema validation. Returns a list of human-readable error strings.
    Detects unknown widget types and unknown properties on valid widget types.
    When line_map is provided (built from raw YAML text), line numbers are included.
    """
    if line_map is None:
        line_map = {}
    errors: list[str] = []
    validator = _Validator(schema)

    for error in sorted(validator.iter_errors(doc), key=lambda e: list(e.path)):
        path = ".".join(str(p) for p in error.path) if error.path else "(root)"
        line = line_map.get(path)
        line_sfx = f" (line {line})" if line else ""

        if (
            error.validator == "oneOf"
            and "widgets" in str(list(error.path))
            and isinstance(error.instance, dict)
            and "type" in error.instance
        ):
            bad_type = error.instance.get("type", "<unknown>")
            if bad_type in SUPPORTED_TYPES:
                # Valid type but bad properties — report the specific branch errors.
                branch_errs = _find_matching_branch_errors(error, bad_type)
                if branch_errs:
                    for be in branch_errs:
                        be_parts = list(be.path)
                        be_path = (
                            path + "." + ".".join(str(p) for p in be_parts)
                            if be_parts else path
                        )
                        be_line = line_map.get(be_path) or line
                        be_sfx = f" (line {be_line})" if be_line else ""
                        errors.append(f"  {be_path}{be_sfx}: {be.message}")
                else:
                    errors.append(
                        f"  {path}{line_sfx}: invalid `{bad_type}` widget definition"
                    )
            else:
                errors.append(
                    f"  {path}{line_sfx}: unknown widget type `{bad_type}`. "
                    f"Supported types: {', '.join(SUPPORTED_TYPES)}"
                )
        else:
            errors.append(f"  {path}{line_sfx}: {error.message}")

    return errors


def _check_style_ref(style_ref: str | None, style_names: set[str],
                      widget_path: str) -> list[str]:
    """Shared "style: names a declared stylesheet" check — every widget type
    accepts style: now (button, the last rejected type, was lifted in
    docs/designs/container-style-cascading.md's Revision). Factored out
    since this same check now runs from 3 sites: the main per-widget loop
    below, the button-face recursion, and the button-group items loop."""
    # A style: that isn't a string is a schema error already.
    if not isinstance(style_ref, str) or style_ref in style_names:
        return []
    return [
        f"  {widget_path}: style '{style_ref}' is not declared in the "
        f"top-level style: block"
    ]


def _semantic_errors_in_map(widgets: dict, path_prefix: str,
                            style_names: set[str]) -> list[str]:
    """
    Recursive semantic check for a widget map.
    - slider min < max
    - dropdown has at most MAX_DROPDOWN_ITEMS items
    - dpad's button children must all have position
    - style: names a declared stylesheet (containers, button face children
      and button-group items included)

    Generated-name uniqueness is checked once for the whole tree in
    semantic_errors(), not per map.
    """
    errors: list[str] = []
    # A value of the wrong type below (a `widgets:` or `items:` list, a
    # non-numeric slider bound) is a schema error already: skip the check
    # rather than crash on it (issue #79).
    if not isinstance(widgets, dict):
        return errors

    for key, widget in widgets.items():
        if not isinstance(widget, dict):
            continue
        wtype = widget.get("type")
        widget_path = f"{path_prefix}.{key}" if path_prefix else f"widgets.{key}"

        errors.extend(_check_style_ref(widget.get("style"), style_names, widget_path))

        if wtype in CONTAINER_TYPES:
            sub_widgets = widget.get("widgets", {})
            if wtype == "dpad" and isinstance(sub_widgets, dict):
                missing = [
                    k for k, v in sub_widgets.items()
                    if isinstance(v, dict) and "position" not in v
                ]
                if missing:
                    errors.append(
                        f"  {widget_path}: dpad requires `position` on every child "
                        f"button; missing: {', '.join(missing)}"
                    )
            errors.extend(_semantic_errors_in_map(sub_widgets, widget_path, style_names))
            continue

        if wtype == "button":
            errors.extend(_semantic_errors_in_map(
                widget.get("widgets", {}), widget_path, style_names))

        if wtype == "button-group":
            # Items are hand-built (no `type:` key, per buttonGroupItem's
            # schema) and have no sub-widgets of their own to recurse into —
            # just check each item's own style: ref.
            items = widget.get("items")
            items = items if isinstance(items, dict) else {}
            for item_key, item in items.items():
                if not isinstance(item, dict):
                    continue
                item_path = f"{widget_path}.{item_key}"
                errors.extend(_check_style_ref(item.get("style"), style_names, item_path))
            for item_key in items:
                if item_key in BUTTON_GROUP_RESERVED_ITEM_KEYS:
                    errors.append(
                        f"  {widget_path}.{item_key}: `{item_key}` is reserved as a "
                        f"button-group item name (generated C++/Python groups have "
                        f"`{item_key}()` methods); rename this item"
                    )

        if wtype == "dropdown" and isinstance(widget.get("items"), dict):
            n_items = len(widget["items"])
            if n_items > MAX_DROPDOWN_ITEMS:
                errors.append(
                    f"  {widget_path}: dropdown has {n_items} items; at most "
                    f"{MAX_DROPDOWN_ITEMS} fit the uint8 selection index"
                )

        if wtype == "slider":
            mn, mx = widget.get("min"), widget.get("max")
            if (_is_number(mn) and _is_number(mx) and mn >= mx):
                errors.append(
                    f"  {widget_path}: slider `min` ({mn}) must be less than `max` ({mx})"
                )

    return errors


def _is_number(value) -> bool:
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def semantic_errors(doc: dict) -> list[str]:
    """
    Semantic checks not expressible in JSON Schema:
    - slider min < max
    - dropdown has at most MAX_DROPDOWN_ITEMS items
    - dpad's button children must all have position
    - style: names a declared stylesheet
    - every widget has a distinct name path: a key appears once per naming
      scope (widget_ids.py), so two `temp` widgets in two transparent rows
      would share WIDGET_ID_TEMP / ui.temp
    - no widget nests deeper than MAX_NESTING_DEPTH and there are at most
      MAX_WIDGETS widgets; if either fails, that is the only error reported
    """
    # "default" is always implicitly valid, even with no style: block at all
    # — matches udisplay-client's YamlParser.cpp parseStyles(), which always
    # populates a "default" entry (from the style.default: block if present,
    # else hardcoded StyleToken C++ defaults).
    if not isinstance(doc, dict):
        return []
    styles = doc.get("style")
    style_names = (set(styles) if isinstance(styles, dict) else set()) | {"default"}
    widgets = doc.get("widgets", {})
    # Every check below recurses once per nesting level and visits every
    # widget an alias expands to (validate()).
    limit_error = widget_limit_error(widgets)
    if limit_error:
        return [f"  {limit_error}"]
    errors = _semantic_errors_in_map(widgets, "", style_names)
    if isinstance(widgets, dict):
        errors += [f"  {describe_name_collision(name, paths)}"
                   for name, paths in name_path_collisions(widgets)]
    return errors


def validate(doc: dict, schema: dict | None = None,
             yaml_text: str | None = None) -> list[str]:
    """Combined schema + semantic validation. Returns all errors.

    Given the YAML text, a mapping key that isn't a plain string
    (mapping_key_error()) is the only error reported: it would change the
    widget paths every other check derives, and differently in the client.
    Then a widget nested deeper than MAX_NESTING_DEPTH, or past MAX_WIDGETS
    (widget_ids.py widget_limit_error()), is the only error reported: the
    line map, the schema check and the semantic checks all recurse once per
    nesting level and visit every widget a YAML alias expands to, so they
    run only on a document known to be small and shallow enough.
    Then a `widgets:`, `items:` or `style:` that isn't a mapping
    (map_shape_error()) is the only error reported, so the client, which
    has no schema, reports the same text. A root that isn't a mapping (an
    empty document included) is reported alone after the key check.
    Then names that aren't lowercase snake_case identifiers (name_errors())
    are the only errors reported, the first MAX_NAME_ERRORS of them with
    their line and column, then a count of the rest: generated identifiers
    derive from names, and the client reports the same text."""
    if yaml_text:
        key_error = mapping_key_error(yaml_text)
        if key_error:
            return [f"  {key_error}"]
    if not isinstance(doc, dict):
        return [f"  {ROOT_NOT_MAPPING_ERROR}"]
    limit_error = widget_limit_error(doc.get("widgets"))
    if limit_error:
        return [f"  {limit_error}"]
    if yaml_text:
        shape_error = map_shape_error(yaml_text)
        if shape_error:
            return [f"  {shape_error}"]
    # Only with a widgets map: the client reports a missing one before it
    # checks any name, theme names included.
    if yaml_text and isinstance(doc.get("widgets"), dict):
        bad_names = name_errors(yaml_text)
        if bad_names:
            return [f"  {e}" for e in bad_names]
    if schema is None:
        schema = load_schema()
    line_map = _yaml_line_map(yaml_text) if yaml_text else {}
    return schema_errors(doc, schema, line_map) + semantic_errors(doc)
