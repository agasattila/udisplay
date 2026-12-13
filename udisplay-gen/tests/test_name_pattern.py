"""Names that aren't lowercase snake_case identifiers (issue #75).

Every key of the schema's six name maps (widget maps, button-group and
dropdown items, theme names) must fully match ^[a-z][a-z0-9_]*$.
validate() reports the first 20 bad names with their line and column, then
counts the rest (name_errors()); udisplay-client's YamlParser reports the
same text. The cross-tool cases
live in tests/protocol_vectors.json (name_pattern_fixtures,
test_vectors.py)."""
import pytest
import yaml
from click.testing import CliRunner

from udisplay_gen.cli import cli
from udisplay_gen.validate import (
    MAX_NAME_ERRORS,
    _quoted_name,
    load_schema,
    name_error_details,
    name_errors,
    schema_errors,
    validate,
)


def test_fixtures_cover_issue_cases(vectors):
    """The cases issue #75 lists, plus every name map, are all pinned."""
    cases = vectors["name_pattern_fixtures"]["cases"]
    errors = "\n".join(e for c in cases.values() for e in c["errors"])
    for shown in ("'Lamp'", "'a-b'", "'1a'", "'_a'", "'lámpa'", r"'lamp\n'",
                  r"'a\t'", r"'b\x01'", r"'c\x7f'", r"'a\\n'", r"'it\'s'",
                  r"'a\u202eb'", r"'e\U000e0041'", "'..."):
        assert shown in errors, shown
    for kind in ("widget name", "item name", "theme name"):
        assert kind in errors, kind
    assert any(not c["errors"] for c in cases.values())


def test_aliased_map_checked_once():
    """A map of bad scalar entries (which don't count toward MAX_WIDGETS)
    aliased under many rows and a dropdown: each name is reported once per
    kind. name_errors() skips a map it already checked, so the walk stays
    linear; this pins the result, not the memory use."""
    keys = 2000
    lines = ["widgets:", "  r0:", "    type: row", "    widgets: &bad"]
    lines += [f"      B{i}: 0" for i in range(keys)]
    for r in range(1, 200):
        lines += [f"  r{r}:", "    type: row", "    widgets: *bad"]
    lines += ["  dd:", "    type: dropdown", "    items: *bad"]
    details, omitted = name_error_details("\n".join(lines) + "\n")
    # Each bad key once as a widget name, once as a dropdown item name:
    # 20 listed, the rest counted.
    assert len(details) + omitted == 2 * keys
    assert [owner for _, owner, _ in details[:2]] == ["dd", "r0"]


def test_many_bad_names_listed_up_to_the_cap():
    """~100k bad names (what fits in the client's 1 MB YAML cap) give 20
    lines and one count, not 100k lines (PR #78 review)."""
    keys = 100_000
    text = "widgets: {" + ", ".join(f"Bad{i}: 0" for i in range(keys)) + "}\n"
    errors = name_errors(text)
    assert len(errors) == MAX_NAME_ERRORS + 1
    assert errors[-1] == f"and {keys - MAX_NAME_ERRORS} more bad names"


@pytest.mark.parametrize("name, shown", [
    ("a\\n", r"'a\\n'"),           # a literal backslash, then n
    ("a\n", r"'a\n'"),               # a newline
    ("it's", r"'it\'s'"),
    ("x\u202ey", r"'x\u202ey'"),     # right-to-left override
    ("\ud800", r"'\ud800'"),         # a lone surrogate ("\ud800" in YAML)
    ("Z" * 65, "'" + "Z" * 64 + "'..."),
])
def test_shown_name(name, shown):
    """A shown name reads back as exactly one name (PR #78 review)."""
    assert _quoted_name(name) == shown


def test_items_of_other_types_are_not_names():
    """Only button-group and dropdown items are names; anything else under
    `items:` is the schema's business (an unknown property)."""
    text = "widgets:\n  t:\n    type: toggle\n    items:\n      Bad: x\n"
    assert name_errors(text) == []


def test_non_mapping_widget_name_still_checked():
    assert "widget name 'Bad'" in name_errors("widgets:\n  Bad: 1\n")[0]


@pytest.mark.parametrize("name", ['"lamp\\n"', "Lamp"])
def test_schema_pattern_is_fully_anchored(name):
    """The schema check alone (no YAML text, so no name_errors()) rejects a
    trailing newline too: Python's `$` would match before it (PR #74
    review)."""
    import yaml
    doc = yaml.safe_load(f"device:\n  name: d\nwidgets:\n  {name}:\n    type: led\n")
    errors = schema_errors(doc, load_schema())
    assert any("does not match '^[a-z][a-z0-9_]*$'" in e for e in errors), errors


def test_schema_color_pattern_is_fully_anchored():
    import yaml
    doc = yaml.safe_load('device:\n  name: d\nstyle:\n  default:\n'
                         '    text: "#ffffff\\n"\nwidgets:\n  a:\n    type: led\n')
    assert any("does not match" in e for e in validate(doc)), validate(doc)


@pytest.mark.parametrize("command", ["validate", "build"])
def test_cli_rejects_trailing_newline_name(tmp_path, command):
    """End to end (PR #74 review): `"lamp\\n"` used to pass validate."""
    src = tmp_path / "names.yaml"
    src.write_text('device:\n  name: d\nwidgets:\n  "lamp\\n":\n    type: led\n')
    args = [command, str(src)] + (["-o", str(tmp_path / "out")] if command == "build" else [])
    result = CliRunner().invoke(cli, args)
    assert result.exit_code == 1
    assert r"line 4, column 3: widget name 'lamp\n' must be lowercase snake_case" in result.output
    assert not (tmp_path / "out").exists()


def test_cli_reports_every_bad_name(tmp_path):
    src = tmp_path / "names.yaml"
    src.write_text('device:\n  name: d\nwidgets:\n  "Lamp":\n    type: led\n'
                   '  "a-b":\n    type: led\n')
    result = CliRunner().invoke(cli, ["validate", str(src)])
    assert result.exit_code == 1
    assert "line 4, column 3: widget name 'Lamp'" in result.output
    assert "line 6, column 3: widget name 'a-b'" in result.output


def test_theme_names_not_checked_without_widgets_map():
    """The client reports a missing or invalid widgets map before any name,
    so validate doesn't lead with a theme-name error either."""
    text = "device:\n  name: d\nstyle:\n  Dark:\n    text: \"#ffffff\"\n"
    errors = validate(yaml.safe_load(text), yaml_text=text)
    assert errors and not any("theme name" in e for e in errors), errors


def test_every_schema_pattern_is_end_anchorable():
    """_end_anchored() turns a final `$` into `\\Z`; that is the whole-string
    match JSON Schema means only for a single `^...$` pattern with no
    top-level alternation. Fail here before a new pattern relies on more."""
    patterns = []

    def walk(node):
        if isinstance(node, dict):
            for key, value in node.items():
                if key == "pattern" and isinstance(value, str):
                    patterns.append(value)
                else:
                    walk(value)
        elif isinstance(node, list):
            for value in node:
                walk(value)

    walk(load_schema())
    assert patterns
    for pattern in patterns:
        assert pattern.startswith("^") and pattern.endswith("$"), pattern
        assert not pattern.endswith("\\$"), pattern
        depth = 0
        for i, c in enumerate(pattern[1:-1]):
            if c == "\\":
                continue
            if c == "(" and pattern[i] != "\\":
                depth += 1
            elif c == ")" and pattern[i] != "\\":
                depth -= 1
            elif c == "|" and pattern[i] != "\\":
                assert depth > 0, f"top-level alternation in {pattern}"
