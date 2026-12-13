/**
 * udisplay dispatch layer tests.
 *
 * Verifies the active-state gating introduced by CLIENT_READY (0x02):
 *   - EVENT messages are dispatched only when active=1.
 *   - STATE_UPDATE sends are blocked when active=0.
 *   - HEARTBEAT is always sent when connected (bypasses active gate).
 *   - active resets to 0 on connect and on disconnect.
 *   - SLIDER_CHANGE events carrying NaN/±Inf are dropped (TODO-058).
 *
 * Also verifies the shared comms-miss watchdog (TODO-014): it now covers
 * BOOTSTRAP stalls (connected=1, active=0) in addition to the original
 * post-active missed-heartbeat-echo case, sharing one counter and
 * threshold (UDISPLAY_HB_MISS_MAX) since the two phases are mutually
 * exclusive per connection.
 */
#include <gtest/gtest.h>
#include "libudisplay/udisplay.h"
#include "protocol.h"
#include <cstring>
#include <limits>
#include <string>
#include <vector>

/* ── Minimal chunk fixture (1 dummy chunk) ───────────────────────────────── */

static const uint8_t kDummyChunk[256]  = {};
static const uint8_t kDummyHash[32]    = {};
static const uint8_t kDummyRoot[32]    = {};
static const uint8_t* kChunks[1]       = { kDummyChunk };
static const uint8_t* kHashes[1]       = { kDummyHash  };
static const uint16_t kLens[1]         = { 50u };

/* ── Test fixture ────────────────────────────────────────────────────────── */

struct Sent {
    std::vector<uint8_t> data;
};

static void on_send(const uint8_t* d, uint16_t n, void* ud)
{
    auto* v = static_cast<std::vector<Sent>*>(ud);
    v->push_back({ std::vector<uint8_t>(d, d + n) });
}

static int g_event_calls = 0;
static int g_ready_calls = 0;
static int g_error_calls = 0;
static udisplay_event_t g_last_event{};
static std::string g_last_text;   /* ev->text.str is valid only during the callback */

static void on_event(const udisplay_event_t* ev, void*)
{
    ++g_event_calls;
    g_last_event = *ev;
    if (ev->event_type == UDISPLAY_EVENT_TEXT_SUBMIT)
        g_last_text.assign(ev->text.str, ev->text.len);
}

static void on_ready(void*)
{
    ++g_ready_calls;
}

static void on_comms_error(void*)
{
    ++g_error_calls;
}

class UDisplayTest : public ::testing::Test {
protected:
    udisplay_t ctx_{};
    std::vector<Sent> sent;

    void SetUp() override {
        g_event_calls = 0;
        g_ready_calls = 0;
        g_error_calls = 0;
        g_last_event  = udisplay_event_t{};
        g_last_text.clear();
        sent.clear();

        udisplay_config_t cfg{};
        cfg.merkle_root      = kDummyRoot;
        cfg.chunks           = kChunks;
        cfg.chunk_hashes     = kHashes;
        cfg.chunk_lens       = kLens;
        cfg.chunk_count      = 1u;
        cfg.send             = on_send;
        cfg.on_event         = on_event;
        cfg.on_client_ready  = on_ready;
        cfg.on_comms_error   = on_comms_error;
        cfg.userdata         = &sent;

        udisplay_init(&ctx_, &cfg);
    }

    /* Helper: feed one raw message */
    void feed(std::initializer_list<uint8_t> bytes) {
        std::vector<uint8_t> v(bytes);
        udisplay_on_message(&ctx_, v.data(), static_cast<uint16_t>(v.size()));
    }

    /* Helper: build a minimal EVENT (button press on widget 0x10) */
    static std::vector<uint8_t> make_event() {
        /* MSG_EVENT=0x31, widget_id=0x10, event_type=0x01 (button) */
        return { 0x31u, 0x10u, 0x01u };
    }
};

/* ── Tests ───────────────────────────────────────────────────────────────── */

TEST_F(UDisplayTest, ClientReady_SetsActive)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });   /* CLIENT_READY */

    /* EVENT should now be dispatched */
    auto ev = make_event();
    udisplay_on_message(&ctx_, ev.data(), static_cast<uint16_t>(ev.size()));
    EXPECT_EQ(g_event_calls, 1);
}

TEST_F(UDisplayTest, ClientReady_Idempotent)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed({ 0x02u });   /* second CLIENT_READY */

    auto ev = make_event();
    udisplay_on_message(&ctx_, ev.data(), static_cast<uint16_t>(ev.size()));
    EXPECT_EQ(g_event_calls, 1);
    EXPECT_EQ(g_ready_calls, 1);   /* on_client_ready fires exactly once */
}

TEST_F(UDisplayTest, Event_DroppedBeforeActive)
{
    udisplay_on_connect(&ctx_);
    /* No CLIENT_READY — active=0 */
    auto ev = make_event();
    udisplay_on_message(&ctx_, ev.data(), static_cast<uint16_t>(ev.size()));
    EXPECT_EQ(g_event_calls, 0);
}

TEST_F(UDisplayTest, Event_DispatchedAfterActive)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });   /* CLIENT_READY → active=1 */
    auto ev = make_event();
    udisplay_on_message(&ctx_, ev.data(), static_cast<uint16_t>(ev.size()));
    EXPECT_EQ(g_event_calls, 1);
}

/* ── SLIDER_CHANGE non-finite rejection (TODO-058) ───────────────────────── */

/* Feed a SLIDER_CHANGE on widget 0x11 whose float32 payload has the given
 * IEEE-754 bit pattern (little-endian on the wire). */
static void feed_slider_bits(udisplay_t* ctx, uint32_t bits)
{
    uint8_t msg[7] = { 0x31u, 0x11u, 0x02u,
                       (uint8_t)bits, (uint8_t)(bits >> 8u),
                       (uint8_t)(bits >> 16u), (uint8_t)(bits >> 24u) };
    udisplay_on_message(ctx, msg, (uint16_t)sizeof(msg));
}

TEST_F(UDisplayTest, SliderChange_FiniteValueDispatched)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed_slider_bits(&ctx_, 0x42960000u);   /* 75.0f */
    ASSERT_EQ(g_event_calls, 1);
    EXPECT_EQ(g_last_event.widget_id, 0x11u);
    EXPECT_EQ(g_last_event.event_type, UDISPLAY_EVENT_SLIDER_CHANGE);
    EXPECT_FLOAT_EQ(g_last_event.slider_value, 75.0f);
}

TEST_F(UDisplayTest, SliderChange_NaNDropped)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed_slider_bits(&ctx_, 0x7FC00000u);   /* quiet NaN */
    feed_slider_bits(&ctx_, 0xFFC00000u);   /* negative quiet NaN */
    feed_slider_bits(&ctx_, 0x7F800001u);   /* signaling NaN */
    feed_slider_bits(&ctx_, 0xFFFFFFFFu);   /* NaN, all mantissa bits set */
    EXPECT_EQ(g_event_calls, 0);
}

TEST_F(UDisplayTest, SliderChange_PositiveInfinityDropped)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed_slider_bits(&ctx_, 0x7F800000u);   /* +Inf */
    EXPECT_EQ(g_event_calls, 0);
}

TEST_F(UDisplayTest, SliderChange_NegativeInfinityDropped)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed_slider_bits(&ctx_, 0xFF800000u);   /* -Inf */
    EXPECT_EQ(g_event_calls, 0);
}

TEST_F(UDisplayTest, SliderChange_FiniteExtremesDispatched)
{
    /* Boundary values next to the non-finite encodings must still pass. */
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed_slider_bits(&ctx_, 0x7F7FFFFFu);   /* FLT_MAX */
    EXPECT_EQ(g_last_event.slider_value, std::numeric_limits<float>::max());
    feed_slider_bits(&ctx_, 0xFF7FFFFFu);   /* -FLT_MAX */
    EXPECT_EQ(g_last_event.slider_value, -std::numeric_limits<float>::max());
    feed_slider_bits(&ctx_, 0x00000001u);   /* smallest positive subnormal */
    EXPECT_GT(g_last_event.slider_value, 0.0f);
    feed_slider_bits(&ctx_, 0x80000000u);   /* -0.0f */
    uint32_t out = 0;
    std::memcpy(&out, &g_last_event.slider_value, 4);
    EXPECT_EQ(out, 0x80000000u);            /* sign bit preserved */
    EXPECT_EQ(g_event_calls, 4);
}

