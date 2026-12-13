// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Attila Agas

/**
 * @file udisplay.h
 * @brief uDisplay firmware library — C public API.
 *
 * Include this header in firmware code. All symbols are extern "C" so
 * the library is usable from both C and C++ firmware.
 *
 * The library is multi-instance: each live protocol session (one per
 * transport/connection) is a `udisplay_t` the firmware allocates and owns.
 * Running two sessions concurrently (e.g. a minimal BLE setup UI and a
 * full-featured WiFi UI on one device) means allocating two `udisplay_t`
 * instances and passing the correct one to every call.
 *
 * Usage pattern (ESP-IDF / FreeRTOS, BLE transport, firmware-provided BLE
 * code). On NimBLE, libudisplay/udisplay_nimble.h replaces everything below
 * except udisplay_init() and the send_float-style calls:
 *
 *   // Provide send callback. The library calls this once per BLE ATT fragment
 *   // (BLE transport) or once per length-prefixed TCP write (TCP transport).
 *   // Framing and fragmentation are handled automatically by the library.
 *   //
 *   static void my_send(const uint8_t* data, uint16_t len, void* ud) {
 *       // BLE: each call is one ATT indication payload (already fragmented,
 *       // v2.2 scheme). Only one indication may be unconfirmed at a time, so
 *       // real firmware queues here and drains on BLE_GAP_EVENT_NOTIFY_TX;
 *       // this direct call is only valid for a single in-flight fragment.
 *       // TCP: each call is one length-prefixed message.
 *       ble_gatts_indicate_custom(conn_handle, data_attr_handle,
 *                                 ble_hs_mbuf_from_flat(data, len));
 *   }
 *
 *   // Provide event callback (called when client interacts with a widget)
 *   static void my_event(const udisplay_event_t* ev, void* ud) {
 *       if (ev->widget_id == WIDGET_ID_RELAY1 &&
 *           ev->event_type == UDISPLAY_EVENT_TOGGLE_CHANGE) {
 *           gpio_set_level(RELAY_PIN, ev->toggle_state);
 *       }
 *   }
 *
 *   static udisplay_t g_ui; // static storage — no heap needed
 *
 *   void app_main(void) {
 *       udisplay_config_t cfg = {
 *           .merkle_root  = UDISPLAY_MERKLE_ROOT,
 *           .chunks       = UDISPLAY_CHUNKS,
 *           .chunk_hashes = UDISPLAY_CHUNK_HASHES,
 *           .chunk_lens   = UDISPLAY_CHUNK_LENS,
 *           .chunk_count  = UDISPLAY_CHUNK_COUNT,
 *           .send         = my_send,
 *           .on_event     = my_event,
 *           .userdata     = NULL,
 *           .transport    = UDISPLAY_TRANSPORT_BLE,
 *       };
 *       udisplay_init(&g_ui, &cfg);
 *
 *       // On BLE subscribe:  udisplay_on_connect(&g_ui)   (starts the HELLO
 *       //                    readiness check; HANDSHAKE follows its echo)
 *       // On BLE disconnect: udisplay_on_disconnect(&g_ui)
 *       // On BLE ATT write from client: udisplay_feed(&g_ui, data, len)
 *       //   (returns -1 on a framing error: disconnect)
 *       // From timer (e.g. every 5s): udisplay_heartbeat(&g_ui)
 *       // From sensor loop: udisplay_send_float(&g_ui, WIDGET_ID_READING, value)
 *       // On BLE MTU event:  udisplay_ble_set_mtu(&g_ui, mtu_value - 3)
 *       // On readiness timer expiry: udisplay_timer_expired(&g_ui)
 *       //   (see udisplay_timer_start_fn — optional, but recommended on BLE)
 *   }
 */

#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Version ─────────────────────────────────────────────────────────────── */

/*
 * libudisplay release version. A framework package (the top-level CMake
 * build's `cmake --install`) has its release version patched into the
 * defaults below; a git checkout says 0.0.0. A CMake build of libudisplay
 * also passes its configured version (UDISPLAY_VERSION /
 * UDISPLAY_VERSION_FULL) to the library and its consumers as compile
 * definitions, which take precedence over these defaults.
 *
 * Example version guard (UDISPLAY_MINIMUM_VERSION also accepts a 0.0.0 git
 * checkout, which tracks the latest sources):
 *
 *   #if UDISPLAY_MINIMUM_VERSION(1, 2, 0)
 *       // API available since 1.2.0
 *   #else
 *       // handle the older library at compile time
 *   #endif
 */
