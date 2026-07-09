// =============================================================
//  STM32 MONITOR v3.0
//  Sensor: DHT21, BH1750, Soil Moisture x2
//  Output: OLED SSD1306, Relay x2, Serial JSON
//  RTC   : DS3231 + EEPROM kalibrasi + settings
//
//  Perubahan v3.0:
//  - Fix soil sensor: nilai naik saat basah (invert ADC)
//  - Relay type: HIGH_ACTIVE atau LOW_ACTIVE (simpan EEPROM)
//  - Timing: loop_delay (default 1 detik), send_interval (default 60 detik)
//  - Ping ke Linux setiap loop_delay, balas -> status ONLINE di OLED
//  - OLED kompak: halaman data + halaman status koneksi & settings
// =============================================================

#include <Wire.h>
#include <BH1750.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>
#include <ArduinoJson.h>
#include <RTClib.h>
#include <EEPROM.h>

// =============================================================
//  PIN & KONSTANTA
// =============================================================

#define DHTPIN        PA0
#define DHTTYPE       DHT21
#define SOIL1_PIN     PA2
#define SOIL2_PIN     PA3
#define RELAY1_PIN    PB0
#define RELAY2_PIN    PB1

#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT  64
#define OLED_ADDR     0x3C
#define BH1750_ADDR   0x23

// EEPROM layout
#define EEPROM_MAGIC_ADDR    0      // 4 byte
#define EEPROM_CAL_ADDR      4      // sizeof(CalData)
#define EEPROM_SETTINGS_ADDR 32     // sizeof(Settings)
#define EEPROM_MAGIC_VAL     0xA5B4C3D2UL
#define EEPROM_SET_MAGIC     0xC1D2E3F4UL

// Halaman OLED
#define PAGE_COUNT       3          // 0=sensor, 1=status koneksi, 2=settings
#define PAGE_INTERVAL_MS 3000UL

// =============================================================
//  OBJEK
// =============================================================

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
BH1750           lightMeter(BH1750_ADDR);
RTC_DS3231       rtc;
DHT              dht(DHTPIN, DHTTYPE);

// =============================================================
//  STRUCT
// =============================================================

struct CalData {
  int s1_dry = 3200;
  int s1_wet = 800;
  int s2_dry = 3200;
  int s2_wet = 800;
};

// relay_type: 0 = LOW_ACTIVE (ON saat LOW), 1 = HIGH_ACTIVE (ON saat HIGH)
struct Settings {
  uint32_t magic       = EEPROM_SET_MAGIC;
  uint32_t loop_delay_ms    = 1000UL;   // delay antar loop (ms)
  uint32_t send_interval_ms = 60000UL;  // interval kirim data ke Linux (ms)
  uint8_t  relay_type       = 0;        // 0=LOW_ACTIVE, 1=HIGH_ACTIVE
  uint8_t  _pad[3]          = {0,0,0};
};

// =============================================================
//  STATE
// =============================================================

CalData  cal;
Settings cfg;

struct SensorData {
  float temp  = 0;
  float hum   = 0;
  float lux   = 0;
  int   soil1 = 0;   // sudah diinvert (0=kering, 4095=basah)
  int   soil2 = 0;
  bool  r1    = false;
  bool  r2    = false;
  bool  dhtOK = false;
  bool  luxOK = false;
  char  tanggal[12] = "00/00/0000";
  char  waktu[10]   = "00:00:00";
} sensor;

bool oledOK = false;
bool rtcOK  = false;

// Halaman OLED
uint8_t       oledPage      = 0;
unsigned long lastPageSwitch = 0;

// Timing kirim & ping
unsigned long lastSendMs  = 0;
unsigned long lastPingMs  = 0;

// Status koneksi Linux
bool     linuxOnline       = false;
unsigned long lastPongMs   = 0;
#define  PONG_TIMEOUT_MS   5000UL   // anggap offline jika > 5 detik tanpa pong

// =============================================================
//  EEPROM HELPERS
// =============================================================

void simpanKalibrasi() {
  uint32_t magic = EEPROM_MAGIC_VAL;
  EEPROM.put(EEPROM_MAGIC_ADDR, magic);
  EEPROM.put(EEPROM_CAL_ADDR, cal);
}

