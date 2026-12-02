/* ===========================================================================
 * AgriSentry_Web_ESP32.ino  (CLASSIC ESP32 unified build, 2026-12-02)
 *
 * Unified classic ESP32 (NodeMCU-32S / ESP32-WROOM-32) firmware combining:
 *   1. Live soil-moisture dashboard + 15-min closed-loop irrigation (v6-web).
 *   2. Individual relay testing from the web UI (POST /relay) and Serial
 *      (TEST_RELAY), using HIGH-LEVEL trigger relays (HIGH = ON, LOW = OFF).
 *   3. Built-in zero-library DHT11 temperature & humidity reader on GPIO23
 *      (live on the web page + drives the enclosure fan at 35 C / 32 C).
 * Keep web_dashboard.h in this same folder.
 *
 * ARDUINO IDE: Tools menu
 *   Board ............ ESP32 Dev Module
 *   Flash Size ....... 4MB (32Mb)
 *   Partition Scheme . Default 4MB with spiffs
 *   PSRAM ............ Disabled
 *   Upload Speed ..... 921600 (use 115200 if the upload fails)
 *   Port ............. the ESP32's COM port
 *   Libraries: None required (uses built-in ESP32 core libraries only).
 *
 * WIRING (NodeMCU-32S, 38-pin, corrected 2026-12-02)
 *   MUX SIG -> GPIO36    MUX S0 -> GPIO32   S1 -> GPIO33   S2 -> GPIO25   S3 -> GPIO12
 *   MUX VCC -> 3V3       MUX GND -> GND     MUX EN -> GND (wire, not a GPIO)
 *   Relay 1 IN1..IN6 -> GPIO15, 2, 26, 13, 14, 27
 *   Relay 2 IN1..IN6 -> GPIO19, 18, 5, 17, 16, 4
 *   Relays are HIGH-LEVEL TRIGGER (pin HIGH = relay ON).
 *   DHT11 data -> GPIO23.  Pi UART later: GPIO21 TX, GPIO22 RX
 *   Probes: VCC -> 3V3, GND -> GND, AOUT -> MUX C0..C8
 *   Tiles P-01..P-09 read MUX channels C8, C7, C6, C5, C4, C3, C2, C1, C0.
 *
 * AFTER UPLOAD: Serial Monitor at 115200, press EN/RST, look for
 *   BOOT,web=AP AgriSentry http://192.168.4.1
 *   Type GET_RAW + Enter (line ending: Newline) to print raw for all 9 inputs.
 * ========================================================================= */

#include <Arduino.h>
#include <Preferences.h>
#include "esp_task_wdt.h"
#include <WiFi.h>
#include <WebServer.h>
#include "web_dashboard.h"

/* ---------------------------------------------------------------------------
 * ACTUATOR MASTER SWITCH  <-- flip to false to lock all relays off
 *
 *   false : relays (9 solenoids, pump, fans, light) are NEVER energised.
 *           Irrigation decisions are still computed and reported as
 *           "LOG,ACTUATORS_OFF,..." lines so the logic can be verified.
 *   true  : normal operation -- web relay/water buttons, fan, light, and
 *           closed-loop irrigation (after TIME sync) drive relays.
 *
 * Rebuild + reflash after changing. The current state is announced on boot as
 * "BOOT,actuators=ENABLED|DISABLED".
 * ------------------------------------------------------------------------- */
const bool ACTUATORS_ENABLED = true;

const int NUM_PODS = 9;

/* ---------------------------------------------------------------------------
 * HARDWARE PIN DEFINITIONS (ESP32-S3 Custom PCB)
 * ------------------------------------------------------------------------- */
// CD74HC4067 16-Channel Analog Multiplexer  (CLASSIC ESP32 pin map, from the
// NodeMCU-32S bench map in THESIS/handoff/HANDOFF-HARDWARE.md)
const int MUX_SIG    = 36;                // ADC1_CH0 (VP), input-only pin, works with Wi-Fi on
const int MUX_SEL[4] = {32, 33, 25, 12};  // S0, S1, S2, S3 (outputs). MUX EN is wired to GND.
// Pot -> MUX channel, unchanged from the system firmware.
const int POD_MUX_CH[9] = {8, 7, 6, 5, 4, 3, 2, 1, 0};

// Relays (Active-LOW). Not used in this calibration build (ACTUATORS_ENABLED = false).
// GPIO 6 to 11 are the flash pins on a classic ESP32 and must never be used.
const int solenoidPins[NUM_PODS] = {2, 26, 13, 14, 27, 19, 18, 17, 16};  // R1 IN2-6, R2 IN1,2,4,5
const int PUMP_PIN       = 4;     // R2 IN6 (not a boot pin)
const int FAN_RELAY_PIN  = 15;    // R1 IN1 (boot pin: may blip at power-up)
const int LIGHT_PIN      = 5;     // R2 IN3 (boot pin: may blip at power-up)

// DHT11 Temperature & Humidity Sensor (data pin)
const int DHT_PIN = 23;

// Serial: classic ESP32 boards send Serial to the USB port (GPIO1 / GPIO3).
const int PI_UART_RX = 3;
const int PI_UART_TX = 1;

// UI Peripherals
const int LED_INDICATOR_PIN = -1;         // none: every free pin is in use
const int PROG_BUTTON_PIN   = 0;          // the BOOT button

const bool RELAY_ACTIVE_LOW = false;   // high-level trigger modules: HIGH = ON

/* ---------------------------------------------------------------------------
 * TREATMENT GROUPS & GERMINATION LOGIC
 * ------------------------------------------------------------------------- */
