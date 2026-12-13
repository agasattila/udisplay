# uDisplay Binary Protocol Specification — v2.7 (proto 0x05)

This document is the authoritative wire format reference. Both `udisplay-gen` (Python)
and `libudisplay` (C++) implement from this spec independently. `tests/protocol_vectors.json`
provides canonical encoded test vectors for each message type; any deviation from those
vectors is a bug, not a spec ambiguity.

For Merkle hash computation, chunk size, and padding rules, see `docs/merkle.md`.

---

## Conventions

- All multi-byte integers are **little-endian**.
- `u8` = 1 byte unsigned. `u16` = 2 bytes unsigned. `i32` = 4 bytes signed. `f32` = 4 bytes IEEE 754.
- All string values are UTF-8, length-prefixed by a `u8` byte (max 255 chars).
- The device is the **server** (serves blob, sends state updates, sends heartbeats).
- The client (Qt app) is the **initiator** (connects, requests chunks, sends events).

---

## Transport Layer

### mDNS/DNS-SD Device Discovery

Devices advertise their TCP endpoint via mDNS (DNS-SD, RFC 6763). The Qt client
(`MdnsScanner`) browses for this service type:

```
_udisplay._tcp
```

The mDNS **service instance name** is the device's human-readable name (e.g., `Multimeter`) and
serves as the stable unique ID in the discovery list. A TXT record `name=<displayName>` overrides
the display label if present.

**Firmware requirement:** `libudisplay` must register the mDNS service on startup. In ESP-IDF:
```c
mdns_service_add(NULL, "_udisplay", "_tcp", udisplay_cfg.port, NULL, 0);
mdns_instance_name_set(device_name);
```

**Client behavior:** `MdnsScanner` (Qt) browses `_udisplay._tcp`. Discovered devices appear in
the `DiscoveryModel` list alongside BLE-discovered devices. Manual TCP entry is always visible
as a fallback.

**Build requirement (Linux):** mDNS scanning requires `libavahi-client-dev`. Without it, the
CMake build falls back to a stub scanner that emits an informational error; the manual TCP
connection path still works normally.

### TCP (WiFi)

Every message is framed with a 2-byte length prefix:

```
[u16 payload_length][payload_length bytes: msg_type u8 + message body]
```

The length field counts the payload bytes only (does not include the 2-byte header itself).
Maximum message size: 1024 bytes (`UDISPLAY_MAX_MSG_SIZE`). Messages with `payload_length > 1024`
are rejected at the framing layer on both sender and receiver. This fits within a standard
Ethernet frame payload and bounds static RAM usage on the device.

### BLE GATT

**Service UUID:** `29825AAA-D882-46F7-A4D6-EA8431AD3455` (uDisplay Service)

Two characteristics:

| Characteristic | UUID | Properties | Direction | Purpose |
|---|---|---|---|---|
| `control` | `29825AAA-D882-46F7-A4D6-EA8431AD3456` | WRITE_WITH_RESPONSE | client → device | Commands: handshake ack, hash request, chunk requests, events |
| `data` | `29825AAA-D882-46F7-A4D6-EA8431AD3457` | INDICATE | device → client | Responses: handshake, hash batch, chunk data, state updates, heartbeat, property messages |

**MTU negotiation:** Client requests MTU = 512 bytes on connect. Device accepts up to its stack maximum (ESP-IDF supports up to 512). Effective payload per ATT packet = negotiated MTU − 3.