void muatKalibrasi() {
  uint32_t magic = 0;
  EEPROM.get(EEPROM_MAGIC_ADDR, magic);
  if (magic == EEPROM_MAGIC_VAL) {
    EEPROM.get(EEPROM_CAL_ADDR, cal);
  } else {
    cal = CalData();
    simpanKalibrasi();
  }
}

void simpanSettings() {
  cfg.magic = EEPROM_SET_MAGIC;
  EEPROM.put(EEPROM_SETTINGS_ADDR, cfg);
}

void muatSettings() {
  Settings tmp;
  EEPROM.get(EEPROM_SETTINGS_ADDR, tmp);
  if (tmp.magic == EEPROM_SET_MAGIC) {
    cfg = tmp;
    // Batas aman
    if (cfg.loop_delay_ms    < 100UL)    cfg.loop_delay_ms    = 100UL;
    if (cfg.loop_delay_ms    > 60000UL)  cfg.loop_delay_ms    = 60000UL;
    if (cfg.send_interval_ms < 1000UL)   cfg.send_interval_ms = 1000UL;
    if (cfg.send_interval_ms > 3600000UL)cfg.send_interval_ms = 3600000UL;
    if (cfg.relay_type > 1)              cfg.relay_type = 0;
  } else {
    cfg = Settings();
    simpanSettings();
  }
}

// =============================================================
//  RELAY HELPER
// =============================================================

// Aktifkan atau nonaktifkan relay sesuai relay_type
// active=true → relay ON
inline void setRelay(uint8_t pin, bool active) {
  if (cfg.relay_type == 1) {
    // HIGH_ACTIVE: ON = HIGH
    digitalWrite(pin, active ? HIGH : LOW);
  } else {
    // LOW_ACTIVE: ON = LOW
    digitalWrite(pin, active ? LOW : HIGH);
  }
}

// Pastikan relay OFF saat boot
inline void relayInit() {
  pinMode(RELAY1_PIN, OUTPUT);
  pinMode(RELAY2_PIN, OUTPUT);
  setRelay(RELAY1_PIN, false);
  setRelay(RELAY2_PIN, false);
}

// =============================================================
//  SERIAL HELPERS
// =============================================================

void sendJSON(const char* key, const char* val) {
  Serial.print(F("{\""));
  Serial.print(key);
  Serial.print(F("\":\""));
  Serial.print(val);
  Serial.println(F("\"}"));
}

void sendStatus(const char* val) { sendJSON("status", val); }
void sendError (const char* val) { sendJSON("error",  val); }
void sendWarn  (const char* val) { sendJSON("warn",   val); }

// Kirim ping ke Linux
void kirimPing() {
  Serial.println(F("{\"ping\":1}"));
}

// =============================================================
//  SETUP
// =============================================================

void setup() {
  Serial.begin(115200);
  delay(300);

  Wire.begin();
  EEPROM.begin();

  muatKalibrasi();
  muatSettings();

  relayInit();

  // OLED
  oledOK = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (!oledOK) sendError("oled_fail");

  // RTC
  rtcOK = rtc.begin();
  if (!rtcOK) {
    sendError("rtc_fail");
  } else if (rtc.lostPower()) {
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
    sendWarn("rtc_lost_power");
  }

  // DHT21
  dht.begin();
  delay(2000);

  // BH1750
  sensor.luxOK = lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE);
  if (!sensor.luxOK) sendError("bh1750_fail");

  // Splash
  if (oledOK) {
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(WHITE);
    display.setCursor(0,  0); display.println(F("STM32 MON v3.0"));
    display.setCursor(0, 12); display.print(F("RTC:")); display.print(rtcOK        ? F("OK ") : F("ERR"));
    display.print(F(" LUX:")); display.println(sensor.luxOK ? F("OK") : F("ERR"));
    display.setCursor(0, 22); display.print(F("Relay:"));
    display.println(cfg.relay_type == 1 ? F("HIGH-ACT") : F("LOW-ACT "));
    display.setCursor(0, 32); display.print(F("Loop:")); display.print(cfg.loop_delay_ms/1000); display.print(F("s"));
    display.print(F(" Send:")); display.print(cfg.send_interval_ms/1000); display.println(F("s"));
    display.display();
    delay(1500);
  }

  sendStatus("boot_ok");

  // Langsung ping pertama
  lastPingMs = millis() - cfg.loop_delay_ms;
  lastSendMs = millis() - cfg.send_interval_ms;
}

