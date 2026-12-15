// SPDX-License-Identifier: LGPL-3.0-only
// Copyright (c) 2026 Attila Agas

#include "YamlParser.h"
#include "udisplay_schema_enums.h"
#include <yaml-cpp/yaml.h>
#include <yaml-cpp/eventhandler.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#include <QRegularExpression>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

using Diags    = QList<YamlParser::ParseDiagnostic>;
using Severity = YamlParser::Severity;

/* ── Helpers ────────────────────────────────────────────────────────────── */

static QString qs(const std::string& s) { return QString::fromStdString(s); }

static QString nodeStr(const YAML::Node& n, const char* key,
                       const QString& def = {})
{
    if (!n[key] || !n[key].IsScalar()) return def;
    return qs(n[key].as<std::string>());
}

static void diag(Diags& diags, Severity sev,
                 const std::string& key, const char* field, const QString& msg)
{
    diags.append({sev, qs(key), QString::fromLatin1(field), msg});
}

/* The widget ID collectPaths() assigned to a path. Every build site asks
 * for a path that walk numbered, so a miss means the two walks disagree;
 * a 0 ID would silently drop every STATE_UPDATE for that widget, so it is
 * a fatal diagnostic instead. */
static uint8_t widgetIdFor(const std::map<std::string, uint8_t>& idMap,
                           const std::string& path, Diags& diags)
{
    auto it = idMap.find(path);
    if (it != idMap.end()) return it->second;
    diag(diags, Severity::Error, path, "widgetId",
         QStringLiteral("internal error: no widget ID assigned to this path"));
    return 0;
}

/* Returns true if v is a member of the constexpr array. */
template <typename Array>
static bool inEnum(const QString& v, const Array& allowed)
{
    std::string sv = v.toStdString();
    for (auto a : allowed)
        if (sv == a) return true;
    return false;
}

/* Row/grid/dpad child flex weight. Omitted (or non-scalar) -> 0, meaning
 * auto-width (the child sizes to its own implicitWidth and does not
 * stretch — see RowWidget.qml/GridWidget.qml's
 * max(implicitWidth, available*flex/totalFlex) layout formula, where
 * flex=0 naturally reduces to implicitWidth). An explicit value < 1 is
 * invalid (schema-side test_flex_zero_rejected mirrors this): warn and
 * clamp up to 1 rather than silently accepting 0 as "explicitly chosen
 * auto-width" — that distinction belongs to omission alone. */
static int parseFlex(const YAML::Node& node, const std::string& key, Diags& diags)
{
    if (!node["flex"] || !node["flex"].IsScalar())
        return 0;
    int flex = node["flex"].as<int>();
    if (flex < 1) {
        diag(diags, Severity::Warning, key, "flex",
             QStringLiteral("flex must be >= 1; got %1; using 1").arg(flex));
        flex = 1;
    }
    return flex;
}

/* Generic "align" enum parser shared by row/grid content alignment
 * (left/right/center) and label text alignment (left/right/center/justify —
 * see kLabelAligns below). Invalid or omitted values fall back to "left"
 * with a warning only when a value was actually present and unrecognised —
 * omission is silent (it's the documented default, not an error). */
template <typename Array>
static QString parseAlign(const YAML::Node& node, const std::string& key,
                          const char* field, const Array& allowed, Diags& diags)
{
    QString align = nodeStr(node, field, QStringLiteral("left"));
    if (!inEnum(align, allowed)) {
        QStringList valid;
        for (auto a : allowed) valid << QString::fromLatin1(a);
        diag(diags, Severity::Warning, key, field,
             QStringLiteral("unknown align '%1'; valid values: %2; using left")
                 .arg(align, valid.join(QStringLiteral(", "))));
        align = QStringLiteral("left");
    }
    return align;
}

static constexpr std::array<const char*, 3> kRowGridAligns = { "left", "right", "center" };
static constexpr std::array<const char*, 4> kLabelAligns   = { "left", "right", "center", "justify" };

/* Grid column count. Omitted (or non-scalar) -> 2 (WidgetDef.h's own
 * default). An explicit value < 1 is invalid (GridLayout needs at least 2
 * columns to mean anything as a grid, 1 technically equivalent with a ColumnLayout): warn and clamp up to 1 — clamped,
 * not just warned, so a negative/zero value never reaches GridWidget.qml,
 * where `props.columns || 2` only guards falsy values (0/null), not
 * negative ones (adversarial-review finding — a negative columns flowed
 * into GridLayout.columns and negative-modulo array indexing in the
 * per-column flex-ratio math before this was clamped here). */
static int parseGridColumns(const YAML::Node& node, const std::string& key, Diags& diags)
{
    if (!node["columns"] || !node["columns"].IsScalar())
        return 2;
    int columns = node["columns"].as<int>();
    if (columns < 1) {
        diag(diags, Severity::Warning, key, "columns",
             QStringLiteral("grid columns must be >= 1; got %1; clamping to 1").arg(columns));
        columns = 1;
    }
    return columns;
}

/* style: (stylesheet reference) — every widget type accepts it now. No type
 * rejects style: any more: row/grid/dpad render color:"transparent" in QML
 * with no chrome of their own, but carry style: as a cascade root
 * (docs/designs/container-style-cascading.md's ancestor walk lets a styled
 * row/grid/dpad propagate that style to descendant widgets that don't set
 * their own). `button` was the last remaining rejected type — same
 * "transparent frame, no cascade consumer" shape as row/grid/dpad, so it
 * was rejected for the same stale reason (v1 had no cascading consumer yet,
 * see docs/designs/unify-widget-style-handling.md's Open Questions) and the
 * PR22 review that shipped row/grid/dpad's acceptance missed generalizing
 * it to button too. Lifting it: button's effective style colors its own
 * ButtonFace chrome AND cascades to its face widgets
 * (docs/designs/container-style-cascading.md's Revision 2).
 * Shared by buildWidget(), buildAndAppendWidgets()'s hand-rolled
 * top-level-section construction, AND the button-group item construction
 * loop below — section widgets and button-group items are NOT built via
 * buildWidget(), so this must be called from all three sites rather than
 * folded into buildWidget() alone (a lesson from TODO-037: this file
 * already has more than one construction path for the same widget type).
 * Only checks whether style: was WRITTEN here — validating that the name
 * refers to an actually-declared stylesheet happens in a post-pass in
 * YamlParser::parse(), once the full style: block (stylesOut) and the full
 * flat widget list both exist. */
static void parseStyleProp(const YAML::Node& node, QVariantMap& props)
{
    if (!node["style"] || !node["style"].IsScalar()) return;
    props[QStringLiteral("style")] = nodeStr(node, "style");
}

/* ══════════════════════════════════════════════════════════════════════════
 *  Widget ID assignment
 * ══════════════════════════════════════════════════════════════════════════ */

struct PathEntry {
    std::string path;
    bool        isChild;
    std::string parentPath;
    std::string childKey;
    std::string namePath;   /* generated firmware name, see below */
};

/* A section/row/grid is transparent to its children's generated firmware
 * names unless it sets `namespace: true`; dpad, button-group and a button
 * face always are namespaces (widget_ids.py, NAMESPACE_FLAG_TYPES). */
static bool isTransparentContainer(const std::string& type, const YAML::Node& w)
{
    if (type != "section" && type != "row" && type != "grid")
        return false;
    bool flag = false;
    const YAML::Node ns = w["namespace"];
    return !(ns && ns.IsScalar() && YAML::convert<bool>::decode(ns, flag) && flag);
}

/* ── Mapping keys ──────────────────────────────────────────────────────────
 *
 * udisplay-gen loads YAML with PyYAML, which reads YAML 1.1 implicit keys
 * as booleans, numbers or dates (`yes:` is True, so its widget would be
 * WIDGET_ID_TRUE), applies `<<` merge keys and keeps the last of two
 * duplicate keys. yaml-cpp keeps the text, doesn't merge and keeps the
 * first. Both tools reject such keys instead, with the same text
 * (validate.py mapping_key_error()), so they derive the same widget paths.
 * Quoting or `!!str` doesn't rescue such a key (issue #70): every key is
 * checked as if it were written plain, so no key ever needs quoting.
 */

