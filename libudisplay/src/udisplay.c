// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Attila Agas

#include "libudisplay/udisplay.h"
#include "protocol.h"
#include "chunk_server.h"
#include "framing.h"
#include <string.h>

// Library version
const char *udisplay_version(void)
{
    return UDISPLAY_VERSION_STRING;
}

/* ── Internal helpers ────────────────────────────────────────────────────── */

/* Fragment one BLE message (protocol or transport control) and emit it. */
static void ble_send(udisplay_t* ctx, const uint8_t* msg, uint16_t len, uint8_t flags)
{
    uint16_t mtu = ctx->ble_mtu_payload;
    if (mtu < 7u) mtu = UDISPLAY_BLE_MTU_PAYLOAD_DEFAULT;
    ble_fragment(msg, len, mtu, ctx->ble_tx_packet_id, flags,
                 ctx->tx_buf.ble_frag, (uint16_t)sizeof(ctx->tx_buf.ble_frag),
                 ctx->cfg.send, ctx->cfg.userdata);
    ctx->ble_tx_packet_id++;
}

/* Route a complete protocol message through transport framing.
 * always=1: send even before ctx->active (bootstrap); always=0: require active. */
static void framed_send_raw(udisplay_t* ctx, const uint8_t* msg, uint16_t len, int always)
{
    if (!ctx->connected || !ctx->cfg.send || len == 0) return;
    if (!always && !ctx->active) return;

    switch (ctx->cfg.transport) {
        case UDISPLAY_TRANSPORT_BLE:
            /* No protocol traffic until the HELLO readiness check passed. */
            if (!ctx->ble_ready) return;
            ble_send(ctx, msg, len, UDISPLAY_BLE_FLAGS_DATA);
            break;
        case UDISPLAY_TRANSPORT_TCP: {
            uint16_t n = udisplay_tcp_frame(ctx->tx_buf.tcp_framed,
                                             (uint16_t)sizeof(ctx->tx_buf.tcp_framed),
                                             msg, len);
            if (n > 0) {
                ctx->cfg.send(ctx->tx_buf.tcp_framed, n, ctx->cfg.userdata);
            }
            break;
        }
        default: /* TRANSPORT_NONE */
            ctx->cfg.send(msg, len, ctx->cfg.userdata);
            break;
    }
}

static void do_send(udisplay_t* ctx, const uint8_t* msg, uint16_t len)
{
    framed_send_raw(ctx, msg, len, 0);
}

static void do_send_always(udisplay_t* ctx, const uint8_t* msg, uint16_t len)
{
    framed_send_raw(ctx, msg, len, 1);
}

static void dispatch_event(udisplay_t* ctx, const proto_inbound_t* in)
{
    if (!ctx->cfg.on_event) return;

    udisplay_event_t ev;
    ev.widget_id  = in->event.widget_id;
    ev.event_type = in->event.event_type;

    const uint8_t* payload = in->event.payload;
    uint8_t        plen    = in->event.payload_len;

    switch (ev.event_type) {
        case UDISPLAY_EVENT_SLIDER_CHANGE:
            /* Drop a truncated payload rather than substituting 0.0: a
             * malformed event must not look like a real move to zero.
             * Trailing bytes past the float32 are ignored. */
            if (plen < 4u) return;
            {
                uint32_t bits = (uint32_t)payload[0]
                              | ((uint32_t)payload[1] << 8u)
                              | ((uint32_t)payload[2] << 16u)
                              | ((uint32_t)payload[3] << 24u);
                /* Drop NaN/±Inf (exponent bits all set) before they reach
                 * the application: NaN slips past ordinary range clamps
                 * since every comparison with it is false. Checked on the
                 * raw bits so it holds under -ffast-math and needs no
                 * libm. TODO-058. */
                if ((bits & 0x7F800000u) == 0x7F800000u) return;
                memcpy(&ev.slider_value, &bits, 4);
            }
            break;

        /* A malformed payload is dropped like a truncated SLIDER_CHANGE,
         * never delivered as a fabricated value: an empty TOGGLE_CHANGE is
         * not "off", an empty SELECTION_CHANGE is not the first item
         * (TODO-062). Trailing bytes are ignored. */
        case UDISPLAY_EVENT_TOGGLE_CHANGE:
            if (plen < 1u) return;
            ev.toggle_state = payload[0];
            break;

        case UDISPLAY_EVENT_TEXT_SUBMIT:
            /* [len][len bytes]: a length byte claiming more text than the
             * payload carries would hand the application a length that
             * reads past the received bytes. */
            if (plen < 1u || payload[0] > plen - 1u) return;
            ev.text.len = payload[0];
            ev.text.str = (ev.text.len > 0u) ? (const char*)(payload + 1) : "";
            break;

        case UDISPLAY_EVENT_SELECTION_CHANGE:
            if (plen < 1u) return;
            ev.selection_index = payload[0];
            break;

        case UDISPLAY_EVENT_BUTTON_CLICK:
        case UDISPLAY_EVENT_BUTTON_PRESS:
        case UDISPLAY_EVENT_BUTTON_RELEASE:
            /* no payload; forwarded as-is */
            break;

        default:
            /* unknown types forwarded as-is */
            break;
    }

    ctx->cfg.on_event(&ev, ctx->cfg.userdata);
}

