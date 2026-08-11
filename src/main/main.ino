#include <Wire.h>
#include <BH1750.h>
#include <U8x8lib.h> // Ganti ke U8x8 agar OLED nyala tanpa memakan RAM 1024 bytes
#include <DHT.h>
#include <RTClib.h>
#include <EEPROM.h>

#define DHTPIN        6
#define DHTTYPE       DHT11
#define SOIL1_PIN     A1
#define SOIL2_PIN     A2
#define TDS_PIN       A6
#define RELAY1_PIN    4
#define RELAY2_PIN    5

#define OLED_ADDR     0x3C
#define BH1750_ADDR   0x23

// EEPROM Config
#define EEPROM_MAGIC_ADDR    0
#define EEPROM_CAL_ADDR      4
#define EEPROM_SETTINGS_ADDR 32
#define EEPROM_MAGIC_VAL     0x4046AABB 
#define EEPROM_SET_MAGIC     0x4046CCDD

// =============================================================
//  OBJEK HARDWARE
// =============================================================
U8X8_SSD1306_128X64_NONAME_HW_I2C display(U8X8_PIN_NONE);
BH1750           lightMeter(BH1750_ADDR);
RTC_DS3231       rtc;
DHT              dht(DHTPIN, DHTTYPE);

// =============================================================
//  STATE & DATA
// =============================================================
struct CalData {
  int s1_dry = 100; int s1_wet = 800;
  int s2_dry = 100; int s2_wet = 800;
} cal;

struct Settings {
  uint32_t magic = EEPROM_SET_MAGIC;
  uint32_t loop_delay_ms = 1000;
  uint32_t send_interval_ms = 60000;
  uint8_t  relay_type = 0; 
  uint8_t  _pad[3] = {0,0,0};
} cfg;

struct SensorData {
  float temp = 0.0, hum = 0.0, lux = 0.0, tds = 0.0;
  int soil1 = 0, soil2 = 0;
  bool r1 = false, r2 = false;
  bool dhtOK = false, luxOK = false;
  char tanggal[16] = "00/00/0000";
  char waktu[16]   = "00:00:00";
} sensor;

bool oledOK = false, rtcOK = false, linuxOnline = false, sdOK = false;
uint8_t oledPage = 0;
uint8_t prevOledPage = 99; 
uint8_t dhtFailCount = 0;
uint8_t bootCursorY = 1;

unsigned long lastDhtMs    = 0;
unsigned long lastSendMs   = 0;
unsigned long lastPongMs   = 0;
unsigned long lastOledPage = 0;

// =============================================================
//  FUNGSI ANTI-FREEZE (I2C PING)
// =============================================================
bool checkI2C(uint8_t addr) {
  Wire.beginTransmission(addr);
  return (Wire.endTransmission() == 0);
}

// =============================================================
//  HELPER: BARE-METAL JSON PARSER
// =============================================================
int getJsonInt(const char* json, const char* key, int defaultVal) {
  char* p = strstr(json, key);
  if (!p) return defaultVal;
  p = strchr(p, ':');
  if (!p) return defaultVal;
  return atoi(p + 1);
}

// =============================================================
//  FUNGSI INISIALISASI
// =============================================================
void loadEEPROM() {
  uint32_t magicCal = 0, magicSet = 0;
  EEPROM.get(EEPROM_MAGIC_ADDR, magicCal);
  if (magicCal == EEPROM_MAGIC_VAL) EEPROM.get(EEPROM_CAL_ADDR, cal);
  else { EEPROM.put(EEPROM_MAGIC_ADDR, EEPROM_MAGIC_VAL); EEPROM.put(EEPROM_CAL_ADDR, cal); }

  EEPROM.get(EEPROM_SETTINGS_ADDR, magicSet);
  if (magicSet == EEPROM_SET_MAGIC) {
    EEPROM.get(EEPROM_SETTINGS_ADDR, cfg);
    if (cfg.loop_delay_ms < 500) cfg.loop_delay_ms = 1000;
    if (cfg.send_interval_ms < 1000) cfg.send_interval_ms = 60000;
    if (cfg.relay_type > 1) cfg.relay_type = 0;
  } else { EEPROM.put(EEPROM_SETTINGS_ADDR, cfg); }
}

void applyRelay(uint8_t pin, bool state) {
  if (cfg.relay_type == 1) digitalWrite(pin, state ? HIGH : LOW);
  else                     digitalWrite(pin, state ? LOW : HIGH);
}

