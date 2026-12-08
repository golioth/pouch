# Changelog

All notable changes to Pouch will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [v0.3.0] - 2026-12-11

### Breaking Changes

- Events: several syncs over one connection now share one uplink
  session, so `POUCH_EVENT_SESSION_START` and `POUCH_EVENT_SESSION_END`
  no longer fire for every sync. With BLE GATT they fire once per
  gateway connection, with the HTTP and CoAP clients at the first sync
  and after a failed sync. Use the new `POUCH_EVENT_POUCH_OPEN` to act
  at the start of every sync, and the return value of the client's sync
  function to act at its end.
- `POUCH_STREAMS_MAX` is 31 instead of 126: at most 31 streams can be
  open at once.
- Zephyr: `CONFIG_POUCH_TRANSPORT_NONE` is removed. Remove it from your
  configuration: selecting no transport is the default.
- `CONFIG_POUCH_TRANSPORT_SAR` can no longer be set in `prj.conf` or
  `sdkconfig`. A custom transport that uses segmentation and reassembly
  (SAR) must select it from its own Kconfig option.
- Transports: custom transports need updating:
  - `struct pouch_uplink` is removed: drop the `uplink` argument from
    `pouch_wait_for_queue()`, `pouch_uplink_fill()`,
    `pouch_uplink_error()` and `pouch_uplink_finish()`.
  - `pouch_uplink_start()` returns `int` and no longer opens a pouch.
    At the start of every sync, call `pouch_uplink_start()` and then the
    new `pouch_uplink_pouch_open()`. At its end, call the new
    `pouch_uplink_pouch_close()`, also when the sync fails. Call
    `pouch_uplink_finish()` when the connection ends.
  - `pouch_downlink_start()` returns `int`, and `-EALREADY` until the
    previous downlink has been ended with `pouch_downlink_finish()`. Do
    not push data into the downlink when it fails.

### Highlights

- New serial transport on Zephyr, for applications that bring their own
  serial link between a device and a gateway.
- A more reliable BLE GATT transport: lost fragments are retransmitted.
- Security fixes in the encryption and the downlink replay protection.
- Several syncs over one connection now share one uplink session. See
  Breaking Changes above.

### Added

- Zephyr: serial transport, enabled with
  `CONFIG_POUCH_TRANSPORT_SERIAL=y` on the device and the gateway. The
  application provides the serial link.
- BLE GATT: `CONFIG_POUCH_TRANSPORT_SAR_TX_WINDOW` (default 3) sets how
  many fragments are sent before waiting for an acknowledgement.
- BLE GATT: `CONFIG_POUCH_TRANSPORT_SAR_MAX_RETRIES` (default 5) sets
  how many times unacknowledged fragments are resent before the
  transfer is given up.
- Examples: `CONFIG_EXAMPLE_FW_UPDATE_SHA256_VERIFY=y` makes
  `zephyr/ble_gatt` log the SHA256 of a downloaded OTA component
  instead of writing it to flash, to test OTA without updating the
  firmware.
- Examples: `CONFIG_EXAMPLE_POUCH_DEVICE_CRT_FILENAME` and
  `CONFIG_EXAMPLE_POUCH_DEVICE_KEY_FILENAME` (defaults `crt.der` and
  `key.der`) set the file names of the device certificate and key in
  `zephyr/ble_gatt`, `zephyr/gateway` and
  `zephyr/gateway_custom_connect`, so several images can keep their
  credentials in one directory.

### Changed

- BLE GATT: the gateway skips uploading the device certificate once the
  device has received a valid downlink since boot, which saves about 400
  bytes per connection. Only the device needs v0.3.0 for this.
- Downlink: a corrupted pouch header, an unsupported header version or
  a rejected session fails the downlink at once instead of letting it
  time out.
- Uplink: the stack now uses statically allocated buffers for encrypted
  payloads instead of malloc.
- ESP-IDF: the component requires ESP-IDF v6.0.1, the supported
  version, and no longer accepts v6.0. On v6.0 the HTTP transport sends
  invalid requests.
- Examples: the Thingy:91X gateways allow 8 Bluetooth connections
  instead of 16 (`CONFIG_BT_MAX_CONN=8`), to leave enough RAM for the
  heap.