#ifndef UDISPLAY_VERSION_MAJOR
#define UDISPLAY_VERSION_MAJOR 0
#endif
#ifndef UDISPLAY_VERSION_MINOR
#define UDISPLAY_VERSION_MINOR 0
#endif
#ifndef UDISPLAY_VERSION_PATCH
#define UDISPLAY_VERSION_PATCH 0
#endif
#ifndef UDISPLAY_VERSION_STRING
#define UDISPLAY_VERSION_STRING "0.0.0"
#endif

#define UDISPLAY_VERSION_ENCODE(major, minor, patch) \
    (((major) * 10000) + ((minor) * 100) + (patch))

#define UDISPLAY_VERSION \
    UDISPLAY_VERSION_ENCODE( \
        UDISPLAY_VERSION_MAJOR, \
        UDISPLAY_VERSION_MINOR, \
        UDISPLAY_VERSION_PATCH)

/** True when the library is at least major.minor.patch, or a 0.0.0 git checkout. */
#define UDISPLAY_MINIMUM_VERSION(major, minor, patch) \
    (UDISPLAY_VERSION == 0 || \
     UDISPLAY_VERSION >= UDISPLAY_VERSION_ENCODE(major, minor, patch))

/** Version string of the compiled library (UDISPLAY_VERSION_STRING). */
const char *udisplay_version(void);

/* ── Constants ───────────────────────────────────────────────────────────── */

#define UDISPLAY_PROTO_VERSION    0x05u
#define UDISPLAY_CHUNK_SIZE_BYTES 256u
#define UDISPLAY_HB_MISS_MAX      3u  /**< Consecutive comms misses (missed HEARTBEAT echo once
                                            active, or missed bootstrap progress before active)
                                            that trigger on_comms_error */

/** Default BLE ATT payload data capacity per fragment (ATT_MTU=23 minus 3 ATT header). */
#define UDISPLAY_BLE_MTU_PAYLOAD_DEFAULT 20u

/* BLE first-fragment `flags` values (see docs/protocol.md, BLE fragmentation).
 * Any other value is a link error. */
#define UDISPLAY_BLE_FLAGS_DATA          0x00u  /**< Payload is a uDisplay protocol message */
#define UDISPLAY_BLE_FLAGS_CONTROL       0x01u  /**< Payload is a BLE transport control message */

/* BLE transport control codes (first payload byte of a flags=CONTROL message). */
#define UDISPLAY_BLE_CTRL_HELLO          0x01u  /**< Readiness probe; the client echoes it */

/** Retry interval for the BLE HELLO readiness probe, in milliseconds. */
#define UDISPLAY_BLE_HELLO_INTERVAL_MS   100u

/*
 * Maximum reassembled/framed message size.
 * Bounds the BLE reassembly buffer and the TCP frame size.
 * All messages larger than this are rejected at the framing layer.
 *
 * The largest per-message response is CHUNK_HEADER_RESPONSE at 34 bytes,
 * so this limit applies uniformly to all message types.
 */
#define UDISPLAY_MAX_MSG_SIZE     1024u

/*
 * TCP inbound reassembly buffer size (udisplay_feed(), TRANSPORT_TCP case).
 * Worst case: up to (UDISPLAY_MAX_MSG_SIZE+1) leftover bytes from a prior
 * partial frame, plus one full (UDISPLAY_MAX_MSG_SIZE+2) framed message =
 * 2*(UDISPLAY_MAX_MSG_SIZE+2) bytes always fits. Firmware that never uses
 * TRANSPORT_TCP (e.g. BLE-only builds) may override this via a build-system
 * define (-DUDISPLAY_RX_BUF_SIZE=...) to shrink the static footprint.
 */
#ifndef UDISPLAY_RX_BUF_SIZE
#define UDISPLAY_RX_BUF_SIZE      (2u * (UDISPLAY_MAX_MSG_SIZE + 2u))
#endif

/* Value types (STATE_UPDATE value_type field) */
#define UDISPLAY_VALUE_FLOAT32  0x01u
#define UDISPLAY_VALUE_INT32    0x02u
#define UDISPLAY_VALUE_UINT8    0x03u
#define UDISPLAY_VALUE_STRING   0x04u

