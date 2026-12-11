// Shelly2Solis: ESP32 liest einen Shelly Pro 3EM per HTTP-RPC und spielt dem
// Solis-Wechselrichter einen Acrel ACR10R (Solis-"Acrel 1 phase"-Map) als Modbus-RTU-Slave vor.
//
// Der Wechselrichter fragt alle 0,5 s  01 03 0000 0041  (FC03, Register 0..64) ab.
// Registermap (aus dem Mitschnitt des echten Zaehlers, deckt sich mit GrugBus Acrel_1_Phase.csv):
//   0-1  U32 Gesamtenergie 0,01 kWh     10   =1 (konstant)
//   11   U16 Spannung 0,1 V             12   U16 Strom 0,01 A
//   13   S16 Wirkleistung W (+ Bezug)   14   S16 Blindleistung var
//   15   S16 Scheinleistung VA          16   S16 Leistungsfaktor 0,01
//   17   U16 Frequenz 0,01 Hz           21   =0x0101 (konstant)
//   34,35 =1 (konstant)                 60-61 S32 Bezug 0,01 kWh, 62-63 S32 Einspeisung 0,01 kWh
//
// WLAN, Shelly-Adresse und Regelparameter werden im Webinterface eingestellt und im Flash gespeichert.
// Ohne (funktionierendes) WLAN oeffnet der ESP32 das Einrichtungs-WLAN "Shelly2Solis-XXXX".

#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <Update.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <esp_system.h>
#include <math.h>
#include <atomic>
#include <algorithm>

#if __has_include("config.h")
#include "config.h"
#else
#include "config.example.h"
#endif
#include "webpage.h"

#define FIRMWARE_VERSION "1.8.2"

static const uint32_t AP_FALLBACK_MS = 30000;   // so lange ohne WLAN-Verbindung -> AP wieder an
static const uint32_t AP_LINGER_MS   = 60000;   // AP nach Verbindung noch offen, solange ein Client dran ist
static const uint32_t STA_ATTEMPT_MS = 20000;   // so lange darf ein Verbindungsversuch dauern
static const uint32_t STA_RETRY_MS   = 60000;   // Pause zwischen zwei Versuchen, solange keine Verbindung

// ---------------------------------------------------------------------------
// Einstellungen (Flash, Preferences)
// ---------------------------------------------------------------------------
struct Settings {
  String ssid, pass, shelly;
  uint8_t phaseMode = 0;   // 0 = Summe, 1..3 = Phase A..C
  bool invert = false;       // Shelly-Messung umkehren (Wandler verkehrt herum)
  bool invertSolis = true;   // Vorzeichen der an den Solis gemeldeten Leistung umkehren
  int32_t offsetW = 0;
  uint32_t maxAgeMs = 3000;
  uint32_t pollMs = POLL_INTERVAL_MS;  // Shelly-Abfrageintervall (bei Sync nur, solange der Solis nicht fragt)
  bool syncSolis = true;               // Shelly-Abfrage an den Solis-Anfragen ausrichten
  int32_t chargeW = 1000;              // zuletzt benutzte Ladeleistung (Lademodus)
  uint32_t chargeMin = 60;             // zuletzt benutzte Dauer in Minuten (0 = unbegrenzt)
  float gain = 1.0f;                   // Verstaerkung der an den Solis gemeldeten Regelgroesse (< 1 = ruhiger)
  uint32_t rampS = 20;                 // Lademodus: Sollwert in so vielen Sekunden rampen statt springen
  uint32_t replyDelayMs = 10;          // Wartezeit Anfrage-Ende -> Antwort (Solis muss seinen Sender erst abschalten)
};
static Settings cfg;
static Preferences prefs;

static void loadSettings() {
  prefs.begin("s2s", true);
  cfg.ssid = prefs.getString("ssid", "");
  cfg.pass = prefs.getString("pass", "");
  cfg.shelly = prefs.getString("shelly", "");
  cfg.phaseMode = prefs.getUChar("phase", 0);
  cfg.invert = prefs.getBool("invert", false);
  if (prefs.isKey("invS")) {
    cfg.invertSolis = prefs.getBool("invS", true);
  } else {
    // Umstieg von <= 1.5: dort drehte "invert" Anzeige UND Solis-Wert. Wer es an hatte, wollte den Solis-Wert drehen.
    cfg.invertSolis = true;
    cfg.invert = false;
  }
  cfg.offsetW = prefs.getInt("offset", 0);
  cfg.maxAgeMs = prefs.getUInt("maxage", 3000);
  cfg.pollMs = prefs.getUInt("poll", POLL_INTERVAL_MS);
  cfg.syncSolis = prefs.getBool("sync", true);
  cfg.chargeW = prefs.getInt("chgW", 1000);
  cfg.chargeMin = prefs.getUInt("chgMin", 60);
  cfg.gain = prefs.getFloat("gain", 1.0f);
  cfg.rampS = prefs.getUInt("ramp", 20);
  cfg.replyDelayMs = prefs.getUInt("rdelay", 10);
  prefs.end();
  cfg.replyDelayMs = min<uint32_t>(cfg.replyDelayMs, 100);
  if (!(cfg.gain >= 0.1f && cfg.gain <= 2.0f)) cfg.gain = 1.0f;
  cfg.rampS = min<uint32_t>(cfg.rampS, 600);
  cfg.pollMs = constrain(cfg.pollMs, 200u, 10000u);
  if (cfg.phaseMode > 3) cfg.phaseMode = 0;
  cfg.maxAgeMs = constrain(cfg.maxAgeMs, 1000u, 60000u);
  // Failsafe-Zeit muss mindestens zwei Abfragen ueberdauern, sonst schweigt der ESP32 staendig
  if (cfg.maxAgeMs < 2 * cfg.pollMs + 500) cfg.maxAgeMs = 2 * cfg.pollMs + 500;
}

static void saveSettings() {
  prefs.begin("s2s", false);
  prefs.putString("ssid", cfg.ssid);
  prefs.putString("pass", cfg.pass);
  prefs.putString("shelly", cfg.shelly);
  prefs.putUChar("phase", cfg.phaseMode);
  prefs.putBool("invert", cfg.invert);
  prefs.putBool("invS", cfg.invertSolis);
  prefs.putInt("offset", cfg.offsetW);
  prefs.putUInt("maxage", cfg.maxAgeMs);
  prefs.putUInt("poll", cfg.pollMs);
  prefs.putBool("sync", cfg.syncSolis);
  prefs.putInt("chgW", cfg.chargeW);
  prefs.putUInt("chgMin", cfg.chargeMin);
  prefs.putFloat("gain", cfg.gain);
  prefs.putUInt("ramp", cfg.rampS);
  prefs.putUInt("rdelay", cfg.replyDelayMs);
  prefs.end();
}

static void forgetWifi() {
  prefs.begin("s2s", false);
  prefs.remove("ssid");
  prefs.remove("pass");
  prefs.end();
}

// ---------------------------------------------------------------------------
// Gemeinsame Messwerte (Shelly-Task schreibt, Modbus-Task und Web lesen)
// ---------------------------------------------------------------------------
struct Meter {
  float gridPower = 0;  // echte Netzleistung laut Shelly (+ Bezug), ohne Offset/Lademodus
  float voltage = 230.0f, current = 0, power = 0, reactive = 0, apparent = 0, pf = 1.0f, freq = 50.0f;
  float phase[3] = {0, 0, 0};
  double importKwh = 0, exportKwh = 0;
  uint32_t powerMillis = 0;  // Zeitpunkt der letzten gueltigen Leistungsmessung (0 = nie)
  bool energyValid = false;
};

static Meter g_meter;
static portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;

// Diagnose
static std::atomic<uint32_t> g_requests{0}, g_answered{0}, g_suppressed{0}, g_garbage{0};
static std::atomic<uint32_t> g_shellyOk{0}, g_shellyErrors{0}, g_shellyLatency{0};
static std::atomic<uint32_t> g_lastRequestMillis{0};
static char g_shellyLastError[64] = "";