TEST_F(UDisplayTest, SliderChange_TrailingBytesIgnored)
{
    /* Only payload[0..3] is the float; extra bytes don't affect the check. */
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed({ 0x31u, 0x11u, 0x02u, 0x00u, 0x00u, 0xC0u, 0x7Fu, 0xAAu });  /* NaN + junk */
    EXPECT_EQ(g_event_calls, 0);
    feed({ 0x31u, 0x11u, 0x02u, 0x00u, 0x00u, 0x80u, 0x3Fu, 0xFFu });  /* 1.0f + junk */
    ASSERT_EQ(g_event_calls, 1);
    EXPECT_FLOAT_EQ(g_last_event.slider_value, 1.0f);
}

TEST_F(UDisplayTest, SliderChange_DropDoesNotWedgeLaterEvents)
{
    /* A rejected value drops only that one event; the next valid one is
     * delivered normally. */
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed_slider_bits(&ctx_, 0x7FC00000u);   /* NaN — dropped */
    feed_slider_bits(&ctx_, 0x3F800000u);   /* 1.0f */
    ASSERT_EQ(g_event_calls, 1);
    EXPECT_FLOAT_EQ(g_last_event.slider_value, 1.0f);
}

TEST_F(UDisplayTest, SliderChange_TruncatedPayloadDropped)
{
    /* A payload shorter than the 4-byte float32 is malformed: it must be
     * dropped, not delivered as 0.0 (which looks like a real move to zero). */
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed({ 0x31u, 0x11u, 0x02u });                          /* 0 bytes */
    feed({ 0x31u, 0x11u, 0x02u, 0x00u });                   /* 1 byte  */
    feed({ 0x31u, 0x11u, 0x02u, 0x00u, 0x00u });            /* 2 bytes */
    feed({ 0x31u, 0x11u, 0x02u, 0x00u, 0x00u, 0x80u });     /* 3 bytes */
    EXPECT_EQ(g_event_calls, 0);
}

TEST_F(UDisplayTest, SliderChange_TruncatedDropDoesNotWedgeLaterEvents)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed({ 0x31u, 0x11u, 0x02u, 0x01u, 0x02u });            /* dropped */
    feed_slider_bits(&ctx_, 0x3F800000u);                   /* 1.0f */
    ASSERT_EQ(g_event_calls, 1);
    EXPECT_FLOAT_EQ(g_last_event.slider_value, 1.0f);
}

TEST_F(UDisplayTest, SendFloat_DroppedBeforeActive)
{
    udisplay_on_connect(&ctx_);
    /* active=0: send callbacks should NOT fire for STATE_UPDATE */
    size_t before = sent.size();
    udisplay_send_float(&ctx_, 0x10u, 3.14f);
    EXPECT_EQ(sent.size(), before);   /* nothing sent */
}

TEST_F(UDisplayTest, SendFloat_AllowedAfterActive)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });   /* CLIENT_READY */
    size_t before = sent.size();
    udisplay_send_float(&ctx_, 0x10u, 3.14f);
    EXPECT_GT(sent.size(), before);   /* something sent */
}

/* ── send_float non-finite rejection and malformed payloads (TODO-062) ──── */

static float float_from_bits(uint32_t bits)
{
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

TEST_F(UDisplayTest, SendFloat_NonFiniteNotSent)
{
    /* float32 values on the wire are finite: NaN and ±Inf are dropped,
     * as dispatch_event drops them inbound. */
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    size_t before = sent.size();
    for (uint32_t bits : { 0x7FC00000u, 0xFFC00000u, 0x7F800001u, 0xFFFFFFFFu,
                           0x7F800000u, 0xFF800000u })
        udisplay_send_float(&ctx_, 0x10u, float_from_bits(bits));
    EXPECT_EQ(sent.size(), before);
}

TEST_F(UDisplayTest, SendFloat_FiniteExtremesSent)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    size_t before = sent.size();
    for (uint32_t bits : { 0x7F7FFFFFu, 0xFF7FFFFFu, 0x00000001u, 0x80000000u })
        udisplay_send_float(&ctx_, 0x10u, float_from_bits(bits));
    EXPECT_EQ(sent.size(), before + 4u);
}

TEST_F(UDisplayTest, ToggleAndSelection_EmptyPayloadDropped)
{
    /* An empty payload is malformed: not "off", not the first item. */
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed({ 0x31u, 0x11u, 0x03u });   /* TOGGLE_CHANGE, no state */
    feed({ 0x31u, 0x12u, 0x05u });   /* SELECTION_CHANGE, no index */
    EXPECT_EQ(g_event_calls, 0);

    feed({ 0x31u, 0x11u, 0x03u, 0x01u, 0xAAu });   /* trailing byte ignored */
    ASSERT_EQ(g_event_calls, 1);
    EXPECT_EQ(g_last_event.event_type, UDISPLAY_EVENT_TOGGLE_CHANGE);
    EXPECT_EQ(g_last_event.toggle_state, 1u);
    feed({ 0x31u, 0x12u, 0x05u, 0x00u });
    ASSERT_EQ(g_event_calls, 2);
    EXPECT_EQ(g_last_event.event_type, UDISPLAY_EVENT_SELECTION_CHANGE);
    EXPECT_EQ(g_last_event.selection_index, 0u);
}

TEST_F(UDisplayTest, TextSubmit_MalformedPayloadDropped)
{
    /* No length byte, or a length byte claiming more text than the payload
     * carries: dropped, so the application never reads past the payload. */
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed({ 0x31u, 0x13u, 0x04u });
    feed({ 0x31u, 0x13u, 0x04u, 0x03u, 'a', 'b' });
    feed({ 0x31u, 0x13u, 0x04u, 0xFFu });
    EXPECT_EQ(g_event_calls, 0);
}

TEST_F(UDisplayTest, TextSubmit_WellFormedPayloadDispatched)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    feed({ 0x31u, 0x13u, 0x04u, 0x00u });              /* empty text */
    ASSERT_EQ(g_event_calls, 1);
    EXPECT_EQ(g_last_event.text.len, 0u);
    EXPECT_EQ(g_last_text, "");
    feed({ 0x31u, 0x13u, 0x04u, 0x02u, 'a', 'b' });    /* exactly fits */
    ASSERT_EQ(g_event_calls, 2);
    EXPECT_EQ(g_last_text, "ab");
    feed({ 0x31u, 0x13u, 0x04u, 0x01u, 'a', 'b' });    /* trailing byte */
    ASSERT_EQ(g_event_calls, 3);
    EXPECT_EQ(g_last_text, "a");
}

TEST_F(UDisplayTest, ActiveReset_OnDisconnect)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });   /* active=1 */
    udisplay_on_disconnect(&ctx_);

    /* Reconnect without another CLIENT_READY */
    udisplay_on_connect(&ctx_);
    auto ev = make_event();
    udisplay_on_message(&ctx_, ev.data(), static_cast<uint16_t>(ev.size()));
    EXPECT_EQ(g_event_calls, 0);   /* active reset by disconnect */
}

TEST_F(UDisplayTest, ActiveReset_OnConnect)
{
    /* Simulate BLE drop without disconnect: active left set */
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });   /* active=1 */

    /* New connection arrives without a disconnect event first */
    udisplay_on_connect(&ctx_);   /* must reset active=0 */

    auto ev = make_event();
    udisplay_on_message(&ctx_, ev.data(), static_cast<uint16_t>(ev.size()));
    EXPECT_EQ(g_event_calls, 0);   /* active was reset by new connect */
}

TEST_F(UDisplayTest, Heartbeat_SentBeforeActive)
{
    udisplay_on_connect(&ctx_);
    /* No CLIENT_READY — active=0 */
    size_t before = sent.size();
    udisplay_heartbeat(&ctx_);
    EXPECT_GT(sent.size(), before);   /* HEARTBEAT bypasses active gate */
    EXPECT_EQ(sent.back().data[0], 0x40u);   /* MSG_HEARTBEAT */
}

/* ── on_client_ready tests ───────────────────────────────────────────────── */

TEST_F(UDisplayTest, ClientReady_CallsOnReadyCallback)
{
    udisplay_on_connect(&ctx_);
    EXPECT_EQ(g_ready_calls, 0);
    feed({ 0x02u });
    EXPECT_EQ(g_ready_calls, 1);
}