enum TreatmentGroup { GROUP_LOW = 0, GROUP_OPTIMAL = 1, GROUP_HIGH = 2 };

struct PodConfig {
  TreatmentGroup group;
  float lowerBound;
  float upperBound;
};

PodConfig podConfig[NUM_PODS] = {
  {GROUP_LOW,     30.0f, 40.0f},   // P-01
  {GROUP_LOW,     30.0f, 40.0f},   // P-02
  {GROUP_LOW,     30.0f, 40.0f},   // P-03
  {GROUP_OPTIMAL, 50.0f, 60.0f},   // P-04
  {GROUP_OPTIMAL, 50.0f, 60.0f},   // P-05
  {GROUP_OPTIMAL, 50.0f, 60.0f},   // P-06
  {GROUP_HIGH,    70.0f, 80.0f},   // P-07
  {GROUP_HIGH,    70.0f, 80.0f},   // P-08
  {GROUP_HIGH,    70.0f, 80.0f}    // P-09
};

const char* groupName(TreatmentGroup g) {
  switch (g) {
    case GROUP_LOW:     return "A_Low";
    case GROUP_OPTIMAL: return "B_Optimal";
    default:            return "C_High";
  }
}

bool  germinationMode        = true;
const float GERM_LOWER_BOUND = 50.0f;
const float GERM_UPPER_BOUND = 60.0f;

/* ---------------------------------------------------------------------------
 * SENSOR CALIBRATION & HYDRAULIC CONSTANTS
 * ------------------------------------------------------------------------- */
// Shared two-point calibration (oven-dried soil = 2483, saturated = 1120), with
// an offset for two probes that read high (2026-10-28, all 9 probes cleaned and
// held in air): the other seven read 4.1-7.0 % (mean 5.9 %), P-03 read 13.5 %
// and P-05 11.4 %. Their dry AND wet points are shifted by the same count
// (P-03 -103, P-05 -75) so they read like the rest in air; the span is unchanged.
//                        P-01  P-02  P-03  P-04  P-05  P-06  P-07  P-08  P-09
int dryADC[NUM_PODS] = {2483, 2483, 2380, 2483, 2408, 2483, 2483, 2483, 2483};
int wetADC[NUM_PODS] = {1120, 1120, 1017, 1120, 1045, 1120, 1120, 1120, 1120};

const int ADC_FAULT_LOW  = 150;
const int ADC_FAULT_HIGH = 4000;
// A reading below this is not soil (oven-dry soil = 0 %, a probe in air ~5 %): treat
// it as a probe fault and do not water. On 2026-11-07/08 a disturbed P-01 probe read
// 0 % in wet soil and got the maximum dose 7 times. Lowest band in this study: 30 %.
const float IMPLAUSIBLE_VWC = 10.0f;

const float ML_PER_PERCENT     = 3.18f;
const float PUMP_FLOW_ML_PER_S = 18.0f;   // measured 2026-10-12: 90 mL in 5 s, all 9 valves
const float MAX_DOSE_ML        = 100.0f;

/* ---------------------------------------------------------------------------
 * THERMAL MANAGEMENT (DHT11 on GPIO23, zero external libraries)
 * ------------------------------------------------------------------------- */
bool  dhtAvailable      = false;
float currentTemp       = 0.0f;
float currentHumidity   = 0.0f;
int   dhtFailCount      = 0;
const float FAN_ON_TEMP  = 35.0f;
const float FAN_OFF_TEMP = 32.0f;
static portMUX_TYPE dhtMux = portMUX_INITIALIZER_UNLOCKED;

/* ---------------------------------------------------------------------------
 * TIMING CONSTANTS & LIGHT TRACKING
 * ------------------------------------------------------------------------- */
const unsigned long SAMPLE_INTERVAL_MS    = 15UL * 60UL * 1000UL;
const unsigned long SM_REPORT_INTERVAL_MS = 30UL * 60UL * 1000UL;
const unsigned long BMP_POLL_INTERVAL_MS  = 5UL * 1000UL;
const unsigned long STABILIZATION_MS      = 2UL * 60UL * 60UL * 1000UL;
const unsigned long MAX_PULSE_MS          = 30000UL;
const int  ADC_SAMPLES                    = 9;
const int  MAX_CONSECUTIVE_FAULTS         = 3;

Preferences prefs;

float         lastVWC[NUM_PODS];
unsigned long lastIrrigationEpoch[NUM_PODS];
uint32_t      irrigationCount[NUM_PODS];
int           consecutiveFaults[NUM_PODS];
bool          podQuarantined[NUM_PODS];
bool          podHold[NUM_PODS];      // HOLD,<n>: still read and logged, never watered

unsigned long lastSampleMs = 0;
unsigned long lastReportMs = 0;
unsigned long lastBmpMs    = 0;
unsigned long lastLedBlinkMs = 0;
bool          ledState     = false;

unsigned long lightOffAtMs = 0;
bool          lightActive  = false;

unsigned long epochAtBoot = 0;
bool          timeSynced  = false;

// Clock "buddy" for the Pi: once synced, the ESP32 keeps time and can hand it
// back to a Pi that rebooted without internet (GET_TIME). Every 10 min the
// synced time is saved to flash, so after a total power loss the last saved
// value says roughly when this board went down.
unsigned long prevAliveEpoch = 0;     // last saved "alive" time from BEFORE this boot
unsigned long lastAliveSaveMs = 0;
const unsigned long ALIVE_SAVE_MS = 10UL * 60UL * 1000UL;
volatile bool irrigating  = false;

void drainPiLink();