void printBootStatus(const char* name, bool ok) {
  if (!oledOK) return;
  display.setCursor(0, bootCursorY);
  display.print(name);
  display.print(ok ? F("OK") : F("FAIL"));
  bootCursorY++;
  delay(300);
}

// =============================================================
//  SETUP
// =============================================================
void setup() {
  Serial.begin(115200);
  Serial.setTimeout(50); 
  
  Wire.begin();
  
  #if defined(__AVR__)
  Wire.setWireTimeout(3000, true); 
  #endif

  loadEEPROM();

  pinMode(RELAY1_PIN, OUTPUT); pinMode(RELAY2_PIN, OUTPUT);
  applyRelay(RELAY1_PIN, false); applyRelay(RELAY2_PIN, false);
  pinMode(TDS_PIN, INPUT); pinMode(SOIL1_PIN, INPUT); pinMode(SOIL2_PIN, INPUT);

  // 1. Cek & Inisialisasi U8x8 OLED
  if (checkI2C(OLED_ADDR)) {
    display.begin();
    oledOK = true;
    display.setFont(u8x8_font_chroma48medium8_r);
    display.setCursor(0, 0); 
    display.print(F("--- BOOTING ---"));
    delay(500);
  }

  // 2. Cek & Inisialisasi RTC
  if (checkI2C(0x68)) {
    rtcOK = rtc.begin();
    if (rtcOK && rtc.lostPower()) rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  }
  printBootStatus("RTC   : ", rtcOK);

  // 3. Cek & Inisialisasi Sensor Cahaya
  if (checkI2C(BH1750_ADDR)) {
    sensor.luxOK = lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE);
  }
  printBootStatus("BH1750: ", sensor.luxOK);

  // 4. Inisialisasi DHT
  dht.begin();
  if (oledOK) {
    display.setCursor(0, bootCursorY); display.print(F("DHT11 : WAIT"));
  }
  
  delay(2000); 
  float t = dht.readTemperature();
  sensor.dhtOK = !isnan(t);
  
  if (oledOK) {
    display.setCursor(8, bootCursorY); 
    display.print(sensor.dhtOK ? F(": OK  ") : F(": FAIL"));
  }

  delay(1500);
  if (oledOK) display.clear();
}

// =============================================================
//  LOOP UTAMA 
// =============================================================
void loop() {
  unsigned long now = millis();
  cekSerialJSON();

  if (now - lastDhtMs >= 2500 || lastDhtMs == 0) {
    lastDhtMs = now; bacaDHT();
  }

  bacaSensorCepat();
  kontrolRelay();
  
  linuxOnline = (lastPongMs > 0) && (now - lastPongMs < 5000);
  tampilOLED();
  
  Serial.println(F("{\"ping\":1}"));

  if (now - lastSendMs >= cfg.send_interval_ms || lastSendMs == 0) {
    lastSendMs = now;
    kirimDataSensor();
  }

  delay(cfg.loop_delay_ms);
}
// =============================================================
//  MODUL: SERIAL HANDLER
// =============================================================
void cekSerialJSON() {
  // Gunakan while agar bisa membaca beberapa baris pesan sekaligus (misal: pong + setdate)
  while (Serial.available()) {
    char raw[128];
    size_t len = Serial.readBytesUntil('\n', raw, sizeof(raw) - 1);
    raw[len] = '\0'; 
    
    // Gunakan continue, bukan return
    if (len < 5) continue; 

    if (strstr(raw, "\"pong\"")) { lastPongMs = millis(); continue; }
    if (strstr(raw, "\"ping\"")) { lastPongMs = millis(); Serial.println(F("{\"pong\":1}")); continue; }
    
    if (strstr(raw, "\"setdate\"")) {
      // Cek apakah RTC normal
      if (rtcOK) {
        rtc.adjust(DateTime(
          getJsonInt(raw, "\"y\"", 0), getJsonInt(raw, "\"m\"", 0), getJsonInt(raw, "\"d\"", 0),
          getJsonInt(raw, "\"h\"", 0), getJsonInt(raw, "\"i\"", 0), getJsonInt(raw, "\"s\"", 0)
        ));
        Serial.println(F("{\"status\":\"date_set\"}"));
      } else {
        // Berikan respons error ke Terminal Linux jika kabel RTC kendur
        Serial.println(F("{\"status\":\"error\", \"msg\":\"Gagal: Modul RTC Offline (rtcOK=false)\"}"));
      }
      continue;
    }

    if (strstr(raw, "\"cal\"")) {
      cal.s1_dry = getJsonInt(raw, "\"s1_dry\"", cal.s1_dry); 
      cal.s1_wet = getJsonInt(raw, "\"s1_wet\"", cal.s1_wet);
      cal.s2_dry = getJsonInt(raw, "\"s2_dry\"", cal.s2_dry); 
      cal.s2_wet = getJsonInt(raw, "\"s2_wet\"", cal.s2_wet);
      
      EEPROM.put(EEPROM_CAL_ADDR, cal);
      Serial.println(F("{\"status\":\"cal_saved\"}"));
    }

    if (strstr(raw, "\"set\"")) {
      cfg.relay_type = getJsonInt(raw, "\"relay_type\"", cfg.relay_type);
      cfg.loop_delay_ms = getJsonInt(raw, "\"loop_delay\"", cfg.loop_delay_ms);
      cfg.send_interval_ms = getJsonInt(raw, "\"send_interval\"", cfg.send_interval_ms);
      
      EEPROM.put(EEPROM_SETTINGS_ADDR, cfg);
      applyRelay(RELAY1_PIN, sensor.r1); applyRelay(RELAY2_PIN, sensor.r2);
      Serial.println(F("{\"status\":\"settings_saved\"}"));
    }

    if (strstr(raw, "\"get_settings\"")) {
      Serial.print(F("{\"settings\":{\"relay_type\":")); Serial.print(cfg.relay_type);
      Serial.print(F(",\"loop_delay\":")); Serial.print(cfg.loop_delay_ms);
      Serial.print(F(",\"send_interval\":")); Serial.print(cfg.send_interval_ms); Serial.println(F("}}"));
    }
  }
}

