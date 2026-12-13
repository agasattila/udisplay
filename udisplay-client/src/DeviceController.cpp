// SPDX-License-Identifier: LGPL-3.0-only
// Copyright (c) 2026 Attila Agas

#include "DeviceController.h"
#include "TcpTransport.h"
#include "DeviceInfo.h"
#include "WidgetDump.h"
#include <QDebug>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <utility>
#ifdef HAVE_BLE
#include "BleTransport.h"
#include <QBluetoothDeviceInfo>
#endif
#include <QFile>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QDir>
#include <zlib.h>

/* ── Style helpers ──────────────────────────────────────────────────────── */

static QVariantMap buildStyleVariantMap(const StyleToken& t)
{
    QVariantMap m;
    m[QStringLiteral("background")]   = t.background;
    m[QStringLiteral("surface")]      = t.surface;
    m[QStringLiteral("text")]         = t.text;
    m[QStringLiteral("text_muted")]   = t.text_muted;
    m[QStringLiteral("text_heading")] = t.text_heading;
    m[QStringLiteral("border")]       = t.border;
    m[QStringLiteral("line")]         = t.line;
    m[QStringLiteral("accent")]       = t.accent;
    m[QStringLiteral("button")]       = t.button;
    m[QStringLiteral("button_text")]  = t.button_text;
    m[QStringLiteral("led_on")]       = t.led_on;
    m[QStringLiteral("led_off")]      = t.led_off;
    m[QStringLiteral("led_border")]   = t.led_border;
    m[QStringLiteral("success")]      = t.success;
    m[QStringLiteral("warning")]      = t.warning;
    m[QStringLiteral("error")]        = t.error;
    return m;
}

DeviceController::DeviceController(QObject* parent)
    : QObject(parent)
{
    m_styles[QStringLiteral("default")] = StyleToken{};
    m_activeStyleMap = buildStyleVariantMap(m_styles[QStringLiteral("default")]);
    initCache();
    m_watchdog.setSingleShot(true);
    m_watchdog.setInterval(kWatchdogMs);
    connect(&m_watchdog, &QTimer::timeout, this, [this]() {
        setError(QStringLiteral("Heartbeat timeout — device not responding"));
        teardown();
        m_model.clear();
    });

    m_debounce.setSingleShot(true);
    connect(&m_debounce, &QTimer::timeout,
            this, &DeviceController::reloadDesignFile);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged,
            this, &DeviceController::onFileChanged);
}

DeviceController::~DeviceController()
{
    teardown();
}

/* ── Cache (SQLite) ─────────────────────────────────────────────────────── */

void DeviceController::initCache()
{
    m_db = QSqlDatabase::addDatabase(
        QStringLiteral("QSQLITE"),
        QStringLiteral("udisplay_cache"));
    QString path = QStandardPaths::writableLocation(
        QStandardPaths::AppDataLocation);
    QDir().mkpath(path);
    m_db.setDatabaseName(path + QStringLiteral("/blob_cache.sqlite"));
    if (!m_db.open()) {
        qWarning("DeviceController: blob cache unavailable: %s",
                 qPrintable(m_db.lastError().text()));
        return;
    }
    QSqlQuery q(m_db);
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS blobs "
            "(root BLOB PRIMARY KEY, compressed BLOB NOT NULL)")))
        qWarning("DeviceController: failed to create cache table: %s",
                 qPrintable(q.lastError().text()));
}

QByteArray DeviceController::cachedBlob(const QByteArray& root) const
{
    if (!m_db.isOpen()) return {};
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT compressed FROM blobs WHERE root = ?"));
    q.addBindValue(root);
    if (q.exec() && q.next())
        return q.value(0).toByteArray();
    return {};
}

void DeviceController::storeBlob(const QByteArray& root,
                                 const QByteArray& blob)
{
    if (!m_db.isOpen()) return;
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT OR REPLACE INTO blobs (root, compressed) VALUES (?, ?)"));
    q.addBindValue(root);
    q.addBindValue(blob);
    if (!q.exec())
        qWarning("DeviceController: storeBlob failed: %s",
                 qPrintable(q.lastError().text()));
}