/* ---------------------------------------------------------------------------
 * LIVE WEB PAGE (added 2026-10-28)
 *
 * The ESP32 runs its own Wi-Fi network; join it and open http://192.168.4.1
 * for fresh probe readings every 2 s (for sorting probes, checking pots, and
 * showing the panel). The only action on the page is a watering TEST for one
 * pot (valve + pump, max 10 s), which runs the existing MANUAL_WATER command,
 * so the Pi logs it as ACK,MANUAL_WATER. Nothing else can be switched.
 *
 * The web readings are separate from the control loop: they do not touch
 * lastVWC, the fault counters or quarantine, so the 15-min irrigation logic
 * and the SM lines sent to the Pi behave exactly as before. Probes are on
 * ADC1 (io1), which keeps working while Wi-Fi is on.
 * ------------------------------------------------------------------------- */
const char* AP_SSID = "AgriSentry";
const char* AP_PASS = "agrisentry";        // network key only; the page is read-only
const unsigned long LIVE_READ_MS = 2000UL;
WebServer     web(80);
bool          webUp = false;
int           liveRaw[NUM_PODS];
float         livePct[NUM_PODS];
unsigned long liveAtMs = 0;

uint64_t millis64() {
  static uint32_t low32 = 0, high32 = 0;
  uint32_t now32 = millis();
  if (now32 < low32) high32++;
  low32 = now32;
  return ((uint64_t)high32 << 32) | low32;
}

unsigned long nowEpoch() { 
  return epochAtBoot + (unsigned long)(millis64() / 1000ULL); 
}

inline void relayOn(int pin) {
  if (!ACTUATORS_ENABLED) return;
  digitalWrite(pin, RELAY_ACTIVE_LOW ? LOW : HIGH);
}
inline void relayOff(int pin) { 
  digitalWrite(pin, RELAY_ACTIVE_LOW ? HIGH : LOW); 
}

void emit(const String& line) {
  Serial.println(line);
}

void reportError(const char* code, const String& detail) {
  emit("ERR," + String(nowEpoch()) + "," + code + "," + detail);
}

// Wait for DHT_PIN to reach target level; returns elapsed us, or -1 on timeout.
static int dhtWaitLevel(int level, unsigned long timeoutUs) {
  unsigned long start = micros();
  while (digitalRead(DHT_PIN) != level) {
    if (micros() - start > timeoutUs) return -1;
  }
  return (int)(micros() - start);
}

bool readDht11(float &tempC, float &humPct) {
  uint8_t d[5] = {0, 0, 0, 0, 0};

  // Start pulse: >= 18 ms LOW (outside critical section so Wi-Fi stays alive)
  pinMode(DHT_PIN, OUTPUT);
  digitalWrite(DHT_PIN, LOW);
  delay(20);
  digitalWrite(DHT_PIN, HIGH);
  delayMicroseconds(30);
  pinMode(DHT_PIN, INPUT_PULLUP);

  bool ok = true;
  portENTER_CRITICAL(&dhtMux);
  if (dhtWaitLevel(LOW, 120) < 0 ||
      dhtWaitLevel(HIGH, 120) < 0 ||
      dhtWaitLevel(LOW, 120) < 0) {
    ok = false;
  } else {
    for (int i = 0; i < 40; i++) {
      if (dhtWaitLevel(HIGH, 100) < 0) { ok = false; break; }
      int highUs = dhtWaitLevel(LOW, 120);
      if (highUs < 0) { ok = false; break; }
      d[i / 8] <<= 1;
      if (highUs > 45) d[i / 8] |= 1;
    }
  }
  portEXIT_CRITICAL(&dhtMux);

  if (!ok) return false;
  if (((uint8_t)(d[0] + d[1] + d[2] + d[3])) != d[4]) return false;

  float h = (float)d[0] + (d[1] < 10 ? d[1] * 0.1f : d[1] * 0.01f);
  float t = (float)d[2] + ((d[3] & 0x7F) < 10 ? (d[3] & 0x7F) * 0.1f : (d[3] & 0x7F) * 0.01f);
  if (d[3] & 0x80) t = -t;
  if (h < 0.0f || h > 100.0f || t < -10.0f || t > 80.0f) return false;

  humPct = h;
  tempC  = t;
  return true;
}

void checkEnclosureThermal() {
  float t = 0.0f, h = 0.0f;
  if (!readDht11(t, h)) {
    dhtFailCount++;
    if (dhtFailCount == 3 && dhtAvailable) {
      dhtAvailable = false;
      reportError("DHT_READ_FAIL", "GPIO23 read failure");
    }
    return;
  }
  dhtFailCount = 0;
  dhtAvailable = true;
  currentTemp = t;
  currentHumidity = h;

  if (currentTemp >= FAN_ON_TEMP) {
    relayOn(FAN_RELAY_PIN);
  } else if (currentTemp <= FAN_OFF_TEMP) {
    relayOff(FAN_RELAY_PIN);
  }
}

int readMuxRaw(int channel) {
  for (int i = 0; i < 4; i++) {
    digitalWrite(MUX_SEL[i], (channel >> i) & 0x01);
  }
  delayMicroseconds(80);
  return analogRead(MUX_SIG);
}

int readMuxMedian(int channel) {
  int s[ADC_SAMPLES];
  for (int i = 0; i < ADC_SAMPLES; i++) {
    s[i] = readMuxRaw(channel);
    delay(2);
  }
  for (int i = 1; i < ADC_SAMPLES; i++) {
    int k = s[i], j = i - 1;
    while (j >= 0 && s[j] > k) { s[j + 1] = s[j]; j--; }
    s[j + 1] = k;
  }
  return s[ADC_SAMPLES / 2];
}