// =============================================================
//  MODUL: SENSOR & LOGIC
// =============================================================
void bacaDHT() {
  float t = dht.readTemperature(); float h = dht.readHumidity();
  if (!isnan(t) && !isnan(h)) { sensor.temp = t; sensor.hum = h; sensor.dhtOK = true; dhtFailCount = 0; } 
  else if (++dhtFailCount >= 3) sensor.dhtOK = false;
}

void bacaSensorCepat() {
  if (rtcOK) {
    DateTime now = rtc.now();
    sprintf(sensor.tanggal, "%02d/%02d/%04d", now.day(), now.month(), now.year());
    sprintf(sensor.waktu, "%02d:%02d:%02d", now.hour(), now.minute(), now.second());
  }

  if (sensor.luxOK) {
    float l = lightMeter.readLightLevel(); if (l >= 0) sensor.lux = l;
  }

  sensor.soil1 = 1024 - analogRead(SOIL1_PIN);
  sensor.soil2 = 1024 - analogRead(SOIL2_PIN);
  sensor.tds = analogRead(TDS_PIN);
}

void kontrolRelay() {
  // Relay menyala JIKA nilai >= dry (100) DAN nilai <= wet (800)
  // Kalau nilai 99 (ke bawah) atau 801 (ke atas), relay otomatis mati (false)
  sensor.r1 = (sensor.soil1 >= cal.s1_dry && sensor.soil1 <= cal.s1_wet);
  sensor.r2 = (sensor.soil2 >= cal.s2_dry && sensor.soil2 <= cal.s2_wet);

  applyRelay(RELAY1_PIN, sensor.r1);
  applyRelay(RELAY2_PIN, sensor.r2);
}