TEST_F(UDisplayTest, ClientReady_CallbackNotCalledIfAlreadyActive)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    EXPECT_EQ(g_ready_calls, 1);
    feed({ 0x02u });   /* second CLIENT_READY — already active */
    EXPECT_EQ(g_ready_calls, 1);
}

TEST_F(UDisplayTest, ClientReady_NullCallback_NoSEGV)
{
    /* Re-init with on_client_ready=NULL */
    udisplay_config_t cfg{};
    cfg.merkle_root  = kDummyRoot;
    cfg.chunks       = kChunks;
    cfg.chunk_hashes = kHashes;
    cfg.chunk_lens   = kLens;
    cfg.chunk_count  = 1u;
    cfg.send         = on_send;
    cfg.userdata     = &sent;
    /* on_client_ready left NULL */
    udisplay_init(&ctx_, &cfg);

    udisplay_on_connect(&ctx_);
    feed({ 0x02u });   /* must not crash */
    SUCCEED();
}

/* ── heartbeat watchdog tests ────────────────────────────────────────────── */

TEST_F(UDisplayTest, Heartbeat_BootstrapWatchdogFiresAt3Misses)
{
    udisplay_on_connect(&ctx_);
    /* active=0, no bootstrap progress — 3 heartbeats SHOULD fire
     * on_comms_error (TODO-014: bootstrap-stall watchdog). */
    udisplay_heartbeat(&ctx_);   /* miss 1 */
    udisplay_heartbeat(&ctx_);   /* miss 2 */
    udisplay_heartbeat(&ctx_);   /* miss 3 → fires */
    EXPECT_EQ(g_error_calls, 1);
}

TEST_F(UDisplayTest, Heartbeat_BootstrapChunkRequest_ResetsCounter)
{
    udisplay_on_connect(&ctx_);
    udisplay_heartbeat(&ctx_);   /* miss 1 */
    udisplay_heartbeat(&ctx_);   /* miss 2 */
    feed({ 0x20u, 0x00u, 0x00u });   /* CHUNK_REQUEST idx 0 — resets counter */
    udisplay_heartbeat(&ctx_);
    udisplay_heartbeat(&ctx_);
    EXPECT_EQ(g_error_calls, 0);   /* only 2 misses since the reset */
    udisplay_heartbeat(&ctx_);   /* miss 3 → fires */
    EXPECT_EQ(g_error_calls, 1);
}

TEST_F(UDisplayTest, Heartbeat_BootstrapChunkHeaderRequest_ResetsCounter)
{
    udisplay_on_connect(&ctx_);
    udisplay_heartbeat(&ctx_);   /* miss 1 */
    udisplay_heartbeat(&ctx_);   /* miss 2 */
    feed({ 0x10u, 0x00u, 0x00u });   /* CHUNK_HEADER_REQUEST idx 0 — resets counter */
    udisplay_heartbeat(&ctx_);
    udisplay_heartbeat(&ctx_);
    EXPECT_EQ(g_error_calls, 0);
    udisplay_heartbeat(&ctx_);   /* miss 3 → fires */
    EXPECT_EQ(g_error_calls, 1);
}

TEST_F(UDisplayTest, Heartbeat_BootstrapHandshakeAck_ResetsCounter)
{
    udisplay_on_connect(&ctx_);
    udisplay_heartbeat(&ctx_);   /* miss 1 */
    udisplay_heartbeat(&ctx_);   /* miss 2 */
    feed({ 0x01u, 0x04u });   /* HANDSHAKE_ACK (no-auth) — resets counter */
    udisplay_heartbeat(&ctx_);
    udisplay_heartbeat(&ctx_);
    EXPECT_EQ(g_error_calls, 0);
    udisplay_heartbeat(&ctx_);   /* miss 3 → fires */
    EXPECT_EQ(g_error_calls, 1);
}

TEST_F(UDisplayTest, Heartbeat_ActiveTransition_NoCarryOverFire)
{
    udisplay_on_connect(&ctx_);
    udisplay_heartbeat(&ctx_);   /* miss 1 */
    udisplay_heartbeat(&ctx_);   /* miss 2 */
    feed({ 0x02u });        /* CLIENT_READY — resets counter, active=1 */
    udisplay_heartbeat(&ctx_);
    EXPECT_EQ(g_error_calls, 0);   /* must not carry the 2 bootstrap misses over */
}

TEST_F(UDisplayTest, Heartbeat_MissCountIncrementsAfterActive)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });   /* active=1 */
    udisplay_heartbeat(&ctx_);   /* miss 1 */
    udisplay_heartbeat(&ctx_);   /* miss 2 */
    EXPECT_EQ(g_error_calls, 0);   /* not yet at threshold */
}

TEST_F(UDisplayTest, Heartbeat_WatchdogFiresAt3Misses)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });   /* active=1 */
    udisplay_heartbeat(&ctx_);   /* miss 1 */
    udisplay_heartbeat(&ctx_);   /* miss 2 */
    udisplay_heartbeat(&ctx_);   /* miss 3 → fires */
    EXPECT_EQ(g_error_calls, 1);
    /* 4th heartbeat must NOT fire again (counter capped) */
    udisplay_heartbeat(&ctx_);
    EXPECT_EQ(g_error_calls, 1);
}

TEST_F(UDisplayTest, Heartbeat_WatchdogNullCallback_NoSEGV)
{
    /* Re-init with on_comms_error=NULL */
    udisplay_config_t cfg{};
    cfg.merkle_root  = kDummyRoot;
    cfg.chunks       = kChunks;
    cfg.chunk_hashes = kHashes;
    cfg.chunk_lens   = kLens;
    cfg.chunk_count  = 1u;
    cfg.send         = on_send;
    cfg.userdata     = &sent;
    /* on_comms_error left NULL */
    udisplay_init(&ctx_, &cfg);

    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    udisplay_heartbeat(&ctx_);
    udisplay_heartbeat(&ctx_);
    udisplay_heartbeat(&ctx_);   /* must not crash */
    SUCCEED();
}

TEST_F(UDisplayTest, Heartbeat_EchoResetsCounter)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });   /* active=1 */
    udisplay_heartbeat(&ctx_);   /* miss 1 */
    udisplay_heartbeat(&ctx_);   /* miss 2 */
    feed({ 0x40u });        /* echo received — counter resets to 0 */
    /* Now need 3 more misses to fire */
    udisplay_heartbeat(&ctx_);
    udisplay_heartbeat(&ctx_);
    EXPECT_EQ(g_error_calls, 0);
    udisplay_heartbeat(&ctx_);   /* miss 3 → fires */
    EXPECT_EQ(g_error_calls, 1);
}

TEST_F(UDisplayTest, Heartbeat_MissCountResetsOnConnect)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });        /* active=1 */
    udisplay_heartbeat(&ctx_);   /* miss 1 */
    udisplay_heartbeat(&ctx_);   /* miss 2 */
    /* Reconnect resets counter */
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });        /* active=1 again */
    udisplay_heartbeat(&ctx_);
    udisplay_heartbeat(&ctx_);
    EXPECT_EQ(g_error_calls, 0);   /* fresh start: only 2 misses */
    udisplay_heartbeat(&ctx_);
    EXPECT_EQ(g_error_calls, 1);
}

TEST_F(UDisplayTest, Heartbeat_MissCountResetsOnDisconnect)
{
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });        /* active=1 */
    udisplay_heartbeat(&ctx_);   /* miss 1 */
    udisplay_heartbeat(&ctx_);   /* miss 2 */
    udisplay_on_disconnect(&ctx_);   /* resets counter */
    /* Reconnect — counter must be 0 */
    udisplay_on_connect(&ctx_);
    feed({ 0x02u });
    udisplay_heartbeat(&ctx_);
    udisplay_heartbeat(&ctx_);
    EXPECT_EQ(g_error_calls, 0);
}

/* ── Authentication tests ────────────────────────────────────────────────── */

/* Auth fixture: device configured with SHA-256 auth */
struct AuthSent { std::vector<uint8_t> data; };
static std::vector<AuthSent> g_auth_sent;
static int g_auth_check_calls = 0;
static int g_auth_check_result = 1; /* default: accept */
static uint8_t g_last_salt[32] = {};
static uint8_t g_last_cred[32] = {};

static void auth_send(const uint8_t* d, uint16_t n, void*)
{
    g_auth_sent.push_back({ std::vector<uint8_t>(d, d + n) });
}

