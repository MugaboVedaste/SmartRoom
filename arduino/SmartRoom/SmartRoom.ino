/*
  Smart Room - ESP32 + Blynk, readings saved to a SQLite database on your PC
  Datastreams (template "Smart Room"):
    V0 Temperature (°C)   V1 Humidity (%)    V2 Gas level (0-4095)
    V3 Light (0/1)        V4 Fan speed (%)   V5 Gas alarm (0/1)
    V6 Someone in room (0/1)

  Wiring:
    DHT11  -> D4
    MQ-2   -> AO on D35
    LDR    -> D34 (analog)
    PIR    -> D27
    LED    -> D26 -> 220 ohm -> LED (+), LED (-) -> GND
    Fan    -> L293D EN1 (pin 1) on D25, IN1 (pin 2) -> 5V, IN2 (pin 7) -> GND
    Buzzer -> D13 (+), GND (-)   <-- change BUZZER_PIN if yours is on another pin

  ---------------- Saving on the PC ----------------
  1. On the PC run:  .\.venv\Scripts\python.exe .\app.py
     It prints the address to use for the ESP32.
  2. Set PC_SERVER_URL below to that address and upload.
  Every minute the ESP32 sends readings over Wi-Fi; app.py saves them in
  smart_room.db on the PC. If the PC is off, up to 2 hours of readings wait in
  the ESP32 memory and are sent when the PC is back. USB serial logging works
  without Wi-Fi when using serial_loader.py.
*/

// ---- 1. Blynk settings: these 3 lines must be at the very top ----
#define BLYNK_TEMPLATE_ID   "TMPL2jcEm8gU7"
#define BLYNK_TEMPLATE_NAME "Smart Room"
#include "arduino_secrets.h"

#define BLYNK_PRINT Serial   // shows Blynk connection messages in Serial Monitor

#include <WiFi.h>
#include <WiFiClient.h>
#include <BlynkSimpleEsp32.h>
#include <HTTPClient.h>
#include <DHT.h>
#include <time.h>

// ---- 2. WiFi (must be a 2.4 GHz network; the PC must be on the same WiFi) ----
char ssid[] = WIFI_SSID;
char pass[] = WIFI_PASS;

// ---- 3. PC address (printed by app.py when it starts) ----
const char *PC_SERVER_URL = "http://10.52.129.209:5003/log";   // update if the PC IP changes

// ---- 4. Pins ----
#define DHT_PIN     4     // DHT11 data
#define DHT_TYPE    DHT11
#define GAS_PIN     35    // MQ-2 AO
#define LDR_PIN     34    // LDR (analog)
#define PIR_PIN     27    // PIR motion sensor
#define LIGHT_PIN   26    // room light LED
#define FAN_PIN     25    // L293D EN1 - speed by PWM
#define BUZZER_PIN  13    // buzzer (+). Change if your buzzer is on another pin

// ---- 5. Light settings ----
// Cover the LDR and watch "LDR=" in the Serial Monitor:
//   number goes DOWN when dark -> LDR_DARK_IS_LOW true, UP -> false.
// Set LDR_DARK_LEVEL halfway between the "room lit" and "covered" numbers.
const bool LDR_DARK_IS_LOW = true;
const int  LDR_DARK_LEVEL  = 1500;
const unsigned long LIGHT_HOLD_MS = 30UL * 1000UL; // light stays on 30 s after the last movement

// ---- 6. Gas alarm settings ----
const unsigned long GAS_WARMUP_MS = 90UL * 1000UL; // ignore alarm while MQ-2 heats up
const int GAS_MARGIN        = 800;   // alarm when reading is this much above clean air
const int GAS_MIN_THRESHOLD = 1500;
const int GAS_MAX_THRESHOLD = 4000;
const int GAS_HYSTERESIS    = 200;
const int GAS_CONFIRM_READS = 3;     // 3 high readings in a row (6 s) before alarming