void DeviceController::removeBlob(const QByteArray& root)
{
    if (!m_db.isOpen()) return;
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("DELETE FROM blobs WHERE root = ?"));
    q.addBindValue(root);
    if (!q.exec())
        qWarning("DeviceController: removeBlob failed: %s",
                 qPrintable(q.lastError().text()));
}

/* ── Blob decompression (zlib) ──────────────────────────────────────────── */

QByteArray DeviceController::decompressBlob(const QByteArray& compressed)
{
    /* Protocol invariant: YAML blobs are small (<64 KB compressed).
     * Reject anything larger to prevent int overflow in the size math below. */
    static constexpr int kMaxCompressedBytes = 256 * 1024; /* 256 KB hard cap */
    if (compressed.size() > kMaxCompressedBytes) return {};

    /* Restart inflate from scratch each time the output buffer is too small.
     * YAML blobs decompress to at most ~4× their compressed size. */
    int outSize = qMax(compressed.size() * 4, 1024);

    for (int attempt = 0; attempt < 8; ++attempt) {
        QByteArray out(outSize, '\0');

        z_stream zs{};
        zs.next_in   = reinterpret_cast<Bytef*>(
            const_cast<char*>(compressed.constData()));
        zs.avail_in  = static_cast<uInt>(compressed.size());
        zs.next_out  = reinterpret_cast<Bytef*>(out.data());
        zs.avail_out = static_cast<uInt>(outSize);

        if (inflateInit(&zs) != Z_OK) return {};
        int ret = inflate(&zs, Z_FINISH);
        uLong produced = zs.total_out;
        inflateEnd(&zs);

        if (ret == Z_STREAM_END) {
            if (produced > static_cast<uLong>(outSize)) return {}; /* sanity */
            out.resize(static_cast<int>(produced));
            return out;
        }
        if (ret != Z_BUF_ERROR && ret != Z_OK) return {}; /* real error */
        outSize *= 2;
        static constexpr int kMaxDecompressedBytes = 1024 * 1024; /* 1 MB cap */
        if (outSize > kMaxDecompressedBytes) return {};  /* reject runaway blobs */
    }
    return {};
}

/* ── Connect / disconnect ───────────────────────────────────────────────── */

void DeviceController::startConnection(Transport* t)
{
    /* The diagnostics belong to the previous device's YAML. Drop them now,
     * so a failure of this attempt for another reason (refused, timeout)
     * doesn't offer that list from DiscoveryScreen's error banner. */
    clearParseWarnings();

    m_bootstrap = new BootstrapManager(t, this);

    m_bootstrap->setBlobLookup([this](const QByteArray& root) {
        return cachedBlob(root);
    });

    connect(m_bootstrap, &BootstrapManager::succeeded,
            this, &DeviceController::onBootstrapSucceeded);
    connect(m_bootstrap, &BootstrapManager::failed,
            this, &DeviceController::onBootstrapFailed);
    connect(m_bootstrap, &BootstrapManager::progressChanged,
            this, [this](int pct) { Q_UNUSED(pct) });
    connect(m_bootstrap, &BootstrapManager::stateUpdateData,
            this, &DeviceController::onStateUpdateData);
    connect(m_bootstrap, &BootstrapManager::propertyCommand,
            this, &DeviceController::onPropertyCommand);
    connect(m_bootstrap, &BootstrapManager::heartbeat,
            this, &DeviceController::onHeartbeat);
    connect(t, &Transport::connected,
            this, [this]() {
                setState(QStringLiteral("bootstrapping"));
            });

    m_bootstrap->start();
}