/* ── Public API ──────────────────────────────────────────────────────────── */

/* Reset whichever inbound reassembly state is active for cfg.transport.
 * ctx->rx is a union (ble_rx and tcp_rx never active simultaneously — see the
 * udisplay_t comment in udisplay.h), so only the current transport's member
 * is meaningful to reset. */
static void rx_reset(udisplay_t* ctx)
{
    if (ctx->cfg.transport == UDISPLAY_TRANSPORT_BLE) {
        ble_rx_reset(&ctx->rx.ble_rx);
    } else if (ctx->cfg.transport == UDISPLAY_TRANSPORT_TCP) {
        tcp_rx_reset(&ctx->rx.tcp_rx);
    }
}

void udisplay_init(udisplay_t* ctx, const udisplay_config_t* cfg)
{
    memcpy(&ctx->cfg, cfg, sizeof(*cfg));
    chunk_server_init(&ctx->chunk_srv,
                      cfg->chunks,
                      cfg->chunk_hashes,
                      cfg->chunk_lens,
                      cfg->chunk_count);
    rx_reset(ctx);
    ctx->connected       = 0;
    ctx->ble_mtu_payload = (cfg->ble_mtu_payload >= 7u)
                        ? cfg->ble_mtu_payload
                        : UDISPLAY_BLE_MTU_PAYLOAD_DEFAULT;
}

static void fill_auth_salt(udisplay_t* ctx)
{
    if (ctx->cfg.fill_random) {
        ctx->cfg.fill_random(ctx->auth_salt, 32u, ctx->cfg.userdata);
    } else {
        /* Insecure deterministic fallback — firmware MUST provide fill_random.
         * Counter lives in ctx (not a function-local static) so it can't race
         * across instances -- see udisplay_t's insecure_salt_ctr field. */
        uint8_t i;
        for (i = 0u; i < 32u; i++) {
            ctx->auth_salt[i] = ++ctx->insecure_salt_ctr ^ (uint8_t)(i * 7u);
        }
    }
}

/* Start the uDisplay protocol: send the first HANDSHAKE (auth challenge or
 * normal). On BLE this runs only once the transport is ready. */
static void protocol_start(udisplay_t* ctx)
{
    if (ctx->cfg.auth_algo != UDISPLAY_AUTH_NONE) {
        fill_auth_salt(ctx);
        ctx->awaiting_auth_ack = 1;
        uint16_t n = proto_handshake_auth(ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE,
                                           ctx->cfg.auth_algo, ctx->auth_salt);
        if (n > 0) {
            framed_send_raw(ctx, ctx->msg_buf, n, 1);
        }
    } else {
        uint16_t n = proto_handshake(ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE,
                                      ctx->cfg.merkle_root, ctx->cfg.chunk_count);
        if (n > 0) {
            framed_send_raw(ctx, ctx->msg_buf, n, 1);
        }
    }
}

/* ── BLE transport readiness (HELLO) ─────────────────────────────────────────
 * Lives entirely in the transport layer: the protocol state machine above
 * never sees HELLO, and protocol_start() is simply deferred until the client
 * has echoed one. */

static int ble_hello_pending(const udisplay_t* ctx)
{
    return ctx->connected && ctx->cfg.transport == UDISPLAY_TRANSPORT_BLE
        && !ctx->ble_ready;
}

static void ble_send_hello(udisplay_t* ctx)
{
    static const uint8_t hello = UDISPLAY_BLE_CTRL_HELLO;
    if (!ctx->cfg.send) return;
    ble_send(ctx, &hello, 1u, UDISPLAY_BLE_FLAGS_CONTROL);
}

