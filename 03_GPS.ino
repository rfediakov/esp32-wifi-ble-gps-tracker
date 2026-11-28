#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <NimBLEDevice.h>
#include <TinyGPS++.h>
#include <U8g2lib.h>
#include <esp_system.h>
#include <string.h>

#include "web_ui.h"

constexpr uint8_t I2C_SDA_PIN = 21;
constexpr uint8_t I2C_SCL_PIN = 22;
constexpr uint8_t GPS_RX_PIN = 16;
constexpr uint8_t GPS_TX_PIN = 17;
constexpr uint8_t BUTTON_A_PIN = 32;
constexpr uint8_t BUTTON_B_PIN = 33;
constexpr uint8_t BUTTON_C_PIN = 25;

constexpr uint32_t GPS_FIX_MAX_AGE_MS = 5000;
constexpr uint32_t ASSET_COOLDOWN_MS = 30000;
constexpr uint32_t WIFI_CHANNEL_SCAN_MS = 250;
constexpr uint32_t BLE_SCAN_DURATION_MS = 3000;
constexpr size_t MAX_RECORDS = 64;
constexpr size_t SEEN_SLOTS = 48;
constexpr size_t LABEL_SIZE = 64;

enum class AssetSource : uint8_t {
  Wifi,
  Ble
};

struct RawObservation {
  AssetSource source;
  int16_t rssi;
  char label[LABEL_SIZE];
};

struct Observation {
  uint32_t id;
  uint32_t uptimeMs;
  AssetSource source;
  int16_t rssi;
  bool hasFix;
  double latitude;
  double longitude;
  uint32_t fixAgeMs;
  char utc[25];
  char label[LABEL_SIZE];
};

struct SeenSlot {
  bool used;
  uint8_t address[6];
  uint32_t lastMs;
};

enum class ScanStage : uint8_t {
  Idle,
  Wifi,
  Ble
};

struct ButtonState {
  bool lastReading = HIGH;
  bool stableState = HIGH;
  bool clicked = false;
  uint32_t lastChangeMs = 0;
};

HardwareSerial gpsSerial(2);
TinyGPSPlus gps;
U8G2_SH1106_128X64_NONAME_F_HW_I2C display(U8G2_R0, U8X8_PIN_NONE);
WebServer server(80);
NimBLEScan* bleScan = nullptr;
QueueHandle_t observationQueue = nullptr;

volatile bool loggingEnabled = false;
volatile bool bleCallbackEnabled = false;
volatile ScanStage scanStage = ScanStage::Idle;
uint32_t nextScanAtMs = 0;
uint32_t nextRecordId = 1;
uint32_t wifiObservationCount = 0;
uint32_t bleObservationCount = 0;
uint32_t droppedObservations = 0;
uint32_t scanFailures = 0;
SeenSlot wifiSeen[SEEN_SLOTS];
SeenSlot bleSeen[SEEN_SLOTS];
portMUX_TYPE seenMux = portMUX_INITIALIZER_UNLOCKED;
Observation recordBuffer[MAX_RECORDS];
size_t recordCount = 0;
size_t recordHead = 0;

const uint8_t BUTTON_PINS[] = {
  BUTTON_A_PIN,
  BUTTON_B_PIN,
  BUTTON_C_PIN
};
ButtonState buttons[3];
uint32_t lastDisplayUpdateMs = 0;

String accessPointName;
String sessionId;

bool parseMac(const char* text, uint8_t out[6]) {
  size_t nibbles = 0;
  uint8_t value = 0;
  if (text == nullptr) {
    return false;
  }
  for (const char* cursor = text; *cursor != '\0'; ++cursor) {
    const unsigned char character = static_cast<unsigned char>(*cursor);
    int digit = -1;
    if (character >= '0' && character <= '9') {
      digit = character - '0';
    } else if (character >= 'a' && character <= 'f') {
      digit = character - 'a' + 10;
    } else if (character >= 'A' && character <= 'F') {
      digit = character - 'A' + 10;
    }
    if (digit < 0) {
      continue;
    }
    if ((nibbles % 2) == 0) {
      value = static_cast<uint8_t>(digit << 4);
    } else if ((nibbles / 2) < 6) {
      out[nibbles / 2] = static_cast<uint8_t>(value | digit);
    }
    ++nibbles;
  }
  return nibbles == 12;
}