bool DeviceController::rejectConnectionInDesignMode()
{
    if (!m_designMode) return false;
    /* Do NOT route through setError(): design mode's documented contract
     * (DeviceController.h) is that state() stays "running" and parse
     * problems surface only via designErrorString — never m_state/
     * errorString. Nothing ever resets m_state back to "running" after
     * setError(), so doing that here would be a permanent, undocumented
     * state corruption for a path that isn't even reachable through the
     * shipped QML today. A log line is enough for a guard whose job is
     * purely defensive (found via adversarial review during /ship). */
    qWarning("DeviceController: connection attempt refused — already in design mode");
    return true;
}

void DeviceController::connectTcp(const QString& host, quint16 port)
{
    if (rejectConnectionInDesignMode()) return;
    teardown();
    setState(QStringLiteral("connecting"));
    auto* tcp = new TcpTransport(host, port, this);
    m_transport = tcp;
    startConnection(tcp);
}

void DeviceController::connectDiscovered(const QVariant& info)
{
    if (rejectConnectionInDesignMode()) return;
    DeviceInfo di = info.value<DeviceInfo>();
    if (di.type == DeviceInfo::Ble) {
#ifdef HAVE_BLE
        teardown();
        setState(QStringLiteral("connecting"));
        QBluetoothDeviceInfo btInfo = di.nativeHandle.value<QBluetoothDeviceInfo>();
        auto* ble = new BleTransport(btInfo, this);
        m_transport = ble;
        startConnection(ble);
#else
        setError(QStringLiteral("BLE not available in this build"));
#endif
    } else {
        connectTcp(di.address, static_cast<quint16>(di.port));
    }
}

void DeviceController::connectDevice(int transportType,
                                     const QString& address,
                                     quint16 port)
{
    /* Must run before the state guard below: design mode leaves state()
     * == "running", which the state guard would otherwise treat as a
     * silent no-op — inconsistent with connectTcp()/connectDiscovered(),
     * which both surface a visible setError() for the same precondition. */
    if (rejectConnectionInDesignMode()) return;
    if (m_state != QStringLiteral("disconnected") && m_state != QStringLiteral("error"))
        return;
    if (transportType == 1) {
        setError(QStringLiteral("BLE connections not supported via connectDevice — use connectDiscovered()"));
        return;
    }
    if (transportType != 0) {
        setError(QStringLiteral("Unknown transport type %1").arg(transportType));
        return;
    }
    connectTcp(address, port);
}

void DeviceController::disconnectDevice()
{
    teardown();
    m_model.clear();
    setState(QStringLiteral("disconnected"));
}

void DeviceController::teardown()
{
    m_watchdog.stop();
    /* Detach the members before calling into the old connection, and cut
     * its signals off from this controller. disconnectFromDevice() can emit
     * Transport::disconnected synchronously (TcpTransport does when the
     * socket is closed from inside its own errorOccurred, e.g. a busy server
     * that accepts and immediately closes — issue #59), which
     * BootstrapManager turns into failed("Disconnected") → onBootstrapFailed
     * → teardown() again. That nested call used to null m_transport, and the
     * outer call then ran nullptr->deleteLater(): "postEvent: Unexpected null
     * receiver" on desktop, a crash on Android. Cutting the signals off
     * also keeps whatever the old connection reports while going down
     * (failed("Disconnected"), a transport error) from overwriting the error
     * that caused the teardown, e.g. "YAML parse failed: ...". */
    BootstrapManager* bootstrap = std::exchange(m_bootstrap, nullptr);
    Transport* transport = std::exchange(m_transport, nullptr);
    if (bootstrap) {
        disconnect(bootstrap, nullptr, this, nullptr);
        bootstrap->deleteLater();
    }
    if (transport) {
        disconnect(transport, nullptr, this, nullptr);
        transport->disconnectFromDevice();
        transport->deleteLater();
    }
}

/* ── Design Mode ────────────────────────────────────────────────────────── */

void DeviceController::startDesignMode(const QString& filePath)
{
    m_designMode = true;
    m_designFilePath = filePath;

    /* Do an initial load. State becomes "running" whether the parse succeeds
     * or fails — the file watcher is active and the developer can fix the YAML. */
    reloadDesignFile();
    setState(QStringLiteral("running"));

    m_watcher.addPath(filePath);
}