// =============================================================
//  LOOP
// =============================================================

void loop() {
  unsigned long now = millis();

  // 1. Cek perintah dari Linux
  cekSerialJSON();

  // 2. Baca sensor
  bacaSensor();

  // 3. Kontrol relay
  kontrolRelay();

  // 4. Update status koneksi Linux
  linuxOnline = ((now - lastPongMs) < PONG_TIMEOUT_MS) && (lastPongMs > 0);

  // 5. Tampil OLED (compact, semua halaman)
  gantHalaman(now);
  tampilOLED();

  // 6. Ping Linux (setiap loop_delay_ms)
  kirimPing();
  lastPingMs = now;

  // 7. Kirim data sensor ke Linux (setiap send_interval_ms)
  if ((now - lastSendMs) >= cfg.send_interval_ms) {
    kirimJSON();
    lastSendMs = now;
  }

  delay(cfg.loop_delay_ms);
}

// =============================================================
//  CEK SERIAL JSON (perintah dari Linux)
// =============================================================

void cekSerialJSON() {
  if (!Serial.available()) return;

  String raw = Serial.readStringUntil('\n');
  raw.trim();
  if (raw.length() == 0) return;

  // Buang karakter non-printable
  String clean = "";
  for (unsigned int i = 0; i < raw.length(); i++) {
    char c = raw[i];
    if (c >= 0x20 && c <= 0x7E) clean += c;
  }
  if (clean.length() == 0) return;

  if (clean[0] != '{') { sendError("not_json"); return; }

  StaticJsonDocument<256> doc;
  DeserializationError err = deserializeJson(doc, clean);
  if (err) { sendError("json_parse_fail"); return; }

  // ── pong (balas ping dari Linux) ──────────────────────────
  if (doc.containsKey("pong")) {
    lastPongMs = millis();
    return;
  }

  // ── setdate ────────────────────────────────────────────────
  if (doc.containsKey("setdate")) {
    if (!rtcOK) { sendError("rtc_not_available"); return; }
    JsonObject dt = doc["setdate"];
    int y = dt["y"] | 0, m = dt["m"] | 0, d = dt["d"] | 0;
    int h = dt["h"] | 0, i = dt["i"] | 0, s = dt["s"] | 0;
    if (y < 2020 || y > 2099 || m < 1 || m > 12 || d < 1 || d > 31) {
      sendError("date_invalid"); return;
    }
    rtc.adjust(DateTime(y, m, d, h, i, s));
    delay(10);
    DateTime now = rtc.now();
    char buf[80];
    snprintf(buf, sizeof(buf),
      "{\"status\":\"date_set\",\"rtc\":\"%02d/%02d/%04d %02d:%02d:%02d\"}",
      now.day(), now.month(), now.year(),
      now.hour(), now.minute(), now.second());
    Serial.println(buf);
    return;
  }

  // ── cal ────────────────────────────────────────────────────
  if (doc.containsKey("cal")) {
    JsonObject c = doc["cal"];
    bool ada = false;
    if (c.containsKey("s1_dry")) { cal.s1_dry = c["s1_dry"]; ada = true; }
    if (c.containsKey("s1_wet")) { cal.s1_wet = c["s1_wet"]; ada = true; }
    if (c.containsKey("s2_dry")) { cal.s2_dry = c["s2_dry"]; ada = true; }
    if (c.containsKey("s2_wet")) { cal.s2_wet = c["s2_wet"]; ada = true; }
    if (ada) {
      simpanKalibrasi();
      char buf[100];
      snprintf(buf, sizeof(buf),
        "{\"status\":\"cal_saved\",\"s1\":[%d,%d],\"s2\":[%d,%d]}",
        cal.s1_dry, cal.s1_wet, cal.s2_dry, cal.s2_wet);
      Serial.println(buf);
    }
    return;
  }

  // ── set (settings device) ──────────────────────────────────
  // {"set":{"relay_type":0}}         0=LOW_ACTIVE, 1=HIGH_ACTIVE
  // {"set":{"loop_delay":1000}}      ms
  // {"set":{"send_interval":60000}}  ms
  if (doc.containsKey("set")) {
    JsonObject s = doc["set"];
    bool changed = false;

    if (s.containsKey("relay_type")) {
      uint8_t rt = s["relay_type"];
      if (rt <= 1) {
        cfg.relay_type = rt;
        changed = true;
        // Terapkan langsung: matikan relay dulu
        setRelay(RELAY1_PIN, false);
        setRelay(RELAY2_PIN, false);
        sensor.r1 = false;
        sensor.r2 = false;
      } else {
        sendError("relay_type_invalid"); return;
      }
    }
    if (s.containsKey("loop_delay")) {
      uint32_t v = s["loop_delay"];
      if (v >= 100UL && v <= 60000UL) { cfg.loop_delay_ms = v; changed = true; }
      else { sendError("loop_delay_out_of_range"); return; }
    }
    if (s.containsKey("send_interval")) {
      uint32_t v = s["send_interval"];
      if (v >= 1000UL && v <= 3600000UL) { cfg.send_interval_ms = v; changed = true; }
      else { sendError("send_interval_out_of_range"); return; }
    }

    if (changed) {
      simpanSettings();
      char buf[150];
      snprintf(buf, sizeof(buf),
        "{\"status\":\"settings_saved\",\"relay_type\":%d,\"loop_delay\":%lu,\"send_interval\":%lu}",
        cfg.relay_type, cfg.loop_delay_ms, cfg.send_interval_ms);
      Serial.println(buf);
    }
    return;
  }

  // ── get_settings ──────────────────────────────────────────
  if (doc.containsKey("get_settings")) {
    char buf[200];
    snprintf(buf, sizeof(buf),
      "{\"settings\":{\"relay_type\":%d,\"loop_delay\":%lu,\"send_interval\":%lu,"
      "\"s1_dry\":%d,\"s1_wet\":%d,\"s2_dry\":%d,\"s2_wet\":%d}}",
      cfg.relay_type, cfg.loop_delay_ms, cfg.send_interval_ms,
      cal.s1_dry, cal.s1_wet, cal.s2_dry, cal.s2_wet);
    Serial.println(buf);
    return;
  }

  // ── ping (dari Linux, STM32 balas pong) ───────────────────
  // Catatan: ping dari Linux artinya Linux masih hidup, catat lastPongMs
  if (doc.containsKey("ping")) {
    lastPongMs = millis();
    sendStatus("pong");
    return;
  }

  sendError("unknown_command");
}

