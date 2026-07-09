// =============================================================
//  STM32 MONITOR v2.0
//  Sensor: DHT21, BH1750, Soil Moisture x2
//  Output: OLED SSD1306, Relay x2, Serial JSON
//  RTC   : DS3231 + EEPROM kalibrasi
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

#define EEPROM_MAGIC_ADDR  0
#define EEPROM_CAL_ADDR    4
#define EEPROM_MAGIC_VAL   0xA5B4C3D2UL

#define PAGE_INTERVAL_MS   3000UL
#define LOOP_DELAY_MS      2000UL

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

// =============================================================
//  STATE
// =============================================================

CalData cal;

struct SensorData {
  float temp  = 0;
  float hum   = 0;
  float lux   = 0;
  int   soil1 = 0;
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

bool          showCalPage    = false;
unsigned long lastPageSwitch = 0;

// =============================================================
//  EEPROM
// =============================================================

void simpanKalibrasi() {
  uint32_t magic = EEPROM_MAGIC_VAL;
  EEPROM.put(EEPROM_MAGIC_ADDR, magic);
  EEPROM.put(EEPROM_CAL_ADDR,   cal);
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

// =============================================================
//  SERIAL HELPER
// =============================================================

void sendJSON(const char* key, const char* val) {
  // {"key":"val"}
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
  Serial.begin(115200);
  delay(300);

  // Relay OFF (active LOW)
  pinMode(RELAY1_PIN, OUTPUT);
  pinMode(RELAY2_PIN, OUTPUT);
  digitalWrite(RELAY1_PIN, HIGH);
  digitalWrite(RELAY2_PIN, HIGH);

  Wire.begin();
  EEPROM.begin();
  muatKalibrasi();

  // OLED
  oledOK = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (!oledOK) sendError("oled_fail");

  // RTC
  rtcOK = rtc.begin();
  if (!rtcOK) {
    sendError("rtc_fail");
  } else if (rtc.lostPower()) {
    // Baterai habis — set ke waktu compile sementara
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
    sendWarn("rtc_lost_power");
  }

  // DHT21 — butuh 2 detik setelah power on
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
    display.setCursor(0, 0);  display.println(F("STM32 MONITOR v2"));
    display.setCursor(0, 12); display.print(F("RTC : ")); display.println(rtcOK       ? F("OK") : F("FAIL"));
    display.setCursor(0, 22); display.print(F("LUX : ")); display.println(sensor.luxOK? F("OK") : F("FAIL"));
    display.setCursor(0, 32); display.println(F("DHT : OK"));
    display.display();
    delay(1500);
  }

  sendStatus("boot_ok");
}

// =============================================================
//  LOOP
// =============================================================

void loop() {
  cekSerialJSON();
  bacaSensor();
  kontrolRelay();
  gantHalaman();
  tampilOLED();
  kirimJSON();
  delay(LOOP_DELAY_MS);
}

// =============================================================
//  CEK SERIAL JSON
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

  // Echo debug — pakai prefix >> bukan JSON agar tidak di-parse
  Serial.print(F(">> rx: "));
  Serial.println(clean);

  if (clean[0] != '{') { sendError("not_json"); return; }

  StaticJsonDocument<256> doc;
  DeserializationError err = deserializeJson(doc, clean);
  if (err) { sendError("json_parse_fail"); return; }