// Synchronisation Shelly <-> Solis
static TaskHandle_t g_shellyTaskHandle = nullptr;
static std::atomic<uint32_t> g_solisPeriodMs{0};   // gemessener Abstand der Solis-Anfragen (gleitender Mittelwert)
static std::atomic<uint32_t> g_latAvgMs{0}, g_latDevMs{0};  // Shelly-Antwortzeit: Mittel und mittlere Abweichung
static std::atomic<int32_t> g_syncDelayMs{-1};     // Wartezeit nach einer Solis-Anfrage bis zur Shelly-Abfrage
static std::atomic<bool> g_syncActive{false};
static std::atomic<bool> g_otaActive{false};       // waehrend eines Firmware-Updates keine Shelly-Abfragen
static std::atomic<uint32_t> g_shellySame{0};      // Shelly lieferte denselben Wert wie zuvor
static std::atomic<uint32_t> g_repeats{0};         // Solis bekam dieselbe Messung ein zweites Mal
static const uint8_t AGE_N = 64;                   // Datenalter bei den letzten Solis-Anfragen
static uint16_t g_ageRing[AGE_N];
static std::atomic<uint32_t> g_ageSeq{0};
static const uint32_t SYNC_MARGIN_MS = 30;         // Sicherheitsabstand: Daten sollen so viel vor der Anfrage da sein

// Ereignisprotokoll (RAM, letzte 40 Eintraege) fuer die Fehlersuche: /api/events und Webseite
static const uint8_t EV_N = 40;
struct Event { uint32_t ms; char txt[72]; };
static Event g_ev[EV_N];
static uint32_t g_evSeq = 0;
static portMUX_TYPE g_evMux = portMUX_INITIALIZER_UNLOCKED;

static void logEvent(const char* fmt, ...) {
  char buf[72];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  uint32_t now = millis();
  portENTER_CRITICAL(&g_evMux);
  Event& e = g_ev[g_evSeq % EV_N];
  e.ms = now;
  memcpy(e.txt, buf, sizeof(buf));
  g_evSeq++;
  portEXIT_CRITICAL(&g_evMux);
  Serial.printf("[%lu] %s\n", (unsigned long)now, buf);
}

static std::atomic<uint32_t> g_replyMaxMs{0};  // laengste Zeit Anfrage-Ende -> Antwort fertig gesendet (inkl. Wartezeit)
static std::atomic<uint32_t> g_replyStartMaxUs{0};  // laengste Zeit Anfrage erkannt -> erstes Antwortbyte
static std::atomic<uint32_t> g_busyBeforeReply{0};  // Antworten, vor denen waehrend der Wartezeit Bytes kamen
static uint32_t g_requestUs = 0;                    // Zeitpunkt, zu dem die aktuelle Anfrage erkannt wurde

// Lademodus (nicht dauerhaft gespeichert: nach einem Neustart immer aus)
// Sollwertaenderungen (Start/Stop) werden ueber cfg.rampS Sekunden linear gerampt, damit der Solis-Regler
// keinen 2000-W-Sprung sieht und nicht ueberschwingt.
static std::atomic<bool> g_chargeActive{false};
static std::atomic<int32_t> g_chargeActiveW{0};    // Ziel
static std::atomic<int32_t> g_chargeFromW{0};      // Wert beim Start der Rampe
static std::atomic<uint32_t> g_chargeRampStart{0};
static std::atomic<uint32_t> g_chargeUntil{0};  // millis(), 0 = unbegrenzt

static int32_t chargeRampW() {
  int32_t from = g_chargeFromW, to = g_chargeActiveW;
  uint32_t rampMs = cfg.rampS * 1000UL, el = millis() - g_chargeRampStart;
  if (!rampMs || el >= rampMs || from == to) return to;
  return from + (int32_t)((int64_t)(to - from) * el / rampMs);
}

static void setChargeTarget(int32_t w) {
  g_chargeFromW = chargeRampW();
  g_chargeRampStart = millis();
  g_chargeActiveW = w;
}

static void stopCharge() {
  setChargeTarget(0);
  g_chargeActive = false;
  g_chargeUntil = 0;
}

static int32_t chargeOffsetW() {
  uint32_t until = g_chargeUntil;
  if (g_chargeActive && until && (int32_t)(millis() - until) >= 0) stopCharge();
  return chargeRampW();  // nach Stop rampt es auf 0 zurueck
}

static int16_t s16(float x) {
  long v = lroundf(x);
  return (int16_t)constrain(v, -32768L, 32767L);
}

// Verlauf der letzten Messungen fuer das Diagramm (Ringspeicher)
static const uint16_t HIST_N = 600;
struct HistEntry { uint32_t t; int16_t grid; int16_t reported; };
static HistEntry g_hist[HIST_N];
static uint32_t g_histSeq = 0;  // Anzahl je geschriebener Eintraege (unter g_mux)

static Meter snapshot() {
  Meter m;
  portENTER_CRITICAL(&g_mux);
  m = g_meter;
  portEXIT_CRITICAL(&g_mux);
  return m;
}

static bool dataFresh(const Meter& m) {
  return m.powerMillis != 0 && (millis() - m.powerMillis) <= cfg.maxAgeMs;
}

// ---------------------------------------------------------------------------
// Shelly Pro 3EM abfragen
// ---------------------------------------------------------------------------
static const char* phasePrefix() {
  switch (cfg.phaseMode) {
    case 1: return "a_";
    case 2: return "b_";
    case 3: return "c_";
    default: return "total_";
  }
}

static void setShellyError(const String& e) {
  strlcpy(g_shellyLastError, e.c_str(), sizeof(g_shellyLastError));
}

static bool httpGetJson(HTTPClient& http, const String& url, JsonDocument& doc) {
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  if (!http.begin(url)) { setShellyError("ungueltige URL"); return false; }
  uint32_t t0 = millis();
  int code = http.GET();
  bool ok = false;
  if (code == HTTP_CODE_OK) {
    DeserializationError err = deserializeJson(doc, http.getStream());
    ok = !err;
    if (err) setShellyError(String("JSON: ") + err.c_str());
    g_shellyLatency = millis() - t0;
  } else if (code < 0) {
    setShellyError(String("HTTP: ") + HTTPClient::errorToString(code));
  } else {
    setShellyError(String("HTTP-Status ") + code);
  }
  http.end();
  return ok;
}

static float jf(JsonDocument& doc, const String& key, float fallback) {
  JsonVariant v = doc[key];
  return v.is<float>() ? v.as<float>() : fallback;
}

static bool pollPower(HTTPClient& http) {
  JsonDocument doc;
  String url = "http://" + cfg.shelly + "/rpc/EM.GetStatus?id=" + SHELLY_EM_ID;
  uint32_t t0 = millis();
  if (!httpGetJson(http, url, doc)) return false;
  {
    // Antwortzeit mitteln (gleitend), daraus berechnet die Synchronisation den Vorlauf
    static float avg = 0, dev = 0;
    float lat = millis() - t0;
    if (avg == 0) avg = lat;
    dev += (fabsf(lat - avg) - dev) / 8.0f;
    avg += (lat - avg) / 8.0f;
    g_latAvgMs = lroundf(avg);
    g_latDevMs = lroundf(dev);
  }

  const String px = phasePrefix();
  JsonVariant pv = doc[px + "act_power"];
  if (!pv.is<float>()) { setShellyError("kein " + px + "act_power (Pro 3EM im Triphase-Profil?)"); return false; }

  float p = pv.as<float>();
  static float lastRaw = NAN;
  if (p == lastRaw) g_shellySame++;
  lastRaw = p;
  float s = jf(doc, px + "aprt_power", fabsf(p));
  String vph = cfg.phaseMode == 0 ? String("a_") : px;  // Summe: Spannung/Frequenz von Phase A
  float v = jf(doc, vph + "voltage", 230.0f);
  float f = jf(doc, vph + "freq", 50.0f);
  float ph[3] = {jf(doc, "a_act_power", 0), jf(doc, "b_act_power", 0), jf(doc, "c_act_power", 0)};

  if (cfg.invert) { p = -p; for (float& x : ph) x = -x; }
  float grid = p;
  // Regelgroesse im Netz-Vorzeichen (+ = Bezug). Der Solis regelt sie auf 0, das Netz landet also bei
  // Offset + Ladeleistung: Offset 30 -> ca. 30 W Bezug; Lademodus 1000 W -> ca. 1000 W Bezug, Akku laedt.
  // Verstaerkung < 1 daempft den Solis-Regler (weniger Ueberschwingen, etwas langsamer); im Ruhezustand
  // aendert sie nichts, weil der Solis die Regelgroesse ohnehin auf 0 bringt.
  float ctrl = (grid - cfg.offsetW - chargeOffsetW()) * cfg.gain;
  p = cfg.invertSolis ? -ctrl : ctrl;  // so geht der Wert an den Solis (Register 13)
  s = fmaxf(s, fabsf(p));
  float q = sqrtf(fmaxf(0.0f, s * s - p * p));
  float pf = s > 1.0f ? p / s : 1.0f;
  float i = v > 50.0f ? s / v : 0.0f;  // Scheinstrom auf der gemeldeten Spannung

  portENTER_CRITICAL(&g_mux);
  g_meter.power = p;
  g_meter.gridPower = grid;
  g_meter.apparent = s;
  g_meter.reactive = q;
  g_meter.pf = pf;
  g_meter.voltage = v;
  g_meter.current = i;
  g_meter.freq = f;
  for (int k = 0; k < 3; k++) g_meter.phase[k] = ph[k];
  g_meter.powerMillis = millis();
  g_hist[g_histSeq % HIST_N] = {g_meter.powerMillis, s16(grid), s16(ctrl)};
  g_histSeq++;
  portEXIT_CRITICAL(&g_mux);
  return true;
}