// =============================================================
//  BACA SENSOR
// =============================================================

void bacaSensor() {
  // RTC
  if (rtcOK) {
    DateTime now = rtc.now();
    snprintf(sensor.tanggal, sizeof(sensor.tanggal),
      "%02d/%02d/%04d", now.day(), now.month(), now.year());
    snprintf(sensor.waktu, sizeof(sensor.waktu),
      "%02d:%02d:%02d", now.hour(), now.minute(), now.second());
  }

  // DHT21
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  sensor.dhtOK = (!isnan(t) && !isnan(h));
  if (sensor.dhtOK) { sensor.temp = t; sensor.hum = h; }

  // BH1750
  if (sensor.luxOK) {
    float l = lightMeter.readLightLevel();
    if (l >= 0) sensor.lux = l;
  }

  // Soil — INVERT: ADC tinggi = kering, ADC rendah = basah
  // Setelah invert: nilai tinggi = basah, nilai rendah = kering
  int raw1 = analogRead(SOIL1_PIN);
  int raw2 = analogRead(SOIL2_PIN);
  // ADC 12-bit STM32: range 0-4095. Invert: basah = 4095 - raw
  sensor.soil1 = 4095 - raw1;
  sensor.soil2 = 4095 - raw2;
}

// =============================================================
//  KONTROL RELAY
// =============================================================