// ---- 7. Buzzer settings ----
const int BUZZER_FREQ = 2000;        // tone works for active and passive buzzers
const unsigned long BEEP_MS = 300;   // alarm pattern: 300 ms on, 300 ms off

// ---- 8. Fan settings ----
const float FAN_START_C = 25.0;   // fan off below this
const float FAN_FULL_C  = 35.0;   // fan 100% at or above this
// Lowest power (0-100 %) at which YOUR fan still turns (from Test 4):
//   spins at PWM 100 -> 45,  140 -> 60,  180 -> 75,  220 -> 90
const int FAN_MIN_POWER = 60;
const unsigned long FAN_KICK_MS = 500; // full power for 0.5 s when starting from stopped

// ---- 9. PC logging settings ----
const unsigned long PC_LOG_MS = 60UL * 1000UL;  // one reading per minute
const int QUEUE_SIZE = 120;                      // readings kept while the PC is unreachable (2 h)
const uint16_t HTTP_TIMEOUT_MS = 2000;
const long TZ_OFFSET_SEC = 2 * 3600;             // Kigali, UTC+2

// Send to Blynk only when a value really changes (saves the monthly message quota)
const float TEMP_STEP = 0.5;
const int   HUM_STEP  = 2;
const int   GAS_STEP  = 100;
const int   FAN_STEP  = 5;
const unsigned long HEARTBEAT_MS = 5UL * 60UL * 1000UL; // resend everything every 5 min

DHT dht(DHT_PIN, DHT_TYPE);
BlynkTimer timer;

// gas calibration state
const int MAX_GAS_SAMPLES = 60;
int gasSamplesBuf[MAX_GAS_SAMPLES];
int gasSamples = 0;
bool gasReady = false;
int gasBaseline = 0;
int gasThreshold = 4095;
int gasHighCount = 0;
int gasAlarm = 0;

// fan / light / buzzer state
int fanDuty = 0;
bool fanRunning = false;
unsigned long lastMotionMs = 0;
bool motionSeen = false;
bool buzzerOn = false;

// latest values (used by the PC logger)
float curTemp = NAN, curHum = NAN;
int curGas = 0, curLdr = 0, curFan = 0, curLight = 0, curOcc = 0;
bool curDark = false;

// queue of JSON items waiting to be sent to the PC
String queueBuf[QUEUE_SIZE];
int queueHead = 0, queueCount = 0;

// last values sent to Blynk (-999 = nothing sent yet)
float lastTemp = -999;
int lastHum = -999, lastGas = -999, lastFan = -999;
int lastLight = -1, lastAlarm = -1, lastOcc = -1;
unsigned long lastHeartbeat = 0;

// ---------------- Helpers ----------------
int readAnalogAverage(int pin) {
  long sum = 0;
  for (int i = 0; i < 10; i++) {
    sum += analogRead(pin);
    delayMicroseconds(200);
  }
  return sum / 10;
}

String timestampNow() {
  struct tm t;
  if (getLocalTime(&t, 10)) {
    char buf[20];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &t);
    return String(buf);
  }
  return "uptime-" + String(millis() / 1000) + "s";   // PC uses its own time for these
}

String jsonNum(float v, int decimals) {
  return isnan(v) ? String("null") : String(v, decimals);
}

// ---------------- PC logging ----------------
void queuePush(const String &item) {
  int idx = (queueHead + queueCount) % QUEUE_SIZE;
  if (queueCount == QUEUE_SIZE) {             // full: drop the oldest
    queueHead = (queueHead + 1) % QUEUE_SIZE;
    queueCount--;
    idx = (queueHead + queueCount) % QUEUE_SIZE;
  }
  queueBuf[idx] = item;
  queueCount++;
}

