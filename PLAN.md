# ESP32 Wi-Fi/BLE GPS Logger — Implementation Plan

## 1. Goal

Build a portable logger using the ESP32, NEO-6M GPS module, I2C display, and
push buttons. It passively scans nearby Wi-Fi access points and BLE advertisers,
associates those observations with GPS position and time, and presents the
session in a local browser UI. The browser stores records locally and can export
them. The OLED shows live logger status.

The device and browser app should work without an internet connection. Use the
logger only where you have permission to survey.

## 2. Scope and privacy boundaries

### In scope

- Passive Wi-Fi and BLE scanning. Every nearby access point and BLE advertiser
  is recorded.
- Advertised name, device address, source, signal strength, time, and GPS fix
  for each observation.
- GPS fix, timestamp, and fix quality attached to each observation.
- An on-device logger status screen and browser session UI.
- Browser-local persistence (IndexedDB) and explicit JSON/CSV export.

### Out of scope

- Wi-Fi client/probe-request collection, packet capture, deauthentication, or
  joining networks.
- BLE connections, GATT reads, pairing, or tracking BLE addresses over time.
- Uploading records to a cloud service or exposing the logger to the public
  internet.
- Treating a missing GPS fix as valid coordinates.

The firmware records the advertised name and address for each accepted device.
It keeps addresses in memory to suppress repeat observations of the same device
for 30 seconds. It does not store raw advertisement payloads. Wi-Fi scanning
covers access points, not client stations or probe requests.

## 3. Hardware assumptions and checks

The supplied photo appears to show an ESP32 development board, a GPS breakout
with `VCC`, `RX`, `TX`, `GND` labels, and a four-pin I2C display. Confirm the
exact board, display controller, and module voltage markings before applying
power. The display model name alone does not establish its controller or
resolution; common 1.3-inch I2C OLEDs use SH1106 or SSD1306 controllers.

### Initial wiring proposal

| Module | Module pin | ESP32 proposal | Notes |
|---|---|---|---|
| I2C display | GND | GND | Common ground |
| I2C display | VCC | 3V3 | Confirm module supports 3.3 V |
| I2C display | SDA | GPIO 21 | Typical ESP32 I2C default; configurable |
| I2C display | SCL | GPIO 22 | Typical ESP32 I2C default; configurable |
| NEO-6M breakout | GND | GND | Common ground |
| NEO-6M breakout | VCC | Per breakout marking | Verify voltage/regulator before wiring |
| NEO-6M breakout | TX | GPIO 16 / UART RX2 | GPS TX goes to ESP32 RX |
| NEO-6M breakout | RX | GPIO 17 / UART TX2 | ESP32 TX goes to GPS RX; optional if not configuring GPS |
| Button 1 | one side | GPIO 32 | Other side to GND; use `INPUT_PULLUP` |
| Button 2 | one side | GPIO 33 | Other side to GND; use `INPUT_PULLUP` |
| Button 3 (optional) | one side | GPIO 25 | Other side to GND; use `INPUT_PULLUP` |

Use the ESP32's 3.3 V logic. Do not feed a 5 V signal into an ESP32 GPIO.
Confirm the GPS breakout's input voltage and the display's supply requirements
from their board markings or documentation. Avoid ESP32 boot-strapping pins for
buttons. Run an I2C scanner and a GPS serial test before assembling the full
prototype. Add a common ground and check for shorts before powering the board.

## 4. Proposed architecture

### Firmware (Arduino framework)

- `HardwareConfig`: pin assignments, I2C address, UART baud rate, and scan
  intervals.
- `DisplayUI`: screen rendering and navigation state; keep drawing separate
  from scan and GPS processing.
- `ButtonInput`: debounced button events (select, back, up/down as available).
- `GpsService`: non-blocking UART parsing, current fix, age, coordinates,
  satellites, and HDOP if exposed by the chosen GPS parser.
- `WifiScanner`: short passive access-point scans; retain every access point and
  never connect to discovered networks.
- `BleScanner`: passive BLE advertisement scanning; retain every advertiser and
  never initiate connections.
- `ObservationStore`: bounded in-memory queue/buffer with a clear full-buffer
  policy and counters. Send records to the browser as they are generated.
- `WebService`: local-only Wi-Fi access point and HTTP page/API (or a
  WebSocket/SSE stream if supported reliably by the selected framework).
- `RecordFormatter`: versioned JSON schema and validation.