float readMoisturePercent(int pod) {
  int raw = readMuxMedian(POD_MUX_CH[pod]);

  if (raw < ADC_FAULT_LOW || raw > ADC_FAULT_HIGH) {
    consecutiveFaults[pod]++;
    reportError("SENSOR_RANGE", "P-0" + String(pod + 1) + ";raw=" + String(raw));
    if (consecutiveFaults[pod] >= MAX_CONSECUTIVE_FAULTS && !podQuarantined[pod]) {
      podQuarantined[pod] = true;
      lastVWC[pod] = -1.0f;
      prefs.putBool(("p" + String(pod) + "q").c_str(), true);
      reportError("POD_QUARANTINE", "P-0" + String(pod + 1) + ";irrigation_suspended");
    }
    return -1.0f;
  }
  consecutiveFaults[pod] = 0;

  int span = dryADC[pod] - wetADC[pod];
  if (span == 0) {
    reportError("CAL_INVALID", "P-0" + String(pod + 1) + ";dry==wet");
    return -1.0f;
  }
  float pct = (float)(dryADC[pod] - raw) / (float)span * 100.0f;
  return constrain(pct, 0.0f, 100.0f);
}

// Display-only read: same median + calibration as readMoisturePercent(), but
// no fault counting, no quarantine, no error lines.
void liveRead() {
  for (int i = 0; i < NUM_PODS; i++) {
    int raw = readMuxMedian(POD_MUX_CH[i]);
    liveRaw[i] = raw;
    int span = dryADC[i] - wetADC[i];
    if (raw < ADC_FAULT_LOW || raw > ADC_FAULT_HIGH || span == 0) { livePct[i] = -1.0f; continue; }
    livePct[i] = constrain((float)(dryADC[i] - raw) / (float)span * 100.0f, 0.0f, 100.0f);
  }
  liveAtMs = millis();
}

void activeBand(int pod, float &lower, float &upper) {
  if (germinationMode) { lower = GERM_LOWER_BOUND; upper = GERM_UPPER_BOUND; }
  else                 { lower = podConfig[pod].lowerBound;
                         upper = podConfig[pod].upperBound; }
}

void handleCommand(String cmd);

// POST /water?pot=1..9&ms=500..10000 -- watering test: valve, then pump.
// Replies first, then runs (blocking, like a normal dose); the page polls
// /api and shows "WATERING NOW" meanwhile.
void handleWater() {
  if (web.method() != HTTP_POST) { web.send(405, "text/plain", "POST only"); return; }
  int pot = web.arg("pot").toInt();
  long ms = web.arg("ms").toInt();
  if (pot < 1 || pot > NUM_PODS || ms < 500 || ms > 10000) {
    web.send(400, "text/plain", "pot 1-9, ms 500-10000"); return;
  }
  if (irrigating) { web.send(409, "text/plain", "busy: watering in progress"); return; }
  if (!ACTUATORS_ENABLED) { web.send(503, "text/plain", "actuators disabled in firmware"); return; }
  web.send(200, "text/plain", "ok");
  emit("LOG,WEB_TEST,P-0" + String(pot) + "," + String(ms) + "ms");
  handleCommand("MANUAL_WATER," + String(pot - 1) + "," + String(ms));
}

// POST /relay?idx=0..11&ms=500..10000 -- click one individual relay
// (0-8 solenoids, 9 pump, 10 fans, 11 light). Valves do NOT start the pump.
void handleRelay() {
  if (web.method() != HTTP_POST) { web.send(405, "text/plain", "POST only"); return; }
  if (!web.hasArg("idx")) { web.send(400, "text/plain", "missing idx"); return; }
  int idx = web.arg("idx").toInt();
  long ms = web.hasArg("ms") ? web.arg("ms").toInt() : 1000L;
  if (idx < 0 || idx > 11 || ms < 500 || ms > 10000) {
    web.send(400, "text/plain", "idx 0-11, ms 500-10000"); return;
  }
  if (irrigating) { web.send(409, "text/plain", "busy: actuator in progress"); return; }
  if (!ACTUATORS_ENABLED) { web.send(503, "text/plain", "actuators disabled in firmware"); return; }
  web.send(200, "text/plain", "ok");
  emit("LOG,WEB_RELAY,idx=" + String(idx) + "," + String(ms) + "ms");
  handleCommand("TEST_RELAY," + String(idx) + "," + String(ms));
}

void handleApi() {
  String j;
  j.reserve(1500);
  j += "{\"up\":" + String(millis() / 1000UL);
  j += ",\"t\":" + String(nowEpoch());
  j += ",\"synced\":" + String(timeSynced ? "true" : "false");
  j += ",\"germ\":" + String(germinationMode ? "true" : "false");
  j += ",\"irrigating\":" + String(irrigating ? "true" : "false");
  j += ",\"bmp\":" + String(dhtAvailable ? "true" : "false");
  j += ",\"dht\":" + String(dhtAvailable ? "true" : "false");
  j += ",\"temp\":" + String(currentTemp, 1);
  j += ",\"hum\":" + String(currentHumidity, 1);
  j += ",\"age_ms\":" + String(liveAtMs ? millis() - liveAtMs : 0UL);
  j += ",\"pots\":[";
  for (int i = 0; i < NUM_PODS; i++) {
    float lo, hi; activeBand(i, lo, hi);
    if (i) j += ",";
    j += "{\"id\":\"P-0" + String(i + 1) + "\",\"ch\":" + String(POD_MUX_CH[i]);
    j += ",\"raw\":" + String(liveRaw[i]) + ",\"pct\":" + String(livePct[i], 1);
    j += ",\"logged\":" + String(lastVWC[i], 1);
    j += ",\"lo\":" + String(lo, 0) + ",\"hi\":" + String(hi, 0);
    j += ",\"grp\":\"" + String(groupName(podConfig[i].group)) + "\"";
    j += ",\"n\":" + String(irrigationCount[i]);
    j += ",\"q\":" + String(podQuarantined[i] ? "true" : "false") + "}";
  }
  j += "]}";
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json", j);
}