void queueEvent(const char *message) {
  String item = "{\"type\":\"event\",\"ts\":\"" + timestampNow() + "\",\"message\":\"";
  for (const char *p = message; *p; p++) {    // escape quotes for JSON
    if (*p == '"' || *p == '\\') item += '\\';
    item += *p;
  }
  item += "\"}";
  queuePush(item);
}

void queueReading() {
  String item = "{\"type\":\"reading\",\"ts\":\"" + timestampNow() + "\"";
  item += ",\"temperature_c\":" + jsonNum(curTemp, 1);
  item += ",\"humidity_pct\":" + jsonNum(curHum, 0);
  item += ",\"gas_level\":" + String(curGas);
  item += ",\"gas_threshold\":" + (gasReady ? String(gasThreshold) : String("null"));
  item += ",\"ldr_value\":" + String(curLdr);
  item += ",\"is_dark\":" + String(curDark ? 1 : 0);
  item += ",\"fan_pct\":" + String(curFan);
  item += ",\"light_on\":" + String(curLight);
  item += ",\"occupied\":" + String(curOcc);
  item += ",\"gas_alarm\":" + String(gasAlarm);
  item += "}";
  queuePush(item);
}

void sendQueueToPc() {
  if (queueCount == 0 || WiFi.status() != WL_CONNECTED) return;

  // send up to 30 items per request to keep it short
  int n = min(queueCount, 30);
  String body = "[";
  for (int i = 0; i < n; i++) {
    if (i) body += ",";
    body += queueBuf[(queueHead + i) % QUEUE_SIZE];
  }
  body += "]";

  HTTPClient http;
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  if (!http.begin(PC_SERVER_URL)) {
    Serial.println("PC log: bad PC_SERVER_URL");
    return;
  }
  http.addHeader("Content-Type", "application/json");
  int code = http.POST(body);
  http.end();

  if (code == 200) {
    queueHead = (queueHead + n) % QUEUE_SIZE;
    queueCount -= n;
    Serial.printf("PC log: sent %d item(s), %d waiting\n", n, queueCount);
  } else {
    Serial.printf("PC log: PC not reachable (code %d), %d item(s) waiting\n", code, queueCount);
  }
}

void logToPc() {
  queueReading();
  sendQueueToPc();
}

// ---------------- Fan ----------------
int fanPercentFromTemp(float t) {
  if (t < FAN_START_C) return 0;
  if (t >= FAN_FULL_C) return 100;
  return (int)((t - FAN_START_C) * 100.0 / (FAN_FULL_C - FAN_START_C));
}

void applyFanDuty() {
  ledcWrite(FAN_PIN, fanDuty);
}

void setFan(int percent) {
  if (percent <= 0) {
    fanDuty = 0;
    fanRunning = false;
    applyFanDuty();
    return;
  }
  int power = map(percent, 1, 100, FAN_MIN_POWER, 100);
  fanDuty = map(power, 0, 100, 0, 255);

  if (!fanRunning) {
    ledcWrite(FAN_PIN, 255);                 // kick-start
    timer.setTimeout(FAN_KICK_MS, applyFanDuty);
    fanRunning = true;
  } else {
    applyFanDuty();
  }
}

// ---------------- Buzzer ----------------
void buzzerSound(bool on) {
  ledcWrite(BUZZER_PIN, on ? 128 : 0);   // 50 % duty = loudest tone
}

void buzzerTick() {
  buzzerOn = gasAlarm ? !buzzerOn : false;
  buzzerSound(buzzerOn);
}

// ---------------- Gas ----------------
int medianOf(int *arr, int n) {
  int tmp[MAX_GAS_SAMPLES];
  for (int i = 0; i < n; i++) tmp[i] = arr[i];
  for (int i = 1; i < n; i++) {
    int key = tmp[i], j = i - 1;
    while (j >= 0 && tmp[j] > key) { tmp[j + 1] = tmp[j]; j--; }
    tmp[j + 1] = key;
  }
  return tmp[n / 2];
}