void formatDeviceLabel(
  char* output,
  size_t outputSize,
  const char* name,
  const uint8_t address[6]
) {
  char mac[18];
  snprintf(
    mac,
    sizeof(mac),
    "%02x:%02x:%02x:%02x:%02x:%02x",
    address[0],
    address[1],
    address[2],
    address[3],
    address[4],
    address[5]
  );
  if (outputSize == 0) {
    return;
  }
  if (name == nullptr || name[0] == '\0' || outputSize < 20) {
    snprintf(output, outputSize, "%s", mac);
    return;
  }
  const size_t maxName = outputSize - 19;
  char trimmed[LABEL_SIZE];
  snprintf(trimmed, maxName + 1, "%s", name);
  snprintf(output, outputSize, "%s %s", trimmed, mac);
}

// Addresses stay in this table only long enough to enforce the per-device
// cooldown. A full scan area can exceed SEEN_SLOTS; the oldest entry is reused.
bool noteSeen(SeenSlot* slots, const uint8_t address[6]) {
  const uint32_t now = millis();
  bool accepted = false;
  portENTER_CRITICAL(&seenMux);

  int freeSlot = -1;
  size_t oldestSlot = 0;
  uint32_t oldestMs = 0xFFFFFFFF;

  for (size_t i = 0; i < SEEN_SLOTS; ++i) {
    if (!slots[i].used) {
      if (freeSlot < 0) {
        freeSlot = static_cast<int>(i);
      }
      continue;
    }
    if (memcmp(slots[i].address, address, 6) == 0) {
      if (now - slots[i].lastMs < ASSET_COOLDOWN_MS) {
        portEXIT_CRITICAL(&seenMux);
        return false;
      }
      slots[i].lastMs = now;
      accepted = true;
      break;
    }
    if (slots[i].lastMs <= oldestMs) {
      oldestMs = slots[i].lastMs;
      oldestSlot = i;
    }
  }

  if (!accepted) {
    const size_t slot = freeSlot >= 0 ? static_cast<size_t>(freeSlot) : oldestSlot;
    slots[slot].used = true;
    memcpy(slots[slot].address, address, 6);
    slots[slot].lastMs = now;
  }

  portEXIT_CRITICAL(&seenMux);
  return true;
}

void clearSeen() {
  portENTER_CRITICAL(&seenMux);
  memset(wifiSeen, 0, sizeof(wifiSeen));
  memset(bleSeen, 0, sizeof(bleSeen));
  portEXIT_CRITICAL(&seenMux);
}

void queueObservation(AssetSource source, int16_t rssi, const char* label) {
  if (!loggingEnabled || observationQueue == nullptr) {
    return;
  }

  RawObservation raw{};
  raw.source = source;
  raw.rssi = rssi;
  snprintf(raw.label, sizeof(raw.label), "%s", label != nullptr ? label : "");
  if (xQueueSend(observationQueue, &raw, 0) != pdTRUE) {
    ++droppedObservations;
  }
}

class PassiveBleCallbacks final : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* device) override {
    if (!bleCallbackEnabled || device == nullptr) {
      return;
    }

    const std::string addressText = device->getAddress().toString();
    uint8_t address[6];
    if (!parseMac(addressText.c_str(), address) || !noteSeen(bleSeen, address)) {
      return;
    }

    std::string name;
    if (device->haveName()) {
      name = device->getName();
    }
    char label[LABEL_SIZE];
    formatDeviceLabel(label, sizeof(label), name.c_str(), address);
    queueObservation(AssetSource::Ble, device->getRSSI(), label);
  }
};

PassiveBleCallbacks bleCallbacks;

bool hasFreshGpsFix() {
  return gps.location.isValid() && gps.location.age() < GPS_FIX_MAX_AGE_MS;
}

void formatUtc(char* output, size_t outputSize) {
  output[0] = '\0';
  if (!gps.date.isValid() || !gps.time.isValid()) {
    return;
  }
  snprintf(
    output,
    outputSize,
    "%04u-%02u-%02uT%02u:%02u:%02uZ",
    gps.date.year(),
    gps.date.month(),
    gps.date.day(),
    gps.time.hour(),
    gps.time.minute(),
    gps.time.second()
  );
}

