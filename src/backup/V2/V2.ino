// =============================================================
//  STM32 MONITOR v3.1
//  Sensor: DHT21, BH1750, Soil Moisture x2
//  Output: OLED SSD1306, Relay x2, Serial JSON
//  RTC   : DS3231 + EEPROM kalibrasi + settings
//
//  Fix v3.1:
//  - Serial baca pakai char-by-char dengan timeout manual (no blocking)
//  - Hapus String dynamic → pakai char buffer static
//  - Fix setup() lastSendMs underflow saat millis() masih kecil
//  - Naikkan JsonDocument size
//  - DHT dibaca dengan retry 3x, delay antar retry
//  - Wire.setClock sebelum begin untuk stabilitas I2C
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
#define EEPROM_MAGIC_ADDR    0
#define EEPROM_CAL_ADDR      4
#define EEPROM_SETTINGS_ADDR 32
#define EEPROM_MAGIC_VAL     0xA5B4C3D2UL
#define EEPROM_SET_MAGIC     0xC1D2E3F4UL

// Halaman OLED
#define PAGE_COUNT       3
#define PAGE_INTERVAL_MS 3000UL

// Buffer serial — cukup untuk 1 baris JSON
#define SERIAL_BUF_SIZE  220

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
  int s1_dry;
  int s1_wet;
  int s2_dry;
  int s2_wet;
};

// relay_type: 0=LOW_ACTIVE (ON saat LOW), 1=HIGH_ACTIVE (ON saat HIGH)
struct Settings {
  uint32_t magic;
  uint32_t loop_delay_ms;
  uint32_t send_interval_ms;
  uint8_t  relay_type;
  uint8_t  _pad[3];
};

// =============================================================
//  STATE GLOBAL
// =============================================================

CalData  cal;
Settings cfg;

struct SensorData {
  float         temp;
  float         hum;
  float         lux;
  int           soil1;  // sudah diinvert (tinggi = basah)
  int           soil2;
  bool          r1;
  bool          r2;
  bool          dhtOK;
  bool          luxOK;
  char          tanggal[12];
  char          waktu[10];
} sensor;

bool oledOK = false;
bool rtcOK  = false;

// Halaman OLED
uint8_t       oledPage      = 0;
unsigned long lastPageSwitch = 0;

// Timing
unsigned long lastSendMs  = 0;
bool          firstSend   = true;  // flag: langsung kirim di loop pertama

// Status koneksi Linux
bool          linuxOnline  = false;
unsigned long lastPongMs   = 0;
#define       PONG_TIMEOUT_MS  5000UL

// Buffer serial (non-blocking, char-by-char)
static char   serialBuf[SERIAL_BUF_SIZE];
static uint8_t serialLen = 0;

// =============================================================
//  INIT STATE (panggil di setup untuk inisialisasi semua field)
// =============================================================

void initState() {
  // CalData default
  cal.s1_dry = 3200;
  cal.s1_wet = 800;
  cal.s2_dry = 3200;
  cal.s2_wet = 800;

  // Settings default
  cfg.magic            = EEPROM_SET_MAGIC;
  cfg.loop_delay_ms    = 1000UL;
  cfg.send_interval_ms = 60000UL;
  cfg.relay_type       = 0;
  cfg._pad[0] = cfg._pad[1] = cfg._pad[2] = 0;

  // SensorData default
  sensor.temp   = 0;
  sensor.hum    = 0;
  sensor.lux    = 0;
  sensor.soil1  = 0;
  sensor.soil2  = 0;
  sensor.r1     = false;
  sensor.r2     = false;
  sensor.dhtOK  = false;
  sensor.luxOK  = false;
  memcpy(sensor.tanggal, "00/00/0000\0", 11);
  memcpy(sensor.waktu,   "00:00:00\0",   9);
}

// =============================================================
//  EEPROM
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
    // Sanitasi batas aman
    if (cfg.loop_delay_ms    < 500UL)      cfg.loop_delay_ms    = 500UL;
    if (cfg.loop_delay_ms    > 60000UL)    cfg.loop_delay_ms    = 60000UL;
    if (cfg.send_interval_ms < 5000UL)     cfg.send_interval_ms = 5000UL;
    if (cfg.send_interval_ms > 3600000UL)  cfg.send_interval_ms = 3600000UL;
    if (cfg.relay_type > 1)                cfg.relay_type = 0;
  } else {
    simpanSettings();
  }
}

// =============================================================
//  RELAY HELPER
// =============================================================