Keep the main loop responsive: parse GPS input and buttons frequently, and run
Wi-Fi/BLE scans as short scheduled jobs rather than blocking the UI for long
periods. Since the ESP32 has one 2.4 GHz radio, schedule Wi-Fi and BLE scanning
sequentially and surface the active scanner state.

### Browser application

- Serve a static page and local API from the ESP32's open, local-only access
  point. Warn that anyone within range can view or control the logger UI.
- Display connection state, GPS validity/age, scan state, record counts, an
  offline GPS-coordinate plot, and clear start/stop/export controls.
- Validate the schema and persist records in IndexedDB, keyed by session and
  record ID. Do not rely on volatile in-memory browser state.
- Make duplicate delivery safe: use stable record IDs and idempotent writes.
- Provide explicit JSON and CSV exports, plus delete-session and clear-all
  controls. Show a clear confirmation before deleting data.
- Use a visible warning when coordinates are stale or unavailable. Store
  coordinates as `null` when no fresh fix exists; do not invent or silently
  reuse a location.

The browser owns durable storage; the ESP32 is a live acquisition device, not
the archive. Explain that browser storage is specific to the browser/device and
can be cleared by browser settings.

## 5. Data format (initial version)

The implementation uses a versioned, browser-local record shape. The label is
the advertised name plus the device address:

```json
{
  "schemaVersion": 1,
  "sessionId": "generated-session-id",
  "id": 12,
  "uptimeMs": 12000,
  "utc": "ISO-8601 timestamp or null",
  "source": "wifi",
  "label": "Cafe WiFi aa:bb:cc:dd:ee:ff",
  "rssi": -63,
  "latitude": 51.5,
  "longitude": -0.12,
  "fixAgeMs": 800
}
```

Coordinates are decimal degrees and are `null` without a fresh fix. The
firmware accepts fixes no older than five seconds. Records without a fresh fix
are retained without coordinates and are omitted from the browser plot.

## 6. User experience

### Device display

Provide a simple, readable set of screens that fits the actual display:

1. **Home/status:** GPS fix indicator, satellite count or fix age, Wi-Fi/BLE
   scan state, and saved/sent record count.
2. **Scan control:** start/stop logging and show which passive scan is active.
3. **GPS detail:** coordinates, fix age, and fix quality; clearly mark no fix.
4. **Device/AP summary:** recent observation counts, not a long identifier
   list.
5. **Settings/about:** browser AP name, local URL, and firmware/schema version.

The logger status screen appears at boot. Button B starts/stops scanning;
Buttons A and C are currently unused.

Buttons should have consistent short/long-press behavior and visible feedback.
Never make a button start an intrusive scan or network connection.

### Browser

The landing page should show setup instructions, connection status, current
session, GPS status, last-record time, record totals by source, and export
actions. The record table should support filtering by source and session. On
disconnect, preserve local records and show that live updates have stopped.

## 7. Implementation phases and gates

### Phase 0 — Confirm parts and safety (human-led)

- Read the labels on the ESP32, display, and GPS breakout; identify the display
  controller and resolution.
- Confirm voltage requirements, I2C address, and button count.
- Approve the privacy defaults and local-only operating mode.
- Record the final pin map and chosen libraries in this folder.

**Gate:** do not connect power until supply and logic levels are confirmed.

### Phase 1 — Prove each module independently

- Run an I2C address scan; test display rendering with the matching controller
  library.
- Parse GPS NMEA data and show fix/no-fix state over serial.
- Test button debouncing and input polarity.
- Confirm the ESP32 can perform a basic passive Wi-Fi scan.
- Confirm BLE advertisement scanning works on the exact ESP32 variant.

**Gate:** each module test is repeatable and has a documented pass result.

### Phase 2 — Integrate GPS and display

- Add non-blocking GPS parsing and screen state transitions.
- Show no-fix, valid-fix, and stale-fix states distinctly.
- Confirm buttons remain responsive while GPS data arrives.

**Gate:** the display remains responsive during a multi-minute GPS test.

### Phase 3 — Add passive scanners and record model

- Normalize Wi-Fi and BLE results into the versioned schema.
- Sequence Wi-Fi and BLE scans to manage radio coexistence.
- Attach GPS only when the fix meets the approved freshness threshold.
- Add bounded buffering, counters, and explicit handling for full buffers.

**Gate:** test captures produce valid records without storing excluded
identifiers, payloads, or connecting to discovered devices.