void storeObservation(const RawObservation& raw) {
  Observation record{};
  record.id = nextRecordId++;
  record.uptimeMs = millis();
  record.source = raw.source;
  record.rssi = raw.rssi;
  record.hasFix = hasFreshGpsFix();
  if (record.hasFix) {
    record.latitude = gps.location.lat();
    record.longitude = gps.location.lng();
    record.fixAgeMs = gps.location.age();
  }
  formatUtc(record.utc, sizeof(record.utc));
  snprintf(record.label, sizeof(record.label), "%s", raw.label);

  recordBuffer[recordHead] = record;
  recordHead = (recordHead + 1) % MAX_RECORDS;
  if (recordCount < MAX_RECORDS) {
    ++recordCount;
  }

  if (raw.source == AssetSource::Wifi) {
    ++wifiObservationCount;
  } else {
    ++bleObservationCount;
  }
}

void drainObservationQueue() {
  if (observationQueue == nullptr) {
    return;
  }
  RawObservation raw{};
  while (xQueueReceive(observationQueue, &raw, 0) == pdTRUE) {
    storeObservation(raw);
  }
}

String jsonQuote(const char* value) {
  String output;
  output.reserve(strlen(value) + 8);
  output += '"';
  for (const unsigned char* cursor =
         reinterpret_cast<const unsigned char*>(value);
       *cursor != '\0';
       ++cursor) {
    switch (*cursor) {
      case '"': output += "\\\""; break;
      case '\\': output += "\\\\"; break;
      case '\b': output += "\\b"; break;
      case '\f': output += "\\f"; break;
      case '\n': output += "\\n"; break;
      case '\r': output += "\\r"; break;
      case '\t': output += "\\t"; break;
      default:
        if (*cursor < 0x20) {
          char escaped[7];
          snprintf(escaped, sizeof(escaped), "\\u%04x", *cursor);
          output += escaped;
        } else {
          output += static_cast<char>(*cursor);
        }
    }
  }
  output += '"';
  return output;
}

String observationJson(const Observation& record) {
  String json;
  json.reserve(360);
  json += "{\"id\":";
  json += String(record.id);
  json += ",\"uptimeMs\":";
  json += String(record.uptimeMs);
  json += ",\"utc\":";
  if (record.utc[0] == '\0') {
    json += "null";
  } else {
    json += jsonQuote(record.utc);
  }
  json += ",\"source\":";
  json += jsonQuote(record.source == AssetSource::Wifi ? "wifi" : "ble");
  json += ",\"label\":";
  json += jsonQuote(record.label);
  json += ",\"rssi\":";
  json += String(record.rssi);
  json += ",\"latitude\":";
  if (record.hasFix) {
    json += String(record.latitude, 6);
  } else {
    json += "null";
  }
  json += ",\"longitude\":";
  if (record.hasFix) {
    json += String(record.longitude, 6);
  } else {
    json += "null";
  }
  json += ",\"fixAgeMs\":";
  if (record.hasFix) {
    json += String(record.fixAgeMs);
  } else {
    json += "null";
  }
  json += '}';
  return json;
}

String stateJson() {
  String json;
  json.reserve(9000);
  const bool fix = hasFreshGpsFix();
  json += "{\"sessionId\":";
  json += jsonQuote(sessionId.c_str());
  json += ",\"apName\":";
  json += jsonQuote(accessPointName.c_str());
  json += ",\"running\":";
  json += loggingEnabled ? "true" : "false";
  json += ",\"wifiCount\":";
  json += String(wifiObservationCount);
  json += ",\"bleCount\":";
  json += String(bleObservationCount);
  json += ",\"droppedObservations\":";
  json += String(droppedObservations);
  json += ",\"scanFailures\":";
  json += String(scanFailures);
  json += ",\"gps\":{\"data\":";
  json += gps.charsProcessed() >= 10 ? "true" : "false";
  json += ",\"fix\":";
  json += fix ? "true" : "false";
  json += ",\"latitude\":";
  if (fix) {
    json += String(gps.location.lat(), 6);
  } else {
    json += "null";
  }
  json += ",\"longitude\":";
  if (fix) {
    json += String(gps.location.lng(), 6);
  } else {
    json += "null";
  }
  json += ",\"satellites\":";
  json += gps.satellites.isValid() ? String(gps.satellites.value()) : "0";
  json += ",\"ageMs\":";
  if (gps.location.isValid()) {
    json += String(gps.location.age());
  } else {
    json += "null";
  }
  json += "},\"records\":[";

  const size_t first = recordCount == MAX_RECORDS ? recordHead : 0;
  for (size_t i = 0; i < recordCount; ++i) {
    if (i != 0) {
      json += ',';
    }
    const size_t index = (first + i) % MAX_RECORDS;
    json += observationJson(recordBuffer[index]);
  }
  json += "]}";
  return json;
}