inline void setRelay(uint8_t pin, bool active) {
  if (cfg.relay_type == 1) {
    digitalWrite(pin, active ? HIGH : LOW);
  } else {
    digitalWrite(pin, active ? LOW : HIGH);
  }
}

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

// =============================================================
//  SETUP
// =============================================================

void setup() {
  initState();

  Serial.begin(115200);
  delay(500);  // beri waktu Serial stabil

  // I2C — kurangi clock agar lebih stabil dengan semua device
  Wire.begin();
  Wire.setClock(100000);  // 100 kHz, lebih stabil dari 400 kHz default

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

  // DHT21 — wajib tunggu 2 detik setelah power on sebelum baca pertama
  dht.begin();
  delay(2000);

  // BH1750
  sensor.luxOK = lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE);
  if (!sensor.luxOK) sendError("bh1750_fail");

  // Splash screen
  if (oledOK) {
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(WHITE);
    display.setCursor(0,  0); display.println(F("STM32 MON v3.1"));
    display.setCursor(0, 12);
    display.print(F("RTC:"));  display.print(rtcOK        ? F("OK ") : F("ERR"));
    display.print(F(" LUX:")); display.println(sensor.luxOK ? F("OK") : F("ERR"));
    display.setCursor(0, 22);
    display.print(F("Relay:"));
    display.println(cfg.relay_type == 1 ? F("HIGH-ACT") : F("LOW-ACT "));
    display.setCursor(0, 32);
    display.print(F("Loop:"));  display.print(cfg.loop_delay_ms / 1000);  display.print(F("s"));
    display.print(F(" Snd:"));  display.print(cfg.send_interval_ms / 1000); display.println(F("s"));
    display.display();
    delay(1500);
  }

  sendStatus("boot_ok");

  // Inisialisasi timer — firstSend=true agar langsung kirim di loop pertama
  lastSendMs  = 0;
  firstSend   = true;
  lastPongMs  = 0;
  serialLen   = 0;
}

// =============================================================
//  LOOP
// =============================================================

void loop() {
  unsigned long now = millis();

  // 1. Baca serial non-blocking (kumpulkan karakter, proses saat '\n')
  bacaSerial();

  // 2. Baca semua sensor
  bacaSensor();

  // 3. Kontrol relay berdasarkan pembacaan sensor
  kontrolRelay();

  // 4. Update status koneksi Linux
  linuxOnline = (lastPongMs > 0) && ((now - lastPongMs) < PONG_TIMEOUT_MS);

  // 5. Tampil OLED
  gantHalaman(now);
  tampilOLED();

  // 6. Ping ke Linux
  Serial.println(F("{\"ping\":1}"));

  // 7. Kirim data sensor (firstSend atau sudah lewat interval)
  if (firstSend || ((now - lastSendMs) >= cfg.send_interval_ms)) {
    kirimJSON();
    lastSendMs = now;
    firstSend  = false;
  }

  delay(cfg.loop_delay_ms);
}

// =============================================================
//  BACA SERIAL (non-blocking, char-by-char)
//  Kumpulkan karakter ke buffer sampai ketemu '\n',
//  baru proses. Tidak ada blocking, tidak pakai String.
// =============================================================

void bacaSerial() {
  while (Serial.available() > 0) {
    char c = (char)Serial.read();

    if (c == '\n' || c == '\r') {
      // Baris selesai → proses jika ada isi
      if (serialLen > 0) {
        serialBuf[serialLen] = '\0';
        prosesPerintah(serialBuf, serialLen);
        serialLen = 0;
      }
      continue;
    }

    // Hanya simpan karakter printable
    if (c >= 0x20 && c <= 0x7E) {
      if (serialLen < SERIAL_BUF_SIZE - 1) {
        serialBuf[serialLen++] = c;
      } else {
        // Buffer penuh tanpa newline → sampah, buang
        serialLen = 0;
        sendError("serial_overflow");
      }
    }
  }
}

// =============================================================
//  PROSES PERINTAH SERIAL
// =============================================================