static int auth_check_fn(const uint8_t* cred, uint8_t len, const uint8_t* salt, void*)
{
    (void)len;
    ++g_auth_check_calls;
    memcpy(g_last_cred, cred, 32);
    memcpy(g_last_salt, salt, 32);
    return g_auth_check_result;
}

static void fill_rand_fn(uint8_t* buf, uint8_t len, void*)
{
    /* Deterministic "random" for test predictability */
    for (uint8_t i = 0; i < len; i++) buf[i] = (uint8_t)(i + 1);
}

static udisplay_config_t make_auth_cfg()
{
    udisplay_config_t cfg{};
    cfg.merkle_root      = kDummyRoot;
    cfg.chunks           = kChunks;
    cfg.chunk_hashes     = kHashes;
    cfg.chunk_lens       = kLens;
    cfg.chunk_count      = 1u;
    cfg.send             = auth_send;
    cfg.on_event         = on_event;
    cfg.on_client_ready  = on_ready;
    cfg.on_comms_error   = on_comms_error;
    cfg.userdata         = nullptr;
    cfg.auth_algo        = UDISPLAY_AUTH_HMAC_SHA256;
    cfg.auth_check       = auth_check_fn;
    cfg.fill_random      = fill_rand_fn;
    return cfg;
}

class AuthTest : public ::testing::Test {
protected:
    udisplay_t ctx_{};

    void SetUp() override {
        g_auth_sent.clear();
        g_auth_check_calls = 0;
        g_auth_check_result = 1;
        g_event_calls = 0;
        g_ready_calls = 0;
        memset(g_last_salt, 0, 32);
        memset(g_last_cred, 0, 32);
        udisplay_config_t cfg = make_auth_cfg();
        udisplay_init(&ctx_, &cfg);
    }

    /* Build and feed a HANDSHAKE_ACK(flags=1, credential) message */
    void feed_auth_ack(const uint8_t credential[32]) {
        uint8_t msg[35];
        msg[0] = 0x01u; msg[1] = 0x04u; msg[2] = 0x01u;
        memcpy(msg + 3, credential, 32);
        udisplay_on_message(&ctx_, msg, 35u);
    }

    /* Build and feed a HANDSHAKE_ACK(flags=0) message */
    void feed_noauth_ack() {
        uint8_t msg[3] = {0x01u, 0x04u, 0x00u};
        udisplay_on_message(&ctx_, msg, 3u);
    }

    static bool sent_is_auth_challenge(const std::vector<uint8_t>& d) {
        return d.size() == 36u && d[0] == 0x00u && d[2] == 0x01u;
    }
    static bool sent_is_noauth_handshake(const std::vector<uint8_t>& d) {
        return d.size() == 39u && d[0] == 0x00u && d[2] == 0x00u;
    }
};

TEST_F(AuthTest, Connect_SendsAuthChallenge)
{
    udisplay_on_connect(&ctx_);
    ASSERT_FALSE(g_auth_sent.empty());
    EXPECT_TRUE(sent_is_auth_challenge(g_auth_sent[0].data));
    EXPECT_EQ(g_auth_sent[0].data[3], 0x01u); /* algo = SHA-256 */
    /* fill_rand_fn fills bytes 1..32 */
    EXPECT_EQ(g_auth_sent[0].data[4], 0x01u);
    EXPECT_EQ(g_auth_sent[0].data[36 - 1], 0x20u);
}

TEST_F(AuthTest, AuthPass_SendsNoAuthHandshake)
{
    udisplay_on_connect(&ctx_);
    g_auth_check_result = 1; /* accept */
    uint8_t cred[32] = {};
    feed_auth_ack(cred);
    EXPECT_EQ(g_auth_check_calls, 1);
    /* After pass, second message must be HANDSHAKE(flags=0) with merkle_root */
    ASSERT_GE(g_auth_sent.size(), 2u);
    EXPECT_TRUE(sent_is_noauth_handshake(g_auth_sent[1].data));
}

TEST_F(AuthTest, AuthFail_ResendsAuthChallenge_WithNewSalt)
{
    udisplay_on_connect(&ctx_);
    g_auth_check_result = 0; /* reject */
    uint8_t cred[32] = {};
    size_t before = g_auth_sent.size();
    feed_auth_ack(cred);
    EXPECT_EQ(g_auth_check_calls, 1);
    /* Must re-send auth challenge (not normal HANDSHAKE) */
    ASSERT_GT(g_auth_sent.size(), before);
    EXPECT_TRUE(sent_is_auth_challenge(g_auth_sent.back().data));
}

TEST_F(AuthTest, AuthDisconnect_ClearsState)
{
    udisplay_on_connect(&ctx_);
    g_auth_check_result = -1; /* terminate */
    uint8_t cred[32] = {};
    feed_auth_ack(cred);
    EXPECT_EQ(g_auth_check_calls, 1);
    /* Library must have cleared connection state — no new auth challenge sent */
    size_t after = g_auth_sent.size();
    /* Feeding another ACK should be ignored (disconnected) */
    feed_auth_ack(cred);
    EXPECT_EQ(g_auth_sent.size(), after);
}

TEST_F(AuthTest, WrongFlags_SilentlyDisconnects)
{
    /* Auth is expected, but client sends flags=0 ACK — reject */
    udisplay_on_connect(&ctx_);
    size_t before = g_auth_sent.size();
    feed_noauth_ack();
    EXPECT_EQ(g_auth_check_calls, 0); /* auth_check must not have been called */
    /* Feeding another message should be ignored (state cleared) */
    feed_noauth_ack();
    EXPECT_EQ(g_auth_sent.size(), before);
}

TEST_F(AuthTest, SaltPassedToAuthCheck)
{
    udisplay_on_connect(&ctx_);
    /* fill_rand_fn fills salt with 0x01..0x20 */
    g_auth_check_result = 1;
    uint8_t cred[32] = {};
    feed_auth_ack(cred);
    EXPECT_EQ(g_last_salt[0], 0x01u);
    EXPECT_EQ(g_last_salt[31], 0x20u);
}

/* ── Handshake/auth enforcement (PR #66 review) ─────────────────────────────
 * A client that skips the handshake must not reach on_client_ready /
 * on_event, nor read the UI, before it has authenticated. */

TEST_F(AuthTest, ClientReadyDuringAuth_Ignored)
{
    udisplay_on_connect(&ctx_);
    uint8_t cr = 0x02u;
    udisplay_on_message(&ctx_, &cr, 1u);
    EXPECT_EQ(ctx_.active, 0);
    EXPECT_EQ(g_ready_calls, 0);
}

TEST_F(AuthTest, ClientReadyThenEventDuringAuth_NoCallbacks)
{
    udisplay_on_connect(&ctx_);
    uint8_t cr = 0x02u;
    uint8_t ev[3] = { 0x31u, 0x10u, 0x01u };   /* button press on widget 0x10 */
    udisplay_on_message(&ctx_, &cr, 1u);
    udisplay_on_message(&ctx_, ev, 3u);
    EXPECT_EQ(g_ready_calls, 0);
    EXPECT_EQ(g_event_calls, 0);
}

TEST_F(AuthTest, ClientReadyAfterFailedAttempt_StillIgnored)
{
    udisplay_on_connect(&ctx_);
    g_auth_check_result = 0;                   /* wrong credential: re-challenge */
    uint8_t cred[32] = {};
    feed_auth_ack(cred);
    ASSERT_EQ(ctx_.awaiting_auth_ack, 1);
    uint8_t cr = 0x02u;
    udisplay_on_message(&ctx_, &cr, 1u);
    EXPECT_EQ(ctx_.active, 0);
    EXPECT_EQ(g_ready_calls, 0);
}

TEST_F(AuthTest, ChunkRequestsDuringAuth_NotServed)
{
    udisplay_on_connect(&ctx_);
    size_t before = g_auth_sent.size();
    uint8_t hdr_req[3]   = { 0x10u, 0x00u, 0x00u };   /* CHUNK_HEADER_REQUEST 0 */
    uint8_t chunk_req[3] = { 0x20u, 0x00u, 0x00u };   /* CHUNK_REQUEST 0 */
    udisplay_on_message(&ctx_, hdr_req, 3u);
    udisplay_on_message(&ctx_, chunk_req, 3u);
    EXPECT_EQ(g_auth_sent.size(), before) << "the UI must not leak before auth";
}