void handleState() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", stateJson());
}

void handleSetLogging() {
  const bool requested = server.arg("enabled") == "1";
  loggingEnabled = requested;
  bleCallbackEnabled = loggingEnabled;
  if (loggingEnabled) {
    nextScanAtMs = millis();
  }
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleClear() {
  loggingEnabled = false;
  bleCallbackEnabled = false;
  if (observationQueue != nullptr) {
    RawObservation pending{};
    while (xQueueReceive(observationQueue, &pending, 0) == pdTRUE) {
    }
  }
  recordCount = 0;
  recordHead = 0;
  wifiObservationCount = 0;
  bleObservationCount = 0;
  droppedObservations = 0;
  scanFailures = 0;
  clearSeen();
  server.send(200, "application/json", "{\"ok\":true}");
}

void setupWebServer() {
  server.on("/", HTTP_GET, []() {
    server.send_P(200, "text/html; charset=utf-8", WEB_UI);
  });
  server.on("/api/state", HTTP_GET, handleState);
  server.on("/api/logging", HTTP_POST, handleSetLogging);
  server.on("/api/clear", HTTP_POST, handleClear);
  server.onNotFound([]() {
    server.send(404, "text/plain", "Not found");
  });
  server.begin();
}

String randomHex(uint32_t value) {
  char text[9];
  snprintf(text, sizeof(text), "%08lx", static_cast<unsigned long>(value));
  return String(text);
}

void setupAccessPoint() {
  accessPointName = "ESP32-Logger-" + randomHex(esp_random()).substring(4);

  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleep(false);
  const IPAddress address(192, 168, 4, 1);
  if (!WiFi.softAPConfig(address, address, IPAddress(255, 255, 255, 0))) {
    Serial.println("ERROR: Could not configure the logger access point.");
    return;
  }
  if (!WiFi.softAP(accessPointName.c_str())) {
    Serial.println("ERROR: Could not start the logger access point.");
    return;
  }

  Serial.println();
  Serial.println("Logger open access point ready (no password)");
  Serial.print("Wi-Fi name: ");
  Serial.println(accessPointName);
  Serial.println("Warning: anyone nearby can connect to the logger.");
  Serial.println("Open http://192.168.4.1 after connecting.");
}

void handleWifiResults(int resultCount) {
  if (resultCount < 0) {
    return;
  }

  if (loggingEnabled) {
    for (int i = 0; i < resultCount; ++i) {
      const uint8_t* bssid = WiFi.BSSID(i);
      if (bssid == nullptr) {
        continue;
      }
      uint8_t address[6];
      memcpy(address, bssid, 6);
      if (!noteSeen(wifiSeen, address)) {
        continue;
      }
      char label[LABEL_SIZE];
      const String ssid = WiFi.SSID(i);
      formatDeviceLabel(label, sizeof(label), ssid.c_str(), address);
      queueObservation(AssetSource::Wifi, WiFi.RSSI(i), label);
      drainObservationQueue();
    }
  }
  WiFi.scanDelete();
}

void runScanners() {
  if (scanStage == ScanStage::Wifi) {
    const int resultCount = WiFi.scanComplete();
    if (resultCount >= 0) {
      handleWifiResults(resultCount);
      if (loggingEnabled && bleScan != nullptr) {
        bleCallbackEnabled = true;
        if (bleScan->start(BLE_SCAN_DURATION_MS, false)) {
          scanStage = ScanStage::Ble;
          return;
        }
        ++scanFailures;
      }
      scanStage = ScanStage::Idle;
      nextScanAtMs = millis() + 1000;
    } else if (resultCount == WIFI_SCAN_FAILED) {
      ++scanFailures;
      WiFi.scanDelete();
      scanStage = ScanStage::Idle;
      nextScanAtMs = millis() + 1000;
    }
  } else if (scanStage == ScanStage::Ble) {
    if (bleScan == nullptr || !bleScan->isScanning()) {
      scanStage = ScanStage::Idle;
      nextScanAtMs = millis() + 1000;
    }
  }

  if (!loggingEnabled ||
      scanStage != ScanStage::Idle ||
      millis() < nextScanAtMs) {
    return;
  }

  const int result = WiFi.scanNetworks(true, true, true, WIFI_CHANNEL_SCAN_MS);
  if (result == WIFI_SCAN_RUNNING) {
    scanStage = ScanStage::Wifi;
  } else if (result >= 0) {
    handleWifiResults(result);
    if (bleScan != nullptr && bleScan->start(BLE_SCAN_DURATION_MS, false)) {
      bleCallbackEnabled = true;
      scanStage = ScanStage::Ble;
    } else {
      ++scanFailures;
      nextScanAtMs = millis() + 1000;
    }
  } else {
    ++scanFailures;
    nextScanAtMs = millis() + 1000;
  }
}

void updateButtons() {
  const uint32_t now = millis();
  for (size_t i = 0; i < 3; ++i) {
    ButtonState& button = buttons[i];
    button.clicked = false;
    const bool reading = digitalRead(BUTTON_PINS[i]);

    if (reading != button.lastReading) {
      button.lastReading = reading;
      button.lastChangeMs = now;
    }

    if (now - button.lastChangeMs >= 35 &&
        reading != button.stableState) {
      button.stableState = reading;
      if (button.stableState == HIGH) {
        button.clicked = true;
      }
    }
  }
}

void handleUiButtons() {
  if (!buttons[1].clicked) {
    return;
  }
  loggingEnabled = !loggingEnabled;
  bleCallbackEnabled = loggingEnabled;
  if (loggingEnabled) {
    nextScanAtMs = millis();
  }
}

void drawLogger() {
  display.setFont(u8g2_font_5x8_tf);
  display.drawStr(0, 8, loggingEnabled ? "LOGGER: SCANNING" : "LOGGER: STOPPED");

  if (gps.charsProcessed() < 10 && millis() > 5000) {
    display.drawStr(0, 18, "GPS: NO SERIAL DATA");
  } else if (hasFreshGpsFix()) {
    display.drawStr(0, 18, "GPS: FIX");
    display.setCursor(0, 28);
    display.print("Lat ");
    display.print(gps.location.lat(), 4);
    display.setCursor(0, 38);
    display.print("Lon ");
    display.print(gps.location.lng(), 4);
  } else {
    display.drawStr(0, 18, "GPS: WAITING FOR FIX");
  }

  display.setCursor(0, 48);
  display.print("Sat ");
  display.print(gps.satellites.isValid() ? gps.satellites.value() : 0);
  display.print("  WiFi ");
  display.print(wifiObservationCount);
  display.print(" BLE ");
  display.print(bleObservationCount);

  display.setFont(u8g2_font_4x6_tf);
  display.drawStr(0, 63, "Button B: scan start/stop");
}

void updateDisplay() {
  if (millis() - lastDisplayUpdateMs < 120) {
    return;
  }
  lastDisplayUpdateMs = millis();
  display.clearBuffer();
  drawLogger();
  display.sendBuffer();
}

void setup() {
  Serial.begin(115200);
  delay(200);

  pinMode(BUTTON_A_PIN, INPUT_PULLUP);
  pinMode(BUTTON_B_PIN, INPUT_PULLUP);
  pinMode(BUTTON_C_PIN, INPUT_PULLUP);
  for (size_t i = 0; i < 3; ++i) {
    buttons[i].lastReading = digitalRead(BUTTON_PINS[i]);
    buttons[i].stableState = buttons[i].lastReading;
    buttons[i].lastChangeMs = millis();
  }

  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
  display.setI2CAddress(0x3C << 1);
  display.begin();
  display.setFont(u8g2_font_5x8_tf);
  display.clearBuffer();
  display.drawStr(0, 12, "Starting logger...");
  display.sendBuffer();

  gpsSerial.begin(9600, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
  observationQueue = xQueueCreate(48, sizeof(RawObservation));
  if (observationQueue == nullptr) {
    Serial.println("ERROR: Could not allocate observation queue.");
  }

  NimBLEDevice::init("");
  bleScan = NimBLEDevice::getScan();
  bleScan->setScanCallbacks(&bleCallbacks, false);
  bleScan->setActiveScan(false);
  bleScan->setInterval(100);
  bleScan->setWindow(60);

  loggingEnabled = true;
  bleCallbackEnabled = true;
  setupAccessPoint();
  setupWebServer();
  nextScanAtMs = millis();

  sessionId = randomHex(esp_random());
  Serial.println("Scanning nearby Wi-Fi access points and BLE advertisers.");
}

void loop() {
  while (gpsSerial.available() > 0) {
    gps.encode(gpsSerial.read());
  }

  server.handleClient();
  updateButtons();
  handleUiButtons();
  runScanners();
  drainObservationQueue();
  updateDisplay();
  delay(2);
}