void kontrolRelay() {
  if (!sensor.dhtOK) {
    setRelay(RELAY1_PIN, false); sensor.r1 = false;
    setRelay(RELAY2_PIN, false); sensor.r2 = false;
    return;
  }

  // Setelah invert: thr sekarang thr_basah
  // Relay ON jika tanah basah melebihi threshold (s1_wet lebih besar dari s1_dry setelah invert)
  int thr1 = (cal.s1_dry + cal.s1_wet) / 2;
  int thr2 = (cal.s2_dry + cal.s2_wet) / 2;

  // soil1/soil2 sudah diinvert: makin tinggi = makin basah
  sensor.r1 = (sensor.soil1 > thr1);
  sensor.r2 = (sensor.soil2 > thr2);

  setRelay(RELAY1_PIN, sensor.r1);
  setRelay(RELAY2_PIN, sensor.r2);
}

// =============================================================
//  GANTI HALAMAN OLED
// =============================================================

void gantHalaman(unsigned long now) {
  if (now - lastPageSwitch >= PAGE_INTERVAL_MS) {
    oledPage = (oledPage + 1) % PAGE_COUNT;
    lastPageSwitch = now;
  }
}

// =============================================================
//  TAMPIL OLED (compact 128x64)
// =============================================================
//
//  Halaman 0 — DATA SENSOR
//  ┌──────────────────────────────┐
//  │DD/MM/YYYY  HH:MM:SS          │  y=0
//  │T:XX.XC  H:XX%     [ONLINE]  │  y=10
//  │Lux:XXXXX                     │  y=20
//  │────────────────────────────  │  y=29
//  │S1:XXXX  S2:XXXX              │  y=34
//  │R1:ON    R2:OFF               │  y=46
//  └──────────────────────────────┘
//
//  Halaman 1 — STATUS KONEKSI
//  ┌──────────────────────────────┐
//  │  LINUX STATUS                │  y=0
//  │────────────────────────────  │  y=10
//  │  >> ONLINE <<   (atau OFFLINE)│  y=18
//  │  Ping:  1000 ms              │  y=32
//  │  Data:  60 s                 │  y=44
//  └──────────────────────────────┘
//
//  Halaman 2 — SETTINGS
//  ┌──────────────────────────────┐
//  │  SETTINGS                    │  y=0
//  │────────────────────────────  │  y=10
//  │  Relay: LOW-ACT              │  y=18
//  │  Loop:  1000ms               │  y=30
//  │  Send:  60s                  │  y=42
//  └──────────────────────────────┘