/* Authentication algorithm identifiers (auth_algo field in udisplay_config_t) */
#define UDISPLAY_AUTH_NONE    0x00u  /**< No authentication (default) */
#define UDISPLAY_AUTH_HMAC_SHA256  0x01u  /**< HMAC-SHA256(key=password, message=salt) per RFC 2104 */

/* Event types (EVENT event_type field) */
#define UDISPLAY_EVENT_BUTTON_CLICK       0x01u  /**< Complete tap: press + release within bounds */
#define UDISPLAY_EVENT_SLIDER_CHANGE      0x02u
#define UDISPLAY_EVENT_TOGGLE_CHANGE      0x03u
#define UDISPLAY_EVENT_TEXT_SUBMIT        0x04u
#define UDISPLAY_EVENT_SELECTION_CHANGE   0x05u  /**< Dropdown selection changed */
#define UDISPLAY_EVENT_BUTTON_PRESS       0x06u  /**< Button pressed down */
#define UDISPLAY_EVENT_BUTTON_RELEASE     0x07u  /**< Button released */
/* v1.7 deprecated alias — remove in v2 */
#define UDISPLAY_EVENT_BUTTON_PRESS_LEGACY 0x01u

/* Property IDs */
#define UDISPLAY_PROP_ENABLED   0x01u
#define UDISPLAY_PROP_VISIBLE   0x02u
#define UDISPLAY_PROP_MODE      0x03u
#define UDISPLAY_PROP_STYLE     0x04u

/* ── Types ───────────────────────────────────────────────────────────────── */

/**
 * Transport mode. Controls how the library frames outbound messages and how
 * inbound data should be fed (see udisplay_feed).
 *
 * UDISPLAY_TRANSPORT_NONE (0) — no auto-framing; send callback receives raw
 *   protocol bytes. Use in unit tests or when the firmware handles framing.
 * UDISPLAY_TRANSPORT_BLE  (2) — outbound messages are BLE-fragmented using the
 *   v2.2 offset+packet_id scheme; send callback is called once per ATT fragment.
 * UDISPLAY_TRANSPORT_TCP  (1) — outbound messages are prepended with a u16_le
 *   length header; send callback is called once per framed message.
 */
typedef enum {
    UDISPLAY_TRANSPORT_NONE = 0,
    UDISPLAY_TRANSPORT_TCP  = 1,
    UDISPLAY_TRANSPORT_BLE  = 2
} udisplay_transport_t;

/** One live protocol session — defined below (see "Internal state layout"). */
typedef struct udisplay udisplay_t;

/** Event received from the client (user interacted with a widget). */
typedef struct {
    uint8_t  widget_id;    /**< Which widget generated the event */
    uint8_t  event_type;   /**< UDISPLAY_EVENT_* constant */
    union {
        float   slider_value;     /**< EVENT_SLIDER_CHANGE; always finite (NaN/±Inf and <4-byte payloads are dropped), range not checked */
        uint8_t toggle_state;     /**< EVENT_TOGGLE_CHANGE (0=off, 1=on); an empty payload is dropped */
        uint8_t selection_index;  /**< EVENT_SELECTION_CHANGE — 0-based item index; an empty payload is dropped, range not checked */
        struct {
            const char* str;    /**< EVENT_TEXT_SUBMIT — valid only during callback; not NUL-terminated. A payload whose length byte exceeds the text it carries is dropped */
            uint8_t     len;
        } text;
    };
} udisplay_event_t;

/**
 * Transport send function. Called by the library to transmit one
 * already-framed unit: one BLE ATT fragment, or one length-prefixed TCP
 * message. The library may call it many times in a row (once per fragment)
 * and possibly from inside the BLE host task, so it MUST NOT block.
 *
 * Contract: accept (copy) @p data before returning, or fail loudly (drop the
 * connection). Silently discarding a fragment corrupts the peer's
 * reassembly. On BLE the data characteristic uses INDICATE, which allows one
 * unconfirmed indication at a time: queue the fragments and send the next one
 * when the previous is confirmed. On NimBLE, the optional built-in backend
 * (libudisplay/udisplay_nimble.h) does all of this.
 */
typedef void (*udisplay_send_fn)(const uint8_t* data, uint16_t len, void* userdata);