**Reliability model.** Both directions use confirmed ATT operations: `control` is written with `WRITE_WITH_RESPONSE`, and `data` uses `INDICATE` (the client's ATT layer confirms each indication) instead of `NOTIFY`, which has no delivery guarantee. The client subscribes by writing `0x0002` to the `data` characteristic's CCCD. Each direction has at most one ATT operation outstanding, and the link delivers them in order. A confirmation means "delivered to the peer's host stack", not "consumed by the application". If a confirmation never arrives, ATT's 30 s transaction timeout terminates the connection, so a stalled link ends in a disconnect, never a silent hang.

Consequences for implementers:
- **Device send path:** only one indication may be unconfirmed at a time, so a device must queue the fragments of a message and send the next one when the previous is confirmed (on NimBLE: `BLE_GAP_EVENT_NOTIFY_TX` with status `BLE_HS_EDONE`). The queue must be bounded; overflow, an allocation failure, or an indication that ends in `BLE_HS_ETIMEOUT` is a link error (disconnect). libudisplay's NimBLE backend (`libudisplay/src/nimble/udisplay_nimble.c`) implements this.
- **Client write timeout (5 s).** The Qt client doesn't rely on the ATT 30 s timeout alone, because some host stacks lose a write response without ending the connection. If a `control` write isn't confirmed within 5 s, the client reports "BLE write timeout" and disconnects. On the device side, the write response goes out only after the GATT write callback returns. On NimBLE that callback is where `udisplay_feed()` runs, and it calls the firmware's event handlers (`on_*_press`, `on_*_change`, ...). **A handler must therefore return well within 5 s.** Move slow work (motor moves, `delay()`, long I/O) out of the handler, for example into a task or a flag polled from the main loop. See libudisplay's NimBLE backend (`ctrl_access` in `libudisplay/src/nimble/udisplay_nimble.c`).
- **No exactly-once across a reconnect.** If the link dies with a message in flight, neither side knows whether it was applied. That needs message-level sequence numbers or idempotent operations above the transport, and is out of scope here.
- **Throughput** is roughly one fragment per connection interval per direction. A future optional fast path may add extra characteristics (for example `WRITE_WITHOUT_RESPONSE` / `NOTIFY` variants); a device would advertise support simply by exposing them, and the confirmed path would remain the fallback. It is not specified here.

**`control` characteristic — WRITE_WITH_RESPONSE:** Every write to `control` uses ATT `WRITE_WITH_RESPONSE`, which provides ATT-level delivery confirmation. This eliminates the silent drop risk present in `WRITE_NO_RESPONSE` on Android (OEM-specific buffering behaviour). Client messages up to and including `HANDSHAKE_ACK(auth)` (35 bytes) exceed a single ATT packet at minimum MTU; all client→device messages are subject to the BLE framing rules below.

**BLE fragmentation (both characteristics).** Any uDisplay message that does not fit in a single ATT packet must be fragmented. The framing header differs between the first and continuation fragments.

**First fragment** (offset = 0):
```
[u16 offset=0  ]  byte position in original message (always 0x0000 for first)
[u8  packet_id ]  increments for each new message; wraps 255 → 0; independent per transmitter
[u16 length    ]  total byte count of the original (unframed) message
[u8  flags     ]  0x00 = data (uDisplay protocol message), 0x01 = control (transport control message);
                  any other value is reserved and rejected
[N×  u8 payload]  first N bytes of the message (as many as fit in the ATT packet)
```

**Continuation fragment** (offset > 0):
```
[u16 offset    ]  byte position of this fragment's payload within the original message
[u8  packet_id ]  same value as the first fragment for this message
[N×  u8 payload]  next N bytes of the message
```

Header sizes: first fragment = 6 bytes; continuation fragment = 3 bytes. Minimum usable MTU is 7 bytes effective payload (covers 6-byte first-fragment header + 1 payload byte). Implementations MUST support any negotiated MTU ≥ 7 effective bytes; the framing spec is MTU-agnostic.

**Single-fragment messages:** When the entire message (including the 6-byte first-fragment header) fits in one ATT packet, it is sent as a single first fragment with no continuations. The receiver detects completion immediately: `offset (0) + fragment_payload_size == length`.

**Completion rule:** The receiver assembles fragments until `offset + fragment_payload_size == length`. At that point the full message is complete and ready for protocol parsing. Any fragment whose payload would cause `accumulated_bytes > length` is a framing error (see the error rules below).

**packet_id semantics and wrap-around:** `packet_id` is an 8-bit counter maintained independently by each transmitter (device for `data`; client for `control`). It increments by 1 for each new message and wraps from 255 to 0. All fragments of the same message carry the same `packet_id`. Wrap-around is a normal condition: a new message with `packet_id = 0` following `packet_id = 255` MUST be accepted as a fresh message, not confused with the preceding packet. `packet_id` counters on both sides reset to 0 on each new BLE connection.

**Receiver error rules:** Because the link is reliable and ordered, a fragment that violates the framing rules can only mean an implementation bug or corrupt state. The receiver MUST treat any of the following as a **link error: discard the in-flight reassembly and disconnect**. It must not resynchronise on the next `offset = 0` fragment.

| Condition | Action |
|---|---|
| Fragment shorter than its header (fewer than 3 bytes, or a first fragment under 6 bytes) | Link error |
| `flags` other than `0x00` (data) or `0x01` (control) in first fragment | Link error |
| Control message that is not a known control code (see below) | Link error |
| `length > 1024` (`UDISPLAY_MAX_MSG_SIZE`) in first fragment | Link error |
| First fragment payload larger than its declared `length` | Link error |
| Continuation fragment with no message in flight | Link error |
| `offset ≠ expected_next_offset` (gap or wrong position) | Link error |
| Unexpected `packet_id` on a continuation fragment | Link error |
| `accumulated_bytes + fragment_payload_size > length` (over-completion) | Link error |

Implementations MUST compute the accumulated size in a type wider than `u16` (`offset` can be up to `0xFFFF`), so that `offset + payload_len` cannot wrap and slip past the bounds check.

A fragment with `offset = 0` always starts a fresh reassembly, discarding any previously accumulated bytes for an incomplete message (this is not an error). The `flags` value of the first fragment applies to the whole message (continuations carry no flags). Values other than `0x00`/`0x01` stay reserved as a forward-compatibility hook.

**Connection reset:** Both `packet_id` counters reset to 0 on BLE disconnect and reconnect. The first fragment of the first message after reconnect will have `offset = 0, packet_id = 0`; the receiver accepts it unconditionally.

**Transport control messages (`flags = 0x01`).** A control message belongs to the BLE transport, not to the uDisplay protocol: it is reassembled like any other message but never passed to the protocol layer. Its first payload byte is the control code; control messages share the transmitter's `packet_id` counter with data messages.

| Code | Name | Payload | Direction |
|---|---|---|---|
| `0x01` | `HELLO` | `[u8 0x01]` (length = 1) | device → client, echoed client → device |

Any other code, or a `HELLO` whose length is not 1, is a link error.

**Transport readiness (HELLO).** An ATT confirmation only proves that the peer's host stack received an indication, not that the application did. On Linux/BlueZ an indication that arrives right after the client subscribes can be confirmed and still never reach the application, so a `HANDSHAKE` sent at that moment could be lost. The protocol therefore does not start until the device has proved the application-level path works in both directions:

1. Once the client has subscribed to `data` indications, the device sends `HELLO` and repeats it every **100 ms** (`UDISPLAY_BLE_HELLO_INTERVAL_MS`) until an echo arrives.
2. The client echoes every `HELLO` it receives, unchanged, as a control message on `control` (with its own `packet_id`). It does nothing else with it and needs no state of its own for this.
3. The first echo makes the transport ready: the device stops retrying and sends `HANDSHAKE`. Echoes of `HELLO`s that were still in flight arrive later and are ignored.

Until the transport is ready, the device sends no protocol messages, `HEARTBEAT` included. Its comms watchdog still runs: a client that never echoes is dropped after `UDISPLAY_HB_MISS_MAX` heartbeat periods, like a stalled bootstrap. A new connection runs the readiness check again.

Example, device's first message of a connection: `00 00 00 01 00 01 01` (offset 0, packet_id 0, length 1, flags = control, `HELLO`).

Compatibility: a client that predates control messages treats `flags = 0x01` as a link error and disconnects, so this requires an updated client. An updated client still works with older firmware, which never sends `HELLO` and starts with `HANDSHAKE`.

---

## Message Types

| Value | Name | Direction | Description |
|---|---|---|---|
| `0x00` | `HANDSHAKE` | device → client | Sent immediately after client connects (BLE: once the HELLO readiness check passed) |
| `0x01` | `HANDSHAKE_ACK` | client → device | Client confirms compatible protocol version |
| `0x02` | `CLIENT_READY` | client → device | Client signals bootstrap complete; device enters active state |
| `0x10` | `CHUNK_HEADER_REQUEST` | client → device | Request header (hash + length) for one chunk |
| `0x11` | `CHUNK_HEADER_RESPONSE` | device → client | Hash and length indicator for one chunk |
| `0x20` | `CHUNK_REQUEST` | client → device | Request a specific chunk by index |
| `0x21` | `CHUNK_RESPONSE` | device → client | One chunk of YAML blob data |
| `0x30` | `STATE_UPDATE` | device → client | Widget value changed |
| `0x31` | `EVENT` | client → device | User interaction (button, slider, toggle, text) |
| `0x32` | `SET_PROPERTY` | device → client | Set a runtime property of a widget |
| `0x33` | `RESET_PROPERTY` | device → client | Reset a widget property to its YAML-defined default |
| `0x40` | `HEARTBEAT` | device ↔ client | Keepalive; client echoes back to device watchdog |
| `0xFF` | `ERR_INVALID_CHUNK` | device → client | Requested chunk index out of bounds |

---

## Widget ID Ranges

```
0x00–0x0F   Reserved system widget IDs (16 slots)
              Reserved for future system use.

0x10–0xFF   User-defined widget IDs (240 slots)
              Assigned by udisplay-gen build, starting at 0x10.
```

The `widget_id` field in STATE_UPDATE, SET_PROPERTY, and RESET_PROPERTY always identifies a user-defined widget (0x10–0xFF). A `widget_id` outside this range is a protocol error — client logs and ignores.

Since proto 0x05 **every** widget has a `widget_id` — containers (`section`, `row`, `grid`, `dpad`) and decorations (`label`, `separator`) included — so SET_PROPERTY / RESET_PROPERTY can target any node of the widget tree. See [Widget ID Assignment](#widget-id-assignment).

---

## Message Formats

### HANDSHAKE (0x00) — device → client

Sent by the device immediately upon client connection. The `flags` byte (proto 0x04+) selects
between the no-auth bootstrap path and the auth-challenge path.

**No authentication (flags = 0x00):**

```
[u8  0x00          ]  msg_type
[u8  proto_version ]  uDisplay protocol version (current = 0x05)
[u8  flags         ]  0x00 = no auth; bits 1-7 reserved (MUST be 0)
[32× u8 merkle_root]  Merkle root of the compressed YAML blob (see docs/merkle.md)
[u16 chunk_count   ]  number of chunks in the blob
[u16 chunk_size    ]  size of each chunk in bytes (v1 = 256; last chunk may be smaller)
```

Total: 39 bytes (proto 0x04+). Prior to proto 0x04 the flags byte was absent: 38 bytes with
merkle_root at offset 2. Clients MUST check `proto_version` before parsing: ≤ 0x03 → old
38-byte layout; ≥ 0x04 → new 39-byte layout.

**Authentication required (flags = 0x01):**

```
[u8  0x00          ]  msg_type
[u8  proto_version ]  uDisplay protocol version (0x04+; current = 0x05)
[u8  flags         ]  0x01 = auth required
[u8  algorithm     ]  hash algorithm: 0x01 = HMAC-SHA256 (others reserved)
[32× u8 salt       ]  device-generated random salt; new salt issued on each attempt
```

Total: 35 bytes. The merkle_root is NOT included — it is sent in a second HANDSHAKE(flags=0)
after authentication succeeds.

### HANDSHAKE_ACK (0x01) — client → device

Client confirms protocol version and echoes the flags byte.

**No authentication (flags = 0x00):**

```
[u8  0x01              ]  msg_type
[u8  client_proto_max  ]  highest protocol version the client supports (current = 0x05)
[u8  flags             ]  0x00 = no auth (echoes HANDSHAKE flags)
```

Total: 3 bytes (proto 0x04+). Old firmware (proto ≤ 0x03) uses `len ≥ 2` check, so the
3-byte ACK is silently forward-compatible.

**Authentication (flags = 0x01):**

```
[u8  0x01              ]  msg_type
[u8  client_proto_max  ]  highest protocol version the client supports
[u8  flags             ]  0x01 = auth credential follows
[32× u8 credential     ]  HMAC-SHA256(key=password, message=salt)
```

Total: 35 bytes.

**Credential computation:** `credential = HMAC-SHA256(key=password, message=salt)` per RFC 2104.
The password is the HMAC key; the challenge salt is the HMAC message. Every platform ships
a well-tested HMAC implementation and the key/message roles are unambiguous — no concatenation
order or pre-hashing convention to get wrong.

**Version compatibility rule:** If `proto_version` from HANDSHAKE ≤ `client_proto_max`, the
client proceeds. If `proto_version` > `client_proto_max`, the client aborts and shows:
"Incompatible device: requires uDisplay protocol v{proto_version}. Update the app."

### Authentication Flow

When the device has `auth_algo = UDISPLAY_AUTH_HMAC_SHA256` configured:

```
CLIENT                                         DEVICE
  |                                               |
  |  [TCP/BLE connect]                            |
  |                            on_connect():      |
  |                            gen random salt    |
  |←──── HANDSHAKE(flags=1, HMAC-SHA256, salt) ───|
  |                                               |
  |  credential = HMAC-SHA256(key=pwd, msg=salt)  |
  |                                               |
  |── HANDSHAKE_ACK(flags=1, credential) ────────→|
  |                          call auth_check():   |
  |                          FAIL ────────────────┐
  |←──── HANDSHAKE(flags=1, HMAC-SHA256, new_salt)┘
  |  [retry — new salt prevents replay]           |
  |── HANDSHAKE_ACK(flags=1, new_credential) ────→|
  |                          PASS ────────────────┐
  |←──── HANDSHAKE(flags=0, merkle_root, ...) ────┘
  |── HANDSHAKE_ACK(flags=0) ────────────────────→|
  |  [normal bootstrap follows]                   |
```

`auth_check` return values: 1 = accepted, 0 = retry (new salt issued), -1 = disconnect.

While the challenge is outstanding the device accepts only `HANDSHAKE_ACK` and `HEARTBEAT`. `CLIENT_READY`, `CHUNK_HEADER_REQUEST`, `CHUNK_REQUEST` and `EVENT` are dropped, so a client that skips authentication can neither download the UI nor reach `on_client_ready` / `on_event`.

No rate limiting is built into the library; firmware MUST limit retries via `auth_check`.

**Security properties:**

| Property | Analysis |
|---|---|
| Password never in clear | Only HMAC-SHA256(key=password, message=salt) is transmitted |
| Replay prevention | New random salt per attempt |
| Brute-force resistance | No rate limiting in library; firmware must limit via `auth_check` |
| Algorithm agility | HMAC-SHA256 only (0x01); other IDs reserved but MUST NOT be implemented |
| Offline dictionary | Weak passwords vulnerable; KDF (PBKDF2, argon2) is firmware's responsibility |

### CLIENT_READY (0x02) — client → device

Client signals that bootstrap is complete and it is ready to receive runtime messages. The device enters **active state** on receipt: STATE_UPDATE pushes begin and EVENT messages are dispatched to firmware callbacks.

```
[u8  0x02]  msg_type
```

Total: 1 byte.

Sent by the client immediately before emitting `succeeded()`, in both the cache-hit path and the full-download path. If the device receives CLIENT_READY before HANDSHAKE_ACK (out-of-order), it is ignored. Receiving CLIENT_READY a second time while already active is idempotent.

**`on_client_ready` callback:** When the device transitions `active` from 0 to 1 on the first CLIENT_READY of a connection, it calls `cfg.on_client_ready(userdata)` (if non-NULL). This fires exactly once per connection; idempotent re-sends do not re-trigger it. Firmware uses this to push initial sensor values and reset internal state after bootstrap completes.

**Device behavior on active=0:** STATE_UPDATE sends are blocked; EVENT messages from the remote are silently dropped. HEARTBEAT is always sent regardless of active state (it only requires `connected=1`).

**Active state resets:** The device resets `active=0` on every new connection (both explicit disconnect+reconnect and reconnect-without-disconnect). A new CLIENT_READY must be sent for each connection.

### CHUNK_HEADER_REQUEST (0x10) — client → device

Client requests the header (hash + length indicator) for one chunk by index. The client sends N such requests after HANDSHAKE_ACK when the YAML blob is not cached.

```
[u8   0x10          ]  msg_type
[u16  chunk_index   ]  zero-based index of the chunk
```

Total: 3 bytes.

The client sends all N requests at once, then accumulates N sequential
CHUNK_HEADER_RESPONSEs. The responses arrive in the same order as the requests
because both TCP and BLE provide ordered delivery.

### CHUNK_HEADER_RESPONSE (0x11) — device → client

Device replies with the chunk's SHA-256 hash and a length indicator byte.
After all N responses are received, the client verifies
`SHA-256(hash_0 ‖ hash_1 ‖ ... ‖ hash_{N-1}) == merkle_root` before downloading chunks.
See `docs/merkle.md` for exact Merkle root computation.

```
[u8   0x11          ]  msg_type
[32×  u8  hash      ]  SHA-256 of the chunk (padded to 256 bytes before hashing)
[u8   len_byte      ]  0 = full 256-byte chunk; 1-255 = partial last chunk byte count
```

Total: 34 bytes (fixed). No chunk index is included — the client fills responses
sequentially into its hash array, relying on ordered delivery.

If `chunk_index` is out of range (≥ chunk_count from HANDSHAKE), the device replies
with `ERR_INVALID_CHUNK` (0xFF) instead.

Over BLE, a 34-byte response is fragmented across two ATT indications at MTU=23 (see BLE GATT § BLE fragmentation).

### CHUNK_REQUEST (0x20) — client → device

Client requests one chunk by zero-based index. The client sends requests for all missing chunks (those whose hash was not in cache or whose cached hash does not match).

```
[u8   0x20          ]  msg_type
[u16  chunk_index   ]  zero-based index of requested chunk
```

Total: 3 bytes.

### CHUNK_RESPONSE (0x21) — device → client

Device sends the requested chunk's raw bytes. No hash included (hashes were downloaded in batch; client verifies before reassembly).

```
[u8   0x21          ]  msg_type
[u16  chunk_index   ]  echoes the requested index
[N×   u8  data      ]  chunk_size bytes (or fewer for the last chunk)
```

Total: 3 + N bytes. For v1 chunk_size = 256: maximum 259 bytes.

The client verifies `SHA-256(data) == hash[chunk_index]` after receipt. On mismatch: discard and re-request the chunk (max 3 retries, then abort with error).

### ERR_INVALID_CHUNK (0xFF) — device → client

Device sends this when the requested chunk_index ≥ chunk_count.

```
[u8   0xFF          ]  msg_type
[u16  chunk_index   ]  echoes the invalid index
```

Total: 3 bytes.

Client behavior on receipt: abort transfer, show "Device reported invalid chunk error — firmware may be corrupted." Log the bad index.

### STATE_UPDATE (0x30) — device → client

Device pushes a new value for a widget.

```
[u8   0x30          ]  msg_type
[u8   widget_id     ]  target widget (0x10–0xFF)
[u8   value_type    ]  see Value Types table below
[N×   u8  value     ]  encoded value (N depends on value_type)
```

### EVENT (0x31) — client → device

Client sends a user interaction event to the device.

```
[u8   0x31          ]  msg_type
[u8   widget_id     ]  target widget ID (must be 0x10–0xFF)
[u8   event_type    ]  see Event Types table below
[N×   u8  value     ]  encoded value (N depends on event_type / value_type)
```

### HEARTBEAT (0x40) — device ↔ client

Device sends periodically to signal it is alive; client echoes the same 1-byte message back to the device. No additional payload.

```
[u8   0x40]  msg_type
```

Total: 1 byte.

**Heartbeat interval:** Recommended 5 seconds. Client watchdog timeout: 15 seconds (3× interval). On timeout, client enters RECONNECTING state.

**Symmetric echo:** When the client receives a HEARTBEAT from the device, it immediately sends an identical HEARTBEAT (0x40) back. This echo is the device's signal that the client is still processing messages.

**Device watchdog (`on_comms_error` callback):** After `active=1`, each call to `udisplay_heartbeat()` that is not preceded by an inbound HEARTBEAT echo increments an internal `hb_missed_count` counter. When `hb_missed_count` reaches `UDISPLAY_HB_MISS_MAX` (3), the library calls `cfg.on_comms_error(userdata)` exactly once. The counter is capped at `UDISPLAY_HB_MISS_MAX` — no further callbacks fire until the counter resets. The counter resets to 0 on: (a) any inbound HEARTBEAT echo, (b) `on_connect()`, or (c) `on_disconnect()`. Before `active=1`, missed heartbeats do not increment the counter (the client is still bootstrapping).

**`UDISPLAY_HB_MISS_MAX`** is defined in `libudisplay/udisplay.h` and equals 3 (15 s at the recommended 5 s interval).

---

### SET_PROPERTY (0x32) — device → client

Device sets a runtime property of a widget. The override is applied immediately and persists until the connection closes.

```
[u8   0x32          ]  msg_type
[u8   widget_id     ]  target widget (0x10–0xFF)
[u8   property_id   ]  which property to set (see Standard Properties below)
[N×   u8  value     ]  new value (encoding depends on property; see Standard Properties)
```

### RESET_PROPERTY (0x33) — device → client

Device resets a widget property to its YAML-defined default. No value bytes.

```
[u8   0x33          ]  msg_type
[u8   widget_id     ]  target widget (0x10–0xFF)
[u8   property_id   ]  which property to reset
```

Total: 3 bytes.

### Standard Properties

| Code | Name | Value type | Applicable to | Description |
|---|---|---|---|---|
| `0x01` | `ENABLED` | `uint8` (0=disabled, 1=enabled) | all widgets | Disabled widget is non-interactive and visually grayed out. On a container: its whole subtree |
| `0x02` | `VISIBLE` | `uint8` (0=hidden, 1=shown) | all widgets | Hidden widget takes no space in the layout. On a container: its whole subtree |
| `0x03` | `MODE` | `uint8` (0=ro, 1=rw) | `text` only | Switch text field between display and input mode at runtime |
| `0x04` | `STYLE` | `uint8` (widget-specific) | TBD | Change visual variant at runtime |
| `0x05–0x0F` | Reserved | TBD | TBD | Event filters, label changes, etc. |
| `0x10–0xFF` | User-defined | TBD | TBD | Future extension space |

**Device firmware API (libudisplay):**
```c
// Disable the rate slider during calibration
udisplay_set_property(WIDGET_ID_RATE, PROP_ENABLED, 0);

// Switch SSID field to read-only after config is saved
udisplay_set_property(WIDGET_ID_SSID, PROP_MODE, 0);

// Re-enable after calibration completes
udisplay_set_property(WIDGET_ID_RATE, PROP_ENABLED, 1);

// Restore SSID to its YAML-defined default mode
udisplay_reset_property(WIDGET_ID_SSID, PROP_MODE);
```

**Client behavior:**
- Property overrides are applied immediately on receipt, before the next render frame.
- Property overrides are **not persisted** — they exist only while the connection is open.
- On reconnect, all widget properties reset to their YAML-defined defaults (full reinitialization).
- An unknown `property_id` is logged and silently ignored (forward-compatible).
- A `widget_id` in the reserved range (< 0x10) is a protocol error — client logs and ignores.

---

## Value Types

Used in STATE_UPDATE (data path) and EVENT messages.

| Code | Name | Size | Encoding |
|---|---|---|---|
| `0x01` | `float32` | 4 bytes | IEEE 754 single-precision, little-endian; always finite (see below) |
| `0x02` | `int32` | 4 bytes | signed 32-bit integer, little-endian |
| `0x03` | `uint8` | 1 byte | unsigned 8-bit integer |
| `0x04` | `string` | 1 + N bytes | `u8` length prefix + UTF-8 bytes (max 255 chars) |

A `float32` value is always finite, in both directions. NaN, +Inf and -Inf (all exponent bits set) are never sent: libudisplay's `udisplay_send_float()` and the MicroPython runtime's `send_float()` drop them (the MicroPython one also drops a value outside the float32 range, which would arrive as ±Inf), and the client clamps a slider value to the float32 range before sending it. A receiver drops a message carrying one: the client ignores such a STATE_UPDATE, so the widget keeps its last value, and the device runtime drops such a `slider_change`. To show a fault such as a missing sensor reading, send a `string` instead.

---

## Event Types

Used in EVENT messages (client → device).

| Code | Name | Value encoding | Sent for widget type |
|---|---|---|---|
| `0x01` | `button_click` | no value (0 bytes) | `button`, `button-group` item |
| `0x02` | `slider_change` | `float32` (new position) | `slider` |
| `0x03` | `toggle_change` | `uint8` (0=off, 1=on) | `toggle` |
| `0x04` | `text_submit` | `string` (confirmed text) | `text` (rw mode) |
| `0x05` | `selection_change` | `uint8` (0-based index) | `dropdown` |
| `0x06` | `button_press` | no value (0 bytes) | `button`, `button-group` item |
| `0x07` | `button_release` | no value (0 bytes) | `button`, `button-group` item |

`button_click` (0x01) fires only on a complete tap (press + release within bounds). `button_press` (0x06) fires on press-down; `button_release` (0x07) fires on any release (including canceled touches). All three are always emitted by the client; firmware wires up only the handlers it needs.

For `button-group`: `widget_id` identifies the pressed item within the group (each item has its own widget_id assigned by codegen). A press does not select the item: selection is device-authoritative. Firmware confirms a selection with STATE_UPDATE on the **group's** `widget_id`, value type `uint8`, value = the selected item's `widget_id` (`0` = no item selected; `0x00`–`0x0F` are reserved, so `0` never names a real item). The client shows the selection only after that STATE_UPDATE arrives.

For `dropdown`: `widget_id` identifies the dropdown itself. The value byte is the 0-based index of the selected item in YAML declaration order.

For `toggle_change`, `selection_change` and `text_submit`: a payload too short for its value is malformed, and the device runtime drops it without invoking the application callback, rather than delivering a made-up value. An empty `toggle_change` is not "off", an empty `selection_change` is not the first item, and a `text_submit` with no length byte, or whose length byte is larger than the bytes that follow, is not delivered as empty or cut-short text. Bytes after the value are ignored.

For `slider_change`: the value must be a finite `float32`. The device runtime (libudisplay and the MicroPython runtime) silently drops an event whose value is NaN, +Inf, or -Inf (all exponent bits set) without invoking the application callback, because NaN slips past ordinary range clamps. No STATE_UPDATE is sent in reply, so a client should not send one. A payload shorter than 4 bytes is malformed and is dropped the same way (it is not delivered as `0.0`); bytes after the first 4 are ignored.

---

## Connection States

The device maintains a two-flag state machine per connection, with an optional `awaiting_auth_ack` sub-state when authentication is enabled, and a shared comms-miss watchdog that covers both a stalled BOOTSTRAP and a silent ACTIVE connection:

```
connected=0, active=0                ← initial / disconnected
       │
       │ on_connect()
       │   BLE only: sends HELLO, retries every 100 ms; nothing else is sent
       │   until the client's echo arrives (ble_ready=1), then:
       │   auth_algo=NONE   → sends HANDSHAKE(flags=0x00)
       │   auth_algo=HMAC_SHA256 → sends HANDSHAKE(flags=0x01, salt), sets awaiting_auth_ack=1
       ▼
connected=1, active=0                ← WAITING / BOOTSTRAP
       │
       │  [awaiting_auth_ack=1: AWAITING_AUTH_ACK sub-state]
       │  HANDSHAKE_ACK(flags=0x01) received:
       │    auth_check() → pass (1) : clears awaiting_auth_ack, sends HANDSHAKE(flags=0x00)
       │    auth_check() → fail (0) : resends HANDSHAKE(flags=0x01) with new salt (retry)
       │    auth_check() → drop (-1): closes connection
       │
       │  [awaiting_auth_ack=0: normal bootstrap]
       │  HANDSHAKE_ACK(flags=0x00) from client → device sends chunk headers/chunks
       │
       │  ┌── comms_miss_count reaches UDISPLAY_HB_MISS_MAX (no HANDSHAKE_ACK,
       │  │   CLIENT_READY, CHUNK_HEADER_REQUEST or CHUNK_REQUEST for N heartbeats)
       │  │   → on_comms_error() → firmware disconnects
       │  │
       │  CLIENT_READY received
       ▼
connected=1, active=1                ← ACTIVE
       │
       │  comms_miss_count reaches UDISPLAY_HB_MISS_MAX (no HEARTBEAT echo for
       │  N heartbeats) → on_comms_error() → firmware disconnects
       │
       │ on_disconnect() OR on_connect() (reconnect without disconnect)
       ▼
connected=0, active=0                ← disconnected (active always reset)
```

**In AWAITING_AUTH_ACK sub-state:**
- HEARTBEAT is sent (requires only `connected=1`).
- All other outbound messages are held until auth passes or the connection drops.
- A misbehaving client that sends HANDSHAKE_ACK(flags=0x00) while `awaiting_auth_ack=1` causes a silent disconnect.

**In WAITING/BOOTSTRAP state:**
- HEARTBEAT is sent (bypasses active gate — requires only `connected=1`).
- STATE_UPDATE pushes are blocked (`active=0`).
- Incoming EVENT messages are silently dropped.
- **Bootstrap-stall watchdog:** if the client connects but never progresses (no `HANDSHAKE_ACK`, `CLIENT_READY`, `CHUNK_HEADER_REQUEST`, or `CHUNK_REQUEST` arrives) for `UDISPLAY_HB_MISS_MAX` consecutive heartbeats, `on_comms_error` fires and the device gives up on the connection — the same recovery path as the post-active heartbeat-miss watchdog below, just triggered earlier. This shares one counter (`comms_miss_count`) and one threshold with the ACTIVE-state watchdog, since a connection is never in both states at once.
- On BLE, the watchdog also covers the HELLO readiness check: before the client echoes a `HELLO`, `udisplay_heartbeat()` sends no `HEARTBEAT` but still counts a miss.
- On BLE transport specifically, this watchdog only starts counting once the counted connection begins (`on_connect()` is called) — the narrower window between radio-level connect and BLE indication subscribe isn't covered by this watchdog (firmware-level concern, not a library state). libudisplay's NimBLE backend covers it: a client that hasn't subscribed after `UDISPLAY_HB_MISS_MAX` heartbeat periods is disconnected.

**In ACTIVE state:**
- All message types flow normally.
- **Heartbeat-miss watchdog:** unchanged from before — resets only on a `HEARTBEAT` echo from the client; fires `on_comms_error` after `UDISPLAY_HB_MISS_MAX` consecutive misses.

**Active flag reset:** `active` is set to 0 on both `on_disconnect()` and `on_connect()`. The second reset handles the BLE drop-without-disconnect case: if the device receives a new connection without a prior disconnect event, it resets active and waits for CLIENT_READY.

---

## Bootstrap Sequence

```
CLIENT                                  DEVICE
  |                                        |
  |                                connected=1, active=0 (WAITING)
  |←────── HANDSHAKE ─────────────────────|  (proto_version, merkle_root, chunk_count)
  |                                        |
  |── HANDSHAKE_ACK ──────────────────────→|  (client_proto_max)
  |                                        |
  | [client checks cache]                  |
  |                                        |
  | [cache HIT]────────────────────────────────────────────────────────────┐
  |                                        |                               │
  | [cache MISS]                           |                               │
  |── CHUNK_HEADER_REQUEST(0) ────────────→|                               │
  |── CHUNK_HEADER_REQUEST(1) ────────────→|                               │
  |    ... (all N sent at once)            |                               │
  |←── CHUNK_HEADER_RESPONSE (hash0, lb0)─|                               │
  |←── CHUNK_HEADER_RESPONSE (hash1, lb1)─|                               │
  |    ... (N responses, ordered)          |                               │
  | [verify SHA256(h0‖…‖hN-1)==merkle_root]|                               │
  |── CHUNK_REQUEST (index i) ────────────→|                               │
  |←────── CHUNK_RESPONSE (index i) ──────|  (or ERR_INVALID_CHUNK)       │
  | [verify chunk hash, retry up to 3×]   |                               │
  | ... repeat for all N chunks ...        |                               │
  | [reassemble blob, store in cache]      |                               │
  |                                        |◄──────────────────────────────┘
  |── CLIENT_READY ───────────────────────→|  device sets active=1 (ACTIVE)
  |                                        |
  |←────── STATE_UPDATE (0x10) ───────────|  (widget data, continuous stream)
  |←────── SET_PROPERTY / RESET_PROPERTY ─|  (property override, optional)
  |←────── HEARTBEAT ─────────────────────|  (every ~5s; also sent during bootstrap)
  |── EVENT (widget_id >= 0x10) ──────────→|
```

**On disconnect:** Client enters RECONNECTING state. All widgets disabled. All runtime property overrides cleared. Full bootstrap sequence runs on reconnect — no fast-resume shortcut.

---

## Widget ID Assignment

Widget IDs are assigned by `udisplay-gen build` at code generation time (ID scheme v5, proto 0x05+):

1. Collect the **ID path** of every widget in the YAML definition — every
   widget gets one: leaves, containers (`section`/`row`/`grid`/`dpad`),
   decorations (`label`/`separator`), `button` face children and
   `button-group` items. `dropdown` items are options, not widgets, and get none.
   - A top-level widget's path is its key (`advanced`).
   - Every other widget's path is its parent's path plus its own key:
     **container keys are namespaces** for their descendants. A slider
     `rate` in a row `tuning` of section `advanced` is
     `advanced.tuning.rate`. The same applies to `button` face children
     (`relay1.relay1_status`, and `btn.face_row.icon` for a row on a button
     face) and `button-group` items (`mode_sel.ac`).
   - This structural path is the wire contract. It does not depend on any
     container's `namespace:` flag (see step 3).
2. Sort all paths alphabetically and assign `widget_id` starting at **0x10**,
   incrementing by 1 in sorted order. Two widgets resolving to the same path
   (only possible with a `.` inside a key, which the schema rejects) are an
   error in both codegen and the client.
3. The mapping is embedded in the generated firmware API under each
   widget's **name path**, which codegen derives from the YAML separately
   from the structural path. A `section`/`row`/`grid` is transparent to
   generated names unless it sets `namespace: true`. A namespace container,
   a `dpad`, a `button-group` and a `button` with face children prefix their
   children's names with their own key. So moving a widget between
   transparent containers changes no firmware identifier (its wire ID may
   change; both sides regenerate it):
   ```c
   #define WIDGET_ID_ADVANCED             0x10   // advanced: a section, namespace: true
   #define WIDGET_ID_ADVANCED_TUNING      0x11   // advanced.tuning: a row in it
   #define WIDGET_ID_ADVANCED_RATE        0x12   // advanced.tuning.rate (row is transparent)
   #define WIDGET_ID_MODE                 0x13
   // relay1.relay1_status is a button face child — also gets its own ID
   #define WIDGET_ID_RELAY1               0x14
   #define WIDGET_ID_RELAY1_RELAY1_STATUS 0x15
   ```
   Name paths must be unique: a key appears once per naming scope, so two
   `temp` widgets in two transparent rows are a validation error ("rename
   one, or set `namespace: true` on a section/row/grid that separates
   them"), and so are name paths that normalize to the same C name
   (`advanced_rate` next to `advanced.rate`). The C++ and MicroPython
   backends nest along the name path: every widget is a member of its
   naming scope (`ui.advanced.rate.set(2.5)`; `ui.advanced.tuning` for the
   row itself), containers included, with `set_property()` /
   `reset_property()`.
4. Maximum 240 widgets per device (0x10–0xFF) — containers, decorations and
   button-group items count (`udisplay-gen` `MAX_WIDGETS`, client
   `kMaxWidgets`).
5. Maximum nesting depth 10: a widget's structural path has at most 10
   keys (`udisplay-gen` `MAX_NESTING_DEPTH`, client
   `kMaxWidgetNestingDepth`). Both sides check rules 4 and 5 in one walk
   in declaration order (parents first) that stops at the first widget past
   either limit, before any other walk: YAML aliases can't make it recurse
   deeper than 10 levels or visit more than 240 widgets.

The Qt client derives the same mapping by parsing the YAML blob (same sort order). Both sides use `widget_id` as the sole identifier in all STATE_UPDATE, EVENT, SET_PROPERTY and RESET_PROPERTY messages.

**Pre-0x05 firmware.** Before proto 0x05 containers and decorations got no
ID and container keys were not part of their children's paths, so the
numbering of any YAML containing a container differs. The client
implements only the current scheme: regenerate firmware built with an older
`udisplay-gen`, and build it against the `libudisplay` from the same release.

**Property inheritance.** `ENABLED` and `VISIBLE` apply to a widget's whole
subtree: setting `ENABLED=0` on a `section` disables every widget inside it;
`VISIBLE=0` hides it with its children. A child's own override still applies
underneath (re-enabling the section does not re-enable a child that was
disabled on its own).

The system property constants are also defined in `udisplay_ui.h`:
```c
#define PROP_ENABLED  0x01
#define PROP_VISIBLE  0x02
#define PROP_MODE     0x03
#define PROP_STYLE    0x04
```

---

## v1 Layout Model

The v1 client renders all top-level widgets in a **single vertical `QScrollArea`**, in
the order they are declared in the YAML definition.

```
┌─────────────────────────┐
│  QScrollArea            │
│  ┌─────────────────┐    │
│  │ widget[0]       │    │
│  ├─────────────────┤    │
│  │ widget[1]       │    │
│  ├─────────────────┤    │
│  │ widget[2]       │    │
│  │   ...           │    │
│  └─────────────────┘    │
└─────────────────────────┘
```

**Rules:**

- YAML declaration order = render order. The codegen does NOT sort top-level widgets
  for rendering (only for widget ID assignment).
- Each top-level widget is full-width within the scroll area.
- `button-group` is the only interactive widget with an internal layout (`layout: grid`
  — the only supported value; a directional pad is the separate `dpad` container type).
- `button` with `widgets:` face children (`led`, `rgbled`, `display`, `label`, or a
  nested `row`/`grid` of those) renders them inline, at normal size, within the
  button — not as a separate row. `label`/`led`/`rgbled` faces use the button's
  accent/face color instead of the standalone text/dot color, but are not
  shrunk (compact mode no longer resizes them).
- Standalone `led` renders as a full-width row (dot + label, left-aligned).
- The `VISIBLE` property (set via `SET_PROPERTY`) hides a widget and
  **collapses its space** — it does not leave a gap.

**v1 layout containers** — `section`, `row`, `grid`, and `dpad` — are available as of
v1 widget expansion. They send no protocol messages of their own, but (since proto
0x05) each has a widget ID so firmware can SET_PROPERTY it (e.g. hide a whole
section). Their children are regular widgets with IDs:

- `section` — groups widgets under a collapsible header. Children render vertically inside.
- `row` — renders children side-by-side with optional `flex` weights (proportional width).
  Children with no `flex` use their implicit width. Children with `flex: N` fill
  remaining space proportionally. Both `row` and its children accept `align`
  (`"left"`\|`"right"`\|`"center"`) to control cross-axis-free positioning for
  non-stretching children.
- `grid` — renders children in a multi-column grid. `columns` controls the column count.
  Same `flex`/`align` semantics as `row`, but `flex` ratios only compete within a column.
- `dpad` — renders `button` children into a 5-position directional pad (cross shape),
  placed by each child's `position` (`"top"`\|`"right"`\|`"bottom"`\|`"left"`\|`"center"`).
  Unlike `button-group`, it has no group-level state or selection — each child button
  sends its own independent BUTTON_PRESS/BUTTON_RELEASE/BUTTON_CLICK events.

All four declare `layout-v2` as their capability token — currently reserved for
future use and not yet enforced by the client (see `docs/widgets.md` § capabilities
field). Omit `capabilities:` in the `device:` block for now.

**v2:** The WebView widget and MVVM reactive datamodel are the planned v2 additions.

---

## Error Codes

| Code | Name | Direction | Meaning |
|---|---|---|---|
| `0xFF` | `ERR_INVALID_CHUNK` | device → client | Requested chunk index ≥ chunk_count |

All other error conditions are handled by the connection layer (disconnect + reconnect) or the Qt client UI (error messages). See `docs/error-codes.md` for the full client-side error catalog.

---

## Protocol Test Vectors

`tests/protocol_vectors.json` contains canonical encoded byte sequences for each message type. Both `pytest` (codegen) and `gtest` (libudisplay) validate against these vectors in CI. Any encoding disagreement between the two implementations is a build failure.

Format:
```json
{
  "HANDSHAKE": {
    "input": { "proto_version": 3, "merkle_root": "...", "chunk_count": 16, "chunk_size": 256 },
    "bytes": "00 03 ..."
  },
  "STATE_UPDATE_data": {
    "input": { "widget_id": "0x10", "value_type": "float32", "value": 3.14 },
    "bytes": "30 10 01 c3 f5 48 40"
  },
  "SET_PROPERTY": {
    "input": { "widget_id": "0x10", "property_id": "ENABLED", "value": 0 },
    "bytes": "32 10 01 00"
  },
  "RESET_PROPERTY": {
    "input": { "widget_id": "0x10", "property_id": "ENABLED" },
    "bytes": "33 10 01"
  },
  ...
}
```

---

## Development Tools

### demo01–demo03 — hardware-less TCP device emulators

`demos/demo01/`, `demos/demo02/`, and `demos/demo03/` are Linux applications that each
act as a uDisplay device over TCP, with no ESP32 required. They are the primary
showcase, development, and integration-test tool for the Qt client — use one instead
of real hardware during desktop development. The three demos share the same widget
layout and TCP device architecture; they differ in which `udisplay-gen` output
language they build against: demo01 generates plain C, demo02 generates C++
(`--lang cpp`), and demo03 generates modern C++ with `std::function` handlers
(`--lang cpp --modern`) — see [Widget reference](widgets.md) for what each generated
API looks like.

**What they simulate:** each demo drives a full YAML widget definition
(`demos/demoNN/demoNN.yaml`) with simulated sensor and interaction behavior — a
numeric reading on a timer, an LED that reacts to a button, a slider/toggle that
echoes back, and so on. The exact widget set and behaviors are demo-specific and
expected to change over time as the showcase evolves; read the relevant `.yaml` and
source file for the current details rather than treating any specific widget list as
fixed.

**Architecture (representative — demo01):**

```
main thread ──── TCP accept (single-client; second connection rejected + logged)
recv thread ──── recv() accumulation + udisplay_tcp_unframe() + udisplay_on_message()
timer thread ─── nanosleep(100ms) base tick
                  ├── heartbeat every 5 s
                  └── data update at (base_rate × multiplier) Hz
```

All libudisplay calls serialised behind a single `pthread_mutex_t`. The send callback
wraps raw messages with `udisplay_tcp_frame()` before writing to the socket.

**Build:**

```bash
cmake -S demos/demo01 -B build/demo01 -DCMAKE_BUILD_TYPE=Debug
cmake --build build/demo01
./build/demo01/demo01 [port]   # default port: 5555
```

Substitute `demo02`/`demo03` for `demo01` to build the other two. Each `CMakeLists.txt`
pulls in `libudisplay` as a subdirectory (standalone non-IDF build) and runs
`udisplay-gen build demoNN.yaml` (with `--lang cpp`/`--lang cpp --modern` for demo02/03)
as a CMake custom command at build time.

**Known gaps (deferred):**
- Not wired into the root CMake build — configure each demo separately as shown above
- No test coverage for the multi-thread architecture
- No graceful SIGINT/SIGTERM handler
- TCP send has no partial-write/EAGAIN retry

**Successor:** `demo05` (minimal ESP32 BLE demo, real hardware) is the first firmware
demo built on real hardware instead of a TCP emulator — see
[`demos/demo05/README.md`](../demos/demo05/README.md). demo01–demo03 remain the
desktop-side development and integration-test tools; demo05 (and eventually demo07)
are the real-hardware showpieces.

---

## Changelog

| Version | Date | Changes |
|---|---|---|
| v1.0 | 2025-03-23 | Initial specification. |
| v1.1 | 2025-03-23 | Reserved widget_id 0x00–0x0F. Added property command processor (widget_id=0x00). User widgets start at 0x10. Added text_submit event type (0x04). |
| v1.2 | 2025-03-24 | Added Development Tools section documenting demo01 (hardware-less TCP emulator, all 7 widget types). |
| v1.3 | 2025-03-26 | Added CLIENT_READY (0x02): client→device message that gates active state. PROTO_VERSION bumped to 0x02. Added Connection States section with active-flag state machine. STATE_UPDATE and EVENT only valid in active state; HEARTBEAT bypasses gate. |
| v1.4 | 2025-03-31 | Dropped Property Command Processor (STATE_UPDATE widget_id=0x00 hack). Replaced with dedicated top-level messages SET_PROPERTY (0x32) and RESET_PROPERTY (0x33). Standard Properties table carried forward. PROTO_VERSION bumped to 0x03. Widget ID range 0x00–0x0F fully reserved (no assigned semantics). |
| v1.5 | 2026-02-03 | Added `selection_change` event (0x05) for `dropdown` widget type. Updated v1 Layout Model to document `section`, `row`, and `grid` as v1 layout containers (not deferred to v2). Fixed HANDSHAKE `proto_version` annotation to reflect current value 0x03. |
| v1.6 | 2026-05-04 | HEARTBEAT (0x40) is now device ↔ client (symmetric echo). Added `on_client_ready` callback (fires once on 0→1 active transition). Added device-side heartbeat watchdog (`hb_missed_count`, `UDISPLAY_HB_MISS_MAX=3`, `on_comms_error` callback). No wire-format change; no protocol version bump. |
| v1.7 | 2026-05-08 | Added `button_press` (0x06) and `button_release` (0x07) event types for `button` and `button-group` items. Renamed existing 0x01 constant to `button_click` (wire code unchanged; backward compatible). No protocol version bump — EVENT message format is unchanged; new event_type values are additive. |
| v2.1 | 2026-05-09 | Optional HMAC-SHA256 challenge-response authentication. PROTO_VERSION bumped to 0x04 (breaking). HANDSHAKE(flags=0x00) now 39 bytes — flags byte inserted at offset 2, merkle_root shifts to offset 3. New HANDSHAKE(flags=0x01) auth-challenge (36 bytes: msg_type + proto_version + flags + algo + salt[32]). HANDSHAKE_ACK(flags=0x00) now 3 bytes; HANDSHAKE_ACK(flags=0x01) 35 bytes (adds 32-byte credential). Connection States updated with AWAITING_AUTH_ACK sub-state. Clients with proto_version < 0x04 continue to receive the legacy 38-byte no-auth HANDSHAKE. |
| v2.2 | 2026-05-17 | BLE GATT framing redesign. Replaced 1-byte `frag_flags` scheme with offset+packet_id framing: first fragment carries `[u16 offset=0][u8 packet_id][u16 length][u8 flags]`; continuations carry `[u16 offset][u8 packet_id]`. Completion detected by `offset + frag_payload_size == length`. `control` characteristic upgraded from WRITE_NO_RESPONSE to WRITE_WITH_RESPONSE (ATT-level delivery confirmation). Both characteristics use BLE framing (not data-only as previously stated — `HANDSHAKE_ACK(auth)` is 35 bytes and requires fragmentation at min MTU). `packet_id` counters are independent per transmitter and reset to 0 on reconnect. Explicit error rules added for flags, length cap (1024 bytes), offset gaps, wrong offsets, unexpected packet_id, and over-completion. No PROTO_VERSION bump — BLE framing is implemented in the client's BleTransport, not yet deployed as of this changelog entry. |
| v2.3 | 2026-07-27 | `dpad` split out of `button-group` into its own v1 layout container (`section`/`row`/`grid`/`dpad`) — `button-group`'s `layout: dpad` removed (grid-only now); a dpad's children are ordinary `button` widgets carrying a `position` (`"top"`\|`"right"`\|`"bottom"`\|`"left"`\|`"center"`). No wire-format change — dpad carries no widget ID and sends no protocol messages of its own; each child button sends its own independent `button_press`/`button_release`/`button_click` events, same as any standalone button. No PROTO_VERSION bump. |
| v2.4 | 2026-09-25 | `button-group` exclusive selection implemented (issue #41): firmware selects an item with STATE_UPDATE(group widget_id, `uint8`, item widget_id), `0` = none. No wire-format change: reuses the existing STATE_UPDATE and `uint8` value type. No PROTO_VERSION bump. |
| v2.5 | 2026-09-30 | BLE transport readiness check (issue #45). First-fragment `flags` now defined: `0x00` = data, `0x01` = transport control; other values stay reserved. New control message `HELLO` (`0x01`): the device repeats it every 100 ms after the client subscribes and sends `HANDSHAKE` only after the client echoes it, because an ATT-confirmed indication can still be lost before it reaches the client application. libudisplay: optional host timer (`timer_start`/`timer_stop` in `udisplay_config_t`, `udisplay_timer_expired()`, `udisplay_set_timer()`); without one, the HELLO is retried from `udisplay_heartbeat()`. BLE only; no PROTO_VERSION bump. Older clients reject `flags = 0x01`, so devices on this version need an updated client. |
| v2.6 | 2026-10-01 | Every widget gets a `widget_id` (issue #43): containers (`section`/`row`/`grid`/`dpad`) and decorations (`label`/`separator`) now take an ID slot, and every container key is a segment of its descendants' ID paths (`section.row.leaf`). Generated firmware names use a separate name path: `section`/`row`/`grid` add a prefix only with `namespace: true`, while `dpad`, `button-group` and button faces always do, and names must be unique per naming scope. SET_PROPERTY/RESET_PROPERTY can target any widget; `ENABLED`/`VISIBLE` on a container apply to its subtree. IDs shift relative to the old leaf-only scheme, so PROTO_VERSION bumped to 0x05: older clients reject v5 devices with the existing "Update the app" error. Firmware generated before 0x05 must be regenerated — the client has no leaf-only fallback (pre-release, no compatibility shim). No message-format change. |
| v2.7 | 2026-10-19 | Client BLE write timeout (issue #23). The Qt client fails the link with "BLE write timeout" when a `control` WRITE_WITH_RESPONSE isn't confirmed within 5 s, instead of waiting on the ATT 30 s timeout, which some host stacks never enforce. Devices must send the write response within that window: on NimBLE it goes out after the write callback (and the event handlers `udisplay_feed()` calls from it) returns. BLE only; no message-format change, no PROTO_VERSION bump. |
| v2.8 | 2026-12-13 | Non-finite floats and malformed events (issue #61, TODO-062). A `float32` value is always finite in both directions: the device runtimes don't send NaN/±Inf, and the client drops a STATE_UPDATE carrying one. The device runtimes drop a `toggle_change` or `selection_change` with an empty payload and a `text_submit` whose length byte exceeds its payload, instead of delivering a made-up value. No wire-format change, no PROTO_VERSION bump. |