void prosesPerintah(const char* buf, uint8_t len) {
  if (len == 0) return;
  if (buf[0] != '{') { sendError("not_json"); return; }

  // Gunakan JsonDocument yang cukup besar
  StaticJsonDocument<384> doc;
  DeserializationError err = deserializeJson(doc, buf, len);
  if (err) { sendError("json_parse_fail"); return; }

  // ── pong dari Linux → tandai online ───────────────────────
  if (doc.containsKey("pong")) {
    lastPongMs = millis();
    return;
  }

  // ── ping dari Linux → balas pong ──────────────────────────
  if (doc.containsKey("ping")) {
    lastPongMs = millis();  // Linux kirim ping = Linux online
    sendStatus("pong");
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
    char buf2[80];
    snprintf(buf2, sizeof(buf2),
      "{\"status\":\"date_set\",\"rtc\":\"%02d/%02d/%04d %02d:%02d:%02d\"}",
      now.day(), now.month(), now.year(),
      now.hour(), now.minute(), now.second());
    Serial.println(buf2);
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
      char buf2[100];
      snprintf(buf2, sizeof(buf2),
        "{\"status\":\"cal_saved\",\"s1\":[%d,%d],\"s2\":[%d,%d]}",
        cal.s1_dry, cal.s1_wet, cal.s2_dry, cal.s2_wet);
      Serial.println(buf2);
    }
    return;
  }

  // ── set (ubah settings, simpan EEPROM) ─────────────────────
  if (doc.containsKey("set")) {
    JsonObject s = doc["set"];
    bool changed = false;

    if (s.containsKey("relay_type")) {
      int rt = s["relay_type"] | -1;
      if (rt == 0 || rt == 1) {
        cfg.relay_type = (uint8_t)rt;
        changed = true;
        setRelay(RELAY1_PIN, false);
        setRelay(RELAY2_PIN, false);
        sensor.r1 = false;
        sensor.r2 = false;
      } else { sendError("relay_type_invalid"); return; }
    }

    if (s.containsKey("loop_delay")) {
      long v = s["loop_delay"] | 0L;
      if (v >= 500L && v <= 60000L) {
        cfg.loop_delay_ms = (uint32_t)v; changed = true;
      } else { sendError("loop_delay_out_of_range"); return; }
    }

    if (s.containsKey("send_interval")) {
      long v = s["send_interval"] | 0L;
      if (v >= 5000L && v <= 3600000L) {
        cfg.send_interval_ms = (uint32_t)v; changed = true;
      } else { sendError("send_interval_out_of_range"); return; }
    }

    if (changed) {
      simpanSettings();
      char buf2[160];
      snprintf(buf2, sizeof(buf2),
        "{\"status\":\"settings_saved\",\"relay_type\":%d,"
        "\"loop_delay\":%lu,\"send_interval\":%lu}",
        (int)cfg.relay_type, cfg.loop_delay_ms, cfg.send_interval_ms);
      Serial.println(buf2);
    }
    return;
  }

  // ── get_settings ──────────────────────────────────────────
  if (doc.containsKey("get_settings")) {
    char buf2[210];
    snprintf(buf2, sizeof(buf2),
      "{\"settings\":{\"relay_type\":%d,\"loop_delay\":%lu,"
      "\"send_interval\":%lu,\"s1_dry\":%d,\"s1_wet\":%d,"
      "\"s2_dry\":%d,\"s2_wet\":%d}}",
      (int)cfg.relay_type, cfg.loop_delay_ms, cfg.send_interval_ms,
      cal.s1_dry, cal.s1_wet, cal.s2_dry, cal.s2_wet);
    Serial.println(buf2);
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

  // DHT21 — coba sampai 3x jika gagal, jeda 200ms antar retry
  // (DHT21 kadang butuh beberapa milidetik untuk siap setelah sebelumnya dibaca)
  float t = NAN, h = NAN;
  for (uint8_t attempt = 0; attempt < 3 && (isnan(t) || isnan(h)); attempt++) {
    if (attempt > 0) delay(200);
    t = dht.readTemperature();
    h = dht.readHumidity();
  }
  sensor.dhtOK = (!isnan(t) && !isnan(h));
  if (sensor.dhtOK) { sensor.temp = t; sensor.hum = h; }

  // BH1750
  if (sensor.luxOK) {
    float l = lightMeter.readLightLevel();
    if (l >= 0) sensor.lux = l;
  }

  // Soil — invert: ADC tinggi saat kering, rendah saat basah
  // Setelah invert: nilai tinggi = basah
  int raw1 = analogRead(SOIL1_PIN);
  int raw2 = analogRead(SOIL2_PIN);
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

  // Threshold tengah antara kering dan basah (setelah invert)
  int thr1 = (cal.s1_dry + cal.s1_wet) / 2;
  int thr2 = (cal.s2_dry + cal.s2_wet) / 2;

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
//
//  Hal.0 DATA SENSOR
//  ┌────────────────────────────────┐
//  │DD/MM/YYYY  HH:MM:SS           │ y=0
//  │T:XX.XC H:XX%           [ON]  │ y=10
//  │Lux: XXXXX                     │ y=20
//  │────────────────────────────── │ y=29
//  │S1:XXXX   S2:XXXX              │ y=34
//  │R1:ON     R2:OFF               │ y=46
//  └────────────────────────────────┘
//
//  Hal.1 LINUX STATUS
//  ┌────────────────────────────────┐
//  │LINUX STATUS                   │ y=0
//  │────────────────────────────── │ y=10
//  │   ONLINE  / OFFLINE           │ y=16 (size 2)
//  │Ping: 1000ms                   │ y=38
//  │Data: 60s                      │ y=50
//  └────────────────────────────────┘
//
//  Hal.2 SETTINGS
//  ┌────────────────────────────────┐
//  │SETTINGS                       │ y=0
//  │────────────────────────────── │ y=10
//  │Relay: LOW-ACT                 │ y=14
//  │Loop:  1000ms                  │ y=26
//  │Send:  60s                     │ y=38
//  │             * . .             │ y=56
//  └────────────────────────────────┘
// =============================================================

void tampilOLED() {
  if (!oledOK) return;

  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(WHITE);

  if (oledPage == 0) {
    // ── Halaman 0: Data Sensor ──────────────────────────────
    display.setCursor(0, 0);
    display.print(sensor.tanggal);
    display.setCursor(70, 0);
    display.print(sensor.waktu);

    display.setCursor(0, 10);
    if (sensor.dhtOK) {
      display.print(F("T:"));
      display.print(sensor.temp, 1);
      display.print(F("C H:"));
      display.print((int)sensor.hum);
      display.print(F("%"));
    } else {
      display.print(F("T:-- H:--"));
    }
    display.setCursor(108, 10);
    display.print(linuxOnline ? F("ON") : F("--"));

    display.setCursor(0, 20);
    display.print(F("Lux:"));
    if (sensor.luxOK) display.print((int)sensor.lux);
    else              display.print(F("---"));

    display.drawLine(0, 29, 127, 29, WHITE);

    display.setCursor(0,  34);
    display.print(F("S1:")); display.print(sensor.soil1);
    display.setCursor(68, 34);
    display.print(F("S2:")); display.print(sensor.soil2);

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
    display.setCursor(linuxOnline ? 16 : 4, 16);
    display.print(linuxOnline ? F("ONLINE") : F("OFFLINE"));
    display.setTextSize(1);

    display.setCursor(0, 38);
    display.print(F("Ping: "));
    display.print(cfg.loop_delay_ms);
    display.print(F("ms"));

    display.setCursor(0, 50);
    display.print(F("Data: "));
    display.print(cfg.send_interval_ms / 1000);
    display.print(F("s"));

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
    display.print(cfg.send_interval_ms / 1000);
    display.print(F("s"));

    // Indikator halaman
    display.setCursor(44, 56);
    for (uint8_t i = 0; i < PAGE_COUNT; i++) {
      display.print(i == oledPage ? F("* ") : F(". "));
    }
  }

  display.display();
}

// =============================================================
//  KIRIM JSON SENSOR KE LINUX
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

  doc["light"]["lux"] = sensor.luxOK ? sensor.lux : (float)-1;

  doc["soil"]["soil1"] = sensor.soil1;
  doc["soil"]["soil2"] = sensor.soil2;

  doc["relay"]["relay1"] = sensor.r1;
  doc["relay"]["relay2"] = sensor.r2;

  doc["cal"]["s1_dry"] = cal.s1_dry;
  doc["cal"]["s1_wet"] = cal.s1_wet;
  doc["cal"]["s2_dry"] = cal.s2_dry;
  doc["cal"]["s2_wet"] = cal.s2_wet;

  doc["cfg"]["relay_type"]    = (int)cfg.relay_type;
  doc["cfg"]["loop_delay"]    = cfg.loop_delay_ms;
  doc["cfg"]["send_interval"] = cfg.send_interval_ms;

  doc["ok"]["rtc"]   = rtcOK;
  doc["ok"]["dht"]   = sensor.dhtOK;
  doc["ok"]["lux"]   = sensor.luxOK;
  doc["ok"]["oled"]  = oledOK;
  doc["ok"]["linux"] = linuxOnline;

  serializeJson(doc, Serial);
  Serial.println();
}