/**
 * Event callback. Called when the client sends an EVENT message.
 * The event pointer is valid only for the duration of the callback.
 */
typedef void (*udisplay_event_fn)(const udisplay_event_t* event, void* userdata);

/** Called once when the client transitions to active state (first CLIENT_READY per connection). */
typedef void (*udisplay_ready_fn)(void* userdata);

/**
 * Called when the comms watchdog detects UDISPLAY_HB_MISS_MAX consecutive
 * misses — either missed HEARTBEAT echoes after the client is active, or a
 * stalled bootstrap (no HANDSHAKE_ACK / CLIENT_READY / chunk request) before
 * the client ever became active. The firmware's response in both cases is
 * typically the same: tear down the connection so the client can retry.
 */
typedef void (*udisplay_error_fn)(void* userdata);

/**
 * Arm the instance's one-shot timer to fire once after @p delay_ms. Arming an
 * already-armed timer restarts it. When it fires, the host calls
 * udisplay_timer_expired(ctx), serialized with the instance's other calls
 * like any other entry point (see the udisplay_t concurrency contract).
 *
 * Used by the BLE transport to retry the HELLO readiness probe every
 * UDISPLAY_BLE_HELLO_INTERVAL_MS until the client echoes it. The library
 * needs one timer per instance; the host creates it up front (e.g. a static
 * FreeRTOS timer) and maps @p ctx to it. Called from inside library calls, so
 * it MUST NOT block or call back into the library.
 */
typedef void (*udisplay_timer_start_fn)(udisplay_t* ctx, uint32_t delay_ms);

/** Disarm the instance's timer. Same rules as udisplay_timer_start_fn. A
 *  late expiry that races the stop is harmless: udisplay_timer_expired()
 *  ignores it. */
typedef void (*udisplay_timer_stop_fn)(udisplay_t* ctx);

/** Library configuration. Filled by the firmware using generated udisplay_ui.h. */
typedef struct {
    const uint8_t*  merkle_root;    /**< 32-byte Merkle root (UDISPLAY_MERKLE_ROOT) */
    const uint8_t* const* chunks;         /**< Chunk data pointers (UDISPLAY_CHUNKS) */
    const uint8_t* const* chunk_hashes;   /**< Per-chunk SHA-256 hashes (UDISPLAY_CHUNK_HASHES) */
    const uint16_t* chunk_lens;     /**< Actual byte count per chunk (UDISPLAY_CHUNK_LENS) */
    uint16_t        chunk_count;    /**< Total chunk count (UDISPLAY_CHUNK_COUNT) */
    udisplay_send_fn   send;            /**< Transport send callback */
    udisplay_event_fn  on_event;        /**< Widget event callback */
    udisplay_ready_fn  on_client_ready; /**< Called once on 0→1 active transition */
    udisplay_error_fn  on_comms_error;  /**< Called when watchdog fires (3 missed echoes) */
    void*              userdata;        /**< Passed through to callbacks */

    /* ── Optional authentication (proto 0x04+) ─────────────────────────────
     * Set auth_algo = UDISPLAY_AUTH_HMAC_SHA256 to require clients to prove knowledge
     * of a shared secret before bootstrap begins.  Leave as UDISPLAY_AUTH_NONE
     * (default zero-initialised value) to disable auth entirely.            */

    /** Hash algorithm to use. UDISPLAY_AUTH_NONE (0) disables auth. */
    uint8_t auth_algo;

    /**
     * Verify a client credential. Called when a HANDSHAKE_ACK(flags=1) arrives.
     * @param credential  32-byte value: HMAC-SHA256(key=password, message=salt)
     * @param hash_len    always 32
     * @param salt        the 32-byte challenge salt used for this attempt
     * @param userdata    opaque pointer from udisplay_config_t
     * @return  1 = accepted (device sends HANDSHAKE flags=0 with merkle_root)
     *          0 = rejected (device re-issues HANDSHAKE flags=1 with a fresh salt)
     *         -1 = disconnect (library clears connection state; transport close
     *              is the firmware's responsibility via its own transport API,
     *              except with the NimBLE backend, which closes the link itself)
     *
     * The credential and salt pointers are valid only during this callback.
     * MUST NOT call udisplay_on_disconnect() from within this callback.
     * NULL when auth_algo == UDISPLAY_AUTH_NONE.
     */
    int (*auth_check)(const uint8_t* credential, uint8_t hash_len,
                      const uint8_t* salt, void* userdata);

    /**
     * Fill buf with len cryptographically random bytes. Required when
     * auth_algo != UDISPLAY_AUTH_NONE. If NULL a deterministic fallback is
     * used — insecure; firmware MUST provide a real PRNG (ESP-IDF: esp_fill_random).
     */
    void (*fill_random)(uint8_t* buf, uint8_t len, void* userdata);

    /* ── Transport framing ───────────────────────────────────────────────────
     * Set transport to select automatic framing. Defaults to
     * UDISPLAY_TRANSPORT_NONE (0) for backward compatibility.              */

    /** Transport mode. Selects automatic outbound framing. */
    udisplay_transport_t transport;

    /**
     * BLE ATT data capacity per fragment in bytes (ATT payload minus 3 ATT
     * header bytes). Ignored when transport != UDISPLAY_TRANSPORT_BLE.
     * Defaults to UDISPLAY_BLE_MTU_PAYLOAD_DEFAULT (20) when set to 0.
     * Call udisplay_ble_set_mtu() after MTU negotiation to update at runtime.
     */
    uint16_t ble_mtu_payload;

    /* ── Timer (optional) ────────────────────────────────────────────────────
     * Host-provided one-shot timer, currently used only by the BLE HELLO
     * readiness probe. Leave both NULL to go without: the probe is then
     * retried from udisplay_heartbeat() instead, so a lost HELLO costs one
     * heartbeat period rather than UDISPLAY_BLE_HELLO_INTERVAL_MS.
     * Firmware using a generated wrapper can set them with
     * udisplay_set_timer() after init.                                     */

    udisplay_timer_start_fn timer_start;  /**< Arm the one-shot timer */
    udisplay_timer_stop_fn  timer_stop;   /**< Disarm it */
} udisplay_config_t;