static bool pollEnergy(HTTPClient& http) {
  JsonDocument doc;
  String url = "http://" + cfg.shelly + "/rpc/EMData.GetStatus?id=" + SHELLY_EM_ID;
  if (!httpGetJson(http, url, doc)) return false;

  String kImp = "total_act", kExp = "total_act_ret";
  if (cfg.phaseMode != 0) {
    String ph = phasePrefix();  // "a_" ...
    kImp = ph + "total_act_energy";
    kExp = ph + "total_act_ret_energy";
  }
  if (!doc[kImp].is<double>() || !doc[kExp].is<double>()) { setShellyError("EMData ohne " + kImp); return false; }
  double imp = doc[kImp].as<double>() / 1000.0;  // Wh -> kWh
  double exp = doc[kExp].as<double>() / 1000.0;
  if (cfg.invert) { double t = imp; imp = exp; exp = t; }

  portENTER_CRITICAL(&g_mux);
  g_meter.importKwh = imp;
  g_meter.exportKwh = exp;
  g_meter.energyValid = true;
  portEXIT_CRITICAL(&g_mux);
  return true;
}

// Shelly-Fehlerserien protokollieren (Beginn mit Fehlertext, Ende mit Anzahl und Dauer)
static void shellyResult(bool ok) {
  static uint32_t streak = 0, since = 0;
  if (ok) {
    g_shellyOk++;
    if (streak) logEvent("Shelly wieder ok nach %u Fehlern / %u ms", (unsigned)streak, (unsigned)(millis() - since));
    streak = 0;
  } else {
    g_shellyErrors++;
    if (!streak++) { since = millis(); logEvent("Shelly-Fehler: %s", g_shellyLastError); }
  }
}

// Einmal sofort wiederholen: der Shelly lehnt gelegentlich eine Verbindung ab ("connection refused"),
// ein zweiter Versuch 20 ms spaeter klappt praktisch immer und rettet die Messung fuer die naechste Solis-Anfrage.
static std::atomic<uint32_t> g_shellyRetries{0};
static bool pollPowerRetry(HTTPClient& http) {
  if (pollPower(http)) return true;
  if (g_otaActive) return false;
  g_shellyRetries++;
  vTaskDelay(pdMS_TO_TICKS(20));
  return pollPower(http);
}

// Synchronisiert (Standard): Nach jeder Solis-Anfrage wird die naechste Shelly-Abfrage so gelegt, dass ihre
// Antwort kurz VOR der naechsten Solis-Anfrage eintrifft:
//   Start = letzte Anfrage + Solis-Takt - (mittlere Antwortzeit + 3 x Streuung + 30 ms)
// Jede Antwort an den Solis enthaelt so genau eine neue Messung mit immer etwa gleichem, kleinem Alter.
// Modbus wird dabei nie blockiert (eigener Task, die Daten liegen schon bereit).
// Fragt der Solis nicht (> 3 s keine Anfrage) oder ist Sync aus, laeuft die Abfrage frei im eingestellten Intervall.
static void shellyTask(void*) {
  HTTPClient http;
  http.setReuse(true);
  uint32_t lastEnergy = 0;
  bool energyOnce = false;
  auto energyDue = [&] { return !energyOnce || millis() - lastEnergy >= ENERGY_INTERVAL_MS; };
  auto doEnergy = [&] {
    if (pollEnergy(http)) energyOnce = true;
    lastEnergy = millis();
  };
  for (;;) {
    if (g_otaActive) {  // Update laeuft: WLAN dem Upload ueberlassen
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }
    uint32_t start = millis();
    uint32_t lr = g_lastRequestMillis;
    bool solisActive = lr && millis() - lr < 3000;
    bool canPoll = !cfg.shelly.isEmpty() && WiFi.status() == WL_CONNECTED;
    if (cfg.shelly.isEmpty()) setShellyError("Shelly-Adresse nicht eingestellt");

    if (cfg.syncSolis && solisActive && canPoll) {
      g_syncActive = true;
      // auf die naechste Solis-Anfrage warten (Benachrichtigung aus dem Modbus-Task)
      if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(3000))) continue;
      uint32_t req = g_lastRequestMillis;
      // Energiezaehler direkt nach der Anfrage holen, dann ist bis zur Leistungsabfrage noch Zeit
      if (energyDue()) doEnergy();
      uint32_t period = g_solisPeriodMs;
      if (!period) period = 500;
      uint32_t lead = g_latAvgMs + 3 * g_latDevMs + SYNC_MARGIN_MS;
      uint32_t delayMs = period > lead ? period - lead : 0;
      g_syncDelayMs = delayMs;
      int32_t wait = (int32_t)(req + delayMs - millis());
      if (wait > 0) vTaskDelay(pdMS_TO_TICKS(min<uint32_t>(wait, period)));
      shellyResult(pollPowerRetry(http));
      continue;
    }

    g_syncActive = false;
    g_syncDelayMs = -1;
    if (canPoll) {
      shellyResult(pollPowerRetry(http));
      if (energyDue()) doEnergy();
    }
    uint32_t took = millis() - start;
    uint32_t poll = cfg.pollMs;
    ulTaskNotifyTake(pdTRUE, 0);  // alte Benachrichtigungen verwerfen
    vTaskDelay(pdMS_TO_TICKS(took < poll ? poll - took : 10));
  }
}

// ---------------------------------------------------------------------------
// Modbus RTU Slave
// ---------------------------------------------------------------------------
static const uint16_t NUM_REGS = 128;  // virtueller Registerbereich, alles ausser der Map ist 0