TEST_F(AuthTest, HeartbeatDuringAuth_StillCountsAsLiveness)
{
    udisplay_on_connect(&ctx_);
    udisplay_heartbeat(&ctx_);
    ASSERT_EQ(ctx_.comms_miss_count, 1u);
    uint8_t hb = 0x40u;
    udisplay_on_message(&ctx_, &hb, 1u);
    EXPECT_EQ(ctx_.comms_miss_count, 0u);
}

TEST_F(AuthTest, ClientReadyAfterAuthPass_Accepted)
{
    udisplay_on_connect(&ctx_);
    uint8_t cred[32] = {};
    feed_auth_ack(cred);
    ASSERT_EQ(ctx_.awaiting_auth_ack, 0);
    uint8_t cr = 0x02u;
    uint8_t ev[3] = { 0x31u, 0x10u, 0x01u };
    udisplay_on_message(&ctx_, &cr, 1u);
    udisplay_on_message(&ctx_, ev, 3u);
    EXPECT_EQ(g_ready_calls, 1);
    EXPECT_EQ(g_event_calls, 1);
}

TEST_F(UDisplayTest, MessagesBeforeConnect_Ignored)
{
    /* No udisplay_on_connect(): no session exists yet. */
    feed({ 0x02u });
    auto ev = make_event();
    udisplay_on_message(&ctx_, ev.data(), static_cast<uint16_t>(ev.size()));
    EXPECT_EQ(ctx_.active, 0);
    EXPECT_EQ(g_ready_calls, 0);
    EXPECT_EQ(g_event_calls, 0);
}

TEST_F(UDisplayTest, MessagesAfterDisconnect_Ignored)
{
    udisplay_on_connect(&ctx_);
    udisplay_on_disconnect(&ctx_);
    feed({ 0x02u });
    EXPECT_EQ(ctx_.active, 0);
    EXPECT_EQ(g_ready_calls, 0);
}

/* ── Transport framing tests ─────────────────────────────────────────────── */

/*
 * HANDSHAKE message size with kDummyRoot / chunk_count=1 is 39 bytes.
 * Confirmed by ProtoEncode.Handshake_39bytes.
 */
static constexpr uint16_t kHandshakeSize = 39u;

static std::vector<Sent> g_transport_sent;

static void transport_send_cb(const uint8_t* d, uint16_t n, void*)
{
    g_transport_sent.push_back({ std::vector<uint8_t>(d, d + n) });
}

/* Client echo of a HELLO: single fragment, flags=CONTROL, payload=HELLO. */
static const uint8_t kHelloEcho[7] = { 0x00u, 0x00u, 0x00u, 0x01u, 0x00u,
                                       UDISPLAY_BLE_FLAGS_CONTROL,
                                       UDISPLAY_BLE_CTRL_HELLO };

class TransportTest : public ::testing::Test {
protected:
    udisplay_t ctx_{};

    void SetUp() override { g_transport_sent.clear(); }

    udisplay_config_t ble_cfg(uint16_t mtu = 0u) const
    {
        udisplay_config_t cfg{};
        cfg.merkle_root     = kDummyRoot;
        cfg.chunks          = kChunks;
        cfg.chunk_hashes    = kHashes;
        cfg.chunk_lens      = kLens;
        cfg.chunk_count     = 1u;
        cfg.send            = transport_send_cb;
        cfg.transport       = UDISPLAY_TRANSPORT_BLE;
        cfg.ble_mtu_payload = mtu;
        return cfg;
    }

    udisplay_config_t tcp_cfg() const
    {
        udisplay_config_t cfg{};
        cfg.merkle_root  = kDummyRoot;
        cfg.chunks       = kChunks;
        cfg.chunk_hashes = kHashes;
        cfg.chunk_lens   = kLens;
        cfg.chunk_count  = 1u;
        cfg.send         = transport_send_cb;
        cfg.transport    = UDISPLAY_TRANSPORT_TCP;
        return cfg;
    }

    void make_active()
    {
        uint8_t cr = 0x02u;
        udisplay_on_message(&ctx_, &cr, 1u);   /* CLIENT_READY → active=1 */
    }

    /* BLE connect + HELLO echo: leaves only the protocol's output (HANDSHAKE
     * fragments) in g_transport_sent. */
    void ble_connect_ready()
    {
        udisplay_on_connect(&ctx_);
        g_transport_sent.clear();
        ASSERT_EQ(udisplay_feed(&ctx_, kHelloEcho, sizeof(kHelloEcho)), 0);
    }
};

/* 1: HANDSHAKE on BLE transport arrives as v2.2 fragmented ATT notifications */
TEST_F(TransportTest, Ble_Handshake_IsFragmented)
{
    auto cfg = ble_cfg();   /* MTU=0 → clamps to default (20), first_cap=14, cont_cap=17 */
    udisplay_init(&ctx_, &cfg);
    ble_connect_ready();

    /* 39 bytes at mtu=20: first 14 + cont 17 + cont 8 = 3 fragments */
    ASSERT_EQ(g_transport_sent.size(), 3u);
    /* First fragment: v2.2 offset field = 0x0000 */
    EXPECT_EQ(g_transport_sent[0].data[0], 0x00u);
    EXPECT_EQ(g_transport_sent[0].data[1], 0x00u);
    /* Continuations have increasing offsets */
    uint16_t off1 = (uint16_t)g_transport_sent[1].data[0]
                  | ((uint16_t)g_transport_sent[1].data[1] << 8u);
    uint16_t off2 = (uint16_t)g_transport_sent[2].data[0]
                  | ((uint16_t)g_transport_sent[2].data[1] << 8u);
    EXPECT_GT(off1, 0u);
    EXPECT_GT(off2, off1);
}

/* 2: State update on BLE transport carries a v2.2 fragment header */
TEST_F(TransportTest, Ble_StateUpdate_HasFlagByte)
{
    auto cfg = ble_cfg();
    udisplay_init(&ctx_, &cfg);
    ble_connect_ready();
    g_transport_sent.clear();
    make_active();

    udisplay_send_float(&ctx_, 0x01u, 1.0f);   /* 7-byte message; fits in 1 fragment */

    ASSERT_EQ(g_transport_sent.size(), 1u);
    /* Single fragment: v2.2 offset lo = 0x00 (single fragment starts at offset 0) */
    EXPECT_EQ(g_transport_sent[0].data[0], 0x00u);
    EXPECT_GT(g_transport_sent[0].data.size(), 6u);   /* 6-byte header + payload */
}

/* 3: Fragment count scales with MTU under v2.2 header overhead */
TEST_F(TransportTest, Ble_FragmentCount_MatchesMtu)
{
    /* mtu=10: first_cap=4, cont_cap=7 → 1 + ceil((39-4)/7) = 6 fragments */
    auto cfg = ble_cfg(10u);
    udisplay_init(&ctx_, &cfg);
    ble_connect_ready();

    ASSERT_EQ(g_transport_sent.size(), 6u);
    /* All but last are full ATT payload (10 bytes) */
    for (size_t i = 0; i + 1 < g_transport_sent.size(); ++i)
        EXPECT_EQ(g_transport_sent[i].data.size(), 10u) << "frag " << i;
    /* Reconstruct total message bytes by subtracting per-fragment header sizes */
    uint32_t total_data = (uint32_t)(g_transport_sent[0].data.size()) - 6u; /* first: 6-byte header */
    for (size_t i = 1; i < g_transport_sent.size(); ++i)
        total_data += (uint32_t)(g_transport_sent[i].data.size()) - 3u;     /* cont: 3-byte header */
    EXPECT_EQ(total_data, kHandshakeSize);
}

/* 4: HANDSHAKE on TCP transport arrives as a single length-prefixed frame */
TEST_F(TransportTest, Tcp_Handshake_IsTcpFramed)
{
    auto cfg = tcp_cfg();
    udisplay_init(&ctx_, &cfg);
    udisplay_on_connect(&ctx_);

    ASSERT_EQ(g_transport_sent.size(), 1u);
    const auto& framed = g_transport_sent[0].data;
    ASSERT_GE(framed.size(), 2u);
    uint16_t declared_len = static_cast<uint16_t>(framed[0])
                          | (static_cast<uint16_t>(framed[1]) << 8u);
    EXPECT_EQ(declared_len, static_cast<uint16_t>(framed.size() - 2u));
    EXPECT_EQ(framed[2], 0x00u);   /* first byte of HANDSHAKE = MSG_HANDSHAKE */
}