/* ── Internal state layout (documented-internal, not opaque) ──────────────
 *
 * These types (chunk_server_t, ble_rx_t, tcp_rx_t, udisplay_t) define the
 * library's instance state. They are exposed here — rather than kept behind
 * a genuinely opaque type — specifically so firmware can statically allocate
 * a udisplay_t with no heap:
 *
 *   static udisplay_t g_ble_ctx;
 *   udisplay_init(&g_ble_ctx, &cfg);
 *
 * A truly opaque (forward-declared-only) type cannot be statically allocated
 * or measured with sizeof() by a caller — both of which no-heap ESP-IDF
 * firmware needs. The tradeoff (the same one mbedTLS and most embedded C
 * libraries make): encapsulation here is a documentation convention, not a
 * compiler-enforced boundary.
 *
 * DO NOT read or write these fields directly from firmware code. Use the
 * functions declared below. Field layout may change between versions.
 */

/** Chunk-server state — serves CHUNK_HEADER_RESPONSE/CHUNK_RESPONSE messages. */
typedef struct {
    const uint8_t* const* chunks;
    const uint8_t* const* chunk_hashes;
    const uint16_t*       chunk_lens;
    uint16_t              chunk_count;
} chunk_server_t;

/** BLE inbound reassembly state (v2.2 offset+packet_id scheme). */
typedef struct {
    uint8_t  buf[UDISPLAY_MAX_MSG_SIZE]; /**< Reassembly buffer */
    uint16_t len;             /**< Bytes accumulated so far */
    uint16_t msg_len;         /**< Total message length declared in first-fragment header */
    uint16_t expected_offset; /**< Next expected fragment byte offset */
    uint8_t  packet_id;       /**< packet_id from first fragment; expected on continuations */
    int      in_progress;     /**< 1 while reassembling; 0 when idle */
    int      overflow;        /**< Set on over-completion (cleared by ble_rx_reset) */
    uint8_t  flags;           /**< flags from first fragment (UDISPLAY_BLE_FLAGS_*) */
} ble_rx_t;

/** TCP inbound reassembly state (u16_le length-prefixed streaming). */
typedef struct {
    uint8_t  buf[UDISPLAY_RX_BUF_SIZE]; /**< Reassembly buffer (partial + in-flight bytes) */
    uint16_t used;                      /**< Bytes currently buffered */
} tcp_rx_t;