/* What PyYAML's YAML 1.1 implicit resolvers read a plain scalar as, tried
 * in PyYAML's order (resolver.py; the first match wins), or nullptr for a
 * string. Null and the merge key are handled by the caller.
 * QRegularExpression, not std::regex: libstdc++'s matcher recurses once
 * per character, so a long tampered key (`1___...`) overflows the stack. */
static const char* implicitKeyKind(const std::string& value)
{
    static const auto re = [](const char* pattern) {
        return QRegularExpression(QRegularExpression::anchoredPattern(
            QString::fromLatin1(pattern)));
    };
    static const QRegularExpression boolRe = re(
        "yes|Yes|YES|no|No|NO|true|True|TRUE|false|False|FALSE|on|On|ON|off|Off|OFF");
    static const QRegularExpression floatRe = re(
        R"([-+]?(?:[0-9][0-9_]*)\.[0-9_]*(?:[eE][-+][0-9]+)?)"
        R"(|\.[0-9][0-9_]*(?:[eE][-+][0-9]+)?)"
        R"(|[-+]?[0-9][0-9_]*(?::[0-5]?[0-9])+\.[0-9_]*)"
        R"(|[-+]?\.(?:inf|Inf|INF)|\.(?:nan|NaN|NAN))");
    static const QRegularExpression intRe = re(
        R"([-+]?0b[0-1_]+|[-+]?0[0-7_]+|[-+]?(?:0|[1-9][0-9_]*))"
        R"(|[-+]?0x[0-9a-fA-F_]+|[-+]?[1-9][0-9_]*(?::[0-5]?[0-9])+)");
    static const QRegularExpression timestampRe = re(
        R"([0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9])"
        R"(|[0-9][0-9][0-9][0-9]-[0-9][0-9]?-[0-9][0-9]?(?:[Tt]|[ \t]+))"
        R"([0-9][0-9]?:[0-9][0-9]:[0-9][0-9](?:\.[0-9]*)?)"
        R"((?:[ \t]*(?:Z|[-+][0-9][0-9]?(?::[0-9][0-9])?))?)");
    const QString v = qs(value);
    if (boolRe.match(v).hasMatch())      return "a boolean";
    if (floatRe.match(v).hasMatch())     return "a float";
    if (intRe.match(v).hasMatch())       return "an integer";
    if (timestampRe.match(v).hasMatch()) return "a timestamp";
    if (value == "=")                    return "a value key";
    return nullptr;
}

/* Where each line of a YAML document starts, so a yaml-cpp Mark becomes
 * "line L, column C: " as udisplay-gen (PyYAML) writes it. yaml-cpp
 * counts columns in bytes, PyYAML in code points, so a multibyte
 * character earlier on the line (`{Über: b, Bad: c}`) would shift the
 * column; prefix() counts the UTF-8 lead bytes before it instead. A BOM,
 * which neither counts, is skipped. Built once per document: finding the
 * line is a lookup, not a scan from the start, so placing many marks stays
 * linear (PR #78 review). */
class SourceLines
{
public:
    explicit SourceLines(const std::string& yaml) : m_yaml(yaml)
    {
        m_starts.push_back(yaml.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0);
        for (size_t i = m_starts.front(); i < yaml.size(); ++i) {
            if (yaml[i] == '\n') m_starts.push_back(i + 1);
        }
    }

    std::string prefix(const YAML::Mark& mark) const
    {
        int column = mark.column;
        if (mark.line >= 0 && static_cast<size_t>(mark.line) < m_starts.size()) {
            const size_t start = m_starts[static_cast<size_t>(mark.line)];
            const size_t end = std::min(m_yaml.size(),
                                        start + static_cast<size_t>(mark.column));
            column = 0;
            for (size_t i = start; i < end; ++i)
                column += (static_cast<unsigned char>(m_yaml[i]) & 0xC0) != 0x80 ? 1 : 0;
        }
        return "line " + std::to_string(mark.line + 1) + ", column "
               + std::to_string(column + 1) + ": ";
    }

private:
    const std::string& m_yaml;
    std::vector<size_t> m_starts;
};

/* Walks yaml-cpp's event stream for the first mapping key that isn't a
 * plain string, throwing KeyError at it. Events visit every node once, so
 * aliases are never expanded and nothing recurses. */
class MappingKeyChecker : public YAML::EventHandler
{
public:
    struct KeyError { std::string message; };

    explicit MappingKeyChecker(const std::string& yaml) : m_yaml(yaml) {}

    void OnDocumentStart(const YAML::Mark&) override {}
    void OnDocumentEnd() override {}

    void OnNull(const YAML::Mark& mark, YAML::anchor_t) override
    {
        if (expectingKey())
            fail(mark, "mapping key is null (empty, ~ or null); keys must be strings");
        nodeDone();
    }
    void OnAlias(const YAML::Mark& mark, YAML::anchor_t) override
    {
        if (expectingKey())
            fail(mark, "mapping key is an alias; keys must be strings");
        nodeDone();
    }
    void OnScalar(const YAML::Mark& mark, const std::string& tag,
                  YAML::anchor_t, const std::string& value) override
    {
        if (expectingKey())
            checkScalarKey(mark, tag, value);
        nodeDone();
    }
    void OnSequenceStart(const YAML::Mark& mark, const std::string&,
                         YAML::anchor_t, YAML::EmitterStyle::value) override
    {
        collectionStart(mark);
        m_stack.push_back({ false, false, {} });
    }
    void OnSequenceEnd() override { m_stack.pop_back(); nodeDone(); }
    void OnMapStart(const YAML::Mark& mark, const std::string&,
                    YAML::anchor_t, YAML::EmitterStyle::value) override
    {
        collectionStart(mark);
        m_stack.push_back({ true, true, {} });
    }
    void OnMapEnd() override { m_stack.pop_back(); nodeDone(); }

private:
    /* One per open collection: whether it is a mapping, whether its next
     * node is a key, and its keys so far. */
    struct Frame { bool isMap; bool expectKey; std::set<std::string> keys; };
    std::vector<Frame> m_stack;
    const std::string& m_yaml;

    bool expectingKey() const
    {
        return !m_stack.empty() && m_stack.back().isMap && m_stack.back().expectKey;
    }
    void nodeDone()
    {
        if (!m_stack.empty() && m_stack.back().isMap)
            m_stack.back().expectKey = !m_stack.back().expectKey;
    }
    void collectionStart(const YAML::Mark& mark)
    {
        if (expectingKey())
            fail(mark, "mapping key is a mapping or sequence; keys must be strings");
    }
    [[noreturn]] void fail(const YAML::Mark& mark, const std::string& problem) const
    {
        throw KeyError{ SourceLines(m_yaml).prefix(mark) + problem };
    }
    void checkScalarKey(const YAML::Mark& mark, const std::string& tag,
                        const std::string& value)
    {
        /* yaml-cpp tags an untagged plain scalar "?" and an untagged
         * quoted one "!". */
        if (tag != "?" && tag != "!" && tag != "tag:yaml.org,2002:str")
            fail(mark, "mapping key '" + value + "' has an explicit non-string tag; "
                       "keys must be strings");
        /* How the key would read written plain, whatever its quoting or
         * tag: no key may need quoting (issue #70). */
        if (YAML::IsNullString(value))
            fail(mark, "mapping key is null (empty, ~ or null); keys must be strings");
        if (value == "<<")
            fail(mark, "YAML merge keys (<<) are not supported; write the keys out");
        if (const char* kind = implicitKeyKind(value))
            fail(mark, "mapping key '" + value + "' reads as " + kind
                       + " in YAML 1.1, not a string; rename it (quoting is not enough)");
        if (!m_stack.back().keys.insert(value).second)
            fail(mark, "duplicate mapping key '" + value + "'");
    }
};

/* The error text for the first mapping key in `yaml`'s first document,
 * in document order, that isn't a plain string, or "" if every key is one
 * (validate.py mapping_key_error()). */