/* 5: State update on TCP transport has the u16le length prefix */
TEST_F(TransportTest, Tcp_StateUpdate_IsTcpFramed)
{
    auto cfg = tcp_cfg();
    udisplay_init(&ctx_, &cfg);
    udisplay_on_connect(&ctx_);
    g_transport_sent.clear();
    make_active();

    udisplay_send_float(&ctx_, 0x01u, 1.0f);

    ASSERT_EQ(g_transport_sent.size(), 1u);
    const auto& framed = g_transport_sent[0].data;
    ASSERT_GE(framed.size(), 2u);
    uint16_t declared_len = static_cast<uint16_t>(framed[0])
                          | (static_cast<uint16_t>(framed[1]) << 8u);
    EXPECT_EQ(declared_len + 2u, static_cast<uint16_t>(framed.size()));
}

/* 6: udisplay_ble_set_mtu() reduces fragment count for subsequent messages */
TEST_F(TransportTest, Ble_SetMtu_UpdatesFragmentSize)
{
    auto cfg = ble_cfg();   /* default mtu=20: 3 frags for 39-byte HANDSHAKE */
    udisplay_init(&ctx_, &cfg);
    ble_connect_ready();
    size_t frags_small_mtu = g_transport_sent.size();
    ASSERT_GT(frags_small_mtu, 1u);   /* must be fragmented */

    g_transport_sent.clear();
    udisplay_on_disconnect(&ctx_);

    /* mtu=45: first_cap=39 → HANDSHAKE (39 bytes) fits in exactly 1 fragment */
    udisplay_ble_set_mtu(&ctx_, 45u);
    ble_connect_ready();

    ASSERT_EQ(g_transport_sent.size(), 1u);
    /* Single fragment: v2.2 offset = 0x0000 */
    EXPECT_EQ(g_transport_sent[0].data[0], 0x00u);
    EXPECT_EQ(g_transport_sent[0].data[1], 0x00u);
}

/* 7: ble_mtu_payload=0 in config clamps to default, no infinite loop */
TEST_F(TransportTest, Ble_ZeroMtuConfig_ClampsToDefault)
{
    auto cfg = ble_cfg(0u);   /* explicit zero → must clamp to mtu=20 */
    udisplay_init(&ctx_, &cfg);
    ble_connect_ready();    /* must not loop or crash */

    ASSERT_FALSE(g_transport_sent.empty());
    /* Same fragment count as explicit mtu=20: 1 + ceil((39-14)/17) = 3 */
    EXPECT_EQ(g_transport_sent.size(), 3u);
    /* First fragment: v2.2 offset = 0x0000 */
    EXPECT_EQ(g_transport_sent[0].data[0], 0x00u);
    EXPECT_EQ(g_transport_sent[0].data[1], 0x00u);
}

/* 8: udisplay_feed() on TCP transport unframes and dispatches the message */
TEST_F(TransportTest, Feed_Tcp_RoundTrip_DispatchesMessage)
{
    auto cfg = tcp_cfg();
    udisplay_init(&ctx_, &cfg);
    udisplay_on_connect(&ctx_);
    g_transport_sent.clear();

    /* Frame CLIENT_READY (0x02) as a TCP message and feed it back */
    uint8_t raw[1]    = { 0x02u };
    uint8_t framed[3] = {};
    uint16_t n = udisplay_tcp_frame(framed, sizeof(framed), raw, 1u);
    ASSERT_EQ(n, 3u);

    udisplay_feed(&ctx_, framed, n);

    /* Library should now be active: state updates must produce output */
    udisplay_send_float(&ctx_, 0x01u, 1.0f);
    EXPECT_FALSE(g_transport_sent.empty());
}

/* 9: udisplay_feed() on TCP transport carries a partial frame across calls */
TEST_F(TransportTest, Feed_Tcp_PartialFrame_CarriesOverToNextCall)
{
    auto cfg = tcp_cfg();
    udisplay_init(&ctx_, &cfg);
    udisplay_on_connect(&ctx_);
    g_transport_sent.clear();

    uint8_t raw[1]    = { 0x02u };   /* CLIENT_READY */
    uint8_t framed[3] = {};
    uint16_t n = udisplay_tcp_frame(framed, sizeof(framed), raw, 1u);
    ASSERT_EQ(n, 3u);

    /* Split the 3-byte frame across two feed() calls */
    udisplay_feed(&ctx_, framed, 2u);
    udisplay_send_float(&ctx_, 0x01u, 1.0f);
    EXPECT_TRUE(g_transport_sent.empty()) << "must not activate on a partial frame";

    udisplay_feed(&ctx_, framed + 2, 1u);
    udisplay_send_float(&ctx_, 0x01u, 1.0f);
    EXPECT_FALSE(g_transport_sent.empty()) << "completed frame must activate the client";
}

/* 10: udisplay_feed() on TCP transport drains multiple complete frames in one call */
TEST_F(TransportTest, Feed_Tcp_MultipleFramesInOneCall_DrainsAll)
{
    auto cfg = tcp_cfg();
    udisplay_init(&ctx_, &cfg);
    udisplay_on_connect(&ctx_);
    g_transport_sent.clear();

    uint8_t client_ready[1] = { 0x02u };
    uint8_t heartbeat[1]    = { 0x03u };
    uint8_t framed[6]       = {};
    uint16_t n1 = udisplay_tcp_frame(framed, sizeof(framed), client_ready, 1u);
    uint16_t n2 = udisplay_tcp_frame(framed + n1, (uint16_t)(sizeof(framed) - n1), heartbeat, 1u);
    ASSERT_EQ(n1, 3u);
    ASSERT_EQ(n2, 3u);

    udisplay_feed(&ctx_, framed, (uint16_t)(n1 + n2));

    /* CLIENT_READY (first frame) must have activated the client */
    udisplay_send_float(&ctx_, 0x01u, 1.0f);
    EXPECT_FALSE(g_transport_sent.empty());
}

/* 11: udisplay_feed() on BLE transport routes through BLE reassembly */
TEST_F(TransportTest, Feed_Ble_RoutesThroughBleReassembly)
{
    auto cfg = ble_cfg(45u);   /* mtu=45: HANDSHAKE fits in 1 fragment */
    udisplay_init(&ctx_, &cfg);
    ble_connect_ready();
    g_transport_sent.clear();

    /* Client subscribes and completes bootstrap out of band for this test;
     * feed a single-fragment CLIENT_READY (v2.2: offset=0, packet_id, len=1,
     * flags=0, payload=0x02) and confirm it activates the client exactly as
     * udisplay_ble_feed() would. */
    uint8_t frag[7] = { 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x00u, 0x02u };
    udisplay_feed(&ctx_, frag, sizeof(frag));

    udisplay_send_float(&ctx_, 0x01u, 1.0f);
    EXPECT_FALSE(g_transport_sent.empty());
}

/* 12: udisplay_feed() on TRANSPORT_NONE passes data straight to udisplay_on_message */
TEST_F(TransportTest, Feed_None_PassesThroughRaw)
{
    udisplay_config_t cfg{};
    cfg.merkle_root  = kDummyRoot;
    cfg.chunks       = kChunks;
    cfg.chunk_hashes = kHashes;
    cfg.chunk_lens   = kLens;
    cfg.chunk_count  = 1u;
    cfg.send         = transport_send_cb;
    cfg.transport    = UDISPLAY_TRANSPORT_NONE;
    udisplay_init(&ctx_, &cfg);
    udisplay_on_connect(&ctx_);
    g_transport_sent.clear();

    uint8_t raw[1] = { 0x02u };   /* CLIENT_READY, already unframed */
    udisplay_feed(&ctx_, raw, 1u);

    udisplay_send_float(&ctx_, 0x01u, 1.0f);
    EXPECT_FALSE(g_transport_sent.empty());
}

/* 12a: BLE feed returns 0 for valid fragments, incl. a partial multi-fragment message */
TEST_F(TransportTest, Feed_Ble_ValidFragmentsReturnZero)
{
    auto cfg = ble_cfg(45u);
    udisplay_init(&ctx_, &cfg);
    ble_connect_ready();

    uint8_t single[7] = { 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x00u, 0x02u };
    EXPECT_EQ(udisplay_feed(&ctx_, single, sizeof(single)), 0);

    /* first fragment of a 4-byte message carrying 2 bytes, then the rest */
    uint8_t first[8] = { 0x00u, 0x00u, 0x01u, 0x04u, 0x00u, 0x00u, 0x02u, 0x00u };
    uint8_t cont[5]  = { 0x02u, 0x00u, 0x01u, 0x00u, 0x00u };
    EXPECT_EQ(udisplay_feed(&ctx_, first, sizeof(first)), 0);
    EXPECT_EQ(udisplay_feed(&ctx_, cont, sizeof(cont)), 0);
}