/**
 * One live uDisplay protocol session/connection. Each concurrently-live
 * session (e.g. a BLE setup UI and a WiFi full UI on one device) needs its
 * own instance. `sizeof(udisplay_t)` is roughly 2-2.5KB (dominated by
 * `msg_buf` at 1024B and `tx_buf` at 1026B) — budget instances accordingly
 * on RAM-constrained ESP32 variants (e.g. ESP32-C2 at 272KB total SRAM,
 * shared with the WiFi/BLE stacks themselves).
 *
 * Concurrency contract: different `udisplay_t` instances may be used
 * concurrently from different tasks/callbacks with no synchronization
 * needed — they share no state. Calls on the SAME instance must be
 * serialized by the caller (e.g. one FreeRTOS task owns one instance, or the
 * firmware provides its own mutex around that instance's calls). The
 * library does not lock internally — a lock held across the user callbacks
 * this library invokes (on_event, auth_check, fill_random) would risk
 * deadlock/reentrancy/blown interrupt latency, so the discipline is left to
 * the caller instead.
 */
struct udisplay {
    udisplay_config_t cfg;
    chunk_server_t    chunk_srv;
    /* Inbound reassembly: exactly one of {ble_rx, tcp_rx} is ever active for
     * the life of a connection (cfg.transport is fixed at udisplay_init()
     * and never changes), so they share one union rather than two
     * always-allocated arrays. */
    union {
        ble_rx_t ble_rx;
        tcp_rx_t tcp_rx;
    }                 rx;
    int               connected;
    int               active;              /**< 1 after CLIENT_READY received; 0 until then */
    uint8_t           comms_miss_count;    /**< Consecutive comms misses; watches BOOTSTRAP stalls
                                                 (resets on any bootstrap-progress message) and,
                                                 once active, missed HEARTBEAT echoes */
    uint8_t           msg_buf[UDISPLAY_MAX_MSG_SIZE];
    /* Auth state (proto 0x04) */
    uint8_t           auth_salt[32];       /**< Current challenge salt */
    uint8_t           awaiting_auth_ack;   /**< 1 after HANDSHAKE(flags=1) sent */
    uint8_t           pending_disconnect;  /**< Set when auth_check returns -1 */
    uint8_t           insecure_salt_ctr;   /**< Counter for the deterministic
                                                 fallback salt generator used only
                                                 when cfg.fill_random is NULL. Was a
                                                 function-local static before the
                                                 multi-instance refactor -- moved
                                                 in-struct so it can't race across
                                                 instances (the fallback path is
                                                 already documented insecure, but
                                                 the concurrency contract above
                                                 promises instances share no state,
                                                 and this field is what makes that
                                                 true even on the fallback path). */
    /* Transport framing */
    uint16_t          ble_mtu_payload;     /**< BLE ATT data bytes per fragment */
    uint8_t           ble_tx_packet_id;    /**< Per-connection outbound packet counter */
    uint8_t           ble_ready;           /**< 1 once the client echoed a HELLO; the protocol
                                                 (HANDSHAKE onwards) starts only after this */
    union {
        uint8_t ble_frag[517];                        /**< BLE outbound: one ATT fragment */
        uint8_t tcp_framed[UDISPLAY_MAX_MSG_SIZE + 2u]; /**< TCP outbound: length + payload */
    } tx_buf;
};

/* ── Lifecycle ───────────────────────────────────────────────────────────── */

/**
 * Initialise a udisplay_t instance. Must be called once before any other
 * function is called on @p ctx. @p ctx is caller-allocated (static, stack, or
 * heap — the library has no opinion); its storage must remain valid for the
 * instance's whole lifetime.
 */
void udisplay_init(udisplay_t* ctx, const udisplay_config_t* cfg);

/**
 * Call when a client connects (on BLE: once the client has subscribed to
 * indications on the data characteristic).
 *
 * TCP / TRANSPORT_NONE: immediately transmits a HANDSHAKE message via the
 * configured send callback.
 *
 * BLE: first verifies the application-level path in both directions. Sends a
 * HELLO transport control message and repeats it every
 * UDISPLAY_BLE_HELLO_INTERVAL_MS (via cfg.timer_start) until the client
 * echoes one back; only then is the HANDSHAKE sent. ATT-level confirmation of
 * an indication does not prove the client application received it: a HELLO
 * lost that way is simply sent again.
 */