void DeviceController::onFileChanged(const QString& path)
{
    /* Re-add the path unconditionally.
     * Atomic-rename editors (vim, vscode, neovim) write to a temp file and
     * rename it into place. Qt's QFileSystemWatcher sees the old path as gone
     * and silently removes it from the watch list. Without this re-add, watching
     * stops after the first save from any such editor. */
    m_watcher.addPath(path);

    /* Debounce: some editors flush in two writes. Restart the 150ms timer on
     * each signal so we only re-parse once the file stops changing. */
    m_debounce.start(150);
}

void DeviceController::reloadDesignFile()
{
    QFile f(m_designFilePath);
    if (!f.open(QIODevice::ReadOnly)) {
        /* Nothing was parsed, so the previous parse's diagnostics no longer
         * describe the file; like a YAML syntax error, the list is empty and
         * designErrorString says why. */
        clearParseWarnings();
        setDesignError(QStringLiteral("Cannot open file: %1").arg(m_designFilePath));
        return;
    }
    const QByteArray raw = f.readAll();
    f.close();

    /* Design mode never passes a capabilityGate, so the result can only be
     * Success or ParseFailed — never Rejected. */
    if (applyParsedYaml(raw, /*designMode=*/true) == ApplyResult::ParseFailed)
        setDesignError(m_yamlParser.errorString());
    else
        setDesignError(QString());
}

void DeviceController::clearParseWarnings()
{
    if (m_parseWarnings.isEmpty())
        return;
    m_parseWarnings.clear();
    emit parseWarningsChanged({});
}

void DeviceController::setDesignError(const QString& msg)
{
    if (m_designErrorString != msg) {
        m_designErrorString = msg;
        emit designErrorStringChanged();
    }
}

void DeviceController::setActiveStyle(const QString& name)
{
    if (!m_styles.contains(name)) return;
    m_activeStyleName = name;
    m_activeStyleMap  = buildStyleVariantMap(m_styles[name]);
    emit activeStyleChanged();
}

QVariantMap DeviceController::effectiveStyleFor(int row)
{
    /* Container-level cascading (docs/designs/container-style-cascading.md):
     * check the widget's own row first (explicit style wins), then walk
     * parentId upward through any styled ancestor (row/grid/dpad/section/
     * button-group), falling back to the app-wide active style. The walk
     * cannot cycle — parentId always points to a lower flat-list row, by
     * construction of YamlParser's top-down recursive build — but it is
     * still capped defensively. The cap is the parser's own nesting limit,
     * so a parsed widget's whole ancestor chain (itself included) fits. */
    int currentRow = row;
    for (int depth = 0; currentRow >= 0 && depth < kMaxWidgetNestingDepth; ++depth) {
        QModelIndex idx = m_model.index(currentRow);
        if (!idx.isValid()) break;

        const QString name = m_model.data(idx, WidgetModel::PropsRole).toMap()
                                  .value(QStringLiteral("style")).toString();
        if (!name.isEmpty() && m_styles.contains(name))
            return buildStyleVariantMap(m_styles.value(name));

        currentRow = m_model.data(idx, WidgetModel::ParentRole).toInt();
    }
    return m_activeStyleMap;
}

/* ── Shared YAML → model helper ─────────────────────────────────────────── */

