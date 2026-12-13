"""Name maps that aren't mappings (issue #79).

A `widgets:`, `items:` or `style:` written as a list, a scalar or nothing
used to crash validate (and build, which runs it) with an AttributeError
from the semantic checks. validate now reports map_shape_error() instead,
the same text udisplay-client reports; the cross-tool cases live in
tests/protocol_vectors.json (map_shape_fixtures, test_vectors.py)."""
import pytest
import yaml
from click.testing import CliRunner

from udisplay_gen.cli import cli
from udisplay_gen.validate import semantic_errors, validate

TOP_LEVEL_LIST = "device:\n  name: d\nwidgets:\n  - a\n  - b\n"
NESTED_LIST = "device:\n  name: d\nwidgets:\n  r:\n    type: row\n    widgets: [a, b]\n"


@pytest.mark.parametrize("command", ["validate", "build"])
@pytest.mark.parametrize("text, error", [
    (TOP_LEVEL_LIST,
     "line 3, column 1: 'widgets' must be a mapping of widget names to widgets"),
    (NESTED_LIST,
     "line 6, column 5: 'widgets' must be a mapping of widget names to widgets"),
    ("- a\n", "YAML root is not a mapping"),
    ("", "YAML root is not a mapping"),
])
def test_cli_reports_error_without_traceback(tmp_path, command, text, error):
    src = tmp_path / "shape.yaml"
    src.write_text(text)
    args = [command, str(src)] + (["-o", str(tmp_path / "out")] if command == "build" else [])
    result = CliRunner().invoke(cli, args)
    assert result.exit_code == 1, result.output
    assert result.exception is None or isinstance(result.exception, SystemExit)
    assert error in result.output


@pytest.mark.parametrize("text", [
    TOP_LEVEL_LIST,
    NESTED_LIST,
    "device: {name: d}\nwidgets: 3\n",
    "device: {name: d}\nstyle: [dark]\nwidgets: {l: {type: label, text: x}}\n",
    "device: {name: d}\nstyle:\nwidgets: {l: {type: label, text: x}}\n",
    "device: {name: d}\nwidgets: {d: {type: dpad, widgets: [a]}}\n",
    "device: {name: d}\nwidgets: {g: {type: button-group, items: [a, b]}}\n",
    "device: {name: d}\nwidgets: {d: {type: dropdown, items: 3}}\n",
])
def test_without_yaml_text_schema_reports_it(text):
    """Without the YAML text there is no map_shape_error(): the schema
    reports the value, and the semantic checks skip it instead of crashing."""
    errors = validate(yaml.safe_load(text))
    assert errors
    assert all("must be a mapping" not in e for e in errors)


@pytest.mark.parametrize("widget", [
    "{type: slider, min: a, max: 1}",          # non-numeric bound
    "{type: label, text: x, style: [dark]}",   # style: that isn't a name
    "{type: button-group, items: {a: {label: A, style: [x]}, b: {label: B}}}",
])
def test_wrongly_typed_values_are_schema_errors(widget):
    """Other values of the wrong type the semantic checks read: the schema
    rejects them, and the semantic checks no longer crash on them."""
    doc = yaml.safe_load(f"device: {{name: d}}\nwidgets: {{w: {widget}}}\n")
    assert semantic_errors(doc) == []
    assert validate(doc)


@pytest.mark.parametrize("doc", [None, [], "text"])
def test_semantic_errors_on_non_mapping_root(doc):
    assert semantic_errors(doc) == []