void udisplay_on_connect(udisplay_t* ctx);

/** Call when the client disconnects. Resets bootstrap state and stops the timer. */
void udisplay_on_disconnect(udisplay_t* ctx);

/* ── Timer ───────────────────────────────────────────────────────────────── */

/**
 * Set (or replace) the timer callbacks after udisplay_init() — for firmware
 * that initialises through a generated wrapper, which leaves them NULL.
 * Call before udisplay_on_connect().
 */
void udisplay_set_timer(udisplay_t* ctx, udisplay_timer_start_fn start,
                        udisplay_timer_stop_fn stop);

/**
 * Call when the timer armed via cfg.timer_start fires. Expiries that arrive
 * after the timer was stopped or the connection closed are ignored.
 */
void udisplay_timer_expired(udisplay_t* ctx);

/* ── Transport-aware inbound feed ────────────────────────────────────────── */

/**
 * Feed raw inbound transport bytes into the library. Dispatches on the
 * transport configured via udisplay_init() (mirrors the outbound dispatch
 * in framed_send_raw()):
 *   UDISPLAY_TRANSPORT_BLE  — routed to udisplay_ble_feed() (v2.2 offset+
 *     packet_id reassembly).
 *   UDISPLAY_TRANSPORT_TCP  — internally buffers and reassembles u16_le
 *     length-prefixed frames (partial frames carry over between calls;
 *     multiple complete frames in one call are drained in a loop), then
 *     calls udisplay_on_message() per complete frame.
 *   UDISPLAY_TRANSPORT_NONE — @p data is treated as one already-complete,
 *     already-unframed message and passed straight to udisplay_on_message().
 *
 * Call this from your transport's receive callback (BLE GATT write on the
 * `control` characteristic, or TCP socket read) regardless of which
 * transport is configured — this is the one entry point firmware needs.
 *
 * @return 0 on success, -1 on a link error: a BLE framing violation (bad
 *         flags, length > UDISPLAY_MAX_MSG_SIZE, orphan continuation, wrong
 *         offset or packet_id, over-completion, malformed or unknown control
 *         message) or a TCP reassembly
 *         overflow. Both links are reliable and ordered, so this means a
 *         bug or corrupt state: the caller should drop the connection.
 *         Reassembly state has already been reset.
 */
int udisplay_feed(udisplay_t* ctx, const uint8_t* data, uint16_t len);

/* ── BLE transport ───────────────────────────────────────────────────────── */

/**
 * Feed a raw BLE ATT write into the library. Internally reassembles
 * fragmented messages (v2.2 offset+packet_id scheme) and calls
 * udisplay_on_message() when a complete message is ready.
 * @return 0 on success, -1 on a framing error (see udisplay_feed()).
 *
 * Lower-level primitive — most firmware should call udisplay_feed() instead
 * and let it dispatch here based on the configured transport.
 */
int udisplay_ble_feed(udisplay_t* ctx, const uint8_t* att_payload, uint16_t len);

/**
 * Update the BLE ATT MTU payload size after MTU negotiation.
 * @p mtu_payload = negotiated ATT MTU minus 3 (ATT header bytes).
 * Call this from your BLE_GAP_EVENT_MTU handler for optimal throughput.
 * @return 1 if accepted, 0 if @p mtu_payload is < 7 (too small to carry even
 *         a minimal fragment) or exceeds the library's fragment buffer
 *         capacity (517 bytes — the BLE 5.0 max ATT_MTU payload) — in
 *         either rejection case the previous value is retained unchanged.
 */
int udisplay_ble_set_mtu(udisplay_t* ctx, uint16_t mtu_payload);

/* ── Raw receive (tests / TRANSPORT_NONE) ────────────────────────────────── */

/**
 * Feed a complete (already-unframed) message directly.
 * Use this for TRANSPORT_NONE (unit tests, MockTransport pattern) or when
 * the firmware handles framing itself before calling this function.
 *
 * Messages are dropped unless a session is open (after udisplay_on_connect()
 * and, on BLE, after the HELLO echo). While an auth challenge is outstanding
 * only HANDSHAKE_ACK and HEARTBEAT are accepted, so on_client_ready and
 * on_event can't be reached without authenticating.
 */
void udisplay_on_message(udisplay_t* ctx, const uint8_t* msg, uint16_t len);