static uint16_t crc16(const uint8_t* d, size_t n) {
  uint16_t crc = 0xFFFF;
  while (n--) {
    crc ^= *d++;
    for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  return crc;
}


static uint16_t u16(float x) {
  long v = lroundf(x);
  return (uint16_t)constrain(v, 0L, 65535L);
}

static void buildRegisters(const Meter& m, uint16_t* r) {
  memset(r, 0, NUM_REGS * sizeof(uint16_t));
  uint32_t imp = m.energyValid ? (uint32_t)llround(m.importKwh * 100.0) : 0;
  uint32_t exp = m.energyValid ? (uint32_t)llround(m.exportKwh * 100.0) : 0;
  uint32_t tot = imp + exp;
  r[0] = tot >> 16;  r[1] = tot & 0xFFFF;
  r[10] = 1;
  r[11] = u16(m.voltage * 10.0f);
  r[12] = u16(m.current * 100.0f);
  r[13] = (uint16_t)s16(m.power);
  r[14] = (uint16_t)s16(m.reactive);
  r[15] = (uint16_t)s16(m.apparent);
  r[16] = (uint16_t)s16(m.pf * 100.0f);
  r[17] = u16(m.freq * 100.0f);
  r[21] = 0x0101;
  r[34] = 1;
  r[35] = 1;
  r[60] = imp >> 16; r[61] = imp & 0xFFFF;
  r[62] = exp >> 16; r[63] = exp & 0xFFFF;
}

static void sendFrame(uint8_t* f, size_t len) {
  uint16_t crc = crc16(f, len);
  f[len++] = crc & 0xFF;
  f[len++] = crc >> 8;
  // Wartezeit vor der Antwort: ein echter Zaehler antwortet nicht sofort. Ohne Pause kann das erste
  // Antwortbyte mit dem Abschalten des Solis-Senders kollidieren. Grob per Taskdelay, den Rest genau.
  uint32_t waitUs = cfg.replyDelayMs * 1000UL;
  while (micros() - g_requestUs + 1500 < waitUs) vTaskDelay(1);
  while (micros() - g_requestUs < waitUs) {}
  // Kam in der Wartezeit etwas auf dem Bus, war er nicht frei: zaehlen und verwerfen
  if (Serial2.available()) {
    g_busyBeforeReply++;
    while (Serial2.available()) { Serial2.read(); g_garbage++; }
  }
  uint32_t startUs = micros() - g_requestUs;
  if (startUs > g_replyStartMaxUs) g_replyStartMaxUs = startUs;
  // DE schaltet der UART im RS485-Halbduplex-Modus selbst (siehe setup)
  Serial2.write(f, len);
  Serial2.flush();
  // Eigenes Echo (bei Modulen ohne RE-Abschaltung) verwerfen
  delay(2);
  while (Serial2.available()) Serial2.read();
}

static void handleRequest(const uint8_t* q) {
  g_requestUs = micros();
  g_requests++;
  uint32_t now = millis();
  uint32_t prev = g_lastRequestMillis.exchange(now);
  if (prev) {
    uint32_t dt = now - prev;
    if (dt > 1500) logEvent("Pause im Solis-Polling: %u ms ohne gueltige Anfrage", (unsigned)dt);
    if (dt >= 150 && dt <= 3000) {  // Solis-Takt mitteln, Ausreisser (Pausen) ignorieren
      uint32_t per = g_solisPeriodMs;
      g_solisPeriodMs = per ? (per * 7 + dt) / 8 : dt;
    }
  }
  if (g_shellyTaskHandle) xTaskNotifyGive(g_shellyTaskHandle);  // Shelly-Abfrage zeitlich ausrichten
  uint8_t fc = q[1];
  uint16_t start = (q[2] << 8) | q[3];
  uint16_t count = (q[4] << 8) | q[5];

  Meter m = snapshot();
  static uint32_t suppStreak = 0;
  if (!dataFresh(m)) {  // Failsafe: schweigen -> Wechselrichter sieht "Zaehler offline"
    g_suppressed++;
    if (!suppStreak++)
      logEvent("Failsafe: schweige, Shelly-Daten %d ms alt", m.powerMillis ? (int)(millis() - m.powerMillis) : -1);
    return;
  }
  if (suppStreak) logEvent("Antworte wieder nach %u unterdrueckten Anfragen", (unsigned)suppStreak);
  suppStreak = 0;

  static uint8_t frame[5 + 2 * 125 + 2];
  if (count == 0 || count > 125 || start + count > NUM_REGS) {
    frame[0] = MODBUS_ADDRESS;
    frame[1] = fc | 0x80;
    frame[2] = 0x02;  // Illegal Data Address
    sendFrame(frame, 3);
    return;
  }

  // Datenalter bei dieser Anfrage fuer die Diagnose merken
  static uint32_t lastSentMillis = 0;
  if (m.powerMillis == lastSentMillis) g_repeats++;
  lastSentMillis = m.powerMillis;
  uint32_t a = millis() - m.powerMillis;
  g_ageRing[g_ageSeq % AGE_N] = a > 65535 ? 65535 : a;
  g_ageSeq++;

  static uint16_t regs[NUM_REGS];
  buildRegisters(m, regs);
  frame[0] = MODBUS_ADDRESS;
  frame[1] = fc;
  frame[2] = count * 2;
  for (uint16_t k = 0; k < count; k++) {
    frame[3 + 2 * k] = regs[start + k] >> 8;
    frame[4 + 2 * k] = regs[start + k] & 0xFF;
  }
  sendFrame(frame, 3 + 2 * count);
  g_answered++;
  uint32_t took = millis() - now;
  if (took > g_replyMaxMs) g_replyMaxMs = took;
}

static void logGarbage() {
  static uint32_t lastLogged = 0, lastMs = 0;
  uint32_t g = g_garbage;
  if (g != lastLogged && millis() - lastMs > 5000) {  // hoechstens alle 5 s
    logEvent("%u ungueltige Bytes auf RS485 (gesamt %u)", (unsigned)(g - lastLogged), (unsigned)g);
    lastLogged = g;
    lastMs = millis();
  }
}

static void modbusTask(void*) {
  // Gleitendes Fenster ueber die letzten 8 Bytes: eine FC03/FC04-Anfrage ist immer 8 Bytes lang,
  // gueltig ist sie, wenn Adresse, Funktionscode und CRC passen. Das ist robust gegen Stoerbytes.
  uint8_t win[8];
  size_t n = 0;
  uint32_t lastByte = 0;
  for (;;) {
    while (Serial2.available()) {
      uint8_t b = Serial2.read();
      uint32_t now = millis();
      if (now - lastByte > 5) { if (n) g_garbage += n; n = 0; }  // > 3,5 Zeichen Pause = neuer Frame
      lastByte = now;
      if (n == sizeof(win)) { memmove(win, win + 1, sizeof(win) - 1); n--; g_garbage++; }
      win[n++] = b;
      if (n == sizeof(win) && win[0] == MODBUS_ADDRESS && (win[1] == 0x03 || win[1] == 0x04)) {
        uint16_t crc = win[6] | (win[7] << 8);
        if (crc == crc16(win, 6)) {
          handleRequest(win);
          n = 0;
          lastByte = millis();
        }
      }
    }
    logGarbage();
    vTaskDelay(1);
  }
}

// ---------------------------------------------------------------------------
// WLAN: AP zum Einrichten, Client im Betrieb
// ---------------------------------------------------------------------------
static WebServer web(80);
static DNSServer dns;
static String apSsid;
static bool apActive = false;
static uint32_t lastConnectedMillis = 0, connectedSinceMillis = 0;
static bool wasConnected = false;
static bool staAttempting = false;
static uint32_t staAttemptStart = 0, staLastAttemptEnd = 0;
static uint32_t staFailedAttempts = 0;
static std::atomic<uint8_t> g_wifiReason{0};  // letzter Trennungsgrund (wifi_err_reason_t)

static const char* wifiReasonText(uint8_t r) {
  switch (r) {
    case 0: return "";
    case 2: case 15: case 202: case 204:
      return "Anmeldung abgelehnt (Passwort falsch?)";
    case 201: case 210: case 211:
      return "WLAN nicht gefunden (Name falsch oder ausser Reichweite?)";
    case 203: case 205: return "Verbindung fehlgeschlagen";
    case 8: return "vom ESP32 getrennt";
    default: {
      static char buf[32];
      snprintf(buf, sizeof(buf), "getrennt, Grund %u", r);
      return buf;
    }
  }
}

static void startAP() {
  if (apActive) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(apSsid.c_str(), AP_PASSWORD);
  dns.start(53, "*", WiFi.softAPIP());  // Captive Portal: jede Adresse zeigt auf die Einrichtungsseite
  apActive = true;
  Serial.printf("AP \"%s\" aktiv, http://%s/\n", apSsid.c_str(), WiFi.softAPIP().toString().c_str());
}

static void stopAP() {
  if (!apActive) return;
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apActive = false;
  Serial.println("AP aus, nur noch Client-Modus");
}

static void beginSta() {
  Serial.printf("Verbinde mit \"%s\" ...\n", cfg.ssid.c_str());
  g_wifiReason = 0;
  WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
  staAttempting = true;
  staAttemptStart = millis();
}

// Ablauf:
//  * Start: AP an, erster Verbindungsversuch.
//  * Verbunden: AP aus (bleibt bis 60 s an, solange noch ein Handy daran haengt).
//  * Versuch scheitert (falsches Passwort, Netz weg, Timeout 20 s): STA stoppen, AP an.
//    Neuer Versuch alle 60 s, aber nur, wenn gerade niemand am AP haengt. So bleibt das
//    Einrichtungs-WLAN stabil, waehrend man die Daten korrigiert (der ESP32 hat nur einen
//    Funkkanal, Verbindungsversuche stoeren den AP).
//  * Verbindung geht spaeter verloren: sofort neu versuchen, AP nach 30 s ohne Verbindung.
static void wifiManager() {
  uint32_t now = millis();
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected && !wasConnected) {
    connectedSinceMillis = now;
    staAttempting = false;
    staFailedAttempts = 0;
    g_wifiReason = 0;
    logEvent("WLAN verbunden, IP %s, %d dBm", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  }
  if (!connected && wasConnected) {
    logEvent("WLAN verloren: %s", wifiReasonText(g_wifiReason));
    staAttempting = false;
    staLastAttemptEnd = now - STA_RETRY_MS;  // sofort neu versuchen
  }
  wasConnected = connected;

  if (connected) {
    lastConnectedMillis = now;
    if (apActive && (WiFi.softAPgetStationNum() == 0 || now - connectedSinceMillis > AP_LINGER_MS)) stopAP();
    return;
  }

  if (cfg.ssid.isEmpty()) { startAP(); return; }

  if (staAttempting) {
    bool failedFast = WiFi.status() == WL_CONNECT_FAILED || WiFi.status() == WL_NO_SSID_AVAIL;
    if (failedFast || now - staAttemptStart > STA_ATTEMPT_MS) {
      staFailedAttempts++;
      Serial.printf("Verbindung zu \"%s\" fehlgeschlagen: %s -> Einrichtungs-WLAN\n", cfg.ssid.c_str(),
                    g_wifiReason ? wifiReasonText(g_wifiReason) : "Zeitueberschreitung");
      WiFi.disconnect(false, false);  // STA-Versuche stoppen, gespeicherte Daten bleiben
      staAttempting = false;
      staLastAttemptEnd = now;
      startAP();
    }
  } else if (now - staLastAttemptEnd > STA_RETRY_MS && (!apActive || WiFi.softAPgetStationNum() == 0)) {
    beginSta();
  }

  if (!apActive && now - lastConnectedMillis > AP_FALLBACK_MS) startAP();
}

// ---------------------------------------------------------------------------
// Webinterface
// ---------------------------------------------------------------------------
static const char* resetReasonText() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "Einschalten";
    case ESP_RST_SW: return "Software-Neustart";
    case ESP_RST_PANIC: return "Absturz (Panic)";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "Watchdog";
    case ESP_RST_BROWNOUT: return "Unterspannung (Brownout)";
    case ESP_RST_DEEPSLEEP: return "Deep Sleep";
    case ESP_RST_EXT: return "Reset-Pin";
    default: return "unbekannt";
  }
}

