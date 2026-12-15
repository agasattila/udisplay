/**
 * Golden-fixture cross-check: YamlParser's widget-ID assignment (this file)
 * vs. udisplay-gen's widget_ids.assign() (see udisplay-gen/tests/
 * test_vectors.py's TestWidgetIdGoldenFixtures). Both are two fully
 * independent re-derivations of the same ID-assignment algorithm; both are
 * checked here against the SAME fixtures in tests/protocol_vectors.json's
 * widget_id_fixtures — an actual automated cross-check, not just matching
 * code comments (see the dpad-split design doc's golden-fixture task).
 *
 * UDISPLAY_PROTOCOL_VECTORS_JSON is injected by CMake as the absolute path
 * to tests/protocol_vectors.json (repo root), so this test works regardless
 * of the CTest working directory.
 */
#include <QtTest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QFile>
#include <QMap>
#include "YamlParser.h"
#include "WidgetDef.h"

#ifndef UDISPLAY_PROTOCOL_VECTORS_JSON
#error "UDISPLAY_PROTOCOL_VECTORS_JSON must be defined by CMake"
#endif

namespace {

void collectIds(const QList<WidgetDef>& widgets, QMap<QString, uint8_t>& out)
{
    /* widgets is a flat list now — every widget, any nesting depth
     * (including former button-group items and dpad items), is its own
     * entry, so no recursion is needed. */
    for (const auto& w : widgets) {
        if (w.widgetId != 0)
            out[w.keyPath] = w.widgetId;
    }
}

} // namespace

class TestWidgetIdGoldenFixtures : public QObject
{
    Q_OBJECT

private slots:

    /* Must match udisplay-gen's assign() on the same fixtures
     * (udisplay-gen/tests/test_vectors.py). Every row gets a non-zero ID
     * (issue #43: every widget is addressable). */
    void fixtures_match_golden_ids()
    {
        QFile f(QStringLiteral(UDISPLAY_PROTOCOL_VECTORS_JSON));
        QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(f.errorString()));
        QJsonParseError err;
        QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        QVERIFY2(err.error == QJsonParseError::NoError, qPrintable(err.errorString()));

        QJsonObject fixtures = doc.object().value(QStringLiteral("widget_id_fixtures")).toObject();
        QVERIFY2(!fixtures.isEmpty(), "widget_id_fixtures must not be empty");