/* Send a HELLO and schedule the next attempt. */
static void ble_hello_attempt(udisplay_t* ctx)
{
    ble_send_hello(ctx);
    if (ctx->cfg.timer_start)
        ctx->cfg.timer_start(ctx, UDISPLAY_BLE_HELLO_INTERVAL_MS);
}

/* Handle a reassembled flags=CONTROL message. Returns -1 on a link error. */
static int ble_on_control(udisplay_t* ctx, const uint8_t* msg, uint16_t len)
{
    if (len != 1u || msg[0] != UDISPLAY_BLE_CTRL_HELLO) return -1;

    /* A HELLO from the client is the echo of one of ours. Echoes of HELLOs
     * that were still in flight when the first one came back are ignored. */
    if (!ble_hello_pending(ctx)) return 0;

    ctx->ble_ready        = 1;
    ctx->comms_miss_count = 0;
    if (ctx->cfg.timer_stop) ctx->cfg.timer_stop(ctx);
    protocol_start(ctx);
    return 0;
}

void udisplay_on_connect(udisplay_t* ctx)
{
    ctx->connected          = 1;
    ctx->active             = 0;
    ctx->comms_miss_count   = 0;
    ctx->awaiting_auth_ack  = 0;
    ctx->pending_disconnect = 0;
    ctx->ble_tx_packet_id   = 0;
    ctx->ble_ready          = 0;
    rx_reset(ctx);

    if (ctx->cfg.transport == UDISPLAY_TRANSPORT_BLE) {
        ble_hello_attempt(ctx);
    } else {
        protocol_start(ctx);
    }
}

void udisplay_on_disconnect(udisplay_t* ctx)
{
    if (ble_hello_pending(ctx) && ctx->cfg.timer_stop) ctx->cfg.timer_stop(ctx);
    ctx->ble_ready          = 0;
    ctx->connected          = 0;
    ctx->active             = 0;
    ctx->comms_miss_count   = 0;
    ctx->awaiting_auth_ack  = 0;
    ctx->pending_disconnect = 0;
    ctx->ble_tx_packet_id   = 0;
    rx_reset(ctx);
}

void udisplay_set_timer(udisplay_t* ctx, udisplay_timer_start_fn start,
                        udisplay_timer_stop_fn stop)
{
    ctx->cfg.timer_start = start;
    ctx->cfg.timer_stop  = stop;
}

void udisplay_timer_expired(udisplay_t* ctx)
{
    /* The timer's only user is the HELLO retry; anything else is a stale
     * expiry that raced timer_stop. */
    if (ble_hello_pending(ctx)) ble_hello_attempt(ctx);
}

int udisplay_ble_feed(udisplay_t* ctx, const uint8_t* att_payload, uint16_t len)
{
    ble_rx_status_t status = ble_rx_feed(&ctx->rx.ble_rx, att_payload, len);
    if (status == BLE_RX_DONE) {
        int rc = 0;
        if (ctx->rx.ble_rx.flags == UDISPLAY_BLE_FLAGS_CONTROL) {
            rc = ble_on_control(ctx, ctx->rx.ble_rx.buf, ctx->rx.ble_rx.len);
        } else {
            udisplay_on_message(ctx, ctx->rx.ble_rx.buf, ctx->rx.ble_rx.len);
        }
        ble_rx_reset(&ctx->rx.ble_rx);
        return rc;
    } else if (status == BLE_RX_ERROR) {
        ble_rx_reset(&ctx->rx.ble_rx);
        return -1;
    }
    return 0;
}

int udisplay_ble_set_mtu(udisplay_t* ctx, uint16_t mtu_payload)
{
    if (mtu_payload < 7u) return 0;
    if (mtu_payload > (uint16_t)sizeof(ctx->tx_buf.ble_frag)) return 0;
    ctx->ble_mtu_payload = mtu_payload;
    return 1;
}

static void on_tcp_message(const uint8_t* msg, uint16_t msg_len, void* ud)
{
    udisplay_t* ctx = (udisplay_t*)ud;
    udisplay_on_message(ctx, msg, msg_len);
}

int udisplay_feed(udisplay_t* ctx, const uint8_t* data, uint16_t len)
{
    switch (ctx->cfg.transport) {
        case UDISPLAY_TRANSPORT_BLE:
            return udisplay_ble_feed(ctx, data, len);
        case UDISPLAY_TRANSPORT_TCP:
            if (tcp_rx_feed(&ctx->rx.tcp_rx, data, len, on_tcp_message, ctx) != 0) {
                /* Overflow: stream desynced, cannot recover byte-by-byte. */
                tcp_rx_reset(&ctx->rx.tcp_rx);
                return -1;
            }
            break;
        default: /* TRANSPORT_NONE */
            udisplay_on_message(ctx, data, len);
            break;
    }
    return 0;
}