static void sendJson(JsonDocument& d) {
  String out;
  serializeJson(d, out);
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json", out);
}

// ---------------------------------------------------------------------------
// Selbstlernen: probiert Kombinationen aus Shelly-Abfrageintervall und Offset durch,
// bewertet jeweils das Regelverhalten (echte Netzleistung) und speichert die beste.
//
// Ein Versuch = Kombination setzen, 45 s einschwingen lassen, 150 s messen.
// Jede Kombination wird in mehreren Runden (zufaellige Reihenfolge) gemessen, gewertet wird
// der Median. So verfaelschen einzelne Lastspruenge im Haus (Wasserkocher ...) das Ergebnis kaum.
//
// Kosten eines Versuchs (kleiner = besser), als mittlere Leistung in W:
//   (Bezug_Wh + Gewicht * Einspeisung_Wh) / Messdauer_h
// Gewicht > 1 heisst: eingespeiste Wh sind schlimmer als bezogene (Energie aus Akku/PV verschenkt).
//
// Gueltig ist ein Versuch nur, wenn der Solis wirklich regelt: Mittelwert hoechstens 100 W vom
// Offset entfernt und >= 70 % der Messungen innerhalb +-300 W um den Offset. Sonst (Akku leer/voll,
// Last zu gross, Lademodus aktiv) wird der Versuch spaeter wiederholt; nach 3 ungueltigen Versuchen
// in Folge wartet der ESP32 10 Minuten.
// ---------------------------------------------------------------------------
static const uint16_t TUNE_POLLS[] = {300, 500, 1000, 2000};
static const int16_t TUNE_OFFSETS[] = {0, 25, 50, 75, 100};
static const uint8_t TUNE_NP = sizeof(TUNE_POLLS) / sizeof(TUNE_POLLS[0]);
static const uint8_t TUNE_NO = sizeof(TUNE_OFFSETS) / sizeof(TUNE_OFFSETS[0]);
static const uint8_t TUNE_NC = TUNE_NP * TUNE_NO;
static const uint8_t TUNE_MAX_ROUNDS = 5;
static const uint32_t TUNE_SETTLE_MS = 45000, TUNE_MEASURE_MS = 150000;
static const uint32_t TUNE_WAIT_MS = 600000, TUNE_MAX_MS = 14UL * 3600 * 1000;

enum TuneState : uint8_t { T_IDLE, T_SETTLE, T_MEASURE, T_WAIT, T_DONE, T_ABORTED };
static const char* const TUNE_STATE_TXT[] = {"idle", "settle", "measure", "wait", "done", "aborted"};

struct TuneCombo {
  float cost[TUNE_MAX_ROUNDS], exportShare[TUNE_MAX_ROUNDS], meanW[TUNE_MAX_ROUNDS];
  uint8_t n;
};

static struct {
  TuneState state = T_IDLE;
  uint8_t rounds = 3;
  float wExport = 2.0f;
  uint8_t queue[TUNE_NC * TUNE_MAX_ROUNDS];
  uint16_t qLen = 0, qPos = 0;
  TuneCombo combo[TUNE_NC];
  uint32_t phaseStart = 0, started = 0;
  // Messung des laufenden Versuchs
  uint32_t lastSeq = 0, lastT = 0;
  uint32_t n = 0, inBand = 0, neg = 0;
  double impWh = 0, expWh = 0, sum = 0, durMs = 0;
  bool chargeSeen = false;
  uint8_t invalidStreak = 0;
  uint16_t invalidTotal = 0, validTotal = 0;
  uint32_t origPoll = 0, origMaxAge = 0;
  int32_t origOffset = 0;
  int8_t best = -1;
  char msg[120] = "";
} T;

static bool tuneRunning() { return T.state == T_SETTLE || T.state == T_MEASURE || T.state == T_WAIT; }

static float median(const float* v, uint8_t n) {
  float a[TUNE_MAX_ROUNDS];
  memcpy(a, v, n * sizeof(float));
  std::sort(a, a + n);
  return n % 2 ? a[n / 2] : 0.5f * (a[n / 2 - 1] + a[n / 2]);
}

static void tuneApply(uint32_t poll, int32_t offset) {
  cfg.pollMs = poll;
  cfg.offsetW = offset;
  cfg.maxAgeMs = max(T.origMaxAge, 2 * poll + 500);
}

static void tuneRestore() { tuneApply(T.origPoll, T.origOffset); cfg.maxAgeMs = T.origMaxAge; }

static void tuneResetAccu() {
  portENTER_CRITICAL(&g_mux);
  T.lastSeq = g_histSeq;
  portEXIT_CRITICAL(&g_mux);
  T.lastT = 0;
  T.n = T.inBand = T.neg = 0;
  T.impWh = T.expWh = T.sum = T.durMs = 0;
  T.chargeSeen = false;
}

static void tuneFinish(bool timeout) {
  int8_t best = -1;
  float bestCost = 1e9f;
  uint8_t need = T.rounds >= 2 ? 2 : 1;
  for (uint8_t c = 0; c < TUNE_NC; c++) {
    if (T.combo[c].n < need) continue;
    float m = median(T.combo[c].cost, T.combo[c].n);
    if (m < bestCost) { bestCost = m; best = c; }
  }
  T.best = best;
  if (best < 0) {
    tuneRestore();
    T.state = T_ABORTED;
    snprintf(T.msg, sizeof(T.msg), "%sZu wenige gueltige Messungen, alte Einstellungen bleiben.",
             timeout ? "Zeitlimit erreicht. " : "");
    return;
  }
  tuneApply(TUNE_POLLS[best / TUNE_NO], TUNE_OFFSETS[best % TUNE_NO]);
  saveSettings();
  T.state = T_DONE;
  snprintf(T.msg, sizeof(T.msg), "%sGespeichert: Abfrageintervall %u ms, Offset %d W (Kosten %.0f W).",
           timeout ? "Zeitlimit erreicht, Teilergebnis. " : "", (unsigned)cfg.pollMs, (int)cfg.offsetW, bestCost);
  Serial.printf("Selbstlernen fertig: %s\n", T.msg);
}

static void tuneStartTrial() {
  if (T.qPos >= T.qLen) { tuneFinish(false); return; }
  uint8_t c = T.queue[T.qPos];
  tuneApply(TUNE_POLLS[c / TUNE_NO], TUNE_OFFSETS[c % TUNE_NO]);
  T.state = T_SETTLE;
  T.phaseStart = millis();
}