static std::string mappingKeyError(const std::string& yaml)
{
    std::istringstream in(yaml);
    YAML::Parser parser(in);
    MappingKeyChecker checker(yaml);
    try {
        parser.HandleNextDocument(checker);
    } catch (const MappingKeyChecker::KeyError& e) {
        return e.message;
    }
    return {};
}

/* udisplay-gen validate's error text for a widget nested past
 * kMaxWidgetNestingDepth (widget_ids.py widget_limit_error()). */
static std::string nestingDepthError(const std::string& path, int depth)
{
    return "widgets." + path + ": nested " + std::to_string(depth)
           + " levels deep; the maximum widget nesting depth is "
           + std::to_string(kMaxWidgetNestingDepth);
}

/* udisplay-gen validate's error text for the widget past kMaxWidgets
 * (widget_ids.py widget_limit_error()). */
static std::string widgetCountError(const std::string& path)
{
    return "widgets." + path + ": widget number " + std::to_string(kMaxWidgets + 1)
           + "; the maximum widget count is " + std::to_string(kMaxWidgets)
           + " (widget IDs 0x10-0xFF)";
}

/* udisplay-gen validate's error text for the first name map, in document
 * order, whose value isn't a mapping (a list, a scalar or empty), or "" if
 * there is none (validate.py map_shape_error(), issue #79). The name maps
 * are the top-level `widgets:` and `style:`, every widget's `widgets:`, and
 * a button-group's or dropdown's `items:`; the position is the key's, so an
 * empty value has one too. Run it once the root is a mapping, every key a
 * plain string and the widget limits checked (collectPaths()): it follows
 * the same edges, plus dropdown items, and visits every widget an alias
 * expands to. Nodes are only ever copy-constructed here, never assigned:
 * Node::operator= would rewrite the document (set_ref). The column counts
 * code points (SourceLines), as udisplay-gen's does. */
static std::string mapShapeError(const YAML::Node& root, const std::string& yaml)
{
    struct Bad {
        YAML::Mark mark;
        std::string field;
        bool operator<(const Bad& o) const
        {
            return std::tie(mark.line, mark.column, field)
                 < std::tie(o.mark.line, o.mark.column, o.field);
        }
    };
    std::vector<Bad> found;
    const auto value = [&found](const YAML::Node& map, const std::string& field) {
        for (auto it = map.begin(); it != map.end(); ++it) {
            if (it->first.Scalar() != field) continue;
            if (it->second.IsMap()) return YAML::Node(it->second);
            found.push_back({ it->first.Mark(), field });
            break;
        }
        return YAML::Node();
    };

    value(root, "style");
    std::vector<YAML::Node> stack;
    stack.push_back(value(root, "widgets"));
    while (!stack.empty()) {
        const YAML::Node widgets(stack.back());
        stack.pop_back();
        if (!widgets.IsMap()) continue;
        for (auto it = widgets.begin(); it != widgets.end(); ++it) {
            const YAML::Node widget(it->second);
            if (!widget.IsMap()) continue;
            std::string type;
            if (widget["type"] && widget["type"].IsScalar())
                type = widget["type"].Scalar();
            stack.push_back(value(widget, "widgets"));
            if (type == "button-group" || type == "dropdown")
                value(widget, "items");
        }
    }
    if (found.empty()) return {};
    const Bad& first = *std::min_element(found.begin(), found.end());
    const char* what = first.field == "widgets" ? "widget names to widgets"
                     : first.field == "items"   ? "item names to items"
                                                : "theme names to themes";
    return SourceLines(yaml).prefix(first.mark) + "'" + first.field
           + "' must be a mapping of " + what;
}

/* At most this many name errors are listed; the rest are counted in one
 * closing "and N more bad names" line (validate.py MAX_NAME_ERRORS). A
 * device can send ~100k bad names (entries that aren't maps never count
 * toward kMaxWidgets), and each would be a row in the diagnostics popup. */
static constexpr size_t kMaxNameErrors = 20;

/* A name longer than this many code points is shown cut short
 * (validate.py MAX_SHOWN_NAME_LENGTH). */
static constexpr size_t kMaxShownNameLength = 64;

/* Characters a name error escapes as \uHHHH (\UHHHHHHHH past U+FFFF)
 * although they're printable in YAML: C1 controls, and the format, line
 * separator and bidirectional controls that would hide or reorder text in
 * the message. A fixed list, not Unicode's Cf category, so that this
 * client and validate.py _INVISIBLE agree without a Unicode table. */
static bool isInvisible(uint32_t cp)
{
    static const std::array<std::pair<uint32_t, uint32_t>, 13> ranges{ {
        { 0x0080, 0x009F }, { 0x00AD, 0x00AD }, { 0x061C, 0x061C },
        { 0x180E, 0x180E }, { 0x200B, 0x200F }, { 0x2028, 0x202E },
        { 0x2060, 0x2064 }, { 0x2066, 0x206F }, { 0xFEFF, 0xFEFF },
        { 0xFFF9, 0xFFFB }, { 0xE0001, 0xE0001 }, { 0xE0020, 0xE007F },
        { 0xD800, 0xDFFF },
    } };
    for (const auto& r : ranges) {
        if (cp >= r.first && cp <= r.second) return true;
    }
    return false;
}

static void appendHex(std::string& out, uint32_t value, int digits)
{
    static const char hex[] = "0123456789abcdef";
    for (int shift = 4 * (digits - 1); shift >= 0; shift -= 4)
        out += hex[(value >> shift) & 0xF];
}

/* Decodes the UTF-8 character at s[i], advancing i past it. A byte that
 * doesn't start a complete sequence is returned as itself, marked
 * `invalid`, so the caller escapes it as \xHH. */
static uint32_t nextCodePoint(const std::string& s, size_t& i, bool& invalid)
{
    const auto c = static_cast<unsigned char>(s[i]);
    const int extra = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1
                    : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
    invalid = extra < 0 || i + static_cast<size_t>(extra) >= s.size();
    if (!invalid) {
        uint32_t cp = extra == 0 ? c : c & (0x3F >> extra);
        for (int k = 1; k <= extra; ++k) {
            const auto cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) { invalid = true; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!invalid) {
            i += 1 + extra;
            return cp;
        }
    }
    ++i;
    return c;
}

/* A name as name errors and their paths print it (validate.py
 * _shown_name()): backslash and quote escaped as \\ and \', \n and \t,
 * other ASCII controls as \xHH, isInvisible() characters as \uHHHH, so
 * every shown name reads back as exactly one name and a "lamp\n" key
 * doesn't split the message. Only the first kMaxShownNameLength code
 * points are shown; `cut` says whether there were more. */
static std::string shownName(const std::string& name, bool& cut)
{
    std::string out;
    size_t shown = 0;
    size_t i = 0;
    while (i < name.size() && shown < kMaxShownNameLength) {
        const size_t at = i;
        bool invalid = false;
        const uint32_t cp = nextCodePoint(name, i, invalid);
        ++shown;
        if (invalid) {
            out += "\\x";
            appendHex(out, cp, 2);
        } else if (cp == '\\' || cp == '\'') {
            out += '\\';
            out += static_cast<char>(cp);
        } else if (cp == '\n') {
            out += "\\n";
        } else if (cp == '\t') {
            out += "\\t";
        } else if (cp < 0x20 || cp == 0x7F) {
            out += "\\x";
            appendHex(out, cp, 2);
        } else if (isInvisible(cp)) {
            out += cp > 0xFFFF ? "\\U" : "\\u";
            appendHex(out, cp, cp > 0xFFFF ? 8 : 4);
        } else {
            out.append(name, at, i - at);
        }
    }
    cut = i < name.size();
    return out;
}

/* `name` quoted for a message: 'name', or 'first 64 code points'...
 * when cut short. Quotes inside are escaped, so the dots after the
 * closing quote can't be part of the name. */
static std::string quotedName(const std::string& name)
{
    bool cut = false;
    const std::string shown = shownName(name, cut);
    return "'" + shown + "'" + (cut ? "..." : "");
}