/* 12b: every BLE framing violation is reported as a link error (-1) and resets reassembly */
TEST_F(TransportTest, Feed_Ble_FramingViolationsReturnMinusOne)
{
    auto cfg = ble_cfg(45u);
    udisplay_init(&ctx_, &cfg);
    ble_connect_ready();

    /* flags other than DATA (0x00) / CONTROL (0x01) */
    uint8_t badFlags[7] = { 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x02u, 0x02u };
    EXPECT_EQ(udisplay_feed(&ctx_, badFlags, sizeof(badFlags)), -1);

    /* declared length 1025 > UDISPLAY_MAX_MSG_SIZE */
    uint8_t tooLong[7] = { 0x00u, 0x00u, 0x00u, 0x01u, 0x04u, 0x00u, 0x02u };
    EXPECT_EQ(udisplay_feed(&ctx_, tooLong, sizeof(tooLong)), -1);

    /* continuation with no first fragment */
    uint8_t orphan[4] = { 0x02u, 0x00u, 0x00u, 0x00u };
    EXPECT_EQ(udisplay_feed(&ctx_, orphan, sizeof(orphan)), -1);

    /* too short to hold any header */
    uint8_t tiny[1] = { 0x00u };
    EXPECT_EQ(udisplay_feed(&ctx_, tiny, sizeof(tiny)), -1);

    uint8_t first[8] = { 0x00u, 0x00u, 0x07u, 0x06u, 0x00u, 0x00u, 0x02u, 0x00u };

    /* wrong packet_id on continuation */
    EXPECT_EQ(udisplay_feed(&ctx_, first, sizeof(first)), 0);
    uint8_t wrongId[4] = { 0x02u, 0x00u, 0x08u, 0x00u };
    EXPECT_EQ(udisplay_feed(&ctx_, wrongId, sizeof(wrongId)), -1);

    /* offset gap */
    EXPECT_EQ(udisplay_feed(&ctx_, first, sizeof(first)), 0);
    uint8_t gap[4] = { 0x03u, 0x00u, 0x07u, 0x00u };
    EXPECT_EQ(udisplay_feed(&ctx_, gap, sizeof(gap)), -1);

    /* over-completion: 2 bytes accumulated of 6, continuation carries 5 */
    EXPECT_EQ(udisplay_feed(&ctx_, first, sizeof(first)), 0);
    uint8_t over[8] = { 0x02u, 0x00u, 0x07u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
    EXPECT_EQ(udisplay_feed(&ctx_, over, sizeof(over)), -1);

    /* the error reset the state: a valid first fragment is accepted again */
    uint8_t ok[7] = { 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x00u, 0x02u };
    EXPECT_EQ(udisplay_feed(&ctx_, ok, sizeof(ok)), 0);
}

/* 12c: u16 offset near 0xFFFF must not overflow the accumulate check */
TEST_F(TransportTest, Feed_Ble_HugeOffsetContinuationIsError)
{
    auto cfg = ble_cfg(45u);
    udisplay_init(&ctx_, &cfg);
    ble_connect_ready();

    uint8_t first[8] = { 0x00u, 0x00u, 0x07u, 0x06u, 0x00u, 0x00u, 0x02u, 0x00u };
    EXPECT_EQ(udisplay_feed(&ctx_, first, sizeof(first)), 0);
    uint8_t huge[6] = { 0xFFu, 0xFFu, 0x07u, 0x01u, 0x02u, 0x03u };
    EXPECT_EQ(udisplay_feed(&ctx_, huge, sizeof(huge)), -1);
}

/* 12d: TCP feed reports reassembly overflow as a link error */
TEST_F(TransportTest, Feed_Tcp_OverflowReturnsMinusOne)
{
    auto cfg = tcp_cfg();
    udisplay_init(&ctx_, &cfg);
    udisplay_on_connect(&ctx_);

    std::vector<uint8_t> junk(UDISPLAY_RX_BUF_SIZE + 1u, 0xFFu);
    EXPECT_EQ(udisplay_feed(&ctx_, junk.data(), (uint16_t)junk.size()), -1);
    uint8_t framed[3] = { 0x01u, 0x00u, 0x02u };
    EXPECT_EQ(udisplay_feed(&ctx_, framed, sizeof(framed)), 0);
}

/* 13: udisplay_ble_set_mtu() rejects a value exceeding the fragment buffer capacity */
TEST_F(TransportTest, Ble_SetMtu_RejectsOverCapacity)
{
    auto cfg = ble_cfg(45u);
    udisplay_init(&ctx_, &cfg);

    EXPECT_EQ(udisplay_ble_set_mtu(&ctx_, 518u), 0) << "one byte over the 517-byte fragment buffer";

    /* Prior value (45) must be retained: HANDSHAKE still fits in exactly 1 fragment */
    ble_connect_ready();
    ASSERT_EQ(g_transport_sent.size(), 1u);
}

/* 14: udisplay_ble_set_mtu() accepts the exact fragment buffer capacity */
TEST_F(TransportTest, Ble_SetMtu_AcceptsExactCapacity)
{
    auto cfg = ble_cfg(45u);
    udisplay_init(&ctx_, &cfg);

    EXPECT_EQ(udisplay_ble_set_mtu(&ctx_, 517u), 1);
}

/* 15: udisplay_ble_set_mtu() still rejects too-small values (existing behaviour, new return value) */
TEST_F(TransportTest, Ble_SetMtu_RejectsTooSmall)
{
    auto cfg = ble_cfg(45u);
    udisplay_init(&ctx_, &cfg);

    EXPECT_EQ(udisplay_ble_set_mtu(&ctx_, 6u), 0);
}

/* ── BLE transport readiness: HELLO (issue #45) ──────────────────────────── */

static std::vector<uint32_t> g_timer_starts;
static int g_timer_stops = 0;

static void timer_start_cb(udisplay_t*, uint32_t delay_ms) { g_timer_starts.push_back(delay_ms); }
static void timer_stop_cb(udisplay_t*) { ++g_timer_stops; }

/* Single first fragment, any packet_id: length=1, flags=CONTROL, HELLO. */
static bool is_hello(const Sent& s)
{
    return s.data.size() == 7u && s.data[0] == 0x00u && s.data[1] == 0x00u
        && s.data[3] == 0x01u && s.data[4] == 0x00u
        && s.data[5] == UDISPLAY_BLE_FLAGS_CONTROL
        && s.data[6] == UDISPLAY_BLE_CTRL_HELLO;
}

class BleHelloTest : public TransportTest {
protected:
    void SetUp() override
    {
        TransportTest::SetUp();
        g_timer_starts.clear();
        g_timer_stops = 0;
        g_error_calls = 0;
    }

    void init_ble(bool with_timer, uint16_t mtu = 45u)
    {
        auto cfg = ble_cfg(mtu);   /* mtu=45: HANDSHAKE fits in 1 fragment */
        cfg.on_comms_error = on_comms_error;
        if (with_timer) {
            cfg.timer_start = timer_start_cb;
            cfg.timer_stop  = timer_stop_cb;
        }
        udisplay_init(&ctx_, &cfg);
    }

    int echo_hello()
    {
        return udisplay_feed(&ctx_, kHelloEcho, sizeof(kHelloEcho));
    }
};

TEST_F(BleHelloTest, Connect_SendsHelloNotHandshake_AndArmsTimer)
{
    init_ble(true);
    udisplay_on_connect(&ctx_);

    ASSERT_EQ(g_transport_sent.size(), 1u);
    EXPECT_TRUE(is_hello(g_transport_sent[0]));
    EXPECT_EQ(g_transport_sent[0].data[2], 0x00u);   /* first message: packet_id 0 */
    ASSERT_EQ(g_timer_starts.size(), 1u);
    EXPECT_EQ(g_timer_starts[0], UDISPLAY_BLE_HELLO_INTERVAL_MS);
}

TEST_F(BleHelloTest, TimerExpiry_ResendsHelloAndRearms)
{
    init_ble(true);
    udisplay_on_connect(&ctx_);
    udisplay_timer_expired(&ctx_);
    udisplay_timer_expired(&ctx_);

    ASSERT_EQ(g_transport_sent.size(), 3u);
    for (size_t i = 0; i < 3; ++i) {
        EXPECT_TRUE(is_hello(g_transport_sent[i])) << i;
        EXPECT_EQ(g_transport_sent[i].data[2], (uint8_t)i) << "packet_id advances per HELLO";
    }
    EXPECT_EQ(g_timer_starts.size(), 3u);
}

/* Before the HELLO echo no HANDSHAKE has gone out: protocol data from the
 * client is a skipped handshake and must not activate the session. */
TEST_F(BleHelloTest, ClientReadyBeforeHelloEcho_Ignored)
{
    init_ble(true);
    ctx_.cfg.on_client_ready = on_ready;
    udisplay_on_connect(&ctx_);
    g_ready_calls = 0;
    const uint8_t cr_frag[7] = { 0x00u, 0x00u, 0x00u, 0x01u, 0x00u,
                                 UDISPLAY_BLE_FLAGS_DATA, 0x02u };
    EXPECT_EQ(udisplay_feed(&ctx_, cr_frag, sizeof(cr_frag)), 0);
    EXPECT_EQ(ctx_.active, 0);
    EXPECT_EQ(g_ready_calls, 0);

    /* Same message after the HELLO echo (no auth configured) is accepted. */
    ASSERT_EQ(echo_hello(), 0);
    EXPECT_EQ(udisplay_feed(&ctx_, cr_frag, sizeof(cr_frag)), 0);
    EXPECT_EQ(ctx_.active, 1);
    EXPECT_EQ(g_ready_calls, 1);
}

TEST_F(BleHelloTest, Echo_StopsTimerAndSendsHandshake)
{
    init_ble(true);
    udisplay_on_connect(&ctx_);
    g_transport_sent.clear();

    EXPECT_EQ(echo_hello(), 0);

    EXPECT_EQ(g_timer_stops, 1);
    ASSERT_EQ(g_transport_sent.size(), 1u);
    const auto& f = g_transport_sent[0].data;
    EXPECT_EQ(f[5], UDISPLAY_BLE_FLAGS_DATA);
    EXPECT_EQ(f[6], 0x00u);                            /* MSG_HANDSHAKE */
    EXPECT_EQ(f[3] | (f[4] << 8), (int)kHandshakeSize);
    EXPECT_EQ(f[2], 0x01u);                            /* after HELLO's packet_id 0 */
}

TEST_F(BleHelloTest, LateEchoes_AreIgnored)
{
    init_ble(true);
    udisplay_on_connect(&ctx_);
    udisplay_timer_expired(&ctx_);   /* two HELLOs in flight */
    ASSERT_EQ(echo_hello(), 0);
    g_transport_sent.clear();

    EXPECT_EQ(echo_hello(), 0);      /* echo of the second HELLO */
    EXPECT_TRUE(g_transport_sent.empty()) << "no second HANDSHAKE";
    EXPECT_EQ(g_timer_stops, 1);

    udisplay_timer_expired(&ctx_);   /* stale expiry racing the stop */
    EXPECT_TRUE(g_transport_sent.empty());
}

TEST_F(BleHelloTest, ProtocolTrafficIsHeldUntilReady)
{
    init_ble(true);
    udisplay_on_connect(&ctx_);
    g_transport_sent.clear();

    make_active();                              /* even if a client jumped ahead */
    udisplay_send_float(&ctx_, 0x10u, 1.0f);
    uint8_t chunk_req[3] = { 0x20u, 0x00u, 0x00u };
    udisplay_on_message(&ctx_, chunk_req, sizeof(chunk_req));

    EXPECT_TRUE(g_transport_sent.empty());
}

TEST_F(BleHelloTest, Heartbeat_BeforeReady_SendsNoHeartbeat_WithTimer)
{
    init_ble(true);
    udisplay_on_connect(&ctx_);
    g_transport_sent.clear();

    udisplay_heartbeat(&ctx_);
    EXPECT_TRUE(g_transport_sent.empty()) << "timer drives the retry; no HEARTBEAT yet";
}

TEST_F(BleHelloTest, NoTimer_HeartbeatRetriesHello)
{
    init_ble(false);
    udisplay_on_connect(&ctx_);
    ASSERT_EQ(g_transport_sent.size(), 1u);
    g_transport_sent.clear();

    udisplay_heartbeat(&ctx_);
    ASSERT_EQ(g_transport_sent.size(), 1u);
    EXPECT_TRUE(is_hello(g_transport_sent[0]));

    g_transport_sent.clear();
    ASSERT_EQ(echo_hello(), 0);
    ASSERT_EQ(g_transport_sent.size(), 1u);
    EXPECT_EQ(g_transport_sent[0].data[6], 0x00u);   /* HANDSHAKE */
}

TEST_F(BleHelloTest, NeverEchoed_WatchdogFires)
{
    init_ble(true);
    udisplay_on_connect(&ctx_);
    for (unsigned i = 0; i < UDISPLAY_HB_MISS_MAX; ++i) udisplay_heartbeat(&ctx_);
    EXPECT_EQ(g_error_calls, 1);
}

TEST_F(BleHelloTest, Echo_ResetsWatchdog)
{
    init_ble(true);
    udisplay_on_connect(&ctx_);
    for (unsigned i = 0; i + 1 < UDISPLAY_HB_MISS_MAX; ++i) udisplay_heartbeat(&ctx_);
    ASSERT_EQ(echo_hello(), 0);
    udisplay_heartbeat(&ctx_);
    EXPECT_EQ(g_error_calls, 0);
}

TEST_F(BleHelloTest, Disconnect_StopsTimer)
{
    init_ble(true);
    udisplay_on_connect(&ctx_);
    udisplay_on_disconnect(&ctx_);
    EXPECT_EQ(g_timer_stops, 1);

    g_transport_sent.clear();
    udisplay_timer_expired(&ctx_);
    EXPECT_TRUE(g_transport_sent.empty());
}

TEST_F(BleHelloTest, Reconnect_RunsReadinessAgain)
{
    init_ble(true);
    udisplay_on_connect(&ctx_);
    ASSERT_EQ(echo_hello(), 0);
    udisplay_on_disconnect(&ctx_);
    g_transport_sent.clear();

    udisplay_on_connect(&ctx_);
    ASSERT_EQ(g_transport_sent.size(), 1u);
    EXPECT_TRUE(is_hello(g_transport_sent[0]));
    EXPECT_EQ(g_transport_sent[0].data[2], 0x00u);   /* packet_id reset per connection */
}

TEST_F(BleHelloTest, MalformedControl_IsLinkError)
{
    init_ble(true);
    udisplay_on_connect(&ctx_);

    uint8_t unknown[7] = { 0x00u, 0x00u, 0x00u, 0x01u, 0x00u,
                           UDISPLAY_BLE_FLAGS_CONTROL, 0x7Fu };
    EXPECT_EQ(udisplay_feed(&ctx_, unknown, sizeof(unknown)), -1);

    uint8_t too_long[8] = { 0x00u, 0x00u, 0x01u, 0x02u, 0x00u,
                            UDISPLAY_BLE_FLAGS_CONTROL, UDISPLAY_BLE_CTRL_HELLO, 0x00u };
    EXPECT_EQ(udisplay_feed(&ctx_, too_long, sizeof(too_long)), -1);
}

TEST_F(BleHelloTest, SetTimerAfterInit_IsUsed)
{
    init_ble(false);
    udisplay_set_timer(&ctx_, timer_start_cb, timer_stop_cb);
    udisplay_on_connect(&ctx_);
    EXPECT_EQ(g_timer_starts.size(), 1u);
    ASSERT_EQ(echo_hello(), 0);
    EXPECT_EQ(g_timer_stops, 1);
}

TEST_F(BleHelloTest, Tcp_IsUnaffected)
{
    auto cfg = tcp_cfg();
    cfg.timer_start = timer_start_cb;
    cfg.timer_stop  = timer_stop_cb;
    udisplay_init(&ctx_, &cfg);
    udisplay_on_connect(&ctx_);

    ASSERT_EQ(g_transport_sent.size(), 1u);
    EXPECT_EQ(g_transport_sent[0].data[2], 0x00u);   /* HANDSHAKE right away */
    EXPECT_TRUE(g_timer_starts.empty());
}