        for (auto it = fixtures.begin(); it != fixtures.end(); ++it) {
            const QString fixtureName = it.key();
            QJsonObject fixture = it.value().toObject();
            QByteArray yamlBytes = fixture.value(QStringLiteral("yaml")).toString().toUtf8();
            QJsonObject expectedIds = fixture.value(QStringLiteral("widget_ids")).toObject();

            YamlParser p;
            QList<WidgetDef> widgets;
            QString name, version;
            QVERIFY2(p.parse(yamlBytes, widgets, name, version),
                     qPrintable(fixtureName + ": " + p.errorString()));

            for (const auto& w : widgets)
                QVERIFY2(w.widgetId != 0,
                         qPrintable(fixtureName + ": widget '" + w.keyPath + "' has no ID"));

            QMap<QString, uint8_t> actual;
            collectIds(widgets, actual);

            QCOMPARE(actual.size(), expectedIds.size());
            for (auto eit = expectedIds.begin(); eit != expectedIds.end(); ++eit) {
                const QString path = eit.key();
                bool ok = false;
                uint8_t expectedId = static_cast<uint8_t>(eit.value().toString().toUInt(&ok, 16));
                QVERIFY2(ok, qPrintable(fixtureName + "." + path + ": bad hex in fixture"));
                QVERIFY2(actual.contains(path),
                         qPrintable(fixtureName + ": missing path '" + path + "'"));
                QCOMPARE(actual.value(path), expectedId);
            }
        }
    }

    /* name_collision_fixtures: the same cases udisplay-gen's
     * semantic_errors() checks (test_vectors.py). A YAML whose generated
     * firmware names collide fails to parse with udisplay-gen's first
     * error, verbatim; one without collisions parses. */
    void nameCollisionFixtures_matchCodegen()
    {
        QFile f(QStringLiteral(UDISPLAY_PROTOCOL_VECTORS_JSON));
        QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(f.errorString()));
        const QJsonObject cases = QJsonDocument::fromJson(f.readAll()).object()
            .value(QStringLiteral("name_collision_fixtures")).toObject()
            .value(QStringLiteral("cases")).toObject();
        QVERIFY2(!cases.isEmpty(), "name_collision_fixtures.cases must not be empty");

        for (auto it = cases.begin(); it != cases.end(); ++it) {
            const QJsonObject c = it.value().toObject();
            const QJsonArray errors = c.value(QStringLiteral("errors")).toArray();
            YamlParser p;
            QList<WidgetDef> widgets;
            QString name, version;
            const bool ok = p.parse(c.value(QStringLiteral("yaml")).toString().toUtf8(),
                                    widgets, name, version);
            if (errors.isEmpty()) {
                QVERIFY2(ok, qPrintable(it.key() + ": " + p.errorString()));
            } else {
                QVERIFY2(!ok, qPrintable(it.key() + ": parsed, expected a name collision"));
                QCOMPARE(p.errorString(), errors.first().toString());
            }
        }
    }

    /* nesting_depth_fixtures: the same cases udisplay-gen's validate()
     * checks (test_vectors.py). A YAML nested past kMaxWidgetNestingDepth,
     * or with more than kMaxWidgets widgets, fails to parse with
     * udisplay-gen's error, verbatim; the others parse. */
    void nestingDepthFixtures_matchCodegen()
    {
        checkParseFixtures(QStringLiteral("nesting_depth_fixtures"));
    }

    /* mapping_key_fixtures: a mapping key that isn't a plain string fails
     * to parse with udisplay-gen's error (mapping_key_error()), verbatim. */
    void mappingKeyFixtures_matchCodegen()
    {
        checkParseFixtures(QStringLiteral("mapping_key_fixtures"));
    }

    /* map_shape_fixtures: a `widgets:`, `items:` or `style:` that isn't a
     * mapping, or a root that isn't one, fails to parse with udisplay-gen's
     * error (map_shape_error()), verbatim (issue #79). */
    void mapShapeFixtures_matchCodegen()
    {
        checkParseFixtures(QStringLiteral("map_shape_fixtures"));
    }

    /* mapping_key_fixtures.plain_keys: the YAML 1.1 implicit resolver
     * (mappingKeyError()'s port of PyYAML's regexes), key by key. */
    void mappingKeyFixtures_plainKeysMatchCodegen()
    {
        QFile f(QStringLiteral(UDISPLAY_PROTOCOL_VECTORS_JSON));
        QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(f.errorString()));
        const QJsonObject keys = QJsonDocument::fromJson(f.readAll()).object()
            .value(QStringLiteral("mapping_key_fixtures")).toObject()
            .value(QStringLiteral("plain_keys")).toObject();
        QVERIFY2(!keys.isEmpty(), "mapping_key_fixtures.plain_keys must not be empty");

        for (auto it = keys.begin(); it != keys.end(); ++it) {
            /* A valid widget makes every accepted key parse (the client
             * ignores unknown top-level keys); only the key check can
             * fail it. */
            const QByteArray yaml = (it.key()
                + QStringLiteral(": x\nwidgets:\n  lamp:\n    type: led\n")).toUtf8();
            YamlParser p;
            QList<WidgetDef> widgets;
            QString name, version;
            const bool ok = p.parse(yaml, widgets, name, version);
            if (it.value().isNull()) {
                QVERIFY2(ok, qPrintable(it.key() + ": " + p.errorString()));
            } else {
                QVERIFY2(!ok, qPrintable(it.key() + ": parsed, expected a key error"));
                QCOMPARE(p.errorString(), it.value().toString());
            }
        }
    }

    /* name_pattern_fixtures: names that aren't lowercase snake_case
     * (issue #75), the cases udisplay-gen's validate() checks
     * (test_vectors.py). The first of udisplay-gen's errors, verbatim, is
     * the error string; all of them, in order, are Error diagnostics. */
    void namePatternFixtures_matchCodegen()
    {
        QFile f(QStringLiteral(UDISPLAY_PROTOCOL_VECTORS_JSON));
        QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(f.errorString()));
        const QJsonObject cases = QJsonDocument::fromJson(f.readAll()).object()
            .value(QStringLiteral("name_pattern_fixtures")).toObject()
            .value(QStringLiteral("cases")).toObject();
        QVERIFY2(!cases.isEmpty(), "name_pattern_fixtures.cases must not be empty");

        for (auto it = cases.begin(); it != cases.end(); ++it) {
            const QJsonObject c = it.value().toObject();
            const QJsonArray errors = c.value(QStringLiteral("errors")).toArray();
            YamlParser p;
            QList<WidgetDef> widgets;
            QString name, version;
            const bool ok = p.parse(c.value(QStringLiteral("yaml")).toString().toUtf8(),
                                    widgets, name, version);
            if (errors.isEmpty()) {
                QVERIFY2(ok, qPrintable(it.key() + ": " + p.errorString()));
                continue;
            }
            QVERIFY2(!ok, qPrintable(it.key() + ": parsed, expected a name error"));
            QCOMPARE(p.errorString(), errors.first().toString());
            /* Each diagnostic's message and where it points: the widget path
             * and field ("owners"), as validate.py name_error_details()
             * gives them (PR #78 review). */
            QStringList diagnosed, owners;
            for (const auto& d : p.diagnostics()) {
                QVERIFY2(d.severity == YamlParser::Severity::Error, qPrintable(it.key()));
                diagnosed << d.message;
                owners << d.widgetKey + QLatin1Char('|') + d.field;
            }
            QStringList expected, expectedOwners;
            for (const auto& e : errors)
                expected << e.toString();
            for (const auto& o : c.value(QStringLiteral("owners")).toArray()) {
                const QJsonArray pair = o.toArray();
                expectedOwners << pair.at(0).toString() + QLatin1Char('|') + pair.at(1).toString();
            }
            QCOMPARE(diagnosed, expected);
            QCOMPARE(owners, expectedOwners);
        }
    }