/* `name` as one segment of a diagnostic's widget path: shown the same
 * way, a cut one ending in "...". */
static std::string pathSegment(const std::string& name)
{
    bool cut = false;
    const std::string shown = shownName(name, cut);
    return cut ? shown + "..." : shown;
}

/* The schema's propertyNames pattern for every name map,
 * ^[a-z][a-z0-9_]*$, matching the whole name (a trailing newline
 * included). */
static bool isSnakeCaseName(const std::string& name)
{
    if (name.empty() || name[0] < 'a' || name[0] > 'z') return false;
    for (const char c : name) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
            return false;
    }
    return true;
}

/* One listed name error: udisplay-gen validate's text for it
 * (validate.py name_errors()), and the map that holds it, for the
 * diagnostics list. */
struct NameError {
    std::string message;
    std::string owner;   // path of the widget whose map holds it ("" at top level)
    const char* field;   // "widgets", "items" or "style"
};

/* nameErrors()'s result: the first kMaxNameErrors errors, in document
 * order, and how many more there were. */
struct NameReport {
    std::vector<NameError> listed;
    size_t omitted = 0;
};

/* A bad name as the walk finds it, before it is placed or worded: only
 * the ones listed are (PR #78 review: placing each was a scan from the
 * document's start, quadratic in the name count). Ordered by position, as
 * validate.py orders them; at one position (a map aliased both as
 * `widgets` and as `items`), by kind. */
struct BadName {
    YAML::Mark mark;
    const char* kind;    // "widget", "item" or "theme"
    std::string name;
    size_t owner;        // index into NameWalk::owners
    const char* field;
    bool operator<(const BadName& o) const
    {
        if (mark.line != o.mark.line) return mark.line < o.mark.line;
        if (mark.column != o.mark.column) return mark.column < o.mark.column;
        return std::strcmp(kind, o.kind) < 0;
    }
};

/* What nameErrors() walks: the maps it already checked, by node identity
 * and kind, and what it found. An alias is the same node, so each map is
 * checked (and walked) once however many aliases repeat it, as
 * validate.py does by id(). There are at most a few hundred distinct maps
 * (one per widget that is a mapping, past collectPaths()'s cap, plus items
 * and style), so a linear search is enough. */
struct NameWalk {
    std::vector<std::pair<YAML::Node, std::string>> checked;
    std::vector<std::string> owners;
    std::vector<BadName> found;
};

/* Checks `map`'s keys; false if it isn't a map or was already checked. */
static bool checkNames(const YAML::Node& map, const char* kind,
                       const std::string& owner, const char* field, NameWalk& walk)
{
    if (!map.IsMap()) return false;
    for (const auto& seen : walk.checked) {
        if (seen.second == kind && seen.first.is(map)) return false;
    }
    walk.checked.emplace_back(map, kind);
    walk.owners.push_back(owner);
    for (auto it = map.begin(); it != map.end(); ++it) {
        /* The name is copied, never kept as a YAML::Node: nameErrors()
         * sorts BadNames by assignment, and YAML::Node's operator=
         * rebinds the node it refers to (set_ref), rewriting the
         * document's keys. */
        const std::string& name = it->first.Scalar();
        if (!isSnakeCaseName(name))
            walk.found.push_back({ it->first.Mark(), kind, name,
                                   walk.owners.size() - 1, field });
    }
    return true;
}

static void checkWidgetNames(const YAML::Node& widgets, const std::string& prefix,
                             NameWalk& walk)
{
    if (!checkNames(widgets, "widget", prefix, "widgets", walk)) return;
    for (auto it = widgets.begin(); it != widgets.end(); ++it) {
        const YAML::Node w = it->second;
        if (!w.IsMap()) continue;
        const std::string key  = pathSegment(it->first.Scalar());
        const std::string path = prefix.empty() ? key : prefix + "." + key;
        if (w["widgets"])
            checkWidgetNames(w["widgets"], path, walk);
        const YAML::Node type = w["type"];
        if (type && type.IsScalar()
            && (type.Scalar() == "button-group" || type.Scalar() == "dropdown")
            && w["items"])
            checkNames(w["items"], "item", path, "items", walk);
    }
}

/* Every name that isn't a lowercase snake_case identifier, in document
 * order (issue #75): the first kMaxNameErrors worded, the rest counted.
 * Names are the keys of the schema's six name maps: every `widgets:` map
 * (top level, row/grid/section, button face, dpad), the `items:` of a
 * button-group or dropdown, and the theme names under the top-level
 * `style:`. Mirrors validate.py name_errors(), which reports the same
 * text, verbatim, and the same owners (path segments shown as names are).
 *
 * Follows the same edges as collectPathsRecursive() (every `widgets:` map
 * of a widget that is a mapping, whatever its type), so it runs only after
 * that walk passed: it then recurses at most kMaxWidgetNestingDepth deep.
 * A map an alias repeats is checked once (NameWalk), so its names are
 * reported once and the walk is linear in the document's size, however
 * many widgets an alias fans out to: entries that aren't maps never count
 * toward kMaxWidgets. */
static NameReport nameErrors(const YAML::Node& doc, const std::string& yaml)
{
    NameWalk walk;
    checkWidgetNames(doc["widgets"], {}, walk);
    if (doc["style"])
        checkNames(doc["style"], "theme", {}, "style", walk);
    NameReport report;
    const size_t listed = std::min(walk.found.size(), kMaxNameErrors);
    std::partial_sort(walk.found.begin(), walk.found.begin() + listed, walk.found.end());
    const SourceLines lines(yaml);
    for (size_t i = 0; i < listed; ++i) {
        const BadName& b = walk.found[i];
        report.listed.push_back({ lines.prefix(b.mark) + b.kind + " name "
                                  + quotedName(b.name) + " must be lowercase "
                                  "snake_case: a letter a-z, then letters a-z, digits "
                                  "or underscores",
                                  walk.owners[b.owner], b.field });
    }
    report.omitted = walk.found.size() - listed;
    return report;
}

/* The line that closes a cut-short list of name errors
 * (validate.py name_errors()). */
static std::string omittedNamesLine(size_t omitted)
{
    return "and " + std::to_string(omitted) + " more bad name" + (omitted == 1 ? "" : "s");
}

/* Mirrors widget_ids.py's _collect(). Every widget map entry gets a path
 * (issue #43): `<prefix>.<key>`, where the prefix is the parent widget's own
 * path. Every widget with `widgets:` (containers and button faces alike) is
 * a namespace for its children, so a path names the whole chain of keys from
 * the top level: `section.row.leaf`. A container's `namespace:` key does not
 * change this: it only shapes each widget's name path (namePrefix), the
 * identifier udisplay-gen generates for firmware, never the wire IDs.
 * Entries are appended in YAML declaration order, parents first.
 *
 * `depth` is the nesting depth of the widgets in `widgets` (1 at the top
 * level). The first widget found past kMaxWidgetNestingDepth, or past
 * kMaxWidgets, stops the walk with overLimit set to the error and false
 * returned, so the recursion never goes deeper than the depth cap however
 * deep the YAML nests, and never visits more than kMaxWidgets widgets
 * however many a YAML alias expands to. These are the only depth and count
 * checks: the walk follows every `widgets:` map and every button-group
 * item, a superset of what buildAndAppendWidgets()/buildWidget() and
 * warnExcludedButtonFaceTypes() recurse into, and parse() runs it first. */