DeviceController::ApplyResult DeviceController::applyParsedYaml(
        const QByteArray& raw, bool designMode,
        const std::function<QString(const QStringList&)>& capabilityGate)
{
    QList<WidgetDef> widgets;
    QString name, version;
    QStringList caps;
    QMap<QString, StyleToken> styles;
    const bool parsed = m_yamlParser.parse(raw, widgets, name, version, caps, styles);

    /* Diagnostics emit right after parse, before any mutation — matches
     * design mode's original ordering (TODO-034 D5). qWarning() logging is
     * bootstrap-only (D4): design mode already surfaces problems via
     * designErrorString/UI. This runs even when capabilityGate is about to
     * reject the connection (D6) — the parser's findings are independent of
     * protocol compatibility, so a rejected connection now surfaces YAML
     * warnings it silently swallowed before. */
    const QList<YamlParser::ParseDiagnostic>& diags = m_yamlParser.diagnostics();

    /* TODO-040: m_parseWarnings is the readable, always-current counterpart
     * to the parseWarningsChanged signal below — a QML element constructed
     * AFTER this parse (not listening at emit time) can still see what
     * happened by reading controller.parseWarnings directly. Updated
     * unconditionally (including back to empty, clearing stale warnings
     * once fixed), but the signal itself only fires on an actual
     * transition (new diagnostics, OR prior diagnostics now cleared) —
     * preserves the existing "no signal for a clean parse with nothing to
     * clear" contract (bootstrap_cleanYaml_noParseWarningsChanged).
     *
     * Published for a failed parse too, so the list always describes the
     * latest attempt: whatever the parser found before giving up (the fatal
     * Error diagnostic included, if that's what stopped it), or nothing for
     * a failure with no diagnostic (e.g. a YAML syntax error). Otherwise a
     * design-mode save that breaks the file would keep showing the previous
     * save's warnings. */
    const bool hadPriorWarnings = !m_parseWarnings.isEmpty();
    QVariantList warnings;
    for (const auto& d : diags) {
        QVariantMap w;
        w[QStringLiteral("severity")]  = d.severity == YamlParser::Severity::Error
                                              ? QStringLiteral("error") : QStringLiteral("warning");
        w[QStringLiteral("widgetKey")] = d.widgetKey;
        w[QStringLiteral("field")]     = d.field;
        w[QStringLiteral("message")]   = d.message;
        warnings.append(w);
    }
    m_parseWarnings = warnings;

    if (!diags.isEmpty()) {
        if (!designMode) {
            for (const auto& d : diags) {
                qWarning("[YamlParser %s] %s.%s: %s",
                         d.severity == YamlParser::Severity::Warning ? "WARNING" : "ERROR",
                         qPrintable(d.widgetKey),
                         qPrintable(d.field),
                         qPrintable(d.message));
            }
        }
        emit parseWarningsChanged(diags);
    } else if (hadPriorWarnings) {
        emit parseWarningsChanged(diags);
    }

    if (!parsed) {
        printDebugFailure(m_yamlParser.errorString());
        return ApplyResult::ParseFailed;
    }

    if (capabilityGate) {
        const QString rejection = capabilityGate(caps);
        if (!rejection.isEmpty()) {
            /* Model is fully resolved at this point — only the compatibility
             * check failed. Dump it (--debug) alongside the rejection reason.
             * Uses the local widgets/name/version, not member state: nothing
             * below this point has mutated m_deviceName/m_styles/m_model, so
             * a rejected connection never clobbers whatever was previously
             * loaded (matches historical bootstrap behavior). */
            printDebugDump(widgets, name, version, QStringLiteral("default"));
            printDebugFailure(rejection);
            return ApplyResult::Rejected;
        }
    }

    if (m_deviceName != name) {
        m_deviceName = name;
        emit deviceNameChanged();
    }

    bool stylesChanged = (m_styles.keys() != styles.keys());
    m_styles = styles;
    if (stylesChanged)
        emit availableStylesChanged();

    /* Active-style reset-vs-preserve divergence (TODO-034 D3): a fresh
     * bootstrap connection may be a different device entirely, so reset to
     * "default"; a design-mode reload is the same file being iterated on, so
     * preserve the current style if the new YAML still defines it. */
    QString newActive;
    if (designMode) {
        newActive = m_styles.contains(m_activeStyleName)
                        ? m_activeStyleName
                        : QStringLiteral("default");
    } else {
        newActive = QStringLiteral("default");
    }
    m_activeStyleName = newActive;
    m_activeStyleMap  = buildStyleVariantMap(m_styles.value(newActive));
    emit activeStyleChanged();

    m_model.setWidgets(widgets);

    /* Inject debug_state preview values in design mode only. widgets is a
     * flat list now (every widget, any depth, is its own entry) — no
     * recursion needed. */
    if (designMode) {
        for (const WidgetDef& w : widgets) {
            if (!w.debugValue.isNull())
                m_model.setValue(w.widgetId, w.debugValue);
        }
    }

    printDebugDump(widgets, name, version, m_activeStyleName);
    return ApplyResult::Success;
}