### Phase 4 — Add local web interface and browser persistence

- Start the open ESP32 access point; do not bridge it to the internet. Warn
  users that nearby clients can access the logger's observations and controls.
- Serve the app and a documented live-record endpoint.
- Implement IndexedDB persistence, reconnect behavior, exports, and deletion.
- Validate incoming records and make delivery idempotent.

**Gate:** records remain available after browser refresh and are exportable
without internet access.

### Phase 5 — Reliability, usability, and documentation

- Test GPS loss/recovery, scanner conflicts, browser disconnect/reconnect,
  buffer pressure, invalid records, and repeated delivery.
- Test for at least 30 minutes on the prototype and inspect reset reasons and
  heap availability.
- Add wiring diagram, library versions, build/upload steps, and troubleshooting
  notes beside the sketch.
- Review the privacy boundaries and UI wording before field use.

**Gate:** acceptance criteria below pass and a human has reviewed the wiring
and privacy behavior.

## 8. LLM-agentic development workflow

Use a human as hardware owner and final approver; assign an agent only bounded,
reviewable software tasks. Do not let an agent infer unverified electrical
ratings, wire hardware, or deploy a public service.

### Suggested task sequence

1. **Hardware reconnaissance (human):** supply exact board/display markings,
   controller, GPS voltage, desired buttons, and final pin map.
2. **Project scaffold agent:** inspect the existing Arduino folder and propose
   a minimal sketch structure and library choices; do not add dependencies
   until the hardware assumptions are confirmed.
3. **Display/GPS agent:** implement and test display status and GPS parsing
   independently, using mock/no-fix cases where hardware is unavailable.
4. **Scanner agent:** implement passive Wi-Fi and BLE metadata collection under
   the privacy boundaries in this plan; add tests for field normalization and
   exclusion of identifiers/payloads.
5. **Web agent:** implement local-only serving, schema validation, IndexedDB,
   exports, and reconnect handling; use synthetic records for tests.
6. **Integration agent:** connect modules, keep operations non-blocking, and
   add an integration checklist. Do not change the data schema without updating
   both firmware and browser code.
7. **Human review:** inspect every diff, run available tests/build, verify
   wiring and voltage independently, and physically test before field use.

### Required agent task brief

For each agent task, include:

- The exact files/modules in scope and a single measurable outcome.
- The privacy boundaries from section 2 and the schema from section 5.
- A requirement to preserve unrelated work and avoid unrelated refactors.
- Tests or build command to run, plus a short report of what was not testable
  without hardware.
- A request for the agent to stop and ask the human if a pin, voltage,
  controller, or behavioral choice is ambiguous.

### Human checkpoints

- Approve hardware identity, wiring, power, and privacy defaults before coding.
- Review dependency selection and any firmware-to-browser protocol changes.
- Confirm records contain advertised names and addresses, not raw payloads.
- Perform on-device acceptance tests; simulated tests cannot prove radio,
  antenna, GPS, or power behavior.

## 9. Verification checklist

- [ ] Display controller/address identified; display starts reliably.
- [ ] GPS serial data parses; no-fix and stale-fix states are correct.
- [ ] Buttons debounce and work during scanning.
- [ ] Wi-Fi results are access-point scan metadata only; no network association.
- [ ] BLE results are advertisement metadata only; no connection/GATT action.
- [ ] Records include advertised name and address, and omit raw payload.
- [ ] Wi-Fi and BLE scans are scheduled without freezing the interface.
- [ ] Missing/stale GPS is clearly indicated and never presented as a fresh fix.
- [ ] Web app is reachable only through the intended local connection.
- [ ] IndexedDB retains records after refresh/reconnect; duplicates are safe.
- [ ] JSON and CSV exports are valid; deletion controls work as described.
- [ ] Browser and firmware handle invalid records and full buffers visibly.
- [ ] No internet/cloud dependency is required for logging or export.

## 10. Decisions to resolve before implementation

- Exact display controller and resolution (likely, but not confirmed, SH1106 or
  SSD1306).
- Exact ESP32 variant and whether BLE scanning is supported by its core/library.
- GPS breakout input voltage and GPS antenna/fix expectations.
- Number of buttons and desired navigation mapping.
- Maximum acceptable GPS fix age and whether no-fix observations are kept.
- How long a scan session should run and the record-buffer full policy.
- Names and addresses of nearby access points and BLE advertisers are retained.