int updateGasAlarm(int gas) {
  if (!gasReady) {
    if (millis() > GAS_WARMUP_MS / 2 && gasSamples < MAX_GAS_SAMPLES) {
      gasSamplesBuf[gasSamples++] = gas;
    }
    if (millis() >= GAS_WARMUP_MS && gasSamples > 0) {
      gasBaseline = medianOf(gasSamplesBuf, gasSamples);
      gasThreshold = max(GAS_MIN_THRESHOLD, gasBaseline + GAS_MARGIN);
      if (gasThreshold > GAS_MAX_THRESHOLD) gasThreshold = GAS_MAX_THRESHOLD;
      gasReady = true;
      char msg[96];
      snprintf(msg, sizeof(msg), "Gas sensor ready. Clean-air baseline=%d, alarm threshold=%d",
               gasBaseline, gasThreshold);
      Serial.println(msg);
      queueEvent(msg);
      if (gasBaseline > 2500) {
        Serial.println("WARNING: clean-air reading is high. If the MQ-2 module runs on 5 V, "
                       "add a voltage divider on AO (e.g. 10k + 20k) before the ESP32 pin.");
      }
    }
    return 0;
  }

  if (gasAlarm == 0) {
    gasHighCount = (gas >= gasThreshold) ? gasHighCount + 1 : 0;
    if (gasHighCount >= GAS_CONFIRM_READS) gasAlarm = 1;
  } else {
    if (gas < gasThreshold - GAS_HYSTERESIS) {
      gasAlarm = 0;
      gasHighCount = 0;
    }
  }
  return gasAlarm;
}

// ---------------- Main work, every 2 s ----------------
void readAndControl() {
  bool forceSend = (millis() - lastHeartbeat) > HEARTBEAT_MS;
  if (forceSend) lastHeartbeat = millis();

  // --- Temperature & humidity ---
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  bool dhtOk = !(isnan(t) || isnan(h));
  if (!dhtOk) Serial.println("DHT read failed - check wiring");

  // --- Gas ---
  int gas = readAnalogAverage(GAS_PIN);
  int alarm = updateGasAlarm(gas);
  if (!alarm) buzzerSound(false);

  // --- Occupancy: stays "occupied" for LIGHT_HOLD_MS after the last movement ---
  if (digitalRead(PIR_PIN) == HIGH) {
    lastMotionMs = millis();
    motionSeen = true;
  }
  int occupied = (motionSeen && millis() - lastMotionMs < LIGHT_HOLD_MS) ? 1 : 0;

  // --- Light: on only when someone is in the room AND it is dark ---
  int ldr = readAnalogAverage(LDR_PIN);
  bool dark = LDR_DARK_IS_LOW ? (ldr < LDR_DARK_LEVEL) : (ldr > LDR_DARK_LEVEL);
  int light = (occupied && dark) ? 1 : 0;
  digitalWrite(LIGHT_PIN, light ? HIGH : LOW);

  // --- Fan: speed follows temperature; full speed on gas alarm to ventilate ---
  int fan = dhtOk ? fanPercentFromTemp(t) : (lastFan > 0 ? lastFan : 0);
  if (alarm) fan = 100;
  setFan(fan);

  // --- keep latest values for the PC logger ---
  if (dhtOk) { curTemp = t; curHum = h; }
  curGas = gas; curLdr = ldr; curDark = dark;
  curFan = fan; curLight = light; curOcc = occupied;

  // --- Send to Blynk only on change ---
  if (dhtOk && (forceSend || fabs(t - lastTemp) >= TEMP_STEP)) { Blynk.virtualWrite(V0, t); lastTemp = t; }
  if (dhtOk && (forceSend || abs((int)h - lastHum) >= HUM_STEP)) { Blynk.virtualWrite(V1, (int)h); lastHum = (int)h; }
  if (forceSend || abs(gas - lastGas) >= GAS_STEP)  { Blynk.virtualWrite(V2, gas); lastGas = gas; }
  if (forceSend || light != lastLight)              { Blynk.virtualWrite(V3, light); lastLight = light; }
  if (forceSend || abs(fan - lastFan) >= FAN_STEP || (fan == 0) != (lastFan == 0)) {
    Blynk.virtualWrite(V4, fan); lastFan = fan;
  }
  if (forceSend || alarm != lastAlarm) {
    Blynk.virtualWrite(V5, alarm);
    if (alarm == 1 && lastAlarm != 1) { Serial.println("GAS ALARM!"); queueEvent("GAS ALARM ON"); }
    if (alarm == 0 && lastAlarm == 1) queueEvent("Gas alarm off");
    lastAlarm = alarm;
  }
  if (forceSend || occupied != lastOcc)             { Blynk.virtualWrite(V6, occupied); lastOcc = occupied; }

  Serial.printf("T=%.1f H=%.0f Gas=%d (thr=%s%d) LDR=%d %s Fan=%d%% (pwm=%d) Light=%d Occ=%d Alarm=%d\n",
                t, h, gas, gasReady ? "" : "warming up, ", gasThreshold,
                ldr, dark ? "dark" : "bright",
                fan, fanDuty, light, occupied, alarm);
}