- Examples: the `frdm_rw612` Wi-Fi builds turn Wi-Fi power save off
  (`CONFIG_NXP_WIFI_AUTO_POWER_SAVE=n`), which makes OTA downloads over
  Wi-Fi two to three times faster.

### Fixed

- Encryption: fixed nonce reuse in long sessions.
- Encryption: fixed an encryption key not being freed when a session
  failed to start.
- Downlink: fixed replay protection being disarmed by an invalid
  downlink and reset for every received pouch.
- BLE GATT: fixed lost data and aborted transfers when a fragment or an
  acknowledgement was lost or repeated. Both the device and the gateway
  need v0.3.0 for this.
- Gateway: fixed buffer overflows on a large CoAP block, and on uplink
  data when `CONFIG_POUCH_BLOCK_SIZE` is not a power of two.
- Gateway: fixed the downlink being left open when there was no uplink
  data.
- Uplink: fixed a stream ID being handed out twice while its stream was
  open.
- Uplink: fixed stream and entry paths longer than 255 bytes being
  accepted.
- Certificates: fixed a server certificate with a too long serial
  number being reported as installed on a device although it was not,
  and overflowing a buffer on the gateway.
- ESP-IDF: fixed the HTTP client corrupting an uplink when its data was
  not ready yet or a write timed out, and leaving stray bytes after the
  request.
- ESP-IDF: fixed the HTTP client not reporting a failed connection or a
  truncated response as a failed sync.
- ESP-IDF: fixed the HTTP client sending the pouch without a
  Content-Type.
- Zephyr: fixed a second gateway taking over a BLE GATT device while
  another gateway was connected to it.
- Zephyr: fixed downlinks longer than one CoAP block, such as OTA
  downloads, omitting the Content-Format option on Block2 requests,
  which broke compliance with RFC 7959, section 2.3.
- Zephyr: fixed the HTTP client corrupting an uplink on a short socket
  write, or ending it with a stray empty chunk.
- Zephyr: fixed the HTTP client reporting a rejected response, such as
  a 404, as a successful sync.
- Zephyr: fixed the HTTP client leaking memory when the response
  headers arrived separately from the body.
- Zephyr: fixed Ethernet on the `frdm_rw612` sometimes not coming up
  after boot. The examples allow 10 s for autonegotiation
  (`CONFIG_PHY_AUTONEG_TIMEOUT_MS=10000`).
- Zephyr: fixed `native_sim` and `nrf52_bsim` hanging when a DTLS
  handshake timed out.
- Zephyr: fixed builds failing when Pouch is checked out in a directory
  not named `pouch`.
- Examples: fixed a shell stack overflow on `wifi cred add` in the
  `frdm_rw612` Wi-Fi examples (`CONFIG_SHELL_STACK_SIZE=2560`).
- Examples: fixed a stack overflow on `smpmgr file download` on boards
  other than the `frdm_rw612`
  (`CONFIG_MCUMGR_TRANSPORT_WORKQUEUE_STACK_SIZE=4096`).
- Examples: fixed `zephyr/ble_gatt` resetting when pairing right after
  boot (`CONFIG_BT_LONG_WQ_STACK_SIZE=1800`, in Zephyr builds without
  NCS).
- Examples: fixed `zephyr/ble_gatt` sometimes not advertising again
  after a disconnection, so that no gateway could connect to it any
  more.
- Examples: fixed provisioning credentials over SMP when the credentials
  directory did not exist yet.
- Examples: fixed `zephyr/gateway_custom_connect` connecting to devices
  whose name only partly matched, and logging every Pouch
  advertisement.
- Examples: fixed the flash layout of `zephyr/gateway_custom_connect`
  on the Thingy:91X, which does not use MCUboot.
- Examples: fixed the console of `zephyr/ncs-serial-modem` on the
  Thingy:91X interfering with the link to the nRF5340. The console and
  logs are now on RTT.
- Examples: fixed clean builds of `zephyr/ncs-serial-modem` sometimes
  failing with `sm_version.h: No such file or directory`.

### Removed

- Examples: the MG100 is no longer supported by `zephyr/gateway` and
  `zephyr/gateway_custom_connect`. Copy `boards/mg100.conf` from v0.2.0
  if you still need it.