/* Whether the session has reached the point where the client may speak:
 * connected and, on BLE, past the HELLO check, so the first HANDSHAKE has
 * gone out. Before that a well-behaved client has nothing to say. */
static int session_open(const udisplay_t* ctx)
{
    if (!ctx->connected) return 0;
    if (ctx->cfg.transport == UDISPLAY_TRANSPORT_BLE && !ctx->ble_ready) return 0;
    return 1;
}

/* While an auth challenge is outstanding the client may only answer it
 * (HANDSHAKE_ACK) or echo heartbeats. CLIENT_READY, chunk requests and
 * events are dropped, so a client that skips authentication can neither
 * read the UI nor reach on_client_ready/on_event. A legitimate client gets
 * the merkle root only after auth, so it never sends them earlier. */
static int allowed_during_auth(proto_inbound_type_t type)
{
    return type == PROTO_HANDSHAKE_ACK || type == PROTO_HEARTBEAT;
}

void udisplay_on_message(udisplay_t* ctx, const uint8_t* msg, uint16_t len)
{
    proto_inbound_t in;
    if (!session_open(ctx)) return;
    if (!proto_parse(msg, len, &in)) return;
    if (ctx->awaiting_auth_ack && !allowed_during_auth(in.type)) return;

    switch (in.type) {
        case PROTO_HANDSHAKE_ACK:
            /* Bootstrap-progress signal: proves the client is still there,
             * even though it hasn't reached CLIENT_READY yet. */
            ctx->comms_miss_count = 0;
            if (ctx->awaiting_auth_ack) {
                /* Validate flags: must echo 0x01 while we're in auth phase */
                if (in.handshake_ack.flags != 0x01u || !in.handshake_ack.credential) {
                    /* Misbehaving client — silently clear connection state */
                    ctx->connected         = 0;
                    ctx->active            = 0;
                    ctx->awaiting_auth_ack = 0;
                    rx_reset(ctx);
                    break;
                }
                int result = ctx->cfg.auth_check(
                    in.handshake_ack.credential, 32u,
                    ctx->auth_salt, ctx->cfg.userdata);
                if (result == 1) {
                    /* Auth passed: clear auth gate and send normal HANDSHAKE */
                    ctx->awaiting_auth_ack = 0;
                    uint16_t n = proto_handshake(ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE,
                                                  ctx->cfg.merkle_root, ctx->cfg.chunk_count);
                    if (n > 0) {
                        framed_send_raw(ctx, ctx->msg_buf, n, 1);
                    }
                } else if (result == 0) {
                    /* Auth failed: issue fresh salt, re-send auth challenge */
                    fill_auth_salt(ctx);
                    uint16_t n = proto_handshake_auth(ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE,
                                                       ctx->cfg.auth_algo, ctx->auth_salt);
                    if (n > 0) {
                        framed_send_raw(ctx, ctx->msg_buf, n, 1);
                    }
                } else {
                    /* result == -1: disconnect requested by firmware.
                     * Do NOT call on_disconnect() here — re-entrant state mutation.
                     * Set flag; state is cleared after the switch. */
                    ctx->pending_disconnect = 1;
                }
            }
            /* If !awaiting_auth_ack: normal no-auth ACK, nothing to do */
            break;

        case PROTO_CLIENT_READY:
            /* Reset unconditionally: CLIENT_READY is itself proof of life,
             * so bootstrap-phase misses must not carry over and combine
             * with post-active misses to fire spuriously right after the
             * transition. */
            ctx->comms_miss_count = 0;
            if (!ctx->active) {
                ctx->active = 1;
                if (ctx->cfg.on_client_ready)
                    ctx->cfg.on_client_ready(ctx->cfg.userdata);
            }
            break;

        case PROTO_HEARTBEAT:
            ctx->comms_miss_count = 0;
            break;

        case PROTO_CHUNK_HEADER_REQUEST: {
            ctx->comms_miss_count = 0;   /* bootstrap-progress signal */
            uint16_t n = chunk_server_header_response(
                &ctx->chunk_srv, ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE, in.chunk_idx);
            do_send_always(ctx, ctx->msg_buf, n);   /* bootstrap: active may be 0 */
            break;
        }

        case PROTO_CHUNK_REQUEST: {
            ctx->comms_miss_count = 0;   /* bootstrap-progress signal */
            uint16_t n = chunk_server_respond(
                &ctx->chunk_srv, ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE, in.chunk_idx);
            do_send_always(ctx, ctx->msg_buf, n);   /* bootstrap: active may be 0 */
            break;
        }

        case PROTO_EVENT:
            if (ctx->active) dispatch_event(ctx, &in);
            break;

        default:
            break;
    }

    if (ctx->pending_disconnect) {
        ctx->pending_disconnect = 0;
        ctx->connected          = 0;
        ctx->active             = 0;
        ctx->awaiting_auth_ack  = 0;
        ctx->comms_miss_count   = 0;
        rx_reset(ctx);
        /* Transport close is firmware's responsibility via its own transport API */
    }
}