void tampilOLED() {
  if (!oledOK) return;

  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(WHITE);

  if (oledPage == 0) {
    // ── Halaman 0: Data Sensor ──────────────────────────────
    // Baris 0: tanggal & waktu (compact)
    display.setCursor(0, 0);
    display.print(sensor.tanggal);
    display.setCursor(70, 0);
    display.print(sensor.waktu);

    // Baris 1: Suhu, Lembab + status online (dot)
    display.setCursor(0, 10);
    if (sensor.dhtOK) {
      display.print(F("T:"));
      display.print(sensor.temp, 1);
      display.print(F("C "));
      display.print(F("H:"));
      display.print((int)sensor.hum);
      display.print(F("%"));
    } else {
      display.print(F("T:-- H:--"));
    }
    // Indikator koneksi di pojok kanan
    display.setCursor(110, 10);
    display.print(linuxOnline ? F("ON") : F("--"));

    // Baris 2: Lux
    display.setCursor(0, 20);
    display.print(F("Lux:"));
    if (sensor.luxOK) display.print((int)sensor.lux);
    else              display.print(F("---"));

    // Garis pemisah
    display.drawLine(0, 29, 127, 29, WHITE);

    // Baris 3: Soil
    display.setCursor(0,  34);
    display.print(F("S1:")); display.print(sensor.soil1);
    display.setCursor(68, 34);
    display.print(F("S2:")); display.print(sensor.soil2);

    // Baris 4: Relay
    display.setCursor(0,  46);
    display.print(F("R1:")); display.print(sensor.r1 ? F("ON ") : F("OFF"));
    display.setCursor(68, 46);
    display.print(F("R2:")); display.print(sensor.r2 ? F("ON ") : F("OFF"));

  } else if (oledPage == 1) {
    // ── Halaman 1: Status Koneksi Linux ────────────────────
    display.setCursor(0, 0);
    display.print(F("LINUX STATUS"));
    display.drawLine(0, 10, 127, 10, WHITE);

    display.setTextSize(2);
    display.setCursor(10, 16);
    if (linuxOnline) {
      display.print(F("ONLINE"));
    } else {
      display.print(F("OFFLINE"));
    }
    display.setTextSize(1);

    display.setCursor(0, 38);
    display.print(F("Ping: "));
    display.print(cfg.loop_delay_ms);
    display.print(F("ms"));

    display.setCursor(0, 50);
    display.print(F("Data: "));
    if (cfg.send_interval_ms >= 1000) {
      display.print(cfg.send_interval_ms / 1000);
      display.print(F("s"));
    } else {
      display.print(cfg.send_interval_ms);
      display.print(F("ms"));
    }

  } else {
    // ── Halaman 2: Settings ─────────────────────────────────
    display.setCursor(0, 0);
    display.print(F("SETTINGS"));
    display.drawLine(0, 10, 127, 10, WHITE);

    display.setCursor(0, 14);
    display.print(F("Relay:"));
    display.print(cfg.relay_type == 1 ? F("HIGH-ACT") : F("LOW-ACT "));

    display.setCursor(0, 26);
    display.print(F("Loop: "));
    display.print(cfg.loop_delay_ms);
    display.print(F("ms"));

    display.setCursor(0, 38);
    display.print(F("Send: "));
    if (cfg.send_interval_ms >= 1000) {
      display.print(cfg.send_interval_ms / 1000);
      display.print(F("s"));
    } else {
      display.print(cfg.send_interval_ms);
      display.print(F("ms"));
    }

    // Halaman indikator (titik-titik)
    display.setCursor(40, 56);
    for (uint8_t i = 0; i < PAGE_COUNT; i++) {
      display.print(i == oledPage ? F("*") : F("."));
      display.print(F(" "));
    }
  }

  display.display();
}

// =============================================================
//  KIRIM JSON KE SERIAL (data sensor, sesuai send_interval)
// =============================================================

void kirimJSON() {
  StaticJsonDocument<600> doc;

  doc["date"]["tanggal"] = sensor.tanggal;
  doc["date"]["waktu"]   = sensor.waktu;

  if (sensor.dhtOK) {
    doc["dht"]["temp"] = sensor.temp;
    doc["dht"]["hum"]  = sensor.hum;
  } else {
    doc["dht"]["temp"] = nullptr;
    doc["dht"]["hum"]  = nullptr;
  }

  doc["light"]["lux"] = sensor.luxOK ? sensor.lux : -1;

  // soil sudah diinvert (tinggi = basah)
  doc["soil"]["soil1"] = sensor.soil1;
  doc["soil"]["soil2"] = sensor.soil2;

  doc["relay"]["relay1"] = sensor.r1;
  doc["relay"]["relay2"] = sensor.r2;

  doc["cal"]["s1_dry"] = cal.s1_dry;
  doc["cal"]["s1_wet"] = cal.s1_wet;
  doc["cal"]["s2_dry"] = cal.s2_dry;
  doc["cal"]["s2_wet"] = cal.s2_wet;

  // Settings aktif
  doc["cfg"]["relay_type"]    = cfg.relay_type;
  doc["cfg"]["loop_delay"]    = cfg.loop_delay_ms;
  doc["cfg"]["send_interval"] = cfg.send_interval_ms;

  doc["ok"]["rtc"]    = rtcOK;
  doc["ok"]["dht"]    = sensor.dhtOK;
  doc["ok"]["lux"]    = sensor.luxOK;
  doc["ok"]["oled"]   = oledOK;
  doc["ok"]["linux"]  = linuxOnline;

  serializeJson(doc, Serial);
  Serial.println();
}