static bool collectPathsRecursive(const YAML::Node& widgets,
                                  const std::string& prefix,
                                  const std::string& namePrefix,
                                  int depth,
                                  std::vector<PathEntry>& entries,
                                  std::string& overLimit)
{
    const auto full = [&entries] {
        return entries.size() >= static_cast<size_t>(kMaxWidgets);
    };
    for (auto it = widgets.begin(); it != widgets.end(); ++it) {
        std::string key = it->first.as<std::string>();
        YAML::Node  w   = it->second;
        if (!w.IsMap()) continue;

        std::string type;
        if (w["type"] && w["type"].IsScalar())
            type = w["type"].as<std::string>();

        std::string path = prefix.empty() ? key : prefix + "." + key;
        std::string namePath = namePrefix.empty() ? key : namePrefix + "." + key;

        if (depth > kMaxWidgetNestingDepth) {
            overLimit = nestingDepthError(path, depth);
            return false;
        }
        if (full()) {
            overLimit = widgetCountError(path);
            return false;
        }
        entries.push_back({ path, !prefix.empty(), prefix, key, namePath });

        if (w["widgets"] && w["widgets"].IsMap()
            && !collectPathsRecursive(w["widgets"], path,
                                      isTransparentContainer(type, w) ? namePrefix : namePath,
                                      depth + 1, entries, overLimit))
            return false;

        if (type == "button-group" && w["items"] && w["items"].IsMap()) {
            for (auto ii = w["items"].begin();
                 ii != w["items"].end(); ++ii) {
                std::string itemKey = ii->first.as<std::string>();
                if (depth + 1 > kMaxWidgetNestingDepth) {
                    overLimit = nestingDepthError(path + "." + itemKey, depth + 1);
                    return false;
                }
                if (full()) {
                    overLimit = widgetCountError(path + "." + itemKey);
                    return false;
                }
                entries.push_back({ path + "." + itemKey, true, path, itemKey,
                                    namePath + "." + itemKey });
            }
        }
    }
    return true;
}

/* The first name path two or more widgets share, as udisplay-gen
 * validate's error text (widget_ids.py describe_name_collision()), or ""
 * if every name is unique. "First" is by first occurrence in declaration
 * order, matching validate's report order, so both tools name the same
 * collision. `entries` must still be in declaration order. */
static std::string firstNameCollision(const std::vector<PathEntry>& entries)
{
    std::map<std::string, std::vector<std::string>> byName;
    std::vector<std::string> order;
    for (const auto& e : entries) {
        auto& paths = byName[e.namePath];
        if (paths.empty()) order.push_back(e.namePath);
        paths.push_back(e.path);
    }
    for (const auto& name : order) {
        const auto& paths = byName[name];
        if (paths.size() < 2) continue;
        std::string msg;
        for (const auto& p : paths)
            msg += (msg.empty() ? "" : ", ") + std::string("widgets.") + p;
        return msg + ": all named '" + name + "' in the generated firmware API; "
               "rename one, or set `namespace: true` on a section/row/grid that "
               "separates them";
    }
    return {};
}

/* Every widget's path in YAML declaration order (collectPathsRecursive());
 * sortedPaths() orders them for ID assignment. Returns false, with
 * overLimit set, if a widget nests past kMaxWidgetNestingDepth or there are
 * more than kMaxWidgets widgets. */
static bool collectPaths(const YAML::Node& widgets,
                         std::vector<PathEntry>& entries, std::string& overLimit)
{
    return collectPathsRecursive(widgets, {}, {}, 1, entries, overLimit);
}

static std::vector<PathEntry> sortedPaths(std::vector<PathEntry> entries)
{
    std::sort(entries.begin(), entries.end(),
              [](const PathEntry& a, const PathEntry& b) {
                  return a.path < b.path;
              });
    return entries;
}

/* ══════════════════════════════════════════════════════════════════════════
 *  Widget parsing — flat model
 *
 *  buildWidget() appends exactly one WidgetDef row for `key`/`node` to `out`
 *  (parentId = `parentId`), then — if the widget is a container type with
 *  its own children (button face, row/grid/dpad members, button-group
 *  items) — recurses to append each child immediately after, with
 *  parentId set to the row index this call just appended. The tree is
 *  walked top-down and flattened as it goes; nothing is built bottom-up and
 *  attached to a parent's `.children` (there is no such field anymore).
 *  Returns the row index this call appended, so callers can post-process
 *  that specific row (flex/align/position overrides) after any nested
 *  children have already been appended after it.
 *  The recursion is at most kMaxWidgetNestingDepth deep: parse() rejects
 *  any deeper document in collectPathsRecursive() before building.
 * ══════════════════════════════════════════════════════════════════════════ */

static int buildWidget(const std::string& key,
                       const YAML::Node& node,
                       uint8_t widgetId,
                       const std::map<std::string, uint8_t>& idMap,
                       int parentId,
                       QList<WidgetDef>& out,
                       Diags& diags);

/* Emits a Warning diagnostic for any excluded interactive type
 * (toggle/slider/text/dropdown/button/button-group) found anywhere in a
 * button's face subtree — walks recursively into nested row/grid, not just
 * direct children. Defense in depth: the client parses device-supplied YAML
 * directly with no runtime schema validation, so this is the only guard for
 * YAML that bypasses `udisplay-gen validate` entirely. Not a parse failure —
 * the client stays permissive (schema-gates, client-warns, matching this
 * project's established pattern). */
static constexpr std::array<const char*, 6> kButtonFaceExcludedTypes = {
    "toggle", "slider", "text", "dropdown", "button", "button-group"
};

static void warnExcludedButtonFaceTypes(const YAML::Node& widgets,
                                        const std::string& buttonKey,
                                        Diags& diags)
{
    for (auto it = widgets.begin(); it != widgets.end(); ++it) {
        std::string childKey = it->first.as<std::string>();
        YAML::Node  w = it->second;
        if (!w.IsMap()) continue;

        std::string type;
        if (w["type"] && w["type"].IsScalar())
            type = w["type"].as<std::string>();

        if (inEnum(qs(type), kButtonFaceExcludedTypes)) {
            diag(diags, Severity::Warning, buttonKey, "widgets",
                 QStringLiteral("'%1' (type '%2') is an interactive control and is "
                                "not allowed inside a button face; it may overlap "
                                "the button's own tap target")
                     .arg(qs(childKey), qs(type)));
        }

        if ((type == "row" || type == "grid") && w["widgets"] && w["widgets"].IsMap())
            warnExcludedButtonFaceTypes(w["widgets"], buttonKey, diags);
    }
}

/* key: this node's full ID path. Every child's ID path is `<key>.<child>`
 * (containers and button faces alike), matching collectPathsRecursive(). */