static void tuneStart(uint8_t rounds, float wExport) {
  if (tuneRunning()) return;
  T.rounds = constrain(rounds, (uint8_t)1, TUNE_MAX_ROUNDS);
  T.wExport = constrain(wExport, 0.0f, 10.0f);
  T.origPoll = cfg.pollMs;
  T.origOffset = cfg.offsetW;
  T.origMaxAge = cfg.maxAgeMs;
  memset(T.combo, 0, sizeof(T.combo));
  T.qLen = 0;
  for (uint8_t r = 0; r < T.rounds; r++) {  // jede Runde in eigener zufaelliger Reihenfolge
    uint8_t perm[TUNE_NC];
    for (uint8_t c = 0; c < TUNE_NC; c++) perm[c] = c;
    for (int k = TUNE_NC - 1; k > 0; k--) std::swap(perm[k], perm[esp_random() % (k + 1)]);
    memcpy(&T.queue[T.qLen], perm, TUNE_NC);
    T.qLen += TUNE_NC;
  }
  T.qPos = 0;
  T.invalidStreak = 0;
  T.invalidTotal = T.validTotal = 0;
  T.best = -1;
  T.started = millis();
  snprintf(T.msg, sizeof(T.msg), "laeuft");
  Serial.printf("Selbstlernen gestartet: %u Runden, Gewicht Einspeisung %.1f\n", T.rounds, T.wExport);
  tuneStartTrial();
}

static void tuneStop() {
  if (!tuneRunning()) return;
  tuneRestore();
  T.state = T_ABORTED;
  snprintf(T.msg, sizeof(T.msg), "Abgebrochen, alte Einstellungen wiederhergestellt.");
}

static void tuneAccumulate() {
  static HistEntry buf[64];
  for (;;) {
    uint32_t n = 0;
    portENTER_CRITICAL(&g_mux);
    if (g_histSeq - T.lastSeq > HIST_N) T.lastSeq = g_histSeq - HIST_N;
    while (T.lastSeq < g_histSeq && n < 64) buf[n++] = g_hist[T.lastSeq++ % HIST_N];
    portEXIT_CRITICAL(&g_mux);
    if (!n) break;
    for (uint32_t k = 0; k < n; k++) {
      float g = buf[k].grid;
      float dev = g - cfg.offsetW;
      T.n++;
      T.sum += g;
      if (fabsf(dev) <= 300) T.inBand++;
      if (g < 0) T.neg++;
      if (T.lastT) {
        uint32_t dt = min<uint32_t>(buf[k].t - T.lastT, 5000);  // Luecken nicht hochrechnen
        T.durMs += dt;
        if (g > 0) T.impWh += g * dt / 3.6e6; else T.expWh -= g * dt / 3.6e6;
      }
      T.lastT = buf[k].t;
    }
  }
  if (g_chargeActive) T.chargeSeen = true;
}

static void tuneEndMeasurement() {
  uint8_t c = T.queue[T.qPos];
  float mean = T.n ? T.sum / T.n : 0;
  bool valid = T.n >= 30 && T.durMs > 60000 && !T.chargeSeen && T.inBand >= 0.7f * T.n &&
               fabsf(mean - TUNE_OFFSETS[c % TUNE_NO]) <= 100;
  if (valid) {
    TuneCombo& k = T.combo[c];
    float hours = T.durMs / 3.6e6f;
    k.cost[k.n] = (T.impWh + T.wExport * T.expWh) / hours;
    k.exportShare[k.n] = 100.0f * T.neg / T.n;
    k.meanW[k.n] = mean;
    k.n++;
    T.validTotal++;
    T.invalidStreak = 0;
    T.qPos++;
    tuneStartTrial();
    return;
  }
  // ungueltig: Versuch ans Ende der Warteschlange
  T.invalidTotal++;
  T.invalidStreak++;
  memmove(&T.queue[T.qPos], &T.queue[T.qPos + 1], T.qLen - T.qPos - 1);
  T.queue[T.qLen - 1] = c;
  Serial.printf("Lernversuch ungueltig (n=%u, Mittel %.0f W, im Band %u%%%s)\n", (unsigned)T.n, mean,
                (unsigned)(T.n ? 100 * T.inBand / T.n : 0), T.chargeSeen ? ", Lademodus" : "");
  if (T.invalidStreak >= 3) {
    tuneRestore();
    T.state = T_WAIT;
    T.phaseStart = millis();
    T.invalidStreak = 0;
  } else {
    tuneStartTrial();
  }
}

static void tuneLoop() {
  if (!tuneRunning()) return;
  uint32_t now = millis();
  if (now - T.started > TUNE_MAX_MS) { tuneFinish(true); return; }
  switch (T.state) {
    case T_SETTLE:
      if (now - T.phaseStart >= TUNE_SETTLE_MS) {
        T.state = T_MEASURE;
        T.phaseStart = now;
        tuneResetAccu();
      }
      break;
    case T_MEASURE:
      tuneAccumulate();
      if (now - T.phaseStart >= TUNE_MEASURE_MS) tuneEndMeasurement();
      break;
    case T_WAIT:
      if (now - T.phaseStart >= TUNE_WAIT_MS) tuneStartTrial();
      break;
    default:
      break;
  }
}

static void handleTuneGet() {
  JsonDocument d;
  uint32_t now = millis();
  d["state"] = TUNE_STATE_TXT[T.state];
  d["msg"] = T.msg;
  d["rounds"] = T.rounds;
  d["w_export"] = T.wExport;
  d["done"] = T.qPos;
  d["total"] = T.qLen;
  d["valid"] = T.validTotal;
  d["invalid"] = T.invalidTotal;
  d["elapsed_s"] = T.started && T.state != T_IDLE ? (now - T.started) / 1000 : 0;
  uint32_t trial = (TUNE_SETTLE_MS + TUNE_MEASURE_MS) / 1000;
  int32_t phaseLeft = 0;
  if (T.state == T_SETTLE) phaseLeft = (TUNE_SETTLE_MS - (now - T.phaseStart)) / 1000 + TUNE_MEASURE_MS / 1000;
  if (T.state == T_MEASURE) phaseLeft = (TUNE_MEASURE_MS - (now - T.phaseStart)) / 1000;
  if (T.state == T_WAIT) phaseLeft = (TUNE_WAIT_MS - (now - T.phaseStart)) / 1000 + trial;
  d["remaining_s"] = tuneRunning() ? (int32_t)(T.qLen - T.qPos - 1) * (int32_t)trial + phaseLeft : 0;
  d["trial_s"] = trial;
  d["current"] = tuneRunning() && T.qPos < T.qLen ? T.queue[T.qPos] : -1;
  d["best"] = T.best;
  d["poll"] = cfg.pollMs;
  d["offset"] = cfg.offsetW;
  JsonArray polls = d["polls"].to<JsonArray>();
  for (uint16_t p : TUNE_POLLS) polls.add(p);
  JsonArray offs = d["offsets"].to<JsonArray>();
  for (int16_t o : TUNE_OFFSETS) offs.add(o);
  JsonArray res = d["results"].to<JsonArray>();
  for (uint8_t c = 0; c < TUNE_NC; c++) {
    JsonObject o = res.add<JsonObject>();
    const TuneCombo& k = T.combo[c];
    o["n"] = k.n;
    if (k.n) {
      o["cost"] = median(k.cost, k.n);
      o["exp"] = median(k.exportShare, k.n);
      o["mean"] = median(k.meanW, k.n);
    }
  }
  sendJson(d);
}

// POST /api/tune  action=start&rounds=3&weight=2   bzw. action=stop
static void handleTunePost() {
  if (web.arg("action") == "start") tuneStart(web.arg("rounds").toInt(), web.arg("weight").toFloat());
  else tuneStop();
  handleTuneGet();
}