/* ── Heartbeat ───────────────────────────────────────────────────────────── */

/**
 * Send a HEARTBEAT message. Call from a periodic timer (recommended: every 5s).
 * Ignored if no client is connected.
 *
 * BLE, before the client has echoed a HELLO: sends no HEARTBEAT (the protocol
 * has not started), resends the HELLO if no timer is configured, and still
 * counts a watchdog miss — a client that never echoes triggers on_comms_error.
 */
void udisplay_heartbeat(udisplay_t* ctx);

/* ── State update senders ───────────────────────────────────────────────── */

/** Send a float32 value for a widget. NaN and ±Inf are not sent (float32
 *  values on the wire are always finite); send a string instead to show a
 *  fault such as a missing sensor reading. */
void udisplay_send_float(udisplay_t* ctx, uint8_t widget_id, float value);

/** Send an int32 value for a widget. */
void udisplay_send_int(udisplay_t* ctx, uint8_t widget_id, int32_t value);

/** Send a boolean (uint8) value for a widget. */
void udisplay_send_bool(udisplay_t* ctx, uint8_t widget_id, uint8_t value);

/** Send a uint8 value for a widget (e.g. dropdown selection index). */
void udisplay_send_uint8(udisplay_t* ctx, uint8_t widget_id, uint8_t value);

/** Send a string value for a widget. @p len must be ≤ 255. */
void udisplay_send_string(udisplay_t* ctx, uint8_t widget_id, const char* str, uint8_t len);

/* ── Property commands ──────────────────────────────────────────────────── */

/**
 * Send SET_PROPERTY command to the client.
 * Overrides a runtime property of widget @p target_id with a uint8 value.
 */
void udisplay_set_property(udisplay_t* ctx, uint8_t target_id, uint8_t property_id,
                            uint8_t value);

/**
 * Send RESET_PROPERTY command to the client.
 * Restores widget @p target_id's @p property_id to its YAML-defined default.
 */
void udisplay_reset_property(udisplay_t* ctx, uint8_t target_id, uint8_t property_id);

/* ── BLE framing utilities (exposed for transport adapters and tests) ─────── */

/**
 * Fragment @p msg_len bytes from @p msg into BLE ATT payloads using the
 * v2.2 offset+packet_id scheme. Each fragment fits within @p mtu_payload
 * bytes (ATT payload = negotiated_mtu - 3). @p packet_id is embedded in every
 * fragment header; the caller is responsible for incrementing it per message.
 *
 * @p frag_buf must be at least @p mtu_payload bytes. The caller owns the buffer
 * (pass a stack or static allocation; the library provides s.tx_buf.ble_frag).
 *
 * Calls @p emit once per fragment. @p userdata is forwarded to @p emit.
 * Minimum effective @p mtu_payload is 7 (6-byte header + 1 payload byte).
 *
 * This is a stateless utility function — it does not take a udisplay_t
 * context, since it has no instance state of its own.
 */
void udisplay_ble_fragment(const uint8_t* msg, uint16_t msg_len,
                            uint16_t mtu_payload, uint8_t packet_id,
                            uint8_t* frag_buf, uint16_t frag_buf_cap,
                            void (*emit)(const uint8_t* frag, uint16_t frag_len, void* ud),
                            void* userdata);

/* ── TCP framing utilities ──────────────────────────────────────────────── */

/**
 * Prepend a u16_le length prefix to @p msg and write the framed message to
 * @p out (which must have capacity @p out_cap ≥ msg_len + 2).
 * Returns total bytes written (msg_len + 2), or 0 if @p out_cap is too small.
 *
 * Stateless utility function — no udisplay_t context needed.
 */
uint16_t udisplay_tcp_frame(uint8_t* out, uint16_t out_cap,
                             const uint8_t* msg, uint16_t msg_len);

/**
 * Parse a u16_le length-prefixed TCP buffer.
 * Returns true and sets *msg_out / *msg_len_out on success.
 * Returns false if @p buf_len < 2 or < 2 + declared payload length.
 *
 * Stateless utility function — no udisplay_t context needed.
 */
int udisplay_tcp_unframe(const uint8_t* buf, uint16_t buf_len,
                          const uint8_t** msg_out, uint16_t* msg_len_out);

#ifdef __cplusplus
}
#endif