private:
    /* Every case of `group` in protocol_vectors.json: a null `error` must
     * parse, anything else must fail with exactly that error. */
    void checkParseFixtures(const QString& group)
    {
        QFile f(QStringLiteral(UDISPLAY_PROTOCOL_VECTORS_JSON));
        QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(f.errorString()));
        const QJsonObject cases = QJsonDocument::fromJson(f.readAll()).object()
            .value(group).toObject()
            .value(QStringLiteral("cases")).toObject();
        QVERIFY2(!cases.isEmpty(), qPrintable(group + ".cases must not be empty"));

        for (auto it = cases.begin(); it != cases.end(); ++it) {
            const QJsonObject c = it.value().toObject();
            const QJsonValue error = c.value(QStringLiteral("error"));
            YamlParser p;
            QList<WidgetDef> widgets;
            QString name, version;
            const bool ok = p.parse(c.value(QStringLiteral("yaml")).toString().toUtf8(),
                                    widgets, name, version);
            if (error.isNull()) {
                QVERIFY2(ok, qPrintable(it.key() + ": " + p.errorString()));
            } else {
                QVERIFY2(!ok, qPrintable(it.key() + ": parsed, expected an error"));
                QCOMPARE(p.errorString(), error.toString());
            }
        }
    }
};

QTEST_MAIN(TestWidgetIdGoldenFixtures)
#include "test_widget_id_golden_fixtures.moc"
