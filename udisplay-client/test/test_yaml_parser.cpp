/**
 * YamlParser tests.
 *
 * Critical property: widget ID assignment must exactly match udisplay-gen.
 * Canonical reference: tests/protocol_vectors.json → merkle.v5_full_vocabulary.
 *
 * widgets is a FLAT list now — every widget, any nesting depth (button face
 * children, row/grid/section/dpad children, button-group items), is its own
 * entry, linked to its container via `parentId` (the containing widget's own
 * row index, -1 for top-level). There is no more `.children` field to
 * recurse into — see WidgetDef.h.
 */
#include <QtTest>
#include "YamlParser.h"
#include "WidgetDef.h"

/* ── Test YAML payloads ──────────────────────────────────────────────────── */

/* v1_tiny_single_chunk: device.name="t", one toggle "a" */
static const char* YAML_V1 =
    "device:\n"
    "  name: t\n"
    "widgets:\n"
    "  a:\n"
    "    type: toggle\n";

/* v5_full_vocabulary: 7 widget types, non-alphabetical declaration order.
 * Sorted alphabetical path order → ID assignment:
 *   0x10 display_volt
 *   0x11 fire_btn
 *   0x12 fire_btn.status_led
 *   0x13 mode_sel
 *   0x14 mode_sel.ac
 *   0x15 mode_sel.dc
 *   0x16 power_led
 *   0x17 slider_rate
 *   0x18 ssid_field
 *   0x19 toggle_relay
 */
static const char* YAML_V5 =
    "device:\n"
    "  name: full vocab test\n"
    "  version: '1.0'\n"
    "widgets:\n"
    "  slider_rate:\n"
    "    type: slider\n"
    "    label: Rate\n"
    "    min: 1\n"
    "    max: 100\n"
    "    step: 1\n"
    "    unit: Hz\n"
    "  toggle_relay:\n"
    "    type: toggle\n"
    "    label: Relay\n"
    "  fire_btn:\n"
    "    type: button\n"
    "    label: Fire\n"
    "    shape: circle\n"
    "    widgets:\n"
    "      status_led:\n"
    "        type: led\n"
    "        label: Active\n"
    "  display_volt:\n"
    "    type: display\n"
    "    label: Voltage\n"
    "    unit: V\n"
    "    format: '%.3f'\n"
    "    displayStyle: large\n"
    "  mode_sel:\n"
    "    type: button-group\n"
    "    layout: grid\n"
    "    items:\n"
    "      dc:\n"
    "        label: DCV\n"
    "      ac:\n"
    "        label: ACV\n"
    "  power_led:\n"
    "    type: led\n"
    "    label: Power\n"
    "  ssid_field:\n"
    "    type: text\n"
    "    label: SSID\n"
    "    mode: rw\n";

/* ─────────────────────────────────────────────────────────────────────────── */

class TestYamlParser : public QObject
{
    Q_OBJECT

private:
    /* Searches the WHOLE flat list — keyPath is unique across every depth,
     * so this finds a widget regardless of nesting. */
    static const WidgetDef* findByKey(const QList<WidgetDef>& list, const char* key)
    {
        QString k = QString::fromLatin1(key);
        for (const auto& w : list)
            if (w.keyPath == k) return &w;
        return nullptr;
    }

    static int findRowByKey(const QList<WidgetDef>& list, const char* key)
    {
        QString k = QString::fromLatin1(key);
        for (int i = 0; i < list.size(); ++i)
            if (list[i].keyPath == k) return i;
        return -1;
    }

    /* Every widget whose parentId == parentRow, in declaration order —
     * the flat-model equivalent of the old WidgetDef.children list. */
    static QList<const WidgetDef*> childrenOf(const QList<WidgetDef>& list, int parentRow)
    {
        QList<const WidgetDef*> out;
        for (const auto& w : list)
            if (w.parentId == parentRow)
                out.append(&w);
        return out;
    }

    /* Top-level widgets (parentId == -1), in declaration order. */
    static QList<const WidgetDef*> topLevel(const QList<WidgetDef>& list)
    {
        return childrenOf(list, -1);
    }

private slots:

    /* ── v1: minimal single-widget YAML ──────────────────────────── */