void startWeb() {
  WiFi.mode(WIFI_AP);
  if (!WiFi.softAP(AP_SSID, AP_PASS, 6, 0, 4)) { emit("BOOT,web=FAILED"); return; }
  WiFi.setTxPower(WIFI_POWER_8_5dBm);      // greenhouse range is enough; lower current draw
  web.on("/", []() { web.send_P(200, "text/html", DASHBOARD_HTML); });
  web.on("/api", handleApi);
  web.on("/water", handleWater);
  web.on("/relay", handleRelay);
  web.onNotFound([]() { web.sendHeader("Location", "/"); web.send(302, "text/plain", ""); });
  web.begin();
  webUp = true;
  emit("BOOT,web=AP " + String(AP_SSID) + " http://" + WiFi.softAPIP().toString());
}

void saveState(int pod) {
  String k = "p" + String(pod);
  prefs.putULong((k + "t").c_str(), lastIrrigationEpoch[pod]);
  prefs.putUInt ((k + "n").c_str(), irrigationCount[pod]);
}

void loadState() {
  germinationMode = prefs.getBool("germ", true);
  for (int i = 0; i < NUM_PODS; i++) {
    String k = "p" + String(i);
    lastIrrigationEpoch[i] = prefs.getULong((k + "t").c_str(), 0);
    irrigationCount[i]     = prefs.getUInt ((k + "n").c_str(), 0);
    consecutiveFaults[i]   = 0;
    podQuarantined[i]      = prefs.getBool((k + "q").c_str(), false);
    podHold[i]             = prefs.getBool((k + "h").c_str(), false);
    lastVWC[i]             = -1.0f;
  }
}

void irrigatePod(int pod, float vwcBefore) {
  float lower, upper;
  activeBand(pod, lower, upper);

  float target  = (lower + upper) / 2.0f;
  float deficit = target - vwcBefore;
  if (deficit <= 0.0f) return;

  float doseMl = deficit * ML_PER_PERCENT;
  if (doseMl > MAX_DOSE_ML) doseMl = MAX_DOSE_ML;

  unsigned long pulseMs = (unsigned long)((doseMl / PUMP_FLOW_ML_PER_S) * 1000.0f);
  if (pulseMs > MAX_PULSE_MS) {
    pulseMs = MAX_PULSE_MS;
    reportError("PULSE_CLAMPED", "P-0" + String(pod + 1));
  }

  if (!ACTUATORS_ENABLED) {
    emit("LOG,ACTUATORS_OFF,P-0" + String(pod + 1) +
         ",would_dose_ml=" + String(doseMl, 1) +
         ",vwc=" + String(vwcBefore, 1));
    return;
  }

  irrigating = true;
  relayOn(solenoidPins[pod]);
  delay(250);
  relayOn(PUMP_PIN);

  unsigned long t0 = millis();
  while (millis() - t0 < pulseMs) {
    drainPiLink();
    delay(20);
  }

  relayOff(PUMP_PIN);
  delay(250);
  relayOff(solenoidPins[pod]);
  irrigating = false;

  irrigationCount[pod]++;
  lastIrrigationEpoch[pod] = nowEpoch();
  saveState(pod);

  emit("EVT," + String(nowEpoch()) +
       ",P-0" + String(pod + 1) +
       "," + (germinationMode ? "GERM_UNIFORM" : groupName(podConfig[pod].group)) +
       "," + String(vwcBefore, 1) +
       "," + String(target, 1) +
       "," + String(doseMl, 1) +
       "," + String(pulseMs) +
       "," + String(irrigationCount[pod]) +
       ",DOSED");
}

void reportSM() {
  String line = "SM," + String(nowEpoch());
  for (int i = 0; i < NUM_PODS; i++) {
    line += "," + (lastVWC[i] < 0 ? String("NaN") : String(lastVWC[i], 1));
  }
  emit(line);
}

void reportThermal() {
  emit("CLIM," + String(nowEpoch()) + "," + String(currentTemp, 1) + "," + String(currentHumidity, 1));
}