BLYNK_CONNECTED() {
  Serial.println("Connected to Blynk!");
  lastTemp = -999; lastHum = lastGas = lastFan = -999;
  lastLight = lastAlarm = lastOcc = -1;
}

void setup() {
  Serial.begin(115200);

  // outputs first, so the fan, LED and buzzer are OFF as early as possible
  ledcAttach(FAN_PIN, 5000, 8);          // ESP32 core 3.x
  ledcWrite(FAN_PIN, 0);
  pinMode(LIGHT_PIN, OUTPUT);
  digitalWrite(LIGHT_PIN, LOW);
  ledcAttach(BUZZER_PIN, BUZZER_FREQ, 8);
  buzzerSound(false);

  pinMode(PIR_PIN, INPUT);
  analogSetPinAttenuation(GAS_PIN, ADC_11db);
  analogSetPinAttenuation(LDR_PIN, ADC_11db);
  dht.begin();

  // short start-up test: beep + LED flash, so you can check both are wired correctly
  Serial.println("Start-up test: buzzer beep + LED flash");
  buzzerSound(true);
  digitalWrite(LIGHT_PIN, HIGH);
  delay(300);
  buzzerSound(false);
  digitalWrite(LIGHT_PIN, LOW);

  // Try Wi-Fi and Blynk briefly, then keep the sensor loop running offline.
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, pass);
  unsigned long wifiStart = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - wifiStart < 10000) {
    delay(100);
  }
  if (WiFi.status() == WL_CONNECTED) {
    Blynk.config(BLYNK_AUTH_TOKEN);
    if (Blynk.connect(1000)) {
      Serial.println("Blynk connected; Wi-Fi logging is available");
    } else {
      Serial.println("Blynk unavailable; continuing with USB serial logging");
    }
    // Internet time is available only when Wi-Fi connects.
    configTime(TZ_OFFSET_SEC, 0, "pool.ntp.org", "time.google.com");
  } else {
    Serial.println("Wi-Fi unavailable; continuing with USB serial logging");
  }
  Serial.print("ESP32 IP: ");
  Serial.println(WiFi.localIP());
  Serial.print("Sending readings to: ");
  Serial.println(PC_SERVER_URL);
  queueEvent("ESP32 started");

  timer.setInterval(2000L, readAndControl);    // read sensors every 2 s
  timer.setInterval(BEEP_MS, buzzerTick);      // alarm beep pattern
  timer.setInterval(PC_LOG_MS, logToPc);       // send to PC every minute
}

void loop() {
  if (Blynk.connected()) Blynk.run();
  timer.run();
}