// =============================================================
//  MODUL: DISPLAY & OUTPUT (U8x8 GRID)
// =============================================================
void tampilOLED() {
  if (!oledOK) return;

  if (millis() - lastOledPage > 3000) {
    oledPage = (oledPage + 1) % 3;
    lastOledPage = millis();
  }

  // Hanya bersihkan layar saat ganti halaman
  if (oledPage != prevOledPage) {
    display.clear();
    prevOledPage = oledPage;
  }

  if (oledPage == 0) {
    display.setCursor(0, 0); display.print(sensor.tanggal); display.print(F(" ")); 
    display.setCursor(0, 1); display.print(sensor.waktu);
    
    display.setCursor(0, 3);
    if (sensor.dhtOK) { display.print(F("T:")); display.print(sensor.temp, 1); display.print(F("C H:")); display.print((int)sensor.hum); display.print(F("% ")); } 
    else display.print(F("T:-- H:--       "));

    display.setCursor(0, 5);
    display.print(F("L:")); if (sensor.luxOK) display.print((int)sensor.lux); else display.print(F("---"));
    display.print(F(" TDS:")); display.print((int)sensor.tds); display.print(F("   "));
    
    display.setCursor(0, 6); 
    display.print(F("S1:")); display.print(sensor.soil1); display.print(F(" S2:")); display.print(sensor.soil2); display.print(F("   "));
    
    display.setCursor(0, 7); 
    display.print(F("R1:")); display.print(sensor.r1 ? F("ON ") : F("OFF")); 
    display.print(F(" R2:")); display.print(sensor.r2 ? F("ON ") : F("OFF"));
  } 
  else if (oledPage == 1) {
    display.setCursor(0, 0); display.print(F("STATUS KONEKSI")); 
    display.setCursor(0, 2); 
    if (linuxOnline) { display.print(F("--- ONLINE ---")); } else { display.print(F("-- OFFLINE -- ")); }
    display.setCursor(0, 4); display.print(F("Ping: ")); display.print(cfg.loop_delay_ms); display.print(F("ms  "));
    display.setCursor(0, 5); display.print(F("Data: ")); display.print(cfg.send_interval_ms / 1000); display.print(F("s  "));
  } 
  else {
    display.setCursor(0, 0); display.print(F("SYSTEM SETTINGS"));
    display.setCursor(0, 2); display.print(F("Relay: "));
    display.print(cfg.relay_type == 1 ? F("HIGH-ACT") : F("LOW-ACT "));
    display.setCursor(0, 4); display.print(F("Delay: ")); display.print(cfg.loop_delay_ms); display.print(F("ms  "));
    display.setCursor(0, 5); display.print(F("SndIn: ")); display.print(cfg.send_interval_ms); display.print(F("ms  "));
  }
}

void kirimDataSensor() {
  Serial.print(F("{\"date\":{\"tanggal\":\"")); Serial.print(sensor.tanggal);
  Serial.print(F("\",\"waktu\":\"")); Serial.print(sensor.waktu);
  
  Serial.print(F("\"},\"dht\":{\"temp\":"));
  if (sensor.dhtOK) Serial.print(sensor.temp, 1); else Serial.print(F("null"));
  Serial.print(F(",\"hum\":"));
  if (sensor.dhtOK) Serial.print(sensor.hum, 1); else Serial.print(F("null"));
  
  Serial.print(F("},\"light\":{\"lux\":")); Serial.print(sensor.luxOK ? sensor.lux : -1.0);
  Serial.print(F("},\"tds\":{\"value\":")); Serial.print(sensor.tds);
  Serial.print(F("},\"soil\":{\"soil1\":")); Serial.print(sensor.soil1);
  Serial.print(F(",\"soil2\":")); Serial.print(sensor.soil2);
  Serial.print(F("},\"relay\":{\"relay1\":")); Serial.print(sensor.r1 ? F("true") : F("false"));
  Serial.print(F(",\"relay2\":")); Serial.print(sensor.r2 ? F("true") : F("false"));
  
  Serial.print(F("},\"cal\":{\"s1_dry\":")); Serial.print(cal.s1_dry);
  Serial.print(F(",\"s1_wet\":")); Serial.print(cal.s1_wet);
  Serial.print(F(",\"s2_dry\":")); Serial.print(cal.s2_dry);
  Serial.print(F(",\"s2_wet\":")); Serial.print(cal.s2_wet);
  
  Serial.print(F("},\"cfg\":{\"relay_type\":")); Serial.print(cfg.relay_type);
  Serial.print(F(",\"loop_delay\":")); Serial.print(cfg.loop_delay_ms);
  Serial.print(F(",\"send_interval\":")); Serial.print(cfg.send_interval_ms);
  
  Serial.print(F("},\"ok\":{\"rtc\":")); Serial.print(rtcOK ? F("true") : F("false"));
  Serial.print(F(",\"dht\":")); Serial.print(sensor.dhtOK ? F("true") : F("false"));
  Serial.print(F(",\"lux\":")); Serial.print(sensor.luxOK ? F("true") : F("false"));
  Serial.print(F(",\"sd\":false")); 
  Serial.print(F(",\"linux\":")); Serial.print(linuxOnline ? F("true") : F("false"));
  
  Serial.println(F("}}"));
}
//./monitoring_app --db-host=localhost --db-user=admin-lab --db-pass=lab-admin --db-name=stm32_monitor --mqtt-host=localhost --mqtt-user=user1 --mqtt-pass=1234