void handleCommand(String cmd) {
  cmd.trim();
  while (cmd.length() > 0 && ((uint8_t)cmd[0] < 32 || (uint8_t)cmd[0] > 126)) {
    cmd.remove(0, 1);
  }
  cmd.trim();
  if (cmd.length() == 0) return;

  // Actuator commands fail loudly when the master switch is off, instead of
  // ACKing a relay that never moved.
  if (!ACTUATORS_ENABLED &&
      (cmd.startsWith("MANUAL_WATER,") || cmd.startsWith("TEST_RELAY,") ||
       cmd.startsWith("TEST_MULTI,"))) {
    reportError("ACTUATORS_DISABLED", cmd);
    return;
  }

  if (cmd.startsWith("MANUAL_WATER,")) {
    int firstComma = cmd.indexOf(',');
    int secondComma = cmd.indexOf(',', firstComma + 1);
    
    if (secondComma != -1) {
      int idx = cmd.substring(firstComma + 1, secondComma).toInt();
      unsigned long duration = cmd.substring(secondComma + 1).toInt();
      
      if (idx >= 0 && idx < NUM_PODS && duration > 0 && duration <= 15000) {
        irrigating = true;
        relayOn(solenoidPins[idx]);
        delay(250);
        relayOn(PUMP_PIN);
        
        unsigned long t0 = millis();
        while (millis() - t0 < duration) {
          drainPiLink();
          delay(20);
        }
        
        relayOff(PUMP_PIN);
        delay(250);
        relayOff(solenoidPins[idx]);
        irrigating = false;
        
        emit("ACK,MANUAL_WATER,P-0" + String(idx + 1) + "," + String(duration) + "ms");
      } else {
        reportError("INVALID_PARAMS", cmd);
      }
    }
  }
  else if (cmd.startsWith("TIME,")) {
    unsigned long e = strtoul(cmd.substring(5).c_str(), NULL, 10);
    if (e > 1700000000UL) {
      epochAtBoot = e - (millis() / 1000UL);
      timeSynced  = true;
      emit("ACK,TIME," + String(nowEpoch()));
    } else {
      reportError("TIME_INVALID", cmd);
    }
  }
  else if (cmd == "GET_SM") {
    reportSM();
  }
  else if (cmd == "GET_CLIM") {
    reportThermal();
  }
  else if (cmd == "GET_SM_FRESH") {
    if (irrigating) {
      reportError("BUSY", "irrigation_in_progress");
    } else {
      for (int i = 0; i < NUM_PODS; i++) {
        if (!podQuarantined[i]) lastVWC[i] = readMoisturePercent(i);
      }
      reportSM();
    }
  }
  else if (cmd.startsWith("HOLD,") || cmd.startsWith("UNHOLD,")) {
    // HOLD,<1-9>: stop automatic watering of one pot (its probe keeps being read
    // and logged). UNHOLD,<1-9> undoes it. Kept in flash across restarts.
    bool hold = cmd.startsWith("HOLD,");
    int pod = cmd.substring(cmd.indexOf(',') + 1).toInt() - 1;
    if (pod < 0 || pod >= NUM_PODS) {
      reportError("INVALID_POD", cmd);
    } else {
      podHold[pod] = hold;
      prefs.putBool(("p" + String(pod) + "h").c_str(), hold);
      emit(String("ACK,") + (hold ? "HOLD" : "UNHOLD") + ",P-0" + String(pod + 1) +
           "," + String(nowEpoch()));
    }
  }
  else if (cmd == "CLEAR_FAULTS") {
    for (int i = 0; i < NUM_PODS; i++) {
      podQuarantined[i]    = false;
      consecutiveFaults[i] = 0;
      prefs.putBool(("p" + String(i) + "q").c_str(), false);
    }
    emit("ACK,CLEAR_FAULTS," + String(nowEpoch()));
  }
  else if (cmd == "RESET_STATE") {
    // New planting: wipe everything kept in flash (irrigation counts, last
    // irrigation times, quarantines, germination flag) back to defaults.
    prefs.clear();
    loadState();
    emit("ACK,RESET_STATE," + String(nowEpoch()));
  }
  else if (cmd == "GET_TIME") {
    // CLOCK,<epoch now>,<synced 1/0>,<uptime_s>,<last alive epoch before this boot>
    emit("CLOCK," + String(timeSynced ? nowEpoch() : 0UL) + "," + String(timeSynced ? 1 : 0) +
         "," + String(millis() / 1000UL) + "," + String(prevAliveEpoch));
  }
  else if (cmd == "PING") {
    emit("PONG," + String(nowEpoch()) + "," + String(millis() / 1000UL));
  }
  else if (cmd == "BANDS_ON") {
    germinationMode = false;
    prefs.putBool("germ", false);
    emit("ACK,BANDS_ON," + String(nowEpoch()));
  }
  else if (cmd == "BANDS_OFF") {
    germinationMode = true;
    prefs.putBool("germ", true);
    emit("ACK,BANDS_OFF," + String(nowEpoch()));
  }
  else if (cmd == "LIGHT_ON") {
    lightActive = true;
    lightOffAtMs = 0;
    relayOn(LIGHT_PIN);
    emit("ACK,LIGHT_ON," + String(nowEpoch()));
  }
  else if (cmd == "LIGHT_OFF") {
    lightActive = false;
    lightOffAtMs = 0;
    relayOff(LIGHT_PIN);
    emit("ACK,LIGHT_OFF," + String(nowEpoch()));
  }
  else if (cmd.startsWith("LIGHT_PULSE,")) {
    unsigned long dur = cmd.substring(12).toInt();
    if (dur > 0 && dur <= 300000UL) {
      relayOn(LIGHT_PIN);
      lightActive = true;
      lightOffAtMs = millis() + dur;
      emit("ACK,LIGHT_PULSE," + String(dur));
    } else {
      reportError("INVALID_DURATION", cmd);
    }
  }
  else if (cmd == "STATUS") {
    for (int i = 0; i < NUM_PODS; i++) {
      float lo, hi; activeBand(i, lo, hi);
      emit("STAT," + String(nowEpoch()) +
           ",P-0" + String(i + 1) +
           "," + (germinationMode ? "GERM_UNIFORM" : groupName(podConfig[i].group)) +
           "," + String(lo, 0) + "," + String(hi, 0) +
           "," + (lastVWC[i] < 0 ? String("NaN") : String(lastVWC[i], 1)) +
           "," + String(irrigationCount[i]) +
           "," + String(lastIrrigationEpoch[i]) +
           "," + (podQuarantined[i] ? "QUARANTINED" : (podHold[i] ? "HOLD" : "OK")) +
           "," + (irrigating ? "IRRIGATING" : "IDLE"));
    }
    reportThermal();
  }
  else if (cmd.startsWith("TEST_RELAY,")) {
    // TEST_RELAY,<idx>[,<ms>]  idx 0-8 solenoids, 9 pump, 10 fans, 11 light.
    // ms defaults to 2000, capped at 10000.
    int c2 = cmd.indexOf(',', 11);
    int idx = (c2 == -1 ? cmd.substring(11) : cmd.substring(11, c2)).toInt();
    unsigned long ms = (c2 == -1) ? 2000UL : (unsigned long)cmd.substring(c2 + 1).toInt();
    if (ms == 0 || ms > 10000UL) ms = 2000UL;

    int pin = -1;
    String name;
    if (idx >= 0 && idx < NUM_PODS) { pin = solenoidPins[idx]; name = "P-0" + String(idx + 1); }
    else if (idx == 9)              { pin = PUMP_PIN;          name = "PUMP"; }
    else if (idx == 10)             { pin = FAN_RELAY_PIN;     name = "FANS"; }
    else if (idx == 11)             { pin = LIGHT_PIN;         name = "LIGHT"; }

    if (pin < 0) {
      reportError("INVALID_RELAY_INDEX", String(idx));
    } else {
      irrigating = true;
      relayOn(pin);
      unsigned long t0 = millis();
      while (millis() - t0 < ms) { drainPiLink(); delay(20); }
      relayOff(pin);
      irrigating = false;
      emit("ACK,TEST_RELAY," + name + "," + String(ms));
    }
  }
  else if (cmd.startsWith("TEST_MULTI,")) {
    // TEST_MULTI,<ms>,<idx>,<idx>,...  several relays ON together (load test).
    // idx as TEST_RELAY: 0-8 solenoids, 9 pump, 10 fans, 11 light.
    // Switched on in ascending idx order 250 ms apart (valves before the pump),
    // held for ms (max 10000), then off in reverse order (pump first).
    int RELAY_PINS[12];
    for (int i = 0; i < NUM_PODS; i++) RELAY_PINS[i] = solenoidPins[i];
    RELAY_PINS[9] = PUMP_PIN; RELAY_PINS[10] = FAN_RELAY_PIN; RELAY_PINS[11] = LIGHT_PIN;
    bool want[12] = {false};
    int c = cmd.indexOf(',');
    int c2 = cmd.indexOf(',', c + 1);
    unsigned long ms = (unsigned long)cmd.substring(c + 1, c2 == -1 ? cmd.length() : c2).toInt();
    if (ms == 0 || ms > 10000UL) ms = 2000UL;
    int count = 0;
    bool bad = (c2 == -1);
    while (c2 != -1) {
      int next = cmd.indexOf(',', c2 + 1);
      int idx = cmd.substring(c2 + 1, next == -1 ? cmd.length() : next).toInt();
      if (idx < 0 || idx > 11) bad = true;
      else if (!want[idx]) { want[idx] = true; count++; }
      c2 = next;
    }
    if (bad || count == 0) {
      reportError("INVALID_RELAY_LIST", cmd);
    } else {
      String names;
      for (int i = 0; i < 12; i++) {
        if (!want[i]) continue;
        relayOn(RELAY_PINS[i]);
        names += (names.length() ? "+" : "") + String(i);
        delay(250);
      }
      unsigned long t0 = millis();
      while (millis() - t0 < ms) { drainPiLink(); delay(20); }
      for (int i = 11; i >= 0; i--) {
        if (!want[i]) continue;
        relayOff(RELAY_PINS[i]);
        delay(100);
      }
      emit("ACK,TEST_MULTI," + names + "," + String(ms));
    }
  }
  else if (cmd == "GET_RAW") {
    // Raw median ADC per pot, no calibration. For bench checks: a disconnected
    // probe reads very differently from one sitting in soil.
    String line = "RAW," + String(nowEpoch());
    for (int i = 0; i < NUM_PODS; i++) line += "," + String(readMuxMedian(POD_MUX_CH[i]));
    emit(line);
  }
  else if (cmd == "INFO") {
    emit(String("INFO,actuators=") + (ACTUATORS_ENABLED ? "ENABLED" : "DISABLED") +
         ",dht11=" + (dhtAvailable ? "ONLINE" : "OFFLINE") +
         ",temp=" + String(currentTemp, 1) +
         ",hum=" + String(currentHumidity, 1) +
         ",germination_mode=" + (germinationMode ? "ON" : "OFF") +
         ",time_synced=" + (timeSynced ? "YES" : "NO") +
         ",uptime_s=" + String(millis() / 1000UL));
  }
  else if (cmd == "REBOOT") {
    emit("ACK,REBOOT," + String(nowEpoch()));
    delay(100);
    esp_restart();
  }
  else {
    reportError("UNKNOWN_CMD", cmd);
  }
}