    void v1_deviceName()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(YAML_V1, widgets, name, version));
        QCOMPARE(name, QStringLiteral("t"));
    }

    void v1_singleToggle_assignsId0x10()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(YAML_V1, widgets, name, version));
        QCOMPARE(widgets.size(), 1);

        const WidgetDef& w = widgets[0];
        QCOMPARE(w.keyPath,  QStringLiteral("a"));
        QCOMPARE(w.widgetId, uint8_t(0x10));
        QCOMPARE(w.type,     WidgetType::Toggle);
    }

    /* ── v5: full vocabulary — widget ID assignment ───────────────── */

    /**
     * These 10 IDs must exactly match udisplay-gen's widget_ids.assign().
     * Reference: protocol_vectors.json → merkle.v5_full_vocabulary.widget_ids
     */
    void v5_topLevel_widgetIds_matchCodegen()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(YAML_V5, widgets, name, version));
        /* 7 top-level + fire_btn.status_led + mode_sel.{dc,ac} = 10 flat rows */
        QCOMPARE(widgets.size(), 10);
        QCOMPARE(topLevel(widgets).size(), 7);

        struct { const char* key; uint8_t id; } expected[] = {
            { "display_volt",  0x10 },
            { "fire_btn",      0x11 },
            { "mode_sel",      0x13 },
            { "power_led",     0x16 },
            { "slider_rate",   0x17 },
            { "ssid_field",    0x18 },
            { "toggle_relay",  0x19 },
        };
        for (auto& e : expected) {
            const WidgetDef* w = findByKey(widgets, e.key);
            QVERIFY2(w, e.key);
            QCOMPARE(w->widgetId, e.id);
        }
    }

    void v5_childIds_matchCodegen()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(YAML_V5, widgets, name, version));

        /* fire_btn child: status_led → 0x12 */
        int fbRow = findRowByKey(widgets, "fire_btn");
        QVERIFY(fbRow >= 0);
        QList<const WidgetDef*> fbChildren = childrenOf(widgets, fbRow);
        QCOMPARE(fbChildren.size(), 1);
        QCOMPARE(fbChildren[0]->keyPath,  QStringLiteral("fire_btn.status_led"));
        QCOMPARE(fbChildren[0]->widgetId, uint8_t(0x12));
        QCOMPARE(fbChildren[0]->label,    QStringLiteral("Active"));

        /* mode_sel items: ac → 0x14, dc → 0x15 — ordinary flat rows now,
         * not a separate groupItems list. */
        int msRow = findRowByKey(widgets, "mode_sel");
        QVERIFY(msRow >= 0);
        QList<const WidgetDef*> items = childrenOf(widgets, msRow);
        QCOMPARE(items.size(), 2);

        bool foundAc = false, foundDc = false;
        for (const auto* item : items) {
            if (item->keyPath == "mode_sel.ac") {
                QCOMPARE(item->widgetId, uint8_t(0x14));
                QCOMPARE(item->label, QStringLiteral("ACV"));
                foundAc = true;
            } else if (item->keyPath == "mode_sel.dc") {
                QCOMPARE(item->widgetId, uint8_t(0x15));
                QCOMPARE(item->label, QStringLiteral("DCV"));
                foundDc = true;
            }
        }
        QVERIFY(foundAc);
        QVERIFY(foundDc);
    }

    /* ── v5: widget type and property parsing ─────────────────────── */

    void v5_types_correct()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(YAML_V5, widgets, name, version));

        QCOMPARE(findByKey(widgets, "display_volt")->type,  WidgetType::Display);
        QCOMPARE(findByKey(widgets, "fire_btn")->type,      WidgetType::Button);
        QCOMPARE(findByKey(widgets, "mode_sel")->type,      WidgetType::ButtonGroup);
        QCOMPARE(findByKey(widgets, "power_led")->type,     WidgetType::Led);
        QCOMPARE(findByKey(widgets, "slider_rate")->type,   WidgetType::Slider);
        QCOMPARE(findByKey(widgets, "ssid_field")->type,    WidgetType::Text);
        QCOMPARE(findByKey(widgets, "toggle_relay")->type,  WidgetType::Toggle);
    }

    void v5_display_props()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(YAML_V5, widgets, name, version));

        const WidgetDef* dv = findByKey(widgets, "display_volt");
        QVERIFY(dv);
        QCOMPARE(dv->label, QStringLiteral("Voltage"));
        QCOMPARE(dv->props[QStringLiteral("unit")].toString(),   QStringLiteral("V"));
        QCOMPARE(dv->props[QStringLiteral("format")].toString(), QStringLiteral("%.3f"));
        QCOMPARE(dv->props[QStringLiteral("displayStyle")].toString(), QStringLiteral("large"));
    }

    void v5_slider_props()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(YAML_V5, widgets, name, version));

        const WidgetDef* sr = findByKey(widgets, "slider_rate");
        QVERIFY(sr);
        QCOMPARE(sr->label, QStringLiteral("Rate"));
        QCOMPARE(sr->props[QStringLiteral("min")].toDouble(),  1.0);
        QCOMPARE(sr->props[QStringLiteral("max")].toDouble(),  100.0);
        QCOMPARE(sr->props[QStringLiteral("step")].toDouble(), 1.0);
        QCOMPARE(sr->props[QStringLiteral("unit")].toString(), QStringLiteral("Hz"));
    }

    void v5_text_props()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(YAML_V5, widgets, name, version));

        const WidgetDef* sf = findByKey(widgets, "ssid_field");
        QVERIFY(sf);
        QCOMPARE(sf->props[QStringLiteral("mode")].toString(), QStringLiteral("rw"));
    }

    void v5_button_props()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(YAML_V5, widgets, name, version));

        const WidgetDef* fb = findByKey(widgets, "fire_btn");
        QVERIFY(fb);
        QCOMPARE(fb->props[QStringLiteral("shape")].toString(), QStringLiteral("circle"));
        /* button never stores a "color" prop — style comes from global stylesheet */
        QVERIFY(!fb->props.contains(QStringLiteral("color")));
    }

    void v5_deviceNameVersion()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(YAML_V5, widgets, name, version));
        QCOMPARE(name,    QStringLiteral("full vocab test"));
        QCOMPARE(version, QStringLiteral("1.0"));
    }

    /* ── Default values ───────────────────────────────────────────── */

    void defaults_enabled_and_visible()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(YAML_V1, widgets, name, version));
        QVERIFY(widgets[0].enabled);
        QVERIFY(widgets[0].visible);
    }

    void display_defaultFormat()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        const char* yaml =
            "widgets:\n"
            "  temp:\n"
            "    type: display\n"
            "    label: Temp\n";
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("format")].toString(), QStringLiteral("%.2f"));
        QCOMPARE(widgets[0].props[QStringLiteral("displayStyle")].toString(), QStringLiteral("default"));
    }

    /* ── Error handling ───────────────────────────────────────────── */

    void noWidgetsBlock_fails()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse("device:\n  name: test\n", widgets, name, version));
        QVERIFY(!p.errorString().isEmpty());
    }

    void unknownWidgetType_failsParse()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        const char* yaml =
            "widgets:\n"
            "  foo:\n"
            "    type: frobnitz\n"
            "    label: Foo\n";
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QVERIFY(!p.errorString().isEmpty());
    }

    /* ── Multiple widgets: declaration order preserved ──────────── */

    void declarationOrder_preserved()
    {
        /* top-level widgets come out in YAML declaration order, not sorted —
         * checked via topLevel(), not raw flat indices, since a widget's
         * own children (fire_btn.status_led, mode_sel's items) are now
         * interspersed immediately after their parent in the flat list. */
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(YAML_V5, widgets, name, version));

        QList<const WidgetDef*> top = topLevel(widgets);
        QCOMPARE(top.size(), 7);
        /* Declaration order: slider_rate, toggle_relay, fire_btn,
         * display_volt, mode_sel, power_led, ssid_field             */
        QCOMPARE(top[0]->keyPath, QStringLiteral("slider_rate"));
        QCOMPARE(top[1]->keyPath, QStringLiteral("toggle_relay"));
        QCOMPARE(top[2]->keyPath, QStringLiteral("fire_btn"));
        QCOMPARE(top[3]->keyPath, QStringLiteral("display_volt"));
        QCOMPARE(top[4]->keyPath, QStringLiteral("mode_sel"));
        QCOMPARE(top[5]->keyPath, QStringLiteral("power_led"));
        QCOMPARE(top[6]->keyPath, QStringLiteral("ssid_field"));
    }

    /* ── Robustness / error paths ─────────────────────────────────── */

    /* >240 widget paths must be rejected (uint8_t ID space 0x10-0xFF = 240) */
    void tooManyWidgets_fails()
    {
        /* Build a YAML with 241 top-level widgets named w000..w240 */
        QByteArray yaml = "widgets:\n";
        for (int i = 0; i <= 240; ++i) {
            char buf[32];
            snprintf(buf, sizeof(buf), "  w%03d:\n    type: toggle\n", i);
            yaml += buf;
        }
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QVERIFY(!p.errorString().isEmpty());
    }

    /* m_error must be cleared when a subsequent parse succeeds */
    void reuseAfterFailure_clearsError()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        /* first parse: fail */
        QVERIFY(!p.parse("device:\n  name: x\n", widgets, name, version));
        QVERIFY(!p.errorString().isEmpty());
        /* second parse: succeed */
        QVERIFY(p.parse(YAML_V1, widgets, name, version));
        QVERIFY(p.errorString().isEmpty());
    }

    /* deviceNameOut must be cleared on a YAML that has no device block */
    void noDeviceBlock_clearsDeviceName()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name = QStringLiteral("stale"), version = QStringLiteral("old");
        const char* yaml = "widgets:\n  a:\n    type: toggle\n";
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(name.isEmpty());
        QVERIFY(version.isEmpty());
    }

    /* Truly malformed YAML triggers a YAML::Exception which must be caught
     * and reported as a parse failure — not a crash. */
    void malformedYaml_returnsError()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        /* The colon with no value followed by a mapping key is a YAML error. */
        const char* bad = ":\n  - bad: [unclosed\n";
        QVERIFY(!p.parse(bad, widgets, name, version));
        QVERIFY(!p.errorString().isEmpty());
    }

    /* ── New widget types: section ────────────────────────────────── */

    /* A section header appears in the widget list with type Section and its
     * own widget ID (issue #43: every widget is addressable). Its children
     * follow immediately. */
    void section_headerAndChildrenFlattened()
    {
        const char* yaml =
            "widgets:\n"
            "  controls:\n"
            "    type: section\n"
            "    label: Controls\n"
            "    widgets:\n"
            "      relay:\n"
            "        type: toggle\n"
            "        label: Relay\n"
            "      fan:\n"
            "        type: toggle\n"
            "        label: Fan\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        /* Output: section header, then two children — 3 entries */
        QCOMPARE(widgets.size(), 3);
        QCOMPARE(widgets[0].type,     WidgetType::Section);
        QCOMPARE(widgets[0].widgetId, uint8_t(0x10));  /* controls < controls.fan < controls.relay */
        QCOMPARE(widgets[0].label,    QStringLiteral("Controls"));
        QCOMPARE(widgets[1].keyPath,  QStringLiteral("controls.relay"));
        QCOMPARE(widgets[1].type,     WidgetType::Toggle);
        QCOMPARE(widgets[2].keyPath,  QStringLiteral("controls.fan"));
        QCOMPARE(widgets[2].type,     WidgetType::Toggle);
    }

    /* A section's key is a segment of its children's ID paths
     * ("group.fan"); the section itself takes a slot under its own key. */
    void section_childrenGetPrefixedIds()
    {
        /* group (0x10), group.fan (0x11), group.relay (0x12) */
        const char* yaml =
            "widgets:\n"
            "  group:\n"
            "    type: section\n"
            "    widgets:\n"
            "      relay:\n"
            "        type: toggle\n"
            "      fan:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        const WidgetDef* fan   = findByKey(widgets, "group.fan");
        const WidgetDef* group = findByKey(widgets, "group");
        const WidgetDef* relay = findByKey(widgets, "group.relay");
        QVERIFY(fan);
        QVERIFY(group);
        QVERIFY(relay);
        QCOMPARE(group->widgetId, uint8_t(0x10));
        QCOMPARE(fan->widgetId,   uint8_t(0x11));
        QCOMPARE(relay->widgetId, uint8_t(0x12));
    }

    /* ── New widget types: separator and label ────────────────────── */

    /* Separator and label are decorations: no value, but still their own
     * widget ID (issue #43 — e.g. SET_PROPERTY(VISIBLE) on a separator). */
    void separator_getsWidgetId()
    {
        const char* yaml =
            "widgets:\n"
            "  divider:\n"
            "    type: separator\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].type,     WidgetType::Separator);
        QCOMPARE(widgets[0].widgetId, uint8_t(0x10));
    }

    void label_getsWidgetId_and_props()
    {
        const char* yaml =
            "widgets:\n"
            "  title:\n"
            "    type: label\n"
            "    text: Hello world\n"
            "    labelStyle: heading\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].type,     WidgetType::Label);
        QCOMPARE(widgets[0].widgetId, uint8_t(0x10));
        QCOMPARE(widgets[0].props[QStringLiteral("text")].toString(), QStringLiteral("Hello world"));
        QCOMPARE(widgets[0].props[QStringLiteral("labelStyle")].toString(), QStringLiteral("heading"));
    }

    /* Decorations take ID slots in sort order like any widget. */
    void decorations_take_id_slots()
    {
        const char* yaml =
            "widgets:\n"
            "  div:\n"
            "    type: separator\n"
            "  lbl:\n"
            "    type: label\n"
            "    text: x\n"
            "  relay:\n"
            "    type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        /* div (0x10) < lbl (0x11) < relay (0x12) */
        QCOMPARE(widgets.size(), 3);
        QCOMPARE(findByKey(widgets, "div")->widgetId, uint8_t(0x10));
        QCOMPARE(findByKey(widgets, "lbl")->widgetId, uint8_t(0x11));
        const WidgetDef* relay = findByKey(widgets, "relay");
        QVERIFY(relay);
        QCOMPARE(relay->widgetId, uint8_t(0x12));
    }

    /* Every widget has an ID: containers and decorations take a slot under
     * their own path, and every container key prefixes its children's. */
    void everyWidget_containersAndDecorationsNumbered()
    {
        const char* yaml =
            "widgets:\n"
            "  div:\n"
            "    type: separator\n"
            "  grp:\n"
            "    type: section\n"
            "    widgets:\n"
            "      r:\n"
            "        type: row\n"
            "        widgets:\n"
            "          relay:\n"
            "            type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        /* div 0x10, grp 0x11, grp.r 0x12, grp.r.relay 0x13 */
        const WidgetDef* div   = findByKey(widgets, "div");
        const WidgetDef* grp   = findByKey(widgets, "grp");
        const WidgetDef* r     = findByKey(widgets, "grp.r");
        const WidgetDef* relay = findByKey(widgets, "grp.r.relay");
        QVERIFY(div && grp && r && relay);
        QCOMPARE(div->widgetId,   uint8_t(0x10));
        QCOMPARE(grp->widgetId,   uint8_t(0x11));
        QCOMPARE(r->widgetId,     uint8_t(0x12));
        QCOMPARE(relay->widgetId, uint8_t(0x13));
    }

    /* Structural paths are local to their parent: a section `advanced` and
     * a toggle `advanced` in section `basic` are distinct paths with
     * distinct IDs. (`basic` must be a namespace, or both would be named
     * `advanced` in the generated firmware API.) */
    void containerNameReusedByLeafInAnotherSection_parses()
    {
        const char* yaml =
            "widgets:\n"
            "  advanced:\n"
            "    type: section\n"
            "    widgets:\n"
            "      x:\n"
            "        type: toggle\n"
            "  basic:\n"
            "    type: section\n"
            "    namespace: true\n"
            "    widgets:\n"
            "      advanced:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        const WidgetDef* section = findByKey(widgets, "advanced");
        const WidgetDef* toggle  = findByKey(widgets, "basic.advanced");
        QVERIFY(section && toggle);
        QVERIFY(section->widgetId != toggle->widgetId);
    }

    /* The 240-slot cap counts containers: a section + 240 leaves overflows. */
    void tooManyWidgets_capCountsContainers()
    {
        QByteArray yaml = "widgets:\n  grp:\n    type: section\n    widgets:\n";
        for (int i = 0; i < 240; ++i) {
            char buf[64];
            snprintf(buf, sizeof(buf), "      w%03d:\n        type: led\n", i);
            yaml += buf;
        }
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QVERIFY(p.errorString().contains(QStringLiteral("241")));
    }

    /* ── Nesting depth cap (issue #24, TODO-036) ─────────────────────
     * The boundary cases (exactly at / one over kMaxWidgetNestingDepth,
     * button-group items, mixed containers) are shared with udisplay-gen in
     * protocol_vectors.json (test_widget_id_golden_fixtures.cpp). These
     * cover what only the client can get wrong: inputs whose recursive
     * walks would exhaust the stack. */

    /* 200 nested rows: shallow enough for YAML::Load (yaml-cpp's scanner
     * gives up at roughly 250), so only the parser's cap stops it. */
    void nesting_farPastMaxDepth_rejectedByDepthCap()
    {
        std::string yaml = "widgets:\n";
        std::string indent = "  ";
        for (int i = 1; i <= 200; ++i) {
            yaml += indent + "l" + std::to_string(i) + ":\n"
                  + indent + "  type: row\n"
                  + indent + "  widgets:\n";
            indent += "    ";
        }
        yaml += indent + "leaf:\n" + indent + "  type: led\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(QByteArray::fromStdString(yaml), widgets, name, version));
        QVERIFY2(p.errorString().startsWith(QStringLiteral(
                     "widgets.l1.l2.l3.l4.l5.l6.l7.l8.l9.l10.l11: nested 11 levels deep")),
                 qPrintable(p.errorString()));
        QVERIFY(widgets.isEmpty());
    }

    /* An alias to an enclosing anchor makes the node graph cyclic: without
     * the cap, every recursive walk over it would never end. */
    void nesting_aliasCycle_rejectedByDepthCap()
    {
        const char* yaml =
            "widgets:\n"
            "  loop: &loop\n"
            "    type: row\n"
            "    widgets:\n"
            "      again: *loop\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QVERIFY2(p.errorString().contains(QStringLiteral("levels deep")),
                 qPrintable(p.errorString()));
    }

    /* ── Mapping keys ───────────────────────────────────────────────── *
     * The shared cases live in protocol_vectors.json (mapping_key_fixtures,
     * test_widget_id_golden_fixtures.cpp). PyYAML can't load a collection
     * key at all (udisplay-gen fails to parse it), so it isn't one. */
    void mappingKeys_collectionKeyRejected()
    {
        const char* yaml =
            "widgets:\n"
            "  ? [a, b]\n"
            "  : {type: led}\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QCOMPARE(p.errorString(), QStringLiteral(
            "line 2, column 5: mapping key is a mapping or sequence; keys must be strings"));
    }

    /* A tampered key long enough to overflow a matcher that recurses per
     * character (libstdc++'s std::regex does) is still just an integer.
     * An explicit `? ` key, since both YAML loaders cap implicit keys at
     * 1024 characters. */
    void mappingKeys_longImplicitKeyRejectedWithoutCrash()
    {
        const std::string key = "1" + std::string(200000, '_');
        const std::string yaml = "? " + key + "\n: x\nwidgets:\n  lamp:\n    type: led\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(QByteArray::fromStdString(yaml), widgets, name, version));
        QVERIFY2(p.errorString().endsWith(QString::fromStdString(key) + QStringLiteral(
                     "' reads as an integer in YAML 1.1, not a string; "
                     "rename it (quoting is not enough)")),
                 qPrintable(p.errorString().left(120)));
    }

    /* Before this check yaml-cpp kept the first of two duplicate keys and
     * udisplay-gen the last, so the two tools showed different widgets. */
    void mappingKeys_duplicateWidgetRejected()
    {
        const char* yaml =
            "widgets:\n"
            "  a:\n"
            "    type: led\n"
            "  a:\n"
            "    type: button\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QCOMPARE(p.errorString(), QStringLiteral("line 4, column 3: duplicate mapping key 'a'"));
    }

    /* ── New widget types: dropdown ───────────────────────────────── */

    void dropdown_items_populated()
    {
        const char* yaml =
            "widgets:\n"
            "  mode:\n"
            "    type: dropdown\n"
            "    label: Mode\n"
            "    items:\n"
            "      sta: Station\n"
            "      ap: Access Point\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        const WidgetDef& w = widgets[0];
        QCOMPARE(w.type,     WidgetType::Dropdown);
        QCOMPARE(w.widgetId, uint8_t(0x10));
        QVariantList items = w.props[QStringLiteral("items")].toList();
        QCOMPARE(items.size(), 2);
        QCOMPARE(items[0].toMap()[QStringLiteral("key")].toString(),   QStringLiteral("sta"));
        QCOMPARE(items[0].toMap()[QStringLiteral("label")].toString(), QStringLiteral("Station"));
        QCOMPARE(items[1].toMap()[QStringLiteral("key")].toString(),   QStringLiteral("ap"));
        QCOMPARE(items[1].toMap()[QStringLiteral("label")].toString(), QStringLiteral("Access Point"));
    }

    /* Dropdown items do NOT get their own widget IDs, and are not flat rows
     * (config-only key/label pairs — see WidgetDef.h). */
    void dropdown_items_have_no_ids()
    {
        /* Only the dropdown itself gets 0x10; items are value-only */
        const char* yaml =
            "widgets:\n"
            "  sel:\n"
            "    type: dropdown\n"
            "    items:\n"
            "      a: A\n"
            "      b: B\n"
            "      c: C\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        /* Only 1 widget (the dropdown), not 4 */
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].widgetId, uint8_t(0x10));
    }

    /* ── New widget types: row and grid ───────────────────────────── */

    void row_children_embedded()
    {
        const char* yaml =
            "widgets:\n"
            "  ctrl_row:\n"
            "    type: row\n"
            "    widgets:\n"
            "      relay:\n"
            "        type: toggle\n"
            "        label: Relay\n"
            "        flex: 1\n"
            "      fan:\n"
            "        type: toggle\n"
            "        label: Fan\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        /* Row + its 2 children are all flat rows now — 3 entries total,
         * children immediately following their container. */
        QCOMPARE(widgets.size(), 3);
        QCOMPARE(widgets[0].type,     WidgetType::Row);
        QCOMPARE(widgets[0].widgetId, uint8_t(0x10));  /* ctrl_row < ctrl_row.fan < ctrl_row.relay */

        const WidgetDef& relay = widgets[1];
        QCOMPARE(relay.keyPath,  QStringLiteral("ctrl_row.relay"));
        QCOMPARE(relay.type,     WidgetType::Toggle);
        QCOMPARE(relay.parentId, 0);
        QCOMPARE(relay.flex,     1);

        const WidgetDef& fan = widgets[2];
        QCOMPARE(fan.keyPath,  QStringLiteral("ctrl_row.fan"));
        QCOMPARE(fan.parentId, 0);
        QCOMPARE(fan.flex,     0);
    }

    void row_flex_invalidValue_warnsAndClampsToOne()
    {
        const char* yaml =
            "widgets:\n"
            "  ctrl_row:\n"
            "    type: row\n"
            "    widgets:\n"
            "      relay:\n"
            "        type: toggle\n"
            "        flex: -3\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[1].flex, 1);
        bool warned = false;
        for (const auto& d : p.diagnostics())
            if (d.field == "flex" && d.severity == YamlParser::Severity::Warning) warned = true;
        QVERIFY(warned);
    }

    void row_align_defaultsToLeft()
    {
        const char* yaml =
            "widgets:\n"
            "  ctrl_row:\n"
            "    type: row\n"
            "    widgets:\n"
            "      relay:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].align, QStringLiteral("left"));
        /* Child didn't declare its own align — always resolves to "left"
         * (its own default), never inherits the container's align. A
         * child's align is independent of its container's; there is no
         * tri-state "unspecified" sentinel. */
        QCOMPARE(widgets[1].align, QStringLiteral("left"));
    }

    void row_align_containerAndChildOverride()
    {
        const char* yaml =
            "widgets:\n"
            "  ctrl_row:\n"
            "    type: row\n"
            "    align: center\n"
            "    widgets:\n"
            "      relay:\n"
            "        type: toggle\n"
            "        align: right\n"
            "      fan:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].align, QStringLiteral("center"));
        QCOMPARE(widgets[1].align, QStringLiteral("right")); /* relay: own override */
        /* fan didn't declare its own align — resolves to "left", NOT the
         * container's "center". A child's align never inherits from its
         * container. */
        QCOMPARE(widgets[2].align, QStringLiteral("left"));
    }

    void row_align_invalidValue_warnsAndDefaultsToLeft()
    {
        const char* yaml =
            "widgets:\n"
            "  ctrl_row:\n"
            "    type: row\n"
            "    align: sideways\n"
            "    widgets:\n"
            "      relay:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].align, QStringLiteral("left"));
        bool warned = false;
        for (const auto& d : p.diagnostics())
            if (d.field == "align" && d.severity == YamlParser::Severity::Warning) warned = true;
        QVERIFY(warned);
    }

    void label_align_parsedAndDefaultsToLeft()
    {
        /* A label's own text alignment is parsed from textAlign: (align: is
         * reserved for row/grid position — see the eefe866 rename). */
        const char* yaml =
            "widgets:\n"
            "  a:\n"
            "    type: label\n"
            "    text: Hi\n"
            "    textAlign: justify\n"
            "  b:\n"
            "    type: label\n"
            "    text: Bye\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("labelAlign")].toString(), QStringLiteral("justify"));
        QCOMPARE(widgets[1].props[QStringLiteral("labelAlign")].toString(), QStringLiteral("left"));
    }

    void label_align_insideRow_doesNotWarnOnJustify()
    {
        /* A label's own text alignment (4-value enum incl. justify) is
         * parsed from textAlign:, a key entirely separate from a row/grid
         * child's position align: (3-value, left/right/center) — so a
         * label using "justify" for its own text as a row child cannot
         * collide with the row-position align validation at all. */
        const char* yaml =
            "widgets:\n"
            "  ctrl_row:\n"
            "    type: row\n"
            "    widgets:\n"
            "      caption:\n"
            "        type: label\n"
            "        text: Hi\n"
            "        textAlign: justify\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[1].props[QStringLiteral("labelAlign")].toString(), QStringLiteral("justify"));
        for (const auto& d : p.diagnostics())
            QVERIFY2(!(d.field == "align" && d.severity == YamlParser::Severity::Warning),
                     "label's own justify textAlign must not warn as an invalid row-align value");
    }

    void row_childrenGetIds_prefixedByContainer()
    {
        /* r (0x10), r.fan (0x11), r.relay (0x12) — the row's key is a
         * segment of its children's paths */
        const char* yaml =
            "widgets:\n"
            "  r:\n"
            "    type: row\n"
            "    widgets:\n"
            "      relay:\n"
            "        type: toggle\n"
            "      fan:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(topLevel(widgets).size(), 1);
        QCOMPARE(widgets[0].widgetId, uint8_t(0x10));
        bool hasFan = false, hasRelay = false;
        for (const auto* child : childrenOf(widgets, 0)) {
            if (child->keyPath == "r.fan")   { QCOMPARE(child->widgetId, uint8_t(0x11)); hasFan = true; }
            if (child->keyPath == "r.relay") { QCOMPARE(child->widgetId, uint8_t(0x12)); hasRelay = true; }
        }
        QVERIFY(hasFan);
        QVERIFY(hasRelay);
    }

    /* ── dpad: container type — items are now ordinary flat rows ─────
     * (this is a behavior change from the pre-flattening design: dpad
     * items used to be id/label/position-only markers with no real type
     * parsing; they now go through the same full parse as any other
     * widget, since every real dpad item already carries an explicit
     * `type:` in YAML — e.g. `type: button`). ────────────────────── */

    void dpad_itemsAreFlatRowsWithPositionInProps()
    {
        const char* yaml =
            "widgets:\n"
            "  dir_pad:\n"
            "    type: dpad\n"
            "    widgets:\n"
            "      up_btn:\n"
            "        type: button\n"
            "        label: Up\n"
            "        position: top\n"
            "      down_btn:\n"
            "        type: button\n"
            "        label: Down\n"
            "        position: bottom\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(topLevel(widgets).size(), 1);
        QCOMPARE(widgets[0].type,     WidgetType::Dpad);
        QCOMPARE(widgets[0].widgetId, uint8_t(0x10));  /* dir_pad < dir_pad.down_btn < dir_pad.up_btn */

        QList<const WidgetDef*> items = childrenOf(widgets, 0);
        QCOMPARE(items.size(), 2);

        const WidgetDef* up = items[0];
        QCOMPARE(up->keyPath, QStringLiteral("dir_pad.up_btn"));
        QCOMPARE(up->type,    WidgetType::Button);
        QCOMPARE(up->label,   QStringLiteral("Up"));
        QCOMPARE(up->props[QStringLiteral("position")].toString(), QStringLiteral("top"));

        const WidgetDef* down = items[1];
        QCOMPARE(down->keyPath, QStringLiteral("dir_pad.down_btn"));
        QCOMPARE(down->label,   QStringLiteral("Down"));
        QCOMPARE(down->props[QStringLiteral("position")].toString(), QStringLiteral("bottom"));
    }

    void dpad_itemsGetIds_prefixedByContainer()
    {
        /* d (0x10), d.down_btn (0x11), d.up_btn (0x12) — the dpad's key is
         * a segment of its items' paths, like every container's (and like
         * button-group items). See tests/protocol_vectors.json's
         * "nesting_and_dpad" golden fixture for the cross-checked version
         * of this same rule. */
        const char* yaml =
            "widgets:\n"
            "  d:\n"
            "    type: dpad\n"
            "    widgets:\n"
            "      up_btn:\n"
            "        type: button\n"
            "        position: top\n"
            "      down_btn:\n"
            "        type: button\n"
            "        position: bottom\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(topLevel(widgets).size(), 1);
        bool hasUp = false, hasDown = false;
        for (const auto* item : childrenOf(widgets, 0)) {
            if (item->keyPath == "d.up_btn")   { QCOMPARE(item->widgetId, uint8_t(0x12)); hasUp = true; }
            if (item->keyPath == "d.down_btn") { QCOMPARE(item->widgetId, uint8_t(0x11)); hasDown = true; }
        }
        QVERIFY(hasUp);
        QVERIFY(hasDown);
    }

    void buttonGroupLayout_dpad_noLongerValid_failsParse()
    {
        /* layout: dpad no longer exists on button-group — it's the separate
         * `dpad` container type now (see the dpad-split design doc). */
        const char* yaml =
            "widgets:\n"
            "  bg:\n"
            "    type: button-group\n"
            "    layout: dpad\n"
            "    items:\n"
            "      a:\n"
            "        label: A\n"
            "      b:\n"
            "        label: B\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        bool hasError = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("layout") &&
                d.severity == YamlParser::Severity::Error) hasError = true;
        QVERIFY(hasError);
    }

    void grid_columns_and_children()
    {
        const char* yaml =
            "widgets:\n"
            "  g:\n"
            "    type: grid\n"
            "    columns: 3\n"
            "    widgets:\n"
            "      a:\n"
            "        type: toggle\n"
            "      b:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(topLevel(widgets).size(), 1);
        QCOMPARE(widgets[0].type, WidgetType::Grid);
        QCOMPARE(widgets[0].props[QStringLiteral("columns")].toInt(), 3);
        QCOMPARE(childrenOf(widgets, 0).size(), 2);
    }

    /* Row nested inside row: outer row → inner row → leaf widgets.
     * Regression test for buildWidget missing Row/Grid case — nested rows
     * parsed with empty children (invisible in QML). */
    void row_inside_row_children_parsed()
    {
        const char* yaml =
            "widgets:\n"
            "  outer:\n"
            "    type: row\n"
            "    widgets:\n"
            "      inner:\n"
            "        type: row\n"
            "        widgets:\n"
            "          relay:\n"
            "            type: toggle\n"
            "            label: Relay\n"
            "            flex: 1\n"
            "      right:\n"
            "        type: display\n"
            "        label: Val\n"
            "        flex: 1\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));

        QCOMPARE(topLevel(widgets).size(), 1);
        QCOMPARE(widgets[0].type, WidgetType::Row);
        QList<const WidgetDef*> outerChildren = childrenOf(widgets, 0);
        QCOMPARE(outerChildren.size(), 2);

        /* inner row — first child (YAML document order) */
        const WidgetDef* inner = outerChildren[0];
        QCOMPARE(inner->type, WidgetType::Row);
        int innerRow = findRowByKey(widgets, "outer.inner");
        QVERIFY(innerRow >= 0);
        QList<const WidgetDef*> innerChildren = childrenOf(widgets, innerRow);
        QCOMPARE(innerChildren.size(), 1);
        QCOMPARE(innerChildren[0]->type, WidgetType::Toggle);
        QCOMPARE(innerChildren[0]->flex, 1);

        /* right display — second child */
        const WidgetDef* right = outerChildren[1];
        QCOMPARE(right->type, WidgetType::Display);
        QCOMPARE(right->flex, 1);
    }

    /* Row nested inside grid (cross-type, depth-2). */
    void row_inside_grid_children_parsed()
    {
        const char* yaml =
            "widgets:\n"
            "  g:\n"
            "    type: grid\n"
            "    columns: 2\n"
            "    widgets:\n"
            "      inner_row:\n"
            "        type: row\n"
            "        widgets:\n"
            "          led1:\n"
            "            type: led\n"
            "            label: A\n"
            "      other:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));

        QCOMPARE(topLevel(widgets).size(), 1);
        QCOMPARE(widgets[0].type, WidgetType::Grid);
        QCOMPARE(widgets[0].props[QStringLiteral("columns")].toInt(), 2);
        QList<const WidgetDef*> gridChildren = childrenOf(widgets, 0);
        QCOMPARE(gridChildren.size(), 2);

        const WidgetDef* innerRow = gridChildren[0];
        QCOMPARE(innerRow->type, WidgetType::Row);
        int innerRowIdx = findRowByKey(widgets, "g.inner_row");
        QVERIFY(innerRowIdx >= 0);
        QList<const WidgetDef*> innerChildren = childrenOf(widgets, innerRowIdx);
        QCOMPARE(innerChildren.size(), 1);
        QCOMPARE(innerChildren[0]->type, WidgetType::Led);
    }

    /* ── capabilities (v5+) ───────────────────────────────────────── */

    void capabilities_parsed()
    {
        const char* yaml =
            "device:\n"
            "  name: testdev\n"
            "  capabilities:\n"
            "    - ble\n"
            "    - wifi\n"
            "widgets:\n"
            "  a:\n"
            "    type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QStringList caps;
        QVERIFY(p.parse(yaml, widgets, name, version, caps));
        QCOMPARE(caps.size(), 2);
        QVERIFY(caps.contains(QStringLiteral("ble")));
        QVERIFY(caps.contains(QStringLiteral("wifi")));
    }

    /* capabilities absent → empty list (device connects without being gated) */
    void capabilities_absent_yields_empty_list()
    {
        const char* yaml =
            "device:\n"
            "  name: testdev\n"
            "widgets:\n"
            "  a:\n"
            "    type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QStringList caps;
        QVERIFY(p.parse(yaml, widgets, name, version, caps));
        QVERIFY(caps.isEmpty());
    }

    /* capabilities present → non-empty list (DeviceController will gate this) */
    void capabilities_present_returns_strings()
    {
        const char* yaml =
            "device:\n"
            "  name: testdev\n"
            "  capabilities:\n"
            "    - some_future_cap\n"
            "widgets:\n"
            "  a:\n"
            "    type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QStringList caps;
        QVERIFY(p.parse(yaml, widgets, name, version, caps));
        QCOMPARE(caps.size(), 1);
        QCOMPARE(caps.at(0), QStringLiteral("some_future_cap"));
    }

    /* ── Collapsible sections ─────────────────────────────────────── */

    void section_collapsible_parsed()
    {
        const char* yaml =
            "widgets:\n"
            "  controls:\n"
            "    type: section\n"
            "    label: Controls\n"
            "    collapsible: true\n"
            "    widgets:\n"
            "      relay:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(widgets[0].props[QStringLiteral("collapsible")].toBool());
    }

    void section_children_get_parentId()
    {
        const char* yaml =
            "widgets:\n"
            "  controls:\n"
            "    type: section\n"
            "    label: Controls\n"
            "    collapsible: true\n"
            "    widgets:\n"
            "      relay:\n"
            "        type: toggle\n"
            "      fan:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        /* widgets[0] = section header at row 0, top-level */
        QCOMPARE(widgets[0].parentId, -1);
        /* widgets[1] and [2] are children — parentId points back to row 0 */
        QCOMPARE(widgets[1].parentId, 0);
        QCOMPARE(widgets[2].parentId, 0);
    }

    void section_nonCollapsible_childrenStillGetParentId()
    {
        /* Unlike the pre-flattening sectionOwnerRow field (only ever
         * assigned for COLLAPSIBLE sections' children), parentId reflects
         * true structural nesting unconditionally — a non-collapsible
         * section's children still point back to it. WidgetModel's
         * VisibleRole walk simply never triggers hiding through a
         * non-collapsible ancestor, so this carries no behavior risk. */
        const char* yaml =
            "widgets:\n"
            "  info:\n"
            "    type: section\n"
            "    label: Info\n"
            "    widgets:\n"
            "      relay:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("collapsible")].toBool(), false);
        QCOMPARE(widgets[1].parentId, 0);
    }

    /* ── LED color property ────────────────────────────────────────── */

    void led_colorParsed()
    {
        const char* yaml =
            "widgets:\n"
            "  status:\n"
            "    type: led\n"
            "    label: Status\n"
            "    color: '#ff0000'\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].type, WidgetType::Led);
        QCOMPARE(widgets[0].props[QStringLiteral("color")].toString(), QStringLiteral("#ff0000"));
    }

    void led_colorDefault()
    {
        const char* yaml =
            "widgets:\n"
            "  status:\n"
            "    type: led\n"
            "    label: Status\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].props[QStringLiteral("color")].toString(), QStringLiteral("#00d4aa"));
    }

    /* ── rgbled widget type ────────────────────────────────────────── */

    void rgbled_typeRecognized()
    {
        const char* yaml =
            "widgets:\n"
            "  rgb:\n"
            "    type: rgbled\n"
            "    label: RGB Status\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].type,     WidgetType::RgbLed);
        QCOMPARE(widgets[0].widgetId, uint8_t(0x10));
        QCOMPARE(widgets[0].label,    QStringLiteral("RGB Status"));
    }

    /* ── Global stylesheet ───────────────────────────────────────── */

    void style_absent_yields_default_token()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QStringList caps;
        QMap<QString, StyleToken> styles;
        QVERIFY(p.parse(YAML_V1, widgets, name, version, caps, styles));
        QVERIFY(styles.contains(QStringLiteral("default")));
        QCOMPARE(styles[QStringLiteral("default")].accent, QStringLiteral("#00d4aa"));
    }

    void style_default_overrides_cpp_defaults()
    {
        const char* yaml =
            "device:\n"
            "  name: t\n"
            "style:\n"
            "  default:\n"
            "    accent: '#ff0000'\n"
            "widgets:\n"
            "  a:\n"
            "    type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QStringList caps;
        QMap<QString, StyleToken> styles;
        QVERIFY(p.parse(yaml, widgets, name, version, caps, styles));
        QCOMPARE(styles[QStringLiteral("default")].accent, QStringLiteral("#ff0000"));
        /* unset tokens still have C++ default */
        QCOMPARE(styles[QStringLiteral("default")].background, QStringLiteral("#0d0d1a"));
    }

    void style_named_theme_inherits_from_default()
    {
        const char* yaml =
            "device:\n"
            "  name: t\n"
            "style:\n"
            "  default:\n"
            "    accent: '#ff0000'\n"
            "  dark:\n"
            "    background: '#000000'\n"
            "widgets:\n"
            "  a:\n"
            "    type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QStringList caps;
        QMap<QString, StyleToken> styles;
        QVERIFY(p.parse(yaml, widgets, name, version, caps, styles));
        QVERIFY(styles.contains(QStringLiteral("dark")));
        /* dark inherits accent from default */
        QCOMPARE(styles[QStringLiteral("dark")].accent, QStringLiteral("#ff0000"));
        /* dark overrides background */
        QCOMPARE(styles[QStringLiteral("dark")].background, QStringLiteral("#000000"));
    }

    void style_invalid_color_ignored()
    {
        const char* yaml =
            "device:\n"
            "  name: t\n"
            "style:\n"
            "  default:\n"
            "    accent: 'notacolor'\n"
            "widgets:\n"
            "  a:\n"
            "    type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QStringList caps;
        QMap<QString, StyleToken> styles;
        QVERIFY(p.parse(yaml, widgets, name, version, caps, styles));
        /* invalid color string must not overwrite C++ default */
        QCOMPARE(styles[QStringLiteral("default")].accent, QStringLiteral("#00d4aa"));
    }

    void style_all_16_tokens_parsed()
    {
        const char* yaml =
            "device:\n"
            "  name: t\n"
            "style:\n"
            "  default:\n"
            "    background: '#111111'\n"
            "    surface: '#222222'\n"
            "    text: '#333333'\n"
            "    text_muted: '#444444'\n"
            "    text_heading: '#555555'\n"
            "    border: '#666666'\n"
            "    line: '#777777'\n"
            "    accent: '#888888'\n"
            "    button: '#999999'\n"
            "    button_text: '#aaaaaa'\n"
            "    led_on: '#bbbbbb'\n"
            "    led_off: 'transparent'\n"
            "    led_border: '#cccccc'\n"
            "    success: '#dddddd'\n"
            "    warning: '#eeeeee'\n"
            "    error: '#ffffff'\n"
            "widgets:\n"
            "  a:\n"
            "    type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QStringList caps;
        QMap<QString, StyleToken> styles;
        QVERIFY(p.parse(yaml, widgets, name, version, caps, styles));
        const StyleToken& t = styles[QStringLiteral("default")];
        QCOMPARE(t.background,   QStringLiteral("#111111"));
        QCOMPARE(t.surface,      QStringLiteral("#222222"));
        QCOMPARE(t.text,         QStringLiteral("#333333"));
        QCOMPARE(t.text_muted,   QStringLiteral("#444444"));
        QCOMPARE(t.text_heading, QStringLiteral("#555555"));
        QCOMPARE(t.border,       QStringLiteral("#666666"));
        QCOMPARE(t.line,         QStringLiteral("#777777"));
        QCOMPARE(t.accent,       QStringLiteral("#888888"));
        QCOMPARE(t.button,       QStringLiteral("#999999"));
        QCOMPARE(t.button_text,  QStringLiteral("#aaaaaa"));
        QCOMPARE(t.led_on,       QStringLiteral("#bbbbbb"));
        QCOMPARE(t.led_off,      QStringLiteral("transparent"));
        QCOMPARE(t.led_border,   QStringLiteral("#cccccc"));
        QCOMPARE(t.success,      QStringLiteral("#dddddd"));
        QCOMPARE(t.warning,      QStringLiteral("#eeeeee"));
        QCOMPARE(t.error,        QStringLiteral("#ffffff"));
    }

    void button_color_ignored_in_yaml()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    label: Test\n"
            "    color: '#ff0000'\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(!widgets[0].props.contains(QStringLiteral("color")));
    }

    /* ── debug_state: design-mode preview values ─────────────────────── */

    void debugState_display_double()
    {
        const char* yaml =
            "widgets:\n"
            "  temp:\n"
            "    type: display\n"
            "    debug_state: 23.4\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].debugValue, QVariant(23.4));
    }

    void debugState_led_bool()
    {
        const char* yaml =
            "widgets:\n"
            "  pump:\n"
            "    type: led\n"
            "    debug_state: true\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].debugValue, QVariant(true));
    }

    void debugState_toggle_bool()
    {
        const char* yaml =
            "widgets:\n"
            "  relay:\n"
            "    type: toggle\n"
            "    debug_state: false\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].debugValue, QVariant(false));
    }

    void debugState_slider_double()
    {
        const char* yaml =
            "widgets:\n"
            "  rate:\n"
            "    type: slider\n"
            "    min: 10\n"
            "    max: 80\n"
            "    debug_state: 42.0\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].debugValue, QVariant(42.0));
    }

    void debugState_text_string()
    {
        const char* yaml =
            "widgets:\n"
            "  ssid:\n"
            "    type: text\n"
            "    debug_state: hello\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].debugValue, QVariant(QStringLiteral("hello")));
    }

    void debugState_dropdown_string()
    {
        const char* yaml =
            "widgets:\n"
            "  mode:\n"
            "    type: dropdown\n"
            "    items:\n"
            "      auto: Automatic\n"
            "      manual: Manual\n"
            "    debug_state: manual\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].debugValue, QVariant(QStringLiteral("manual")));
    }

    void debugState_rgbled_int()
    {
        const char* yaml =
            "widgets:\n"
            "  rgb:\n"
            "    type: rgbled\n"
            "    debug_state: 16711680\n";  /* 0xFF0000 */
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].debugValue, QVariant(16711680));
    }

    void debugState_buttonChild_bool()
    {
        const char* yaml =
            "widgets:\n"
            "  fire:\n"
            "    type: button\n"
            "    label: Fire\n"
            "    widgets:\n"
            "      arm:\n"
            "        type: led\n"
            "        label: Arm\n"
            "        debug_state: true\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(topLevel(widgets).size(), 1);
        QList<const WidgetDef*> children = childrenOf(widgets, 0);
        QCOMPARE(children.size(), 1);
        QCOMPARE(children[0]->debugValue, QVariant(true));
    }

    void debugState_absent_isNull()
    {
        const char* yaml =
            "widgets:\n"
            "  temp:\n"
            "    type: display\n"
            "    label: Temperature\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QVERIFY(widgets[0].debugValue.isNull());
    }

    /* ── text.mode normalization ─────────────────────────────────────────── */

    /* Schema enum value "ro" must be normalized to "readonly" at parse time.
     * QML TextWidget.qml checks for "readonly" and "rw" — "ro" left as-is
     * would make both display layers invisible. */
    void text_mode_ro_normalizedToReadonly()
    {
        const char* yaml =
            "widgets:\n"
            "  ssid:\n"
            "    type: text\n"
            "    label: SSID\n"
            "    mode: ro\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].props[QStringLiteral("mode")].toString(),        QStringLiteral("readonly"));
        QCOMPARE(widgets[0].props[QStringLiteral("defaultMode")].toString(), QStringLiteral("readonly"));
    }

    /* "rw" must pass through unchanged. */
    void text_mode_rw_unchanged()
    {
        const char* yaml =
            "widgets:\n"
            "  ssid:\n"
            "    type: text\n"
            "    label: SSID\n"
            "    mode: rw\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].props[QStringLiteral("mode")].toString(), QStringLiteral("rw"));
    }

    /* Absent mode: defaults to "readonly". */
    void text_mode_absent_defaultsToReadonly()
    {
        const char* yaml =
            "widgets:\n"
            "  ssid:\n"
            "    type: text\n"
            "    label: SSID\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].props[QStringLiteral("mode")].toString(), QStringLiteral("readonly"));
    }

    /* ── Strict validation: fatal errors (parse fails) ───────────────── */

    void unknownType_topLevel_fails()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        const char* yaml =
            "widgets:\n"
            "  a:\n"
            "    type: frobnitz\n";
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QVERIFY(!p.errorString().isEmpty());
        QVERIFY(!p.diagnostics().isEmpty());
        QCOMPARE(p.diagnostics()[0].severity, YamlParser::Severity::Error);
        QCOMPARE(p.diagnostics()[0].field, QStringLiteral("type"));
    }

    void unknownType_inRowContainer_fails()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        const char* yaml =
            "widgets:\n"
            "  r:\n"
            "    type: row\n"
            "    widgets:\n"
            "      x:\n"
            "        type: nosuchtype\n";
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QVERIFY(!p.errorString().isEmpty());
    }

    /* ── Strict validation: warnings (parse succeeds) ────────────────── */

    void buttonShape_invalid_failsParse()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    shape: oval\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QVERIFY(!p.errorString().isEmpty());
        QVERIFY(!p.diagnostics().isEmpty());
        QCOMPARE(p.diagnostics()[0].severity, YamlParser::Severity::Error);
        QCOMPARE(p.diagnostics()[0].field,    QStringLiteral("shape"));
    }

    void buttonGroupLayout_invalid_failsParse()
    {
        const char* yaml =
            "widgets:\n"
            "  bg:\n"
            "    type: button-group\n"
            "    layout: circular\n"
            "    items:\n"
            "      a:\n"
            "        label: A\n"
            "      b:\n"
            "        label: B\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QVERIFY(!p.errorString().isEmpty());
        bool hasError = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("layout") &&
                d.severity == YamlParser::Severity::Error) hasError = true;
        QVERIFY(hasError);
    }

    void textMode_invalid_failsParse()
    {
        const char* yaml =
            "widgets:\n"
            "  f:\n"
            "    type: text\n"
            "    mode: readwrite\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QVERIFY(!p.errorString().isEmpty());
        bool hasError = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("mode") &&
                d.severity == YamlParser::Severity::Error) hasError = true;
        QVERIFY(hasError);
    }

    void displayStyle_invalid_failsParse()
    {
        const char* yaml =
            "widgets:\n"
            "  d:\n"
            "    type: display\n"
            "    displayStyle: hero\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QVERIFY(!p.errorString().isEmpty());
        bool hasError = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("displayStyle") &&
                d.severity == YamlParser::Severity::Error) hasError = true;
        QVERIFY(hasError);
    }

    void labelStyle_invalid_failsParse()
    {
        const char* yaml =
            "widgets:\n"
            "  lbl:\n"
            "    type: label\n"
            "    text: Hello\n"
            "    labelStyle: giant\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QVERIFY(!p.errorString().isEmpty());
        bool hasError = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("labelStyle") &&
                d.severity == YamlParser::Severity::Error) hasError = true;
        QVERIFY(hasError);
    }

    /* ── style: (stylesheet reference), separate from displayStyle/labelStyle ── */

    void oldStyleKey_onDisplay_hitsUnknownStylesheetDiagnostic()
    {
        /* The OLD variant-selector key ("style") is now a DIFFERENT property
         * (stylesheet reference) on display widgets — see
         * docs/designs/unify-widget-style-handling.md. A migrated author who
         * forgot to rename to displayStyle: gets a clear diagnostic (unknown
         * stylesheet name), not a silently-wrong variant. */
        const char* yaml =
            "widgets:\n"
            "  d:\n"
            "    type: display\n"
            "    style: large\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        bool hasError = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("style") &&
                d.severity == YamlParser::Severity::Error) hasError = true;
        QVERIFY(hasError);
    }

    void style_unknownStylesheetName_failsParse()
    {
        const char* yaml =
            "widgets:\n"
            "  d:\n"
            "    type: display\n"
            "    style: alarm\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        bool hasError = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("style") &&
                d.severity == YamlParser::Severity::Error) hasError = true;
        QVERIFY(hasError);
    }

    /* The unknown-stylesheet-name post-pass (YamlParser::parse(), after
     * stylesOut and the full flat list both exist) is a single shared
     * check applied to every widget's props["style"] regardless of type —
     * but row/grid/dpad/button only gained style: acceptance in the
     * container-style-cascading feature, and the test above only exercises
     * the pre-existing `display` type. Exercise the combination directly. */
    void style_unknownStylesheetName_onNewlyAcceptingTypes_failsParse()
    {
        const char* cases[][2] = {
            { "row",   "    widgets:\n      a:\n        type: toggle\n" },
            { "grid",  "    columns: 1\n    widgets:\n      a:\n        type: toggle\n" },
            { "dpad",  "    widgets:\n      u:\n        type: button\n        position: top\n" },
            { "button", "" },
        };
        for (const auto& c : cases) {
            const QString yamlStr = QStringLiteral(
                "widgets:\n"
                "  w:\n"
                "    type: %1\n"
                "    style: nope\n%2").arg(QString::fromLatin1(c[0]), QString::fromLatin1(c[1]));
            YamlParser p;
            QList<WidgetDef> widgets;
            QString name, version;
            QVERIFY2(!p.parse(yamlStr.toUtf8(), widgets, name, version), c[0]);
            bool hasError = false;
            for (const auto& d : p.diagnostics())
                if (d.field == QStringLiteral("style") &&
                    d.severity == YamlParser::Severity::Error) hasError = true;
            QVERIFY2(hasError, c[0]);
        }
    }

    void style_knownStylesheetName_parsesOk()
    {
        const char* yaml =
            "style:\n"
            "  alarm:\n"
            "    accent: '#ff0000'\n"
            "widgets:\n"
            "  d:\n"
            "    type: display\n"
            "    style: alarm\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("style")].toString(), QStringLiteral("alarm"));
    }

    /* `button` was the last rejected type — same "transparent frame, no
     * cascade consumer" shape as row/grid/dpad, lifted for the same reason
     * (docs/designs/container-style-cascading.md, Revision). This is the
     * PR22 reviewer's own example: a button's style: cascades to its face
     * children (`effectiveStyleFor_buttonFaceChild_inheritsButtonStyle` in
     * test_device_controller.cpp covers the resolution itself). */
    void style_onButton_accepted()
    {
        const QString yamlStr = QStringLiteral(
            "style:\n"
            "  alarm:\n"
            "    accent: '#ff0000'\n"
            "widgets:\n"
            "  c:\n"
            "    type: button\n"
            "    style: alarm\n");
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yamlStr.toUtf8(), widgets, name, version));
        const WidgetDef* c = findByKey(widgets, "c");
        QVERIFY(c);
        QCOMPARE(c->props[QStringLiteral("style")].toString(), QStringLiteral("alarm"));
    }

    /* Button-group items are hand-built (no `type:` key), so they need
     * their own parseStyleProp() call site (YamlParser.cpp's ButtonGroup
     * case) — this is the client-parser half of what
     * `effectiveStyleFor_buttonGroupItem_explicitOverridesGroup_
     * siblingInherits` (test_device_controller.cpp) exercises for
     * resolution. */
    void style_onButtonGroupItem_accepted()
    {
        const QString yamlStr = QStringLiteral(
            "style:\n"
            "  alarm:\n"
            "    accent: '#ff0000'\n"
            "widgets:\n"
            "  grp:\n"
            "    type: button-group\n"
            "    items:\n"
            "      a:\n"
            "        label: A\n"
            "        style: alarm\n"
            "      b:\n"
            "        label: B\n");
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yamlStr.toUtf8(), widgets, name, version));
        const WidgetDef* a = findByKey(widgets, "grp.a");
        QVERIFY(a);
        QCOMPARE(a->props[QStringLiteral("style")].toString(), QStringLiteral("alarm"));
        /* Item "b" has no style: — props shouldn't even contain the key
         * (matches every other unstyled widget's parseStyleProp() no-op). */
        const WidgetDef* b = findByKey(widgets, "grp.b");
        QVERIFY(b);
        QVERIFY(!b->props.contains(QStringLiteral("style")));
    }

    /* Negative-path counterpart to style_onButtonGroupItem_accepted — the
     * Python/schema side already had this
     * (test_style_on_button_group_item_unknown_stylesheet_rejected), but the
     * C++ side didn't, unlike row/grid/dpad/button which got explicit
     * negative tests on both. Caught by the pre-landing testing specialist
     * during /ship. */
    void style_onButtonGroupItem_unknownName_rejected()
    {
        const QString yamlStr = QStringLiteral(
            "widgets:\n"
            "  grp:\n"
            "    type: button-group\n"
            "    items:\n"
            "      a:\n"
            "        label: A\n"
            "        style: nope\n"
            "      b:\n"
            "        label: B\n");
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yamlStr.toUtf8(), widgets, name, version));
        bool hasError = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("style") &&
                d.severity == YamlParser::Severity::Error) hasError = true;
        QVERIFY(hasError);
    }

    /* Two DIFFERENT buttons each with a same-named face child — a valid,
     * non-colliding pattern (widget identity is compound-path-based:
     * "btn_a.icon" != "btn_b.icon", per widget_ids.py/YamlParser.cpp's
     * collectPathsRecursive()) that must keep parsing cleanly now that
     * button face children are visible to more of the pipeline. Client-side
     * counterpart to test_validate.py's equivalent udisplay-gen check. */
    void style_twoButtonsSameFaceChildName_accepted()
    {
        const QString yamlStr = QStringLiteral(
            "widgets:\n"
            "  btn_a:\n"
            "    type: button\n"
            "    widgets:\n"
            "      icon:\n"
            "        type: label\n"
            "        text: A\n"
            "  btn_b:\n"
            "    type: button\n"
            "    widgets:\n"
            "      icon:\n"
            "        type: label\n"
            "        text: B\n");
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yamlStr.toUtf8(), widgets, name, version));
        QVERIFY(findByKey(widgets, "btn_a.icon"));
        QVERIFY(findByKey(widgets, "btn_b.icon"));
    }

    /* row/grid/dpad accept style: as a cascade root now
     * (docs/designs/container-style-cascading.md) — the client parser side
     * of the restriction lift; cascading resolution itself is
     * DeviceController::effectiveStyleFor()'s job, covered in
     * test_device_controller.cpp. */
    void style_onRowGridDpad_accepted()
    {
        for (const char* type : { "row", "grid", "dpad" }) {
            QString widgetYaml = QStringLiteral(
                "    type: %1\n"
                "    style: alarm\n").arg(QString::fromLatin1(type));
            if (qstrcmp(type, "grid") == 0)
                widgetYaml += QStringLiteral("    columns: 1\n");
            widgetYaml += (qstrcmp(type, "dpad") == 0)
                ? QStringLiteral(
                      "    widgets:\n"
                      "      up:\n"
                      "        type: button\n"
                      "        position: top\n")
                : QStringLiteral(
                      "    widgets:\n"
                      "      lbl:\n"
                      "        type: label\n"
                      "        text: hi\n");

            const QString yamlStr = QStringLiteral(
                "style:\n"
                "  alarm:\n"
                "    accent: '#ff0000'\n"
                "widgets:\n"
                "  c:\n") + widgetYaml;
            YamlParser p;
            QList<WidgetDef> widgets;
            QString name, version;
            QVERIFY2(p.parse(yamlStr.toUtf8(), widgets, name, version), type);
            const WidgetDef* c = findByKey(widgets, "c");
            QVERIFY2(c, type);
            QCOMPARE(c->props[QStringLiteral("style")].toString(), QStringLiteral("alarm"));
        }
    }

    void style_onSectionAndButtonGroup_accepted()
    {
        const char* yaml =
            "style:\n"
            "  alarm:\n"
            "    accent: '#ff0000'\n"
            "widgets:\n"
            "  sec:\n"
            "    type: section\n"
            "    style: alarm\n"
            "    widgets:\n"
            "      lbl:\n"
            "        type: label\n"
            "        text: hi\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        const WidgetDef* sec = findByKey(widgets, "sec");
        QVERIFY(sec);
        QCOMPARE(sec->props[QStringLiteral("style")].toString(), QStringLiteral("alarm"));
    }

    void sliderStep_zero_warns()
    {
        const char* yaml =
            "widgets:\n"
            "  s:\n"
            "    type: slider\n"
            "    min: 0\n"
            "    max: 100\n"
            "    step: 0\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("step")].toDouble(), 1.0);
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("step")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    void sliderStep_negative_warns()
    {
        const char* yaml =
            "widgets:\n"
            "  s:\n"
            "    type: slider\n"
            "    min: 0\n"
            "    max: 100\n"
            "    step: -5\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("step")].toDouble(), 1.0);
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("step")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    void sliderMaxBelowMin_warns()
    {
        const char* yaml =
            "widgets:\n"
            "  s:\n"
            "    type: slider\n"
            "    min: 100\n"
            "    max: 10\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("max")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    void textMaxlength_zero_warns()
    {
        const char* yaml =
            "widgets:\n"
            "  f:\n"
            "    type: text\n"
            "    maxlength: 0\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("maxlength")].toInt(), 1);
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("maxlength")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    void textMaxlength_tooLarge_warns()
    {
        const char* yaml =
            "widgets:\n"
            "  f:\n"
            "    type: text\n"
            "    maxlength: 999\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("maxlength")].toInt(), 255);
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("maxlength")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    void ledColor_invalid_warns()
    {
        const char* yaml =
            "widgets:\n"
            "  led:\n"
            "    type: led\n"
            "    color: 'red'\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("color")].toString(), QStringLiteral("#00d4aa"));
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("color")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    void ledColor_fourCharHex_warns()
    {
        /* #rgb (4-char) is valid for style tokens but not for LED color. */
        const char* yaml =
            "widgets:\n"
            "  led:\n"
            "    type: led\n"
            "    color: '#f00'\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("color")].toString(), QStringLiteral("#00d4aa"));
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("color")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    void buttonGroup_oneItem_warns()
    {
        const char* yaml =
            "widgets:\n"
            "  bg:\n"
            "    type: button-group\n"
            "    items:\n"
            "      a:\n"
            "        label: A\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("items")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    void button_twoChildren_noWarning()
    {
        /* Multiple button children are now valid — no "at most 1" warning. */
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      a:\n"
            "        type: led\n"
            "      b:\n"
            "        type: led\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(p.diagnostics().isEmpty());
        QCOMPARE(childrenOf(widgets, 0).size(), 2);
    }

    void gridColumns_one_acceptedAsColumnLayout()
    {
        /* columns: 1 is a deliberately supported degenerate case (single-
         * column "ColumnWidget" via grid) — GridWidget.qml's `props.columns
         * || 2` fallback only guards falsy values (0/null), so 1 flows
         * through unchanged and renders correctly. No warning expected. */
        const char* yaml =
            "widgets:\n"
            "  g:\n"
            "    type: grid\n"
            "    columns: 1\n"
            "    widgets:\n"
            "      a:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("columns")].toInt(), 1);
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("columns")) hasWarning = true;
        QVERIFY(!hasWarning);
    }

    void gridColumns_negative_warnsAndClampsToOne()
    {
        /* Adversarial-review finding: GridWidget.qml's `props.columns || 2`
         * only guards falsy values (0/null) — a negative value would flow
         * straight through to GridLayout.columns and negative-modulo array
         * indexing in the per-column flex-ratio math. The parser must
         * clamp, not just warn, so QML never sees an invalid value. */
        const char* yaml =
            "widgets:\n"
            "  g:\n"
            "    type: grid\n"
            "    columns: -3\n"
            "    widgets:\n"
            "      a:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("columns")].toInt(), 1);
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("columns")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    void debugState_wrongType_display_warns()
    {
        /* debug_state: "notanumber" on a display widget → Warning, not crash. */
        const char* yaml =
            "widgets:\n"
            "  d:\n"
            "    type: display\n"
            "    debug_state: notanumber\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(widgets[0].debugValue.isNull());
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("debug_state")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    void debugState_wrongType_led_warns()
    {
        const char* yaml =
            "widgets:\n"
            "  l:\n"
            "    type: led\n"
            "    debug_state: notabool\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(widgets[0].debugValue.isNull());
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("debug_state")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    void debugState_wrongType_toggle_warns()
    {
        const char* yaml =
            "widgets:\n"
            "  t:\n"
            "    type: toggle\n"
            "    debug_state: '42'\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(widgets[0].debugValue.isNull());
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("debug_state")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    /* ── State isolation ──────────────────────────────────────────────── */

    void diagnostics_clearedBetweenParses()
    {
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;

        /* First parse: triggers a warning (LED with invalid color). */
        const char* warnYaml =
            "widgets:\n"
            "  led:\n"
            "    type: led\n"
            "    color: not_a_hex_color\n";
        QVERIFY(p.parse(warnYaml, widgets, name, version));
        QVERIFY(!p.diagnostics().isEmpty());

        /* Second parse: clean YAML — diagnostics must be cleared. */
        QVERIFY(p.parse(YAML_V1, widgets, name, version));
        QVERIFY(p.diagnostics().isEmpty());
    }

    /* ── Valid inputs produce no warnings ────────────────────────────── */

    void buttonShape_valid_noWarnings()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    shape: circle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("shape")].toString(), QStringLiteral("circle"));
        QVERIFY(p.diagnostics().isEmpty());
    }

    void ledColor_valid_noWarnings()
    {
        const char* yaml =
            "widgets:\n"
            "  led:\n"
            "    type: led\n"
            "    color: '#ff0000'\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("color")].toString(), QStringLiteral("#ff0000"));
        QVERIFY(p.diagnostics().isEmpty());
    }

    void sliderStep_valid_noWarnings()
    {
        const char* yaml =
            "widgets:\n"
            "  s:\n"
            "    type: slider\n"
            "    min: 0\n"
            "    max: 10\n"
            "    step: 0.5\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("step")].toDouble(), 0.5);
        QVERIFY(p.diagnostics().isEmpty());
    }

    void buttonGroup_twoItems_noWarnings()
    {
        const char* yaml =
            "widgets:\n"
            "  bg:\n"
            "    type: button-group\n"
            "    items:\n"
            "      a:\n"
            "        label: A\n"
            "      b:\n"
            "        label: B\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(p.diagnostics().isEmpty());
    }

    void textMaxlength_valid_noWarnings()
    {
        const char* yaml =
            "widgets:\n"
            "  f:\n"
            "    type: text\n"
            "    maxlength: 64\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets[0].props[QStringLiteral("maxlength")].toInt(), 64);
        QVERIFY(p.diagnostics().isEmpty());
    }

    /* ── Button child type acceptance ────────────────────────────────── */

    /* Legacy `children:` key on a button warns and drops the face content —
     * must not silently lose data, since the client parses device-supplied
     * YAML directly with no schema validation at runtime. */
    void buttonChild_legacyChildrenKey_warnsAndDropsContent()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    children:\n"
            "      arm:\n"
            "        type: led\n"
            "        label: Armed\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(childrenOf(widgets, 0).size(), 0);
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.field == QStringLiteral("children")) hasWarning = true;
        QVERIFY(hasWarning);
    }

    /* A label button child gets its own ID slot (issue #43), exactly where
     * widget_ids.py's _collect() puts it — any disagreement would shift
     * every alphabetically-later widget's ID relative to the firmware. */
    void buttonChild_labelType_getsOwnIdSlot()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      caption:\n"
            "        type: label\n"
            "        text: Hi\n"
            "      status:\n"
            "        type: led\n"
            "  zzz_toggle:\n"
            "    type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));

        int btnRow = findRowByKey(widgets, "btn");
        QVERIFY(btnRow >= 0);
        QCOMPARE(widgets[btnRow].widgetId, uint8_t(0x10));
        QCOMPARE(childrenOf(widgets, btnRow).size(), 2);
        /* btn=0x10, btn.caption=0x11, btn.status=0x12, zzz_toggle=0x13 */
        QCOMPARE(findByKey(widgets, "btn.caption")->widgetId, uint8_t(0x11));
        const WidgetDef* status = findByKey(widgets, "btn.status");
        QVERIFY(status);
        QCOMPARE(status->widgetId, uint8_t(0x12));

        const WidgetDef* zzz = findByKey(widgets, "zzz_toggle");
        QVERIFY(zzz);
        QCOMPARE(zzz->widgetId, uint8_t(0x13));
    }

    /* A button child with type: led is accepted — regression guard for demos. */
    void buttonChild_ledType_accepted()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      arm:\n"
            "        type: led\n"
            "        label: Armed\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(p.diagnostics().isEmpty());
        QList<const WidgetDef*> children = childrenOf(widgets, 0);
        QCOMPARE(children.size(), 1);
        QCOMPARE(children[0]->type,  WidgetType::Led);
        QCOMPARE(children[0]->label, QStringLiteral("Armed"));
    }

    /* A button child with type: rgbled parses correctly via real YAML text
     * (not just a hand-built WidgetDef) — the schema now widens to allow it. */
    void buttonChild_rgbledType_accepted()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      status:\n"
            "        type: rgbled\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(p.diagnostics().isEmpty());
        QList<const WidgetDef*> children = childrenOf(widgets, 0);
        QCOMPARE(children.size(), 1);
        QCOMPARE(children[0]->type, WidgetType::RgbLed);
    }

    /* A button child with type: display parses correctly via real YAML text —
     * the schema now widens to allow it. */
    void buttonChild_displayType_accepted()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      volt:\n"
            "        type: display\n"
            "        label: Volts\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(p.diagnostics().isEmpty());
        QList<const WidgetDef*> children = childrenOf(widgets, 0);
        QCOMPARE(children.size(), 1);
        QCOMPARE(children[0]->type,  WidgetType::Display);
        QCOMPARE(children[0]->label, QStringLiteral("Volts"));
    }

    /* A button child with any widget type is now accepted (not just led). */
    void buttonChild_nonLedType_accepted()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      ctrl:\n"
            "        type: toggle\n"
            "        label: Enable\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QList<const WidgetDef*> children = childrenOf(widgets, 0);
        QCOMPARE(children.size(), 1);
        QCOMPARE(children[0]->type,  WidgetType::Toggle);
        QCOMPARE(children[0]->label, QStringLiteral("Enable"));
    }

    /* A button with no type field produces an Unknown-type child (not an Error). */
    void buttonChild_missingType_producesUnknownChild()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      arm:\n"
            "        label: Arm\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        p.parse(yaml, widgets, name, version);
        /* Parse may warn about unknown type but must not hard-fail the whole YAML */
        QList<const WidgetDef*> children = childrenOf(widgets, 0);
        QCOMPARE(children.size(), 1);
        QCOMPARE(children[0]->type, WidgetType::Unknown);
    }

    /* A button can have multiple children (no "at most 1" restriction). */
    void buttonChild_multipleChildren_accepted()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      led1:\n"
            "        type: led\n"
            "      led2:\n"
            "        type: led\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(p.diagnostics().isEmpty());
        QCOMPARE(childrenOf(widgets, 0).size(), 2);
    }

    /* debug_state on a button child is propagated to child.debugValue. */
    void buttonChild_debugValue_propagatesOnChild()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      status:\n"
            "        type: led\n"
            "        debug_state: true\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QList<const WidgetDef*> children = childrenOf(widgets, 0);
        QCOMPARE(children.size(), 1);
        QCOMPARE(children[0]->debugValue, QVariant(true));
    }

    /* ── button face row/grid nesting ───────────────── */

    /* A grid nested inside a button face is a namespace for its children,
     * matching top-level container semantics — the grid itself gets its own
     * ID ("btn.face"), and its led grandchild's path runs through it
     * ("btn.face.status"). Regression guard for collectPathsRecursive's
     * button-child loop (previously flat, one level only). */
    void button_gridChild_ledGrandchild_getsRealId()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      face:\n"
            "        type: grid\n"
            "        columns: 1\n"
            "        widgets:\n"
            "          status:\n"
            "            type: led\n"
            "  zzz_toggle:\n"
            "    type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));

        int btnRow = findRowByKey(widgets, "btn");
        QVERIFY(btnRow >= 0);
        QCOMPARE(widgets[btnRow].widgetId, uint8_t(0x10));
        QList<const WidgetDef*> btnChildren = childrenOf(widgets, btnRow);
        QCOMPARE(btnChildren.size(), 1);

        const WidgetDef* face = btnChildren[0];
        QCOMPARE(face->type, WidgetType::Grid);
        QCOMPARE(face->widgetId, uint8_t(0x11));   /* "btn.face" */
        int faceRow = findRowByKey(widgets, "btn.face");
        QVERIFY(faceRow >= 0);
        QList<const WidgetDef*> faceChildren = childrenOf(widgets, faceRow);
        QCOMPARE(faceChildren.size(), 1);

        const WidgetDef* status = faceChildren[0];
        QCOMPARE(status->type, WidgetType::Led);
        /* btn=0x10, btn.face=0x11, btn.face.status=0x12 */
        QCOMPARE(status->keyPath, QStringLiteral("btn.face.status"));
        QCOMPARE(status->widgetId, uint8_t(0x12));

        const WidgetDef* zzz = findByKey(widgets, "zzz_toggle");
        QVERIFY(zzz);
        QCOMPARE(zzz->widgetId, uint8_t(0x13));
    }

    /* A row nested inside a button face is likewise a namespace for its
     * children (same mechanism as grid above, different container type). */
    void button_rowChild_ledGrandchild_getsRealId()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      face:\n"
            "        type: row\n"
            "        widgets:\n"
            "          status:\n"
            "            type: rgbled\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));

        int btnRow = findRowByKey(widgets, "btn");
        QVERIFY(btnRow >= 0);
        QList<const WidgetDef*> btnChildren = childrenOf(widgets, btnRow);
        QCOMPARE(btnChildren.size(), 1);
        const WidgetDef* face = btnChildren[0];
        QCOMPARE(face->type, WidgetType::Row);
        QCOMPARE(face->widgetId, uint8_t(0x11));
        int faceRow = findRowByKey(widgets, "btn.face");
        QList<const WidgetDef*> faceChildren = childrenOf(widgets, faceRow);
        QCOMPARE(faceChildren.size(), 1);
        QCOMPARE(faceChildren[0]->type, WidgetType::RgbLed);
        QCOMPARE(faceChildren[0]->widgetId, uint8_t(0x12));
    }

    /* A direct excluded interactive type (toggle) in a button face emits a
     * Warning — not a parse failure. The client stays permissive (defense
     * in depth for device-supplied YAML that bypasses `udisplay-gen
     * validate` entirely); the schema is the hard gate. */
    void buttonChild_excludedInteractiveType_warns()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      ctrl:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));

        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.severity == YamlParser::Severity::Warning
                && d.widgetKey == QStringLiteral("btn")
                && d.message.contains(QStringLiteral("toggle")))
                hasWarning = true;
        QVERIFY(hasWarning);

        /* Still parses and would render — not stripped, just flagged. */
        QList<const WidgetDef*> children = childrenOf(widgets, 0);
        QCOMPARE(children.size(), 1);
        QCOMPARE(children[0]->type, WidgetType::Toggle);
    }

    /* The excluded-type warning walks the FULL recursive face subtree, not
     * just direct children — a slider two levels deep (button -> row ->
     * slider) must still warn. */
    void buttonChild_excludedType_warnsRecursivelyInNestedContainer()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      face:\n"
            "        type: row\n"
            "        widgets:\n"
            "          bad:\n"
            "            type: slider\n"
            "            min: 0\n"
            "            max: 10\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));

        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.severity == YamlParser::Severity::Warning
                && d.widgetKey == QStringLiteral("btn")
                && d.message.contains(QStringLiteral("slider")))
                hasWarning = true;
        QVERIFY(hasWarning);
    }

    /* The recursive warning walk must still fire two containers deep
     * (button -> row -> grid -> slider) — the exact depth the schema-side
     * test (test_button_row_grandchild_slider_rejected in
     * udisplay-gen/tests/test_validate.py) already covers, mirrored here so
     * the client-side warning and the schema enforcement are proven to
     * agree at the same depth, not just depth 1. */
    void buttonChild_excludedType_warnsTwoContainersDeep()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      face:\n"
            "        type: row\n"
            "        widgets:\n"
            "          inner:\n"
            "            type: grid\n"
            "            columns: 1\n"
            "            widgets:\n"
            "              bad:\n"
            "                type: slider\n"
            "                min: 0\n"
            "                max: 10\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));

        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.severity == YamlParser::Severity::Warning
                && d.widgetKey == QStringLiteral("btn")
                && d.message.contains(QStringLiteral("slider")))
                hasWarning = true;
        QVERIFY(hasWarning);
    }

    /* Two sibling containers inside ONE button face, each with a
     * same-named leaf: each container's key is a segment of its child's
     * path ("btn.left.x" vs "btn.right.x"), so both get their own ID.
     * (The grids set `namespace: true` so the generated names differ too.) */
    void sameLeafName_inSiblingFaceContainers_getsDistinctIds()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      left:\n"
            "        type: grid\n"
            "        columns: 1\n"
            "        namespace: true\n"
            "        widgets:\n"
            "          x:\n"
            "            type: led\n"
            "      right:\n"
            "        type: grid\n"
            "        columns: 1\n"
            "        namespace: true\n"
            "        widgets:\n"
            "          x:\n"
            "            type: led\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        const WidgetDef* left  = findByKey(widgets, "btn.left.x");
        const WidgetDef* right = findByKey(widgets, "btn.right.x");
        QVERIFY(left && right);
        QVERIFY(left->widgetId != right->widgetId);
    }

    /* Same shape at the top level (two sibling rows, no button involved). */
    void sameLeafName_inTopLevelSiblingContainers_getsDistinctIds()
    {
        const char* yaml =
            "widgets:\n"
            "  left:\n"
            "    type: row\n"
            "    namespace: true\n"
            "    widgets:\n"
            "      x:\n"
            "        type: toggle\n"
            "  right:\n"
            "    type: row\n"
            "    namespace: true\n"
            "    widgets:\n"
            "      x:\n"
            "        type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        /* left 0x10, left.x 0x11, right 0x12, right.x 0x13 */
        const WidgetDef* left  = findByKey(widgets, "left.x");
        const WidgetDef* right = findByKey(widgets, "right.x");
        QVERIFY(left && right);
        QCOMPARE(left->widgetId,  uint8_t(0x11));
        QCOMPARE(right->widgetId, uint8_t(0x13));
    }

    /* Issue #75: every name that isn't lowercase snake_case is an Error
     * diagnostic placed on the map that holds it (owning widget path +
     * "widgets"/"items"/"style"); the first one is the error string. The
     * exact text is pinned by name_pattern_fixtures
     * (test_widget_id_golden_fixtures.cpp). */
    void badNames_listedAsDiagnosticsOnTheirMap()
    {
        const char* yaml =
            "style:\n"
            "  Dark:\n"
            "    text: \"#ffffff\"\n"
            "widgets:\n"
            "  panel:\n"
            "    type: row\n"
            "    widgets:\n"
            "      Kid:\n"
            "        type: led\n"
            "  mode:\n"
            "    type: dropdown\n"
            "    items:\n"
            "      auto: \"Auto\"\n"
            "      Manual: \"Manual\"\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QVERIFY(widgets.isEmpty());
        QVERIFY(p.errorString().startsWith(
            QStringLiteral("line 2, column 3: theme name 'Dark' must be lowercase snake_case")));
        const auto diags = p.diagnostics();
        QCOMPARE(diags.size(), 3);
        QCOMPARE(diags[0].widgetKey, QString());
        QCOMPARE(diags[0].field, QStringLiteral("style"));
        QCOMPARE(diags[1].widgetKey, QStringLiteral("panel"));
        QCOMPARE(diags[1].field, QStringLiteral("widgets"));
        QVERIFY(diags[1].message.contains(QStringLiteral("widget name 'Kid'")));
        QCOMPARE(diags[2].widgetKey, QStringLiteral("mode"));
        QCOMPARE(diags[2].field, QStringLiteral("items"));
        QVERIFY(diags[2].message.contains(QStringLiteral("item name 'Manual'")));
    }

    /* A map of bad scalar entries (which don't count toward kMaxWidgets),
     * aliased under many rows and a dropdown: each name is counted once as
     * a widget and once as an item, never once per row. nameErrors() skips
     * a map it already checked (NameWalk), so the walk stays linear; this
     * pins the result, not the memory use. */
    void badNames_aliasedMapCheckedOnce()
    {
        const int keys = 2000;
        std::string yaml = "widgets:\n  r0:\n    type: row\n    widgets: &bad\n";
        for (int i = 0; i < keys; ++i)
            yaml += "      B" + std::to_string(i) + ": 0\n";
        for (int r = 1; r < 200; ++r)
            yaml += "  r" + std::to_string(r) + ":\n    type: row\n    widgets: *bad\n";
        yaml += "  dd:\n    type: dropdown\n    items: *bad\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(QByteArray::fromStdString(yaml), widgets, name, version));
        const auto diags = p.diagnostics();
        QCOMPARE(diags.size(), 21);
        /* B0 first as an item, then as a widget: one position, two kinds. */
        QCOMPARE(diags[0].widgetKey, QStringLiteral("dd"));
        QCOMPARE(diags[0].field, QStringLiteral("items"));
        QCOMPARE(diags[1].widgetKey, QStringLiteral("r0"));
        QCOMPARE(diags[1].field, QStringLiteral("widgets"));
        QCOMPARE(diags.last().message,
                 QStringLiteral("and %1 more bad names").arg(2 * keys - 20));
        QCOMPARE(diags.last().widgetKey, QString());
        QCOMPARE(diags.last().field, QString());
    }

    /* A device can send up to 1 MB of YAML (DeviceController's
     * decompression cap) holding ~100k bad names, as entries that aren't
     * maps never count toward kMaxWidgets. Placing each name used to scan
     * the document from its start: quadratic, minutes of CPU on the GUI
     * thread. Now the walk sorts the raw positions, keeps the first
     * kMaxNameErrors and places only those, through one line index.
     * Both shapes: every name on one line (flow map) and one per line. */
    void badNames_manyNamesStayLinear_data()
    {
        QTest::addColumn<bool>("oneLine");
        QTest::newRow("flow map, one line") << true;
        QTest::newRow("block map, a line each") << false;
    }
    void badNames_manyNamesStayLinear()
    {
        QFETCH(bool, oneLine);
        const int keys = 100000;
        /* The same document with every name valid ("bad" for "Bad"): the
         * same yaml-cpp work, which dominates, and no name errors. */
        auto document = [&](const char* stem) {
            std::string yaml = oneLine ? "widgets: {" : "widgets:\n";
            for (int i = 0; i < keys; ++i) {
                const std::string key = stem + std::to_string(i);
                yaml += oneLine ? (i ? ", " : "") + key + ": 0" : "  " + key + ": 0\n";
            }
            if (oneLine) yaml += "}\n";
            return QByteArray::fromStdString(yaml);
        };
        QList<WidgetDef> widgets;
        QString name, version;
        QElapsedTimer timer;
        YamlParser baseline;
        timer.start();
        baseline.parse(document("bad"), widgets, name, version);
        const qint64 baselineMs = timer.elapsed();
        YamlParser p;
        timer.restart();
        QVERIFY(!p.parse(document("Bad"), widgets, name, version));
        const qint64 ms = timer.elapsed();
        qDebug("%d names: %lld ms valid, %lld ms bad", keys, baselineMs, ms);
        /* Linear: about the baseline (measured 1.0x). Placing every name
         * from the document's start took 26x (flow) and 7x (block). */
        // gstack-timing-ok: relative to a same-size baseline parsed just before, 3x + 1 s slack; the regression it catches is 7-26x
        QVERIFY2(ms < 3 * baselineMs + 1000, "name errors cost more than linear time");
        const auto diags = p.diagnostics();
        QCOMPARE(diags.size(), 21);
        QCOMPARE(diags.last().message,
                 QStringLiteral("and %1 more bad names").arg(keys - 20));
    }

    /* A key containing '.' could make two widgets resolve to one ID path
     * (`a.b` beside container `a` with child `b`). The name check rejects
     * it first (issue #75), so parse() never reaches its duplicate-ID-path
     * backstop: a hard parse failure, never two widgets sharing one
     * protocol ID. */
    void dottedKey_rejectedAsName()
    {
        const char* yaml =
            "widgets:\n"
            "  a:\n"
            "    type: row\n"
            "    widgets:\n"
            "      b:\n"
            "        type: led\n"
            "  a.b:\n"
            "    type: led\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(!p.parse(yaml, widgets, name, version));
        QCOMPARE(p.errorString(),
                 QStringLiteral("line 7, column 3: widget name 'a.b' must be lowercase "
                                "snake_case: a letter a-z, then letters a-z, digits or "
                                "underscores"));
    }

    /* `namespace:` only shapes udisplay-gen's generated identifiers: wire
     * IDs stay alphabetical by the full structural path, so the same tree
     * with and without the flags numbers every widget identically, and no
     * widget is left with widget ID 0. */
    void namespaceKey_doesNotChangeWidgetIds()
    {
        auto yamlWith = [](const char* ns) {
            return QStringLiteral(
                "widgets:\n"
                "  indoor:\n"
                "    type: section\n"
                "%1"
                "    widgets:\n"
                "      temp_row:\n"
                "        type: row\n"
                "%2"
                "        widgets:\n"
                "          temperature:\n"
                "            type: display\n"
                "  outdoor:\n"
                "    type: section\n"
                "    namespace: true\n"
                "    widgets:\n"
                "      temperature:\n"
                "        type: display\n")
                .arg(QString::fromLatin1(ns), QString::fromLatin1(ns).replace("    ", "        "))
                .toUtf8();
        };
        YamlParser plain, flagged;
        QList<WidgetDef> a, b;
        QString name, version;
        QVERIFY(plain.parse(yamlWith(""), a, name, version));
        QVERIFY2(flagged.parse(yamlWith("    namespace: true\n"), b, name, version),
                 qPrintable(flagged.errorString()));
        QCOMPARE(a.size(), 5);
        QCOMPARE(b.size(), a.size());
        for (int i = 0; i < a.size(); ++i) {
            QCOMPARE(b[i].keyPath,  a[i].keyPath);
            QCOMPARE(b[i].widgetId, a[i].widgetId);
            QVERIFY(a[i].widgetId != 0);
        }
        QCOMPARE(findByKey(b, "indoor.temp_row.temperature")->widgetId, uint8_t(0x12));
    }

    /* Allowed face types (led/rgbled/display/label/row/grid) never trigger
     * the excluded-type warning — regression guard against false positives.
     * Also verifies ID sequencing survives recursion into a nested
     * container with a decoration sibling (label), which takes its own ID
     * slot like any widget. */
    void buttonChild_allowedNestedTypes_noWarning()
    {
        const char* yaml =
            "widgets:\n"
            "  btn:\n"
            "    type: button\n"
            "    widgets:\n"
            "      face:\n"
            "        type: grid\n"
            "        columns: 2\n"
            "        widgets:\n"
            "          a:\n"
            "            type: led\n"
            "          b:\n"
            "            type: display\n"
            "          c:\n"
            "            type: label\n"
            "            text: Hi\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QVERIFY(p.diagnostics().isEmpty());

        int btnRow = findRowByKey(widgets, "btn");
        QVERIFY(btnRow >= 0);
        QCOMPARE(widgets[btnRow].widgetId, uint8_t(0x10));
        QList<const WidgetDef*> btnChildren = childrenOf(widgets, btnRow);
        QCOMPARE(btnChildren.size(), 1);

        int faceRow = findRowByKey(widgets, "btn.face");
        QVERIFY(faceRow >= 0);
        QList<const WidgetDef*> faceChildren = childrenOf(widgets, faceRow);
        QCOMPARE(faceChildren.size(), 3);

        /* keyPath = ID path: face-grid children are "btn.face.a" */
        const WidgetDef* a = findByKey(widgets, "btn.face.a");
        const WidgetDef* b = findByKey(widgets, "btn.face.b");
        const WidgetDef* c = findByKey(widgets, "btn.face.c");
        QVERIFY(a); QVERIFY(b); QVERIFY(c);
        /* btn 0x10, btn.face 0x11, btn.face.a 0x12, btn.face.b 0x13, btn.face.c 0x14 */
        QCOMPARE(findByKey(widgets, "btn.face")->widgetId, uint8_t(0x11));
        QCOMPARE(a->type, WidgetType::Led);
        QCOMPARE(a->widgetId, uint8_t(0x12));
        QCOMPARE(b->type, WidgetType::Display);
        QCOMPARE(b->widgetId, uint8_t(0x13));
        QCOMPARE(c->type, WidgetType::Label);
        QCOMPARE(c->widgetId, uint8_t(0x14));
    }

    /* ── Non-map widget entry emits a warning ─────────────── */

    /* A scalar entry in the widgets map (e.g. "foo: bar") must emit a
     * Warning and continue — parse succeeds for any valid siblings. */
    void nonMapWidget_emitsWarning()
    {
        const char* yaml =
            "widgets:\n"
            "  somerandom_text: hello\n"
            "  relay:\n"
            "    type: toggle\n";
        YamlParser p;
        QList<WidgetDef> widgets;
        QString name, version;
        QVERIFY(p.parse(yaml, widgets, name, version));
        QCOMPARE(widgets.size(), 1);
        QCOMPARE(widgets[0].keyPath, QStringLiteral("relay"));
        bool hasWarning = false;
        for (const auto& d : p.diagnostics())
            if (d.widgetKey == QStringLiteral("somerandom_text") &&
                d.severity == YamlParser::Severity::Warning) hasWarning = true;
        QVERIFY(hasWarning);
    }
};

QTEST_MAIN(TestYamlParser)
#include "test_yaml_parser.moc"