/*
 * Single miss-count watchdog covering every connection phase:
 *   - BLE HELLO (connected=1, ble_ready=0): resets when the HELLO echo
 *     arrives (see ble_on_control) — a client that never echoes is dropped.
 *   - BOOTSTRAP (connected=1, active=0): resets on HANDSHAKE_ACK,
 *     CLIENT_READY, CHUNK_HEADER_REQUEST, CHUNK_REQUEST (see
 *     udisplay_on_message) — any sign the client is still bootstrapping.
 *   - ACTIVE (connected=1, active=1): resets only on HEARTBEAT echo,
 *     unchanged from the original post-active-only watchdog.
 * The phases are sequential within a connection, so one counter and one
 * threshold (UDISPLAY_HB_MISS_MAX) serve them all.
 */
void udisplay_heartbeat(udisplay_t* ctx)
{
    if (ble_hello_pending(ctx)) {
        /* Protocol not started yet: no HEARTBEAT. Without a timer this is
         * the HELLO retry; the watchdog below still counts the miss. */
        if (!ctx->cfg.timer_start) ble_send_hello(ctx);
    } else {
        uint16_t n = proto_heartbeat(ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE);
        do_send_always(ctx, ctx->msg_buf, n);
    }

    if (ctx->connected && ctx->comms_miss_count < UDISPLAY_HB_MISS_MAX) {
        if (++ctx->comms_miss_count == UDISPLAY_HB_MISS_MAX) {
            if (ctx->cfg.on_comms_error)
                ctx->cfg.on_comms_error(ctx->cfg.userdata);
        }
    }
}

void udisplay_send_float(udisplay_t* ctx, uint8_t widget_id, float value)
{
    /* float32 values on the wire are finite (docs/protocol.md): drop NaN
     * and ±Inf here, as dispatch_event drops them inbound, so a sensor
     * fault never reaches the client as a number. Checked on the raw bits
     * so it holds under -ffast-math and needs no libm. TODO-062. */
    uint32_t bits;
    memcpy(&bits, &value, 4);
    if ((bits & 0x7F800000u) == 0x7F800000u) return;
    uint16_t n = proto_state_float(ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE, widget_id, value);
    do_send(ctx, ctx->msg_buf, n);
}

void udisplay_send_int(udisplay_t* ctx, uint8_t widget_id, int32_t value)
{
    uint16_t n = proto_state_int32(ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE, widget_id, value);
    do_send(ctx, ctx->msg_buf, n);
}

void udisplay_send_bool(udisplay_t* ctx, uint8_t widget_id, uint8_t value)
{
    uint16_t n = proto_state_uint8(ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE, widget_id, value);
    do_send(ctx, ctx->msg_buf, n);
}

void udisplay_send_uint8(udisplay_t* ctx, uint8_t widget_id, uint8_t value)
{
    uint16_t n = proto_state_uint8(ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE, widget_id, value);
    do_send(ctx, ctx->msg_buf, n);
}

void udisplay_send_string(udisplay_t* ctx, uint8_t widget_id, const char* str, uint8_t len)
{
    uint16_t n = proto_state_string(ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE, widget_id, str, len);
    do_send(ctx, ctx->msg_buf, n);
}

void udisplay_set_property(udisplay_t* ctx, uint8_t target_id, uint8_t property_id,
                            uint8_t value)
{
    uint16_t n = proto_set_property(ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE,
                                     target_id, property_id, value);
    do_send(ctx, ctx->msg_buf, n);
}

void udisplay_reset_property(udisplay_t* ctx, uint8_t target_id, uint8_t property_id)
{
    uint16_t n = proto_reset_property(ctx->msg_buf, UDISPLAY_MAX_MSG_SIZE,
                                       target_id, property_id);
    do_send(ctx, ctx->msg_buf, n);
}