#define CMD_QUEUE_DEPTH 4
String cmdQueue[CMD_QUEUE_DEPTH];
int    cmdQueueLen = 0;

void queueCommand(const String& c) {
  if (c.length() == 0) return;
  if (cmdQueueLen < CMD_QUEUE_DEPTH) cmdQueue[cmdQueueLen++] = c;
}

void drainPiLink() {
  static String buf;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n') { queueCommand(buf); buf = ""; }
    else if (c != '\r' && buf.length() < 96) { buf += c; }
  }
}

void pollPiLink() {
  drainPiLink();
  for (int i = 0; i < cmdQueueLen; i++) handleCommand(cmdQueue[i]);
  cmdQueueLen = 0;
}

void setup() {
  // Bind hardware UART0: RX = GPIO 44, TX = GPIO 43
  Serial.begin(115200, SERIAL_8N1, PI_UART_RX, PI_UART_TX);
  delay(200);

  // Status LED (Active-LOW: start OFF)
  if (LED_INDICATOR_PIN >= 0) pinMode(LED_INDICATOR_PIN, OUTPUT);
  if (LED_INDICATOR_PIN >= 0) digitalWrite(LED_INDICATOR_PIN, HIGH);
  pinMode(PROG_BUTTON_PIN, INPUT_PULLUP);

  // Initialize Relays OFF (Active-LOW: HIGH = OFF)
  for (int i = 0; i < NUM_PODS; i++) {
    digitalWrite(solenoidPins[i], LOW);   // off (high-level trigger)
    pinMode(solenoidPins[i], OUTPUT);
  }
  
  digitalWrite(PUMP_PIN, LOW);
  pinMode(PUMP_PIN, OUTPUT);

  digitalWrite(FAN_RELAY_PIN, LOW);
  pinMode(FAN_RELAY_PIN, OUTPUT);

  digitalWrite(LIGHT_PIN, LOW);
  pinMode(LIGHT_PIN, OUTPUT);

  // Multiplexer Address Select Lines
  for (int i = 0; i < 4; i++) {
    pinMode(MUX_SEL[i], OUTPUT);
    digitalWrite(MUX_SEL[i], LOW);
  }

  analogReadResolution(12);
  pinMode(MUX_SIG, INPUT);
  analogSetPinAttenuation(MUX_SIG, ADC_11db);

  // DHT11 on GPIO23 (let sensor settle ~1 s before first read)
  pinMode(DHT_PIN, INPUT_PULLUP);
  delay(1000);
  checkEnclosureThermal();

  prefs.begin("irrigation", false);
  loadState();
  prevAliveEpoch = prefs.getULong("alive", 0);

  // Startup announcements to Pi
  emit("BOOT," + String(millis()) + ",ESP32_UNIFIED_IRRIGATION,v6-web,relays=12");
  emit(String("BOOT,dht11=") + (dhtAvailable ? "ONLINE" : "OFFLINE"));
  emit(String("BOOT,germination_mode=") + (germinationMode ? "ON" : "OFF"));
  emit(String("BOOT,actuators=") + (ACTUATORS_ENABLED ? "ENABLED" : "DISABLED"));
  for (int i = 0; i < NUM_PODS; i++)
    if (podHold[i]) emit("BOOT,watering on HOLD for P-0" + String(i + 1));
  emit("BOOT,awaiting TIME sync from Pi");

  liveRead();
  startWeb();

  // Indicate successful setup complete (Turn LED ON)
  if (LED_INDICATOR_PIN >= 0) digitalWrite(LED_INDICATOR_PIN, LOW);
}