  // ── setdate ────────────────────────────────────────────────
  if (doc.containsKey("setdate")) {
    if (!rtcOK) { sendError("rtc_not_available"); return; }

    JsonObject dt = doc["setdate"];
    int y = dt["y"] | 0;
    int m = dt["m"] | 0;
    int d = dt["d"] | 0;
    int h = dt["h"] | 0;
    int i = dt["i"] | 0;
    int s = dt["s"] | 0;

    if (y < 2020 || y > 2099 || m < 1 || m > 12 || d < 1 || d > 31) {
      sendError("date_invalid");
      return;
    }

    rtc.adjust(DateTime(y, m, d, h, i, s));
    delay(10);

    // Verifikasi: baca balik RTC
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

  // ── ping ───────────────────────────────────────────────────
  if (doc.containsKey("ping")) {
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

  // Soil
  sensor.soil1 = analogRead(SOIL1_PIN);
  sensor.soil2 = analogRead(SOIL2_PIN);
}

// =============================================================
//  KONTROL RELAY
// =============================================================

void kontrolRelay() {
  // Relay nonaktif jika DHT belum siap
  if (!sensor.dhtOK) {
    digitalWrite(RELAY1_PIN, HIGH); sensor.r1 = false;
    digitalWrite(RELAY2_PIN, HIGH); sensor.r2 = false;
    return;
  }

  int thr1 = (cal.s1_dry + cal.s1_wet) / 2;
  int thr2 = (cal.s2_dry + cal.s2_wet) / 2;

  sensor.r1 = (sensor.soil1 > thr1);
  sensor.r2 = (sensor.soil2 > thr2);

  digitalWrite(RELAY1_PIN, sensor.r1 ? LOW : HIGH);
  digitalWrite(RELAY2_PIN, sensor.r2 ? LOW : HIGH);
}

// =============================================================
//  GANTI HALAMAN OLED
// =============================================================

void gantHalaman() {
  if (millis() - lastPageSwitch >= PAGE_INTERVAL_MS) {
    showCalPage    = !showCalPage;
    lastPageSwitch = millis();
  }
}

// =============================================================
//  TAMPIL OLED
// =============================================================

void tampilOLED() {
  if (!oledOK) return;

  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(WHITE);

  // Baris 0: Tanggal & Waktu
  display.setCursor(0,  0); display.print(sensor.tanggal);
  display.setCursor(66, 0); display.print(sensor.waktu);

  // Baris 1: Suhu & Lembab
  display.setCursor(0, 12);
  if (sensor.dhtOK) {
    display.print(F("T:")); display.print(sensor.temp, 1); display.print(F("C"));
    display.setCursor(66, 12);
    display.print(F("H:")); display.print(sensor.hum, 0);  display.print(F("%"));
  } else {
    display.print(F("T:--.- C"));
    display.setCursor(66, 12);
    display.print(F("H:-- %"));
  }

  // Baris 2: Cahaya
  display.setCursor(0, 24);
  display.print(F("Lux:"));
  if (sensor.luxOK) display.print(sensor.lux, 0);
  else              display.print(F("---"));

  // Garis pemisah
  display.drawLine(0, 33, 127, 33, WHITE);

  // Baris 3-4: bergantian
  if (!showCalPage) {
    display.setCursor(0,  36); display.print(F("S1:")); display.print(sensor.soil1);
    display.setCursor(66, 36); display.print(F("S2:")); display.print(sensor.soil2);
    display.setCursor(0,  48); display.print(F("R1:")); display.print(sensor.r1 ? F("ON ") : F("OFF"));
    display.setCursor(66, 48); display.print(F("R2:")); display.print(sensor.r2 ? F("ON ") : F("OFF"));
  } else {
    display.setCursor(0, 36);
    display.print(F("C1:")); display.print(cal.s1_wet); display.print(F("-")); display.print(cal.s1_dry);
    display.setCursor(0, 48);
    display.print(F("C2:")); display.print(cal.s2_wet); display.print(F("-")); display.print(cal.s2_dry);
  }

  display.display();
}

// =============================================================
//  KIRIM JSON KE SERIAL
// =============================================================

void kirimJSON() {
  StaticJsonDocument<512> doc;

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

  doc["soil"]["soil1"] = sensor.soil1;
  doc["soil"]["soil2"] = sensor.soil2;

  doc["relay"]["relay1"] = sensor.r1;
  doc["relay"]["relay2"] = sensor.r2;

  doc["cal"]["s1_dry"] = cal.s1_dry;
  doc["cal"]["s1_wet"] = cal.s1_wet;
  doc["cal"]["s2_dry"] = cal.s2_dry;
  doc["cal"]["s2_wet"] = cal.s2_wet;

  doc["ok"]["rtc"]  = rtcOK;
  doc["ok"]["dht"]  = sensor.dhtOK;
  doc["ok"]["lux"]  = sensor.luxOK;
  doc["ok"]["oled"] = oledOK;

  serializeJson(doc, Serial);
  Serial.println();
}