static void handleStatus() {
  Meter m = snapshot();
  JsonDocument d;
  d["fresh"] = dataFresh(m);
  d["data_age_ms"] = m.powerMillis ? (int32_t)(millis() - m.powerMillis) : -1;
  d["power_w"] = m.power;          // an den Solis gemeldet
  d["grid_power_w"] = m.gridPower;  // echte Netzleistung
  int32_t chg = chargeOffsetW();
  d["charge_active"] = (bool)g_chargeActive;
  d["charge_w"] = chg;
  uint32_t until = g_chargeUntil;
  d["charge_remaining_s"] = (g_chargeActive && until) ? (int32_t)(until - millis()) / 1000 : -1;
  d["apparent_va"] = m.apparent;
  d["reactive_var"] = m.reactive;
  d["pf"] = m.pf;
  d["voltage_v"] = m.voltage;
  d["current_a"] = m.current;
  d["freq_hz"] = m.freq;
  JsonArray ph = d["phases"].to<JsonArray>();
  for (float x : m.phase) ph.add(x);
  d["import_kwh"] = m.importKwh;
  d["export_kwh"] = m.exportKwh;
  d["wifi_connected"] = WiFi.status() == WL_CONNECTED;
  d["ssid"] = cfg.ssid;
  d["ip"] = WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("");
  d["rssi"] = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
  d["ap_active"] = apActive;
  d["ap_ssid"] = apSsid;
  d["ap_ip"] = WiFi.softAPIP().toString();
  d["wifi_error"] = wifiReasonText(g_wifiReason);
  d["wifi_failed_attempts"] = staFailedAttempts;
  d["wifi_attempting"] = staAttempting;
  d["shelly_host"] = cfg.shelly;
  d["shelly_ok"] = g_shellyOk.load();
  d["shelly_errors"] = g_shellyErrors.load();
  d["shelly_latency_ms"] = g_shellyLatency.load();
  d["shelly_last_error"] = (const char*)g_shellyLastError;
  d["modbus_requests"] = g_requests.load();
  d["modbus_answered"] = g_answered.load();
  d["modbus_suppressed"] = g_suppressed.load();
  d["modbus_garbage"] = g_garbage.load();
  d["modbus_reply_max_ms"] = g_replyMaxMs.load();
  d["modbus_reply_start_max_us"] = g_replyStartMaxUs.load();
  d["modbus_busy_before_reply"] = g_busyBeforeReply.load();
  d["reply_delay_ms"] = cfg.replyDelayMs;
  d["shelly_retries"] = g_shellyRetries.load();
  d["now_ms"] = millis();
  d["sync_enabled"] = cfg.syncSolis;
  d["sync_active"] = g_syncActive.load();
  d["solis_period_ms"] = g_solisPeriodMs.load();
  d["sync_delay_ms"] = g_syncDelayMs.load();
  d["shelly_latency_avg_ms"] = g_latAvgMs.load();
  d["shelly_latency_dev_ms"] = g_latDevMs.load();
  d["shelly_same_value"] = g_shellySame.load();
  d["modbus_repeats"] = g_repeats.load();
  {
    uint32_t n = min<uint32_t>(g_ageSeq, AGE_N);
    uint32_t sum = 0, mn = 65535, mx = 0;
    for (uint32_t k = 0; k < n; k++) { uint32_t v = g_ageRing[k]; sum += v; mn = min(mn, v); mx = max(mx, v); }
    d["age_at_request_avg_ms"] = n ? (int32_t)(sum / n) : -1;
    d["age_at_request_min_ms"] = n ? (int32_t)mn : -1;
    d["age_at_request_max_ms"] = n ? (int32_t)mx : -1;
  }
  uint32_t lr = g_lastRequestMillis.load();
  d["last_request_ms_ago"] = lr ? (int32_t)(millis() - lr) : -1;
  d["uptime_s"] = millis() / 1000;
  d["free_heap"] = ESP.getFreeHeap();
  d["reset_reason"] = resetReasonText();
  d["firmware"] = FIRMWARE_VERSION;
  sendJson(d);
}

static void handleConfigGet() {
  JsonDocument d;
  d["ssid"] = cfg.ssid;
  d["shelly"] = cfg.shelly;
  d["phase"] = cfg.phaseMode;
  d["offset"] = cfg.offsetW;
  d["invert"] = cfg.invert;
  d["invert_solis"] = cfg.invertSolis;
  d["maxage"] = cfg.maxAgeMs;
  d["poll"] = cfg.pollMs;
  d["sync"] = cfg.syncSolis;
  d["charge_w"] = cfg.chargeW;
  d["charge_min"] = cfg.chargeMin;
  d["gain"] = cfg.gain;
  d["ramp"] = cfg.rampS;
  d["reply_delay"] = cfg.replyDelayMs;
  sendJson(d);  // Passwort wird nie zurueckgegeben
}

static void restartSoon() {
  delay(500);
  ESP.restart();
}

static void handleSave() {
  String ssid = web.arg("ssid");
  ssid.trim();
  String shelly = web.arg("shelly");
  shelly.trim();
  shelly.replace("http://", "");
  if (shelly.endsWith("/")) shelly.remove(shelly.length() - 1);
  if (ssid != cfg.ssid) cfg.pass = "";            // neues Netz -> altes Passwort nicht weiterverwenden
  if (web.arg("pass").length()) cfg.pass = web.arg("pass");
  cfg.ssid = ssid;
  cfg.shelly = shelly;
  cfg.phaseMode = constrain(web.arg("phase").toInt(), 0L, 3L);
  cfg.offsetW = constrain(web.arg("offset").toInt(), -5000L, 5000L);
  cfg.invert = web.arg("invert") == "1";
  cfg.invertSolis = web.arg("invsolis") == "1";
  cfg.maxAgeMs = constrain(web.arg("maxage").toInt(), 1000L, 60000L);
  cfg.pollMs = constrain(web.arg("poll").toInt(), 200L, 10000L);
  cfg.syncSolis = web.arg("sync") != "0";
  if (web.hasArg("gain")) cfg.gain = constrain(web.arg("gain").toFloat(), 0.1f, 2.0f);
  if (web.hasArg("ramp")) cfg.rampS = constrain(web.arg("ramp").toInt(), 0L, 600L);
  if (web.hasArg("rdelay")) cfg.replyDelayMs = constrain(web.arg("rdelay").toInt(), 0L, 100L);
  if (cfg.maxAgeMs < 2 * cfg.pollMs + 500) cfg.maxAgeMs = 2 * cfg.pollMs + 500;
  saveSettings();
  web.send_P(200, "text/html", SAVED_HTML);
  restartSoon();
}

// POST /api/charge  on=1&watts=1500&minutes=60   bzw. on=0
static void handleCharge() {
  if (web.arg("on") == "1") {
    cfg.chargeW = constrain(web.arg("watts").toInt(), 50L, 10000L);
    cfg.chargeMin = constrain(web.arg("minutes").toInt(), 0L, 24L * 60);
    saveSettings();  // nur als Vorschlag fuers naechste Mal, der Modus selbst ist nach Neustart aus
    setChargeTarget(cfg.chargeW);
    g_chargeUntil = cfg.chargeMin ? (millis() + cfg.chargeMin * 60000UL) | 1 : 0;
    g_chargeActive = true;
    Serial.printf("Lademodus an: %d W, %u min\n", (int)cfg.chargeW, cfg.chargeMin);
  } else {
    stopCharge();
    Serial.println("Lademodus aus");
  }
  JsonDocument d;
  d["ok"] = true;
  sendJson(d);
}

// GET /api/history?since=<seq>  -> nur Eintraege, die neuer sind als seq
static void handleHistory() {
  static HistEntry copy[HIST_N];
  uint32_t since = web.hasArg("since") ? strtoul(web.arg("since").c_str(), nullptr, 10) : 0;
  uint32_t seq, first, n;
  portENTER_CRITICAL(&g_mux);
  seq = g_histSeq;
  if (since > seq) since = 0;  // Geraet wurde neu gestartet
  first = since;
  if (seq - first > HIST_N) first = seq - HIST_N;
  n = seq - first;
  for (uint32_t k = 0; k < n; k++) copy[k] = g_hist[(first + k) % HIST_N];
  portEXIT_CRITICAL(&g_mux);

  String out;
  out.reserve(64 + n * 22);
  out += "{\"seq\":"; out += seq;
  out += ",\"now\":"; out += millis();
  out += ",\"poll\":"; out += cfg.pollMs;
  out += ",\"t\":[";
  for (uint32_t k = 0; k < n; k++) { if (k) out += ','; out += copy[k].t; }
  out += "],\"g\":[";
  for (uint32_t k = 0; k < n; k++) { if (k) out += ','; out += copy[k].grid; }
  out += "],\"r\":[";
  for (uint32_t k = 0; k < n; k++) { if (k) out += ','; out += copy[k].reported; }
  out += "]}";
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json", out);
}

// GET /api/events -> letzte Ereignisse, neueste zuerst
static void handleEvents() {
  static Event copy[EV_N];
  uint32_t n, seq;
  portENTER_CRITICAL(&g_evMux);
  seq = g_evSeq;
  n = min<uint32_t>(seq, EV_N);
  for (uint32_t k = 0; k < n; k++) copy[k] = g_ev[(seq - 1 - k) % EV_N];
  portEXIT_CRITICAL(&g_evMux);
  JsonDocument d;
  d["now"] = millis();
  JsonArray a = d["events"].to<JsonArray>();
  for (uint32_t k = 0; k < n; k++) {
    JsonObject o = a.add<JsonObject>();
    o["t"] = copy[k].ms;
    o["msg"] = (const char*)copy[k].txt;
  }
  sendJson(d);
}