void DeviceController::printDebugDump(const QList<WidgetDef>& widgets, const QString& name,
                                       const QString& version, const QString& activeStyleName) const
{
    if (!m_debugMode) return;
    qInfo().noquote() << dumpWidgetTree(widgets, name, version, activeStyleName);
}

void DeviceController::printDebugFailure(const QString& reason) const
{
    if (!m_debugMode) return;
    qInfo().noquote() << QStringLiteral("[debug] parse failed: %1").arg(reason);
}

/* ── Bootstrap callbacks ────────────────────────────────────────────────── */

/* Known capabilities this client version supports. */
static const QStringList kKnownCapabilities = {
    // QStringLiteral("exampe_cap1"),
    // QStringLiteral("exampe_cap2"),
};


void DeviceController::onBootstrapSucceeded(QByteArray merkleRoot,
                                            QByteArray compressedBlob)
{
    /* Every failure below ends in setError() + teardown() (TODO-046): the
     * transport is up but there is nothing to show, and the heartbeat
     * watchdog only starts on success, so a connection left open here would
     * stay open forever.
     *
     * A blob this client can't decompress or parse is also evicted from the
     * cache. A freshly downloaded one was never stored, but one stored by an
     * older client version that accepted YAML this parser now rejects still
     * passes Merkle verification and would be reused on every reconnect;
     * evicting it makes the next attempt download it again. A capability
     * rejection keeps its entry: the blob is fine, the app is too old, and
     * the cached copy is valid for the updated app. */
    QByteArray yaml = decompressBlob(compressedBlob);
    if (yaml.isEmpty()) {
        setError(QStringLiteral("Failed to decompress YAML blob"));
        printDebugFailure(QStringLiteral("failed to decompress YAML blob"));
        removeBlob(merkleRoot);
        teardown();
        return;
    }

    /* Captured by reference so the wrapper has the rejection message ready
     * for setError() without applyParsedYaml needing to return it directly. */
    QString rejectionReason;
    auto capabilityGate = [&rejectionReason](const QStringList& capabilities) -> QString {
        for (const QString& cap : capabilities) {
            if (!kKnownCapabilities.contains(cap)) {
                rejectionReason = QStringLiteral(
                    "Device requires app update — unknown capability: %1").arg(cap);
                return rejectionReason;
            }
        }
        return QString();
    };

    switch (applyParsedYaml(yaml, /*designMode=*/false, capabilityGate)) {
    case ApplyResult::ParseFailed:
        setError(QStringLiteral("YAML parse failed: %1").arg(m_yamlParser.errorString()));
        removeBlob(merkleRoot);
        teardown();
        return;
    case ApplyResult::Rejected:
        setError(rejectionReason);
        teardown();
        return;
    case ApplyResult::Success:
        break;
    }

    storeBlob(merkleRoot, compressedBlob);
    setState(QStringLiteral("running"));
    m_watchdog.start();
}

void DeviceController::onBootstrapFailed(QString reason)
{
    setError(reason);
    teardown();
}

/* ── Running-phase events ───────────────────────────────────────────────── */

void DeviceController::onStateUpdateData(Proto::StateUpdateData update)
{
    QVariant val;
    switch (update.valueType) {
    case Proto::VAL_FLOAT32: val = static_cast<double>(update.f32Value); break;
    case Proto::VAL_INT32:   val = static_cast<int>(update.i32Value);    break;
    case Proto::VAL_UINT8:   val = static_cast<int>(update.u8Value);     break;
    case Proto::VAL_STRING:  val = update.strValue;                      break;
    default: return;
    }
    m_model.setValue(update.widgetId, val);
}