static int buildWidget(const std::string& key,
                       const YAML::Node& node,
                       uint8_t widgetId,
                       const std::map<std::string, uint8_t>& idMap,
                       int parentId,
                       QList<WidgetDef>& out,
                       Diags& diags)
{
    WidgetDef w;
    w.keyPath  = qs(key);
    w.widgetId = widgetId;
    w.type     = widgetTypeFromString(nodeStr(node, "type"));
    w.label    = nodeStr(node, "label");
    w.parentId = parentId;

    if (w.type == WidgetType::Unknown) {
        diag(diags, Severity::Error, key, "type",
             QStringLiteral("unknown widget type: '%1'")
                 .arg(nodeStr(node, "type")));
        out.append(w);
        return out.size() - 1;
    }

    switch (w.type) {
    case WidgetType::Display: {
        w.props[QStringLiteral("unit")]   = nodeStr(node, "unit");
        w.props[QStringLiteral("format")] = nodeStr(node, "format", QStringLiteral("%.2f"));
        QString displayStyle = nodeStr(node, "displayStyle", QStringLiteral("default"));
        if (!inEnum(displayStyle, UDisplaySchema::kDisplayStyles)) {
            diag(diags, Severity::Error, key, "displayStyle",
                 QStringLiteral("unknown displayStyle '%1'; valid values: default, large")
                     .arg(displayStyle));
        }
        w.props[QStringLiteral("displayStyle")] = displayStyle;
        break;
    }

    case WidgetType::Led: {
        QString rawColor = nodeStr(node, "color", QStringLiteral("#00d4aa"));
        /* LED color must be exactly 6-digit hex per schema. */
        bool valid = (rawColor.size() == 7 && rawColor[0] == '#');
        if (valid) {
            for (int i = 1; i < 7; ++i) {
                char c = rawColor[i].toLatin1();
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                      (c >= 'A' && c <= 'F'))) {
                    valid = false;
                    break;
                }
            }
        }
        if (!valid) {
            diag(diags, Severity::Warning, key, "color",
                 QStringLiteral("invalid LED color '%1'; must be 6-digit hex (e.g. #ff0000)")
                     .arg(rawColor));
            rawColor = QStringLiteral("#00d4aa");
        }
        w.props[QStringLiteral("color")] = rawColor;
        break;
    }

    case WidgetType::RgbLed:
        break;

    case WidgetType::Button: {
        QString shape = nodeStr(node, "shape", QStringLiteral("rect"));
        if (!inEnum(shape, UDisplaySchema::kButtonShapes)) {
            diag(diags, Severity::Error, key, "shape",
                 QStringLiteral("unknown button shape '%1'; valid values: rect, circle, square")
                     .arg(shape));
        }
        w.props[QStringLiteral("shape")] = shape;
        break;
    }

    case WidgetType::ButtonGroup: {
        QString layout = nodeStr(node, "layout", QStringLiteral("grid"));
        if (!inEnum(layout, UDisplaySchema::kButtonGroupLayouts)) {
            diag(diags, Severity::Error, key, "layout",
                 QStringLiteral("unknown button-group layout '%1'; valid values: grid")
                     .arg(layout));
        }
        w.props[QStringLiteral("layout")] = layout;
        break;
    }

    case WidgetType::Dpad:
        break;

    case WidgetType::Slider: {
        double sliderMin = 0.0, sliderMax = 100.0, sliderStep = 1.0;
        if (node["min"] && node["min"].IsScalar())
            sliderMin = node["min"].as<double>();
        if (node["max"] && node["max"].IsScalar())
            sliderMax = node["max"].as<double>();
        if (node["step"] && node["step"].IsScalar()) {
            sliderStep = node["step"].as<double>();
            if (sliderStep <= 0.0) {
                diag(diags, Severity::Warning, key, "step",
                     QStringLiteral("slider step must be > 0; got %1; using 1")
                         .arg(sliderStep));
                sliderStep = 1.0;
            }
        }
        if (sliderMax <= sliderMin) {
            diag(diags, Severity::Warning, key, "max",
                 QStringLiteral("slider max (%1) must be greater than min (%2)")
                     .arg(sliderMax).arg(sliderMin));
        }
        w.props[QStringLiteral("min")]  = sliderMin;
        w.props[QStringLiteral("max")]  = sliderMax;
        w.props[QStringLiteral("step")] = sliderStep;
        w.props[QStringLiteral("unit")] = nodeStr(node, "unit");
        break;
    }

    case WidgetType::Text: {
        QString rawMode = nodeStr(node, "mode", QStringLiteral("ro"));
        if (!inEnum(rawMode, UDisplaySchema::kTextModes)) {
            diag(diags, Severity::Error, key, "mode",
                 QStringLiteral("unknown text mode '%1'; valid values: ro, rw").arg(rawMode));
        }
        QString textMode = (rawMode == u"ro") ? QStringLiteral("readonly") : rawMode;
        w.props[QStringLiteral("mode")]        = textMode;
        w.props[QStringLiteral("defaultMode")] = textMode;
        w.props[QStringLiteral("placeholder")] = nodeStr(node, "placeholder");
        int maxlen = 255;
        if (node["maxlength"] && node["maxlength"].IsScalar()) {
            int ml = node["maxlength"].as<int>();
            if (ml < 1 || ml > 255) {
                diag(diags, Severity::Warning, key, "maxlength",
                     QStringLiteral("maxlength %1 out of range [1, 255]").arg(ml));
                ml = qBound(1, ml, 255);
            }
            maxlen = ml;
        }
        w.props[QStringLiteral("maxlength")] = maxlen;
        break;
    }

    case WidgetType::Dropdown: {
        QVariantList items;
        if (node["items"] && node["items"].IsMap()) {
            for (auto ii = node["items"].begin();
                 ii != node["items"].end(); ++ii) {
                QVariantMap m;
                m[QStringLiteral("key")]   = qs(ii->first.as<std::string>());
                m[QStringLiteral("label")] = qs(ii->second.IsScalar()
                                                ? ii->second.as<std::string>() : "");
                items.append(m);
            }
        }
        w.props[QStringLiteral("items")] = items;
        break;
    }

    case WidgetType::Label: {
        w.props[QStringLiteral("text")] = nodeStr(node, "text");
        QString labelStyle = nodeStr(node, "labelStyle", QStringLiteral("body"));
        if (!inEnum(labelStyle, UDisplaySchema::kLabelStyles)) {
            diag(diags, Severity::Error, key, "labelStyle",
                 QStringLiteral("unknown labelStyle '%1'; valid values: heading, body, caption")
                     .arg(labelStyle));
        }
        w.props[QStringLiteral("labelStyle")] = labelStyle;
        w.props[QStringLiteral("labelAlign")] = parseAlign(node, key, "textAlign", kLabelAligns, diags);
        break;
    }

    case WidgetType::Section: {
        bool collapsible = false;
        if (node["collapsible"] && node["collapsible"].IsScalar())
            collapsible = node["collapsible"].as<bool>();
        w.props[QStringLiteral("collapsible")] = collapsible;
        break;
    }

    case WidgetType::Row:
    case WidgetType::Grid:
        if (w.type == WidgetType::Grid)
            w.props[QStringLiteral("columns")] = parseGridColumns(node, key, diags);
        w.align = parseAlign(node, key, "align", kRowGridAligns, diags);
        break;

    default:
        break;
    }

    parseStyleProp(node, w.props);

    /* debug_state: optional design-mode preview value, per-type coercion.
     * Per-field try-catch so a type mismatch emits a Warning instead of
     * propagating a YAML::BadConversion up to the outer catch. */
    if (node["debug_state"] && node["debug_state"].IsScalar()) {
        switch (w.type) {
        case WidgetType::Display:
        case WidgetType::Slider:
            try { w.debugValue = node["debug_state"].as<double>(); }
            catch (const YAML::BadConversion&) {
                diag(diags, Severity::Warning, key, "debug_state",
                     QStringLiteral("expected number"));
            }
            break;
        case WidgetType::Led:
        case WidgetType::Toggle:
            try { w.debugValue = node["debug_state"].as<bool>(); }
            catch (const YAML::BadConversion&) {
                diag(diags, Severity::Warning, key, "debug_state",
                     QStringLiteral("expected boolean"));
            }
            break;
        case WidgetType::RgbLed:
            try { w.debugValue = node["debug_state"].as<int>(); }
            catch (const YAML::BadConversion&) {
                diag(diags, Severity::Warning, key, "debug_state",
                     QStringLiteral("expected integer"));
            }
            break;
        case WidgetType::Text:
        case WidgetType::Dropdown:
            try { w.debugValue = qs(node["debug_state"].as<std::string>()); }
            catch (const YAML::BadConversion&) {
                diag(diags, Severity::Warning, key, "debug_state",
                     QStringLiteral("expected string"));
            }
            break;
        default:
            break;
        }
    }

    out.append(w);
    const int myRow = out.size() - 1;

    /* ── Children (appended flat, immediately after this row) ──────────── */
    switch (w.type) {
    case WidgetType::Button: {
        if (node["widgets"] && node["widgets"].IsMap()) {
            warnExcludedButtonFaceTypes(node["widgets"], key, diags);
            for (auto ci = node["widgets"].begin();
                 ci != node["widgets"].end(); ++ci) {
                std::string ck = ci->first.as<std::string>();
                std::string cp = key + "." + ck;
                uint8_t cid = widgetIdFor(idMap, cp, diags);
                int idx = buildWidget(cp, ci->second, cid, idMap, myRow, out, diags);
                out[idx].flex  = parseFlex(ci->second, key, diags);
                out[idx].align = parseAlign(ci->second, key, "align", kRowGridAligns, diags);
            }
        } else if (node["children"] && node["children"].IsMap()) {
            /* Legacy key, renamed to `widgets:` — warn instead of silently
             * dropping the button's face content. The client parses
             * device-supplied YAML directly (no schema validation at
             * runtime), so stale/hand-authored firmware YAML using the old
             * key must not lose data without a diagnostic. */
            diag(diags, Severity::Warning, key, "children",
                 QStringLiteral("'children:' is deprecated for button widgets; "
                                 "use 'widgets:' instead — this button's face content "
                                 "was not parsed"));
        }
        break;
    }

    case WidgetType::ButtonGroup: {
        if (node["items"] && node["items"].IsMap()) {
            int itemCount = 0;
            for (auto ii = node["items"].begin();
                 ii != node["items"].end(); ++ii) {
                ++itemCount;
                std::string ik = ii->first.as<std::string>();
                std::string ip = key + "." + ik;
                /* Button-group items have no `type:` field in YAML — they
                 * are implicitly button-shaped click targets (BUTTON_PRESS/
                 * RELEASE/CLICK), matching widget_ids.py's "button-group-item"
                 * pseudo-type. Built directly rather than through
                 * buildWidget(), which requires a `type:` key. */
                WidgetDef item;
                item.keyPath  = qs(ip);
                item.widgetId = widgetIdFor(idMap, ip, diags);
                item.type     = WidgetType::Button;
                item.label    = nodeStr(ii->second, "label");
                item.parentId = myRow;
                item.props[QStringLiteral("position")] = nodeStr(ii->second, "position");
                /* Container-level style cascading (docs/designs/
                 * container-style-cascading.md, Revision): an item's own
                 * explicit style: overrides the group's cascaded/explicit
                 * style — the same "explicit widget style wins" resolution
                 * order every other widget already gets, since item.parentId
                 * = myRow (the group's own row) puts it directly in the
                 * ancestor walk. Button-group items are hand-built (no
                 * type: key), so this call site needs its own
                 * parseStyleProp(), same as top-level sections. */
                parseStyleProp(ii->second, item.props);
                out.append(item);
            }
            if (itemCount < 2) {
                diag(diags, Severity::Warning, key, "items",
                     QStringLiteral("button-group requires at least 2 items; found %1")
                         .arg(itemCount));
            }
        }
        break;
    }

    case WidgetType::Dpad: {
        if (node["widgets"] && node["widgets"].IsMap()) {
            int itemCount = 0;
            for (auto ii = node["widgets"].begin();
                 ii != node["widgets"].end(); ++ii) {
                ++itemCount;
                std::string ik = ii->first.as<std::string>();
                /* Dpad items get full type-specific parsing via
                 * buildWidget() (they always carry an explicit `type:` in
                 * YAML, e.g. `type: button`). */
                std::string idPath = key + "." + ik;
                uint8_t cid = widgetIdFor(idMap, idPath, diags);
                int idx = buildWidget(idPath, ii->second, cid, idMap, myRow, out, diags);
                out[idx].props[QStringLiteral("position")] = nodeStr(ii->second, "position");
            }
            if (itemCount < 1) {
                diag(diags, Severity::Warning, key, "widgets",
                     QStringLiteral("dpad requires at least 1 item; found %1")
                         .arg(itemCount));
            }
        }
        break;
    }

    case WidgetType::Row:
    case WidgetType::Grid: {
        /* Nested row/grid: recurse so depth-2+ layouts parse their children.
         * Mirrors the depth-1 handling in buildAndAppendWidgets. */
        if (node["widgets"] && node["widgets"].IsMap()) {
            for (auto ci = node["widgets"].begin();
                 ci != node["widgets"].end(); ++ci) {
                std::string ck = ci->first.as<std::string>();
                std::string idPath = key + "." + ck;
                uint8_t cid = widgetIdFor(idMap, idPath, diags);
                int idx = buildWidget(idPath, ci->second, cid, idMap, myRow, out, diags);
                out[idx].flex  = parseFlex(ci->second, ck, diags);
                out[idx].align = parseAlign(ci->second, ck, "align", kRowGridAligns, diags);
                out[idx].props[QStringLiteral("position")] = nodeStr(ci->second, "position");
            }
        }
        break;
    }

    default:
        break;
    }

    return myRow;
}