## [v0.2.0] - 2026-07-23

### Highlights

- **Gateway integrated** — Gateway code brought into the Pouch repository
  and rewritten on the CoAP transport stack.
- **ESP-IDF support** — Pouch now runs on ESP-IDF v6.0.1 with BLE GATT
  and HTTP client transports.
- **Zephyr / NCS updates** — Zephyr bumped to 4.4.0, nRF Connect SDK
  bumped to v3.4-branch tip.
- **Port abstraction layer** — Cross-platform abstractions (mutex,
  semaphore, work queues, atomic ops, logging) decoupled from Zephyr,
  enabling ESP-IDF and future ports.
- **CoAP transport** — New CoAP transport layer for Zephyr; the gateway
  and coap_client sample are built on it.
- **Build system** — Consolidated to standard CMake.

### Added

#### Gateway
- All Gateway code brought into the Pouch repository and substantially
  rewritten.
- Gateway uses the CoAP transport stack with a cloud transport vtable.
- nRF9160-DK `nrf9160` target replaced by nRF9160-DK `nrf52840`.
- Thingy:91X `nrf9151` target replaced by Thingy:91X `nrf5340`.
- `ncs-serial-modem` application for nRF91 Serial LTE Modem integration.
- Unit tests for gateway cloud/uplink/downlink modules.

#### New Examples
- `esp_idf/http_client` — HTTP transport client with runtime provisioning
  and OTA.
- `esp_idf/ble_gatt` — BLE GATT peripheral client with runtime
  provisioning and OTA.
- `zephyr/http_client` — HTTP transport client with native_sim support
  and OTA.
- `zephyr/coap_client` — CoAP transport client with DTLS support.
- `zephyr/ble_gatt` — BLE GATT peripheral client (refactored from
  monolithic app).
- `zephyr/gateway` — Multi-platform gateway application.
- `zephyr/mcumgr_shell`, `zephyr/mcumgr_echo`, `zephyr/serial_comm` —
  MCUmgr and serial samples.

#### Port Abstraction Layer
- Cross-platform port abstractions: mutex, semaphore, work queue, atomic
  operations, logging, singly-linked lists, message queues, iterable
  sections, big endian, delayable work, compile-time assertions.
- Implemented **ESP-IDF** port at v6.0.1
- Add timepoint support.

#### Transport Layer
- Zephyr: CoAP transport
- Zephyr: HTTP client transport
- ESP-IDF: BLE GATT transport
- ESP-IDF: HTTP client transport
- BLE GATT: SAR (Segmentation and Reassembly) sender and receiver
  modules.
- Sliding window acknowledgements for GATT transport.
- `POUCH_TRANSPORT_SAR` Kconfig option.
- `POUCH_TRANSPORT_NONE` choice for unit testing.

#### CI/CD
- `native_parallel` runner for parallel native simulator tests.
- `pytest-pouch` shared pytest plugin.
- Pinned container images and GitHub Actions to digest SHAs.
- CI requirement hashes pinned for reproducibility.
- `encryption_mock` used for testing.
- ESP-IDF HIL (Hardware-in-the-Loop) test workflow.
- ESP-IDF unit test workflow with JUnit report aggregation.

### Changed

- **Zephyr** bumped to 4.4.0;
- **nRF Connect SDK** bumped to v3.4-branch tip.
- Consolidated build system using standard CMake
- Moved Zephyr transports into `port/zephyr/transport/`.

### Fixed

- Downlink: fix `pouch_buf` memory leak.
- Uplink: null pointer check in `pouch_uplink_finish()`.
- Downlink: allocate decode buffer before popping stored block from
  queue.
- Downlink: flush decrypt work before ending crypto session.
- Downlink: free stored `encrypted_block` after `buf_alloc` returns NULL.
- Bufview: all byte accesses made safe (out-of-bounds guards).
- SAEAD: check for active session before attempting decrypt.
- Blockbuf: properly initialize buffers on allocation.
- GATT transport: enforce Bluetooth Secure Connections; add passkey
  confirmation.
- OTA: reject overlong component versions; guard against component name
  overflow.

### Removed

- `encryption_none` replaced by `encryption_mock`.
- Unused `mock_bearer.c` in transport tests.