void loop() {
  pollPiLink();

  unsigned long now = millis();

  // Heartbeat LED: Toggles every 1 second to confirm the loop is running
  if (now - lastLedBlinkMs >= 1000UL) {
    lastLedBlinkMs = now;
    ledState = !ledState;
    if (LED_INDICATOR_PIN >= 0) digitalWrite(LED_INDICATOR_PIN, ledState ? LOW : HIGH);
  }

  // Live web page: serve requests, refresh the display-only readings
  if (webUp) {
    web.handleClient();
    if (!irrigating && now - liveAtMs >= LIVE_READ_MS) liveRead();
  }

  // Auto-shutoff for camera light flash
  if (lightActive && lightOffAtMs > 0 && now >= lightOffAtMs) {
    relayOff(LIGHT_PIN);
    lightActive = false;
    lightOffAtMs = 0;
  }

  // 1. Enclosure Temperature Regulation (every 5 seconds)
  if (now - lastBmpMs >= BMP_POLL_INTERVAL_MS || lastBmpMs == 0) {
    lastBmpMs = now;
    checkEnclosureThermal();
  }

  // 2. Closed-Loop Irrigation Execution (every 15 minutes)
  if (now - lastSampleMs >= SAMPLE_INTERVAL_MS || lastSampleMs == 0) {
    lastSampleMs = now;

    for (int i = 0; i < NUM_PODS; i++) {
      if (podQuarantined[i]) continue;

      float vwc = readMoisturePercent(i);
      lastVWC[i] = vwc;
      if (vwc < 0) continue;

      if (!timeSynced) continue;

      unsigned long sinceLast = nowEpoch() - lastIrrigationEpoch[i];
      if (lastIrrigationEpoch[i] != 0 &&
          sinceLast < (STABILIZATION_MS / 1000UL)) continue;

      float lo, hi; activeBand(i, lo, hi);

      if (vwc < IMPLAUSIBLE_VWC) {
        // logged every sample while it lasts; watering resumes by itself once the
        // probe reads like soil again
        reportError("SENSOR_IMPLAUSIBLE", "P-0" + String(i + 1) + ";vwc=" + String(vwc, 1) +
                    ";not_watered");
      } else if (vwc < lo) {
        if (podHold[i]) {
          emit("INFO," + String(nowEpoch()) + ",WATER_HOLD,P-0" + String(i + 1) +
               ";vwc=" + String(vwc, 1));
        } else {
          irrigatePod(i, vwc);
        }
      } else if (vwc > hi) {
        reportError("ABOVE_BAND", "P-0" + String(i + 1) + ";vwc=" + String(vwc, 1));
      }

      delay(200);
    }
  }

  // Alive stamp for power-loss forensics (only meaningful once time-synced)
  if (timeSynced && (lastAliveSaveMs == 0 || now - lastAliveSaveMs >= ALIVE_SAVE_MS)) {
    lastAliveSaveMs = now;
    prefs.putULong("alive", nowEpoch());
  }

  // 3. Periodic SM Telemetry Report to Pi (every 30 minutes)
  if (now - lastReportMs >= SM_REPORT_INTERVAL_MS) {
    lastReportMs = now;
    reportSM();
  }

  delay(20);
}