/* ══════════════════════════════════════════════════════════════════════════
 *  Top-level list builder
 * ══════════════════════════════════════════════════════════════════════════ */

/* prefix: the ID path of the enclosing section ("" at the top level). */
static void buildAndAppendWidgets(const YAML::Node& widgets,
                                   const std::string& prefix,
                                   const std::map<std::string, uint8_t>& idMap,
                                   int parentId,
                                   QList<WidgetDef>& out,
                                   Diags& diags)
{
    for (auto it = widgets.begin(); it != widgets.end(); ++it) {
        const std::string bareKey = it->first.as<std::string>();
        const std::string key = prefix.empty() ? bareKey : prefix + "." + bareKey;
        YAML::Node  node = it->second;
        if (!node.IsMap()) {
            diag(diags, Severity::Warning, key, "type",
                 QStringLiteral("widget entry is not a map; skipped"));
            continue;
        }

        std::string type;
        if (node["type"] && node["type"].IsScalar())
            type = node["type"].as<std::string>();

        if (type == "section") {
            WidgetDef s;
            s.keyPath  = qs(key);
            s.widgetId = widgetIdFor(idMap, key, diags);
            s.type     = WidgetType::Section;
            s.label    = nodeStr(node, "label");
            bool collapsible = false;
            if (node["collapsible"] && node["collapsible"].IsScalar())
                collapsible = node["collapsible"].as<bool>();
            s.props[QStringLiteral("collapsible")] = collapsible;
            s.parentId = parentId;
            parseStyleProp(node, s.props);
            out.append(s);
            int sectionRow = out.size() - 1;
            if (node["widgets"] && node["widgets"].IsMap())
                buildAndAppendWidgets(node["widgets"], key, idMap, sectionRow, out, diags);

        } else if (type == "row" || type == "grid") {
            /* Top-level row/grid: its own flex is never used (nothing above
             * a top-level widget reads its flex weight) — matches original
             * behavior, which never parsed flex for a top-level row/grid
             * either. */
            uint8_t wid = widgetIdFor(idMap, key, diags);
            buildWidget(key, node, wid, idMap, parentId, out, diags);

        } else {
            uint8_t wid = widgetIdFor(idMap, key, diags);
            int idx = buildWidget(key, node, wid, idMap, parentId, out, diags);
            out[idx].flex = parseFlex(node, key, diags);
        }
    }
}

/* ══════════════════════════════════════════════════════════════════════════
 *  Style parsing
 * ══════════════════════════════════════════════════════════════════════════ */

/* Returns true if s is a valid CSS hex color (#rgb, #rrggbb, #rrggbbaa)
 * or the keyword "transparent". Invalid strings are silently ignored. */
static bool isValidColor(const std::string& s)
{
    if (s == "transparent") return true;
    if (s.empty() || s[0] != '#') return false;
    size_t len = s.size();
    if (len != 4 && len != 7 && len != 9) return false;
    for (size_t i = 1; i < len; ++i) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return false;
    }
    return true;
}