static void handleScan() {
  JsonDocument d;
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_FAILED) {
    WiFi.scanNetworks(true);
    d["done"] = false;
  } else if (n == WIFI_SCAN_RUNNING) {
    d["done"] = false;
  } else {
    d["done"] = true;
    JsonArray a = d["networks"].to<JsonArray>();
    for (int k = 0; k < n; k++) {
      if (WiFi.SSID(k).isEmpty()) continue;
      JsonObject o = a.add<JsonObject>();
      o["ssid"] = WiFi.SSID(k);
      o["rssi"] = WiFi.RSSI(k);
    }
    WiFi.scanDelete();
  }
  sendJson(d);
}

// ---------------------------------------------------------------------------
// Firmware-Update ueber das Webinterface: POST /update?pw=<OTA_PASSWORD>, multipart mit firmware.bin
// ---------------------------------------------------------------------------
static bool g_updateAuthOk = false;
static String g_updateError;

static void handleUpdateUpload() {
  HTTPUpload& u = web.upload();
  if (u.status == UPLOAD_FILE_START) {
    g_updateError = "";
    g_updateAuthOk = web.arg("pw") == OTA_PASSWORD;
    if (!g_updateAuthOk) { g_updateError = "Passwort falsch"; return; }
    g_otaActive = true;
    logEvent("Web-Update startet");
    Serial.printf("Web-Update: %s\n", u.filename.c_str());
    if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) g_updateError = Update.errorString();
  } else if (!g_updateAuthOk || g_updateError.length()) {
    if (g_updateAuthOk && (u.status == UPLOAD_FILE_ABORTED || u.status == UPLOAD_FILE_END)) Update.abort();
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (Update.write(u.buf, u.currentSize) != u.currentSize) g_updateError = Update.errorString();
  } else if (u.status == UPLOAD_FILE_END) {
    if (!Update.end(true)) g_updateError = Update.errorString();
    else Serial.printf("Web-Update ok: %u Bytes\n", (unsigned)u.totalSize);
  } else if (u.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    g_updateError = "Upload abgebrochen";
  }
  if (u.status == UPLOAD_FILE_ABORTED) g_otaActive = false;
}

static void handleUpdateDone() {
  g_otaActive = false;
  bool ok = g_updateAuthOk && g_updateError.isEmpty() && Update.isFinished();
  if (ok) {
    web.send(200, "text/plain", "OK");
    restartSoon();
  } else {
    web.send(g_updateAuthOk ? 500 : 403, "text/plain", g_updateError.length() ? g_updateError : String("Update fehlgeschlagen"));
  }
}

static void setupWeb() {
  web.on("/", HTTP_GET, [] { web.send_P(200, "text/html", INDEX_HTML); });
  web.on("/api/status", HTTP_GET, handleStatus);
  web.on("/api/config", HTTP_GET, handleConfigGet);
  web.on("/api/scan", HTTP_GET, handleScan);
  web.on("/api/charge", HTTP_POST, handleCharge);
  web.on("/api/history", HTTP_GET, handleHistory);
  web.on("/api/events", HTTP_GET, handleEvents);
  web.on("/api/tune", HTTP_GET, handleTuneGet);
  web.on("/api/tune", HTTP_POST, handleTunePost);
  web.on("/save", HTTP_POST, handleSave);
  web.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  web.on("/restart", HTTP_POST, [] {
    web.send(200, "text/html", "<meta charset=utf-8>Neustart …<script>setTimeout(()=>location='/',8000)</script>");
    restartSoon();
  });
  web.on("/forget", HTTP_POST, [] {
    forgetWifi();
    web.send(200, "text/html", "<meta charset=utf-8>WLAN-Daten gelöscht. Neustart in den Einrichtungsmodus …");
    restartSoon();
  });
  // Captive Portal: alles Unbekannte auf die Startseite umleiten
  web.onNotFound([] {
    web.sendHeader("Location", String("http://") + (apActive ? WiFi.softAPIP().toString() : WiFi.localIP().toString()) + "/");
    web.send(302, "text/plain", "");
  });
  web.begin();
}

// ---------------------------------------------------------------------------
// BOOT-Taste 5 s halten = WLAN-Daten loeschen
// ---------------------------------------------------------------------------
static void checkResetButton() {
#if RESET_BUTTON_PIN >= 0
  static uint32_t pressedSince = 0;
  if (digitalRead(RESET_BUTTON_PIN) == LOW) {
    if (!pressedSince) pressedSince = millis();
    if (millis() - pressedSince > 5000) {
      Serial.println("Taste gehalten: WLAN-Daten geloescht");
      forgetWifi();
      ESP.restart();
    }
  } else {
    pressedSince = 0;
  }
#endif
}

void setup() {
  Serial.begin(115200);
  Serial.println("\nShelly2Solis " FIRMWARE_VERSION " startet");
#if RESET_BUTTON_PIN >= 0
  pinMode(RESET_BUTTON_PIN, INPUT_PULLUP);
#endif
  loadSettings();
#ifdef SEED_WIFI_SSID  // nur fuer Tests: pio run ... mit PLATFORMIO_BUILD_FLAGS='-DSEED_WIFI_SSID=\"x\" -DSEED_WIFI_PASS=\"y\"'
  cfg.ssid = SEED_WIFI_SSID;
  cfg.pass = SEED_WIFI_PASS;
  saveSettings();
#endif

  Serial2.begin(MODBUS_BAUD, SERIAL_8N1, RS485_RX_PIN, RS485_TX_PIN);
#if RS485_DE_PIN >= 0
  Serial2.setPins(RS485_RX_PIN, RS485_TX_PIN, -1, RS485_DE_PIN);  // RTS = DE/RE
  if (!Serial2.setMode(UART_MODE_RS485_HALF_DUPLEX)) Serial.println("RS485-Modus fehlgeschlagen");
#endif

  uint64_t mac = ESP.getEfuseMac();
  char suffix[5];
  snprintf(suffix, sizeof(suffix), "%04X", (uint16_t)(mac >> 32));
  apSsid = String("Shelly2Solis-") + suffix;

  WiFi.persistent(false);
  WiFi.setHostname(HOSTNAME);
  WiFi.setAutoReconnect(false);  // Wiederverbinden steuert wifiManager()
  WiFi.onEvent([](arduino_event_id_t e, arduino_event_info_t info) {
    if (e == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) g_wifiReason = info.wifi_sta_disconnected.reason;
  });
  startAP();  // immer zuerst im AP-Modus, schaltet nach erfolgreicher Verbindung ab
  WiFi.setSleep(false);  // geringe Latenz fuer die HTTP-Abfragen
  if (cfg.ssid.length()) {
    beginSta();
  } else {
    Serial.println("Kein WLAN eingestellt - bitte ueber das Einrichtungs-WLAN konfigurieren");
  }

  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([] { g_otaActive = true; logEvent("OTA-Update startet"); });
  ArduinoOTA.onEnd([] { g_otaActive = false; });
  ArduinoOTA.onError([](ota_error_t e) { g_otaActive = false; Serial.printf("OTA-Fehler %u\n", (unsigned)e); });
  ArduinoOTA.begin();  // startet auch mDNS (shelly2solis.local)
  MDNS.addService("http", "tcp", 80);

  setupWeb();
  logEvent("Start, Firmware " FIRMWARE_VERSION ", Neustart wegen: %s", resetReasonText());

  // Modbus auf Kern 1 mit hoher Prioritaet, Shelly-HTTP auf Kern 0 (neben dem WLAN-Stack)
  xTaskCreatePinnedToCore(modbusTask, "modbus", 4096, nullptr, 5, nullptr, 1);
  xTaskCreatePinnedToCore(shellyTask, "shelly", 8192, nullptr, 2, &g_shellyTaskHandle, 0);
}

void loop() {
  wifiManager();
  if (apActive) dns.processNextRequest();
  ArduinoOTA.handle();
  web.handleClient();
  checkResetButton();
  tuneLoop();

  static uint32_t lastLog = 0;
  if (millis() - lastLog > 10000) {
    lastLog = millis();
    Meter m = snapshot();
    Serial.printf("P=%.0f W  fresh=%d  req=%u ans=%u supp=%u shellyOk=%u err=%u  %s\n",
                  m.power, dataFresh(m), g_requests.load(), g_answered.load(), g_suppressed.load(),
                  g_shellyOk.load(), g_shellyErrors.load(), g_shellyLastError);
  }
  delay(2);
}