void DeviceController::onPropertyCommand(Proto::PropertyCommand cmd)
{
    if (cmd.isSet)
        m_model.setProperty(cmd.targetId, cmd.propertyId, cmd.value);
    else
        m_model.resetProperty(cmd.targetId, cmd.propertyId);
}

void DeviceController::onHeartbeat()
{
    m_watchdog.start();
    if (m_transport && m_transport->isConnected())
        m_transport->send(Proto::encodeHeartbeat());
}

/* ── QML invokables ─────────────────────────────────────────────────────── */

void DeviceController::sendButtonPress(int widgetId)
{
    if (widgetId < 0x10 || widgetId > 0xFF) return;
    if (m_transport && m_transport->isConnected())
        m_transport->send(Proto::encodeEventButtonPress(
            static_cast<uint8_t>(widgetId)));
}

void DeviceController::sendButtonRelease(int widgetId)
{
    if (widgetId < 0x10 || widgetId > 0xFF) return;
    if (m_transport && m_transport->isConnected())
        m_transport->send(Proto::encodeEventButtonRelease(
            static_cast<uint8_t>(widgetId)));
}

void DeviceController::sendButtonClick(int widgetId)
{
    if (widgetId < 0x10 || widgetId > 0xFF) return;
    if (m_transport && m_transport->isConnected())
        m_transport->send(Proto::encodeEventButtonClick(
            static_cast<uint8_t>(widgetId)));
}

void DeviceController::sendSliderChange(int widgetId, double value)
{
    if (widgetId < 0x10 || widgetId > 0xFF) return;
    /* SLIDER_CHANGE carries a finite float32, and the device drops any
     * other (docs/protocol.md). YamlParser keeps min/max within float32,
     * so this only guards the narrowing: drop NaN, clamp the rest, since
     * a double past FLT_MAX would narrow to ±Inf. TODO-062. */
    if (std::isnan(value)) return;
    const double flt = std::numeric_limits<float>::max();
    value = std::clamp(value, -flt, flt);
    if (m_transport && m_transport->isConnected())
        m_transport->send(Proto::encodeEventSliderChange(
            static_cast<uint8_t>(widgetId),
            static_cast<float>(value)));
}

void DeviceController::sendToggleChange(int widgetId, bool state)
{
    if (widgetId < 0x10 || widgetId > 0xFF) return;
    if (m_transport && m_transport->isConnected())
        m_transport->send(Proto::encodeEventToggleChange(
            static_cast<uint8_t>(widgetId),
            state ? 1u : 0u));
}

void DeviceController::sendTextSubmit(int widgetId, const QString& text)
{
    if (widgetId < 0x10 || widgetId > 0xFF) return;
    if (m_transport && m_transport->isConnected())
        m_transport->send(Proto::encodeEventTextSubmit(
            static_cast<uint8_t>(widgetId), text));
}

void DeviceController::sendSelectionChange(int widgetId, int index)
{
    if (widgetId < 0x10 || widgetId > 0xFF) return;
    if (index < 0 || index > 0xFF) return;
    if (m_transport && m_transport->isConnected())
        m_transport->send(Proto::encodeEventSelectionChange(
            static_cast<uint8_t>(widgetId),
            static_cast<uint8_t>(index)));
}

/* ── Private helpers ────────────────────────────────────────────────────── */

void DeviceController::setState(const QString& s)
{
    if (m_state != s) {
        m_state = s;
        if (s != QStringLiteral("error"))
            m_errorString.clear();
        emit stateChanged();
    }
}

void DeviceController::setError(const QString& msg)
{
    m_errorString = msg;
    m_state = QStringLiteral("error");
    emit errorStringChanged();
    emit stateChanged();
}