static void parseStyles(const YAML::Node& styleNode,
                        QMap<QString, StyleToken>& stylesOut)
{
    StyleToken defaults;

    if (styleNode["default"] && styleNode["default"].IsMap()) {
        const YAML::Node& d = styleNode["default"];
#define APPLY_TOKEN(field) \
        if (d[#field] && d[#field].IsScalar()) { \
            auto sv = d[#field].as<std::string>(); \
            if (isValidColor(sv)) defaults.field = qs(sv); \
        }
        APPLY_TOKEN(background)
        APPLY_TOKEN(surface)
        APPLY_TOKEN(text)
        APPLY_TOKEN(text_muted)
        APPLY_TOKEN(text_heading)
        APPLY_TOKEN(border)
        APPLY_TOKEN(line)
        APPLY_TOKEN(accent)
        APPLY_TOKEN(button)
        APPLY_TOKEN(button_text)
        APPLY_TOKEN(led_on)
        APPLY_TOKEN(led_off)
        APPLY_TOKEN(led_border)
        APPLY_TOKEN(success)
        APPLY_TOKEN(warning)
        APPLY_TOKEN(error)
#undef APPLY_TOKEN
    }
    stylesOut[QStringLiteral("default")] = defaults;

    for (auto it = styleNode.begin(); it != styleNode.end(); ++it) {
        std::string name = it->first.as<std::string>();
        if (name == "default") continue;
        if (!it->second.IsMap()) continue;

        StyleToken t = defaults;
        const YAML::Node& n = it->second;
#define APPLY_TOKEN(field) \
        if (n[#field] && n[#field].IsScalar()) { \
            auto sv = n[#field].as<std::string>(); \
            if (isValidColor(sv)) t.field = qs(sv); \
        }
        APPLY_TOKEN(background)
        APPLY_TOKEN(surface)
        APPLY_TOKEN(text)
        APPLY_TOKEN(text_muted)
        APPLY_TOKEN(text_heading)
        APPLY_TOKEN(border)
        APPLY_TOKEN(line)
        APPLY_TOKEN(accent)
        APPLY_TOKEN(button)
        APPLY_TOKEN(button_text)
        APPLY_TOKEN(led_on)
        APPLY_TOKEN(led_off)
        APPLY_TOKEN(led_border)
        APPLY_TOKEN(success)
        APPLY_TOKEN(warning)
        APPLY_TOKEN(error)
#undef APPLY_TOKEN
        stylesOut[qs(name)] = t;
    }
}

/* ══════════════════════════════════════════════════════════════════════════
 *  Public API
 * ══════════════════════════════════════════════════════════════════════════ */

bool YamlParser::parse(const QByteArray& yamlBytes,
                       QList<WidgetDef>& widgetsOut,
                       QString& deviceNameOut,
                       QString& deviceVersionOut,
                       QStringList& capabilitiesOut,
                       QMap<QString, StyleToken>& stylesOut)
{
    m_error.clear();
    m_diagnostics.clear();
    deviceNameOut.clear();
    deviceVersionOut.clear();
    capabilitiesOut.clear();
    stylesOut.clear();
    YAML::Node doc;
    const std::string yaml(yamlBytes.constData(), yamlBytes.size());
    try {
        doc = YAML::Load(yaml);

        /* Before anything reads a key: a key that isn't a plain string
         * would give a different widget path here than in udisplay-gen. */
        const std::string keyError = mappingKeyError(yaml);
        if (!keyError.empty()) {
            m_error = qs(keyError);
            return false;
        }

        if (!doc.IsMap()) {
            m_error = QStringLiteral("YAML root is not a mapping");
            return false;
        }
    } catch (const YAML::Exception& e) {
        m_error = QStringLiteral("YAML parse error: %1").arg(qs(e.what()));
        return false;
    }

    try {
    if (doc["device"] && doc["device"].IsMap()) {
        deviceNameOut    = nodeStr(doc["device"], "name");
        deviceVersionOut = nodeStr(doc["device"], "version");

        if (doc["device"]["capabilities"] && doc["device"]["capabilities"].IsSequence()) {
            for (auto cap : doc["device"]["capabilities"])
                capabilitiesOut.append(qs(cap.as<std::string>()));
        }
    }

    if (doc["style"] && doc["style"].IsMap())
        parseStyles(doc["style"], stylesOut);
    else
        stylesOut[QStringLiteral("default")] = StyleToken{};

    /* Nesting depth and widget count first: every other walk over
     * `widgets` recurses once per level and visits every widget an alias
     * expands to; collectPaths() alone stops at the caps. Then a `widgets:`,
     * `items:` or `style:` that isn't a mapping, which every later walk
     * would skip silently; udisplay-gen reports both in this order. */
    std::vector<PathEntry> declared;
    std::string overLimit;
    if (doc["widgets"] && doc["widgets"].IsMap()
        && !collectPaths(doc["widgets"], declared, overLimit)) {
        m_error = qs(overLimit);
        return false;
    }
    const std::string shapeError = mapShapeError(doc, yaml);
    if (!shapeError.empty()) {
        m_error = qs(shapeError);
        return false;
    }
    if (!doc["widgets"]) {
        m_error = QStringLiteral("Missing or invalid 'widgets' map");
        return false;
    }
    const YAML::Node& widgets = doc["widgets"];
    /* Names next, as udisplay-gen validate does: a name that isn't
     * lowercase snake_case can't become a generated identifier (issue #75).
     * The first is the error; the first kMaxNameErrors are listed as
     * diagnostics, then one line counting the rest. */
    const NameReport badNames = nameErrors(doc, yaml);
    if (!badNames.listed.empty()) {
        for (const NameError& e : badNames.listed)
            diag(m_diagnostics, Severity::Error, e.owner, e.field, qs(e.message));
        if (badNames.omitted)
            diag(m_diagnostics, Severity::Error, {}, "", qs(omittedNamesLine(badNames.omitted)));
        m_error = qs(badNames.listed.front().message);
        return false;
    }
    /* Name collisions are reported in declaration order (see
     * firstNameCollision()), so find one before sorting; the check itself
     * runs below, after the path-level ones. */
    const std::string nameCollision = firstNameCollision(declared);
    auto entries = sortedPaths(std::move(declared));
    /* Duplicate id-paths: two widgets resolving to the same protocol ID.
     * Every parent's key is a segment of its children's paths, so valid
     * YAML can't produce one; only a key containing a dot (`a.b` next to a
     * container `a` with a child `b`) could, and nameErrors() above now
     * rejects that. Kept as a backstop: idMap[e.path] = nextId++ below
     * would otherwise silently overwrite, cross-applying STATE_UPDATE
     * messages between two unrelated widgets. entries is
     * sorted by path (see sortedPaths()), so adjacent duplicates catch
     * every collision in one pass. */
    for (size_t i = 1; i < entries.size(); ++i) {
        if (entries[i].path == entries[i - 1].path) {
            m_error = QStringLiteral(
                "Duplicate widget ID path '%1' — two widgets resolve to the same "
                "protocol ID. Widget keys must not contain '.'.")
                          .arg(qs(entries[i].path));
            return false;
        }
    }
    /* Duplicate generated names: two widgets udisplay-gen would emit under
     * one WIDGET_ID_* / ui.<member> (the same key twice in one naming
     * scope). Wire IDs would still be distinct, but this YAML can never be
     * built into firmware, so reject it here too: design mode then catches
     * it as early as `udisplay-gen validate` does. */
    if (!nameCollision.empty()) {
        m_error = qs(nameCollision);
        return false;
    }
    std::map<std::string, uint8_t> idMap;
    uint8_t nextId = 0x10;
    for (auto& e : entries)
        idMap[e.path] = nextId++;

    widgetsOut.clear();
    buildAndAppendWidgets(widgets, /*prefix=*/{}, idMap, /*parentId=*/-1, widgetsOut, m_diagnostics);

    /* style: name validation — a post-pass over the fully-built flat list,
     * now that stylesOut (the full named-stylesheet registry, parsed before
     * widgets: — see this file's header) is available. Each widget's own
     * buildWidget() call already decided WHETHER style: is syntactically
     * allowed on its type; this pass only checks that a present name
     * actually refers to a declared stylesheet. */
    for (const WidgetDef& w : widgetsOut) {
        if (!w.props.contains(QStringLiteral("style"))) continue;
        const QString name = w.props.value(QStringLiteral("style")).toString();
        if (!stylesOut.contains(name)) {
            diag(m_diagnostics, Severity::Error, w.keyPath.toStdString(), "style",
                 QStringLiteral("unknown stylesheet '%1' — not declared in the top-level "
                                "style: block").arg(name));
        }
    }

    /* Any Error diagnostic is fatal — report the first one. */
    for (const auto& d : m_diagnostics) {
        if (d.severity == Severity::Error) {
            m_error = QStringLiteral("[%1.%2] %3")
                          .arg(d.widgetKey, d.field, d.message);
            return false;
        }
    }

    return true;
    } catch (const YAML::Exception& e) {
        m_error = QStringLiteral("YAML error: %1").arg(qs(e.what()));
        return false;
    }
}
