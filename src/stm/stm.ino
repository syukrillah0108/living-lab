// =============================================================
//  STM32 MONITOR v3.3 (TDS, Relay, SD Card, Boot Screen)
//  Sensor: DHT11, BH1750, Soil Moisture x2, TDS Meter
//  Output: OLED SSD1306, Relay x2, Serial JSON, MicroSD CSV
// =============================================================

#include <Wire.h>
#include <BH1750.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>
#include <ArduinoJson.h>
#include <RTClib.h>
#include <EEPROM.h>
#include <SPI.h>
#include <SD.h>

// =============================================================
//  PIN & KONSTANTA
// =============================================================
#define DHTPIN        PA8
#define DHTTYPE       DHT11
#define SD_CS_PIN     PA1 // Pin CS untuk modul MicroSD
#define SOIL1_PIN     PA2
#define SOIL2_PIN     PA3
#define TDS_PIN       PA4
#define RELAY1_PIN    PB0
#define RELAY2_PIN    PB1

#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT 64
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
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
BH1750           lightMeter(BH1750_ADDR);
RTC_DS3231       rtc;
DHT              dht(DHTPIN, DHTTYPE);

// =============================================================
//  STATE & DATA
// =============================================================
struct CalData {
  int s1_dry = 100; int s1_wet = 400;
  int s2_dry = 100; int s2_wet = 400;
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
uint8_t dhtFailCount = 0;
uint8_t bootCursorY = 12; // Posisi Y untuk teks di boot screen

char logFileName[16];

// Timer Variables
unsigned long lastDhtMs    = 0;
unsigned long lastSendMs   = 0;
unsigned long lastPongMs   = 0;
unsigned long lastOledPage = 0;

// =============================================================
//  FUNGSI INISIALISASI, RELAY, BOOT SCREEN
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

// Fungsi pembantu untuk cetak status modul saat booting
void printBootStatus(const char* name, bool ok) {
  if (!oledOK) return;
  display.setCursor(0, bootCursorY);
  display.print(name);
  if (ok) { display.print(F("OK")); } 
  else    { display.print(F("FAIL")); }
  display.display();
  bootCursorY += 10; // Turun ke baris bawahnya
  delay(300); // Efek dramatis loading
}

// =============================================================
//  SETUP
// =============================================================
void setup() {
  Serial.begin(115200);
  Serial.setTimeout(20);
  
  Wire.begin();
  EEPROM.begin();
  loadEEPROM();

  pinMode(RELAY1_PIN, OUTPUT);
  pinMode(RELAY2_PIN, OUTPUT);
  pinMode(SOIL1_PIN, INPUT);
  pinMode(SOIL2_PIN, INPUT);
  applyRelay(RELAY1_PIN, false); 
  applyRelay(RELAY2_PIN, false);
  pinMode(TDS_PIN, INPUT_ANALOG);
  analogReadResolution(10);

  // 1. Inisialisasi OLED Pertama Kali
  oledOK = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (oledOK) {
    display.clearDisplay();
    display.setTextColor(WHITE); display.setTextSize(1);
    display.setCursor(0, 0); 
    display.print(F("--- SYSTEM BOOT ---"));
    display.display();
    delay(500);
  }
  
  // 2. Inisialisasi & Cek RTC
  rtcOK = rtc.begin();
  if (rtcOK && rtc.lostPower()) rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  printBootStatus("RTC   : ", rtcOK);

  // 3. Inisialisasi & Cek MicroSD
  sdOK = SD.begin(SD_CS_PIN);
  printBootStatus("SDCard: ", sdOK);

  // 4. Inisialisasi & Cek Sensor Cahaya
  sensor.luxOK = lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE);
  printBootStatus("BH1750: ", sensor.luxOK);

  // 5. Inisialisasi & Cek DHT11
  dht.begin();
  if (oledOK) {
    display.setCursor(0, bootCursorY);
    display.print(F("DHT11 : WAIT...")); // DHT Butuh 2 detik sebelum bisa dibaca
    display.display();
  }
  
  delay(2000); // Tunggu sensor DHT stabil
  float t = dht.readTemperature();
  sensor.dhtOK = !isnan(t);
  
  if (oledOK) {
    // Hapus tulisan "WAIT..." dengan blok hitam, lalu timpa dengan status aslinya
    display.fillRect(0, bootCursorY, 128, 10, BLACK);
    display.setCursor(0, bootCursorY);
    display.print(F("DHT11 : ")); 
    if (sensor.dhtOK) display.print(F("OK")); else display.print(F("FAIL"));
    display.display();
  }

  // Selesai Booting
  delay(1500);
  if (oledOK) display.clearDisplay();
}

// =============================================================
//  LOOP UTAMA 
// =============================================================
void loop() {
  unsigned long now = millis();
  cekSerialJSON();

  if (now - lastDhtMs >= 2500 || lastDhtMs == 0) {
    lastDhtMs = now;
    bacaDHT();
  }

  bacaSensorCepat();
  kontrolRelay();
  
  linuxOnline = (lastPongMs > 0) && (now - lastPongMs < 5000);
  tampilOLED();
  Serial.println(F("{\"ping\":1}"));
  
  if (now - lastSendMs >= cfg.send_interval_ms || lastSendMs == 0) {
    lastSendMs = now;
    kirimDataSensor();
    logKeSD(); // Simpan ke MicroSD setiap kali data dikirim
  }

  delay(cfg.loop_delay_ms);
}

// =============================================================
//  MODUL: LOGGING MICRO SD
// =============================================================
void logKeSD() {
  if (!sdOK || !rtcOK) return; 

  DateTime now = rtc.now();
  
  // Format nama file: YYYYMMDD.csv 
  snprintf(logFileName, sizeof(logFileName), "%04d%02d%02d.csv", now.year(), now.month(), now.day());

  bool fileSudahAda = SD.exists(logFileName);
  File dataFile = SD.open(logFileName, FILE_WRITE);

  if (dataFile) {
    if (!fileSudahAda) {
      dataFile.println(F("Tanggal,Waktu,Temp(C),Hum(%),Lux,Soil1,Soil2,TDS,Relay1,Relay2"));
    }
    
    dataFile.print(sensor.tanggal); dataFile.print(",");
    dataFile.print(sensor.waktu); dataFile.print(",");
    
    if (sensor.dhtOK) {
      dataFile.print(sensor.temp, 1); dataFile.print(",");
      dataFile.print(sensor.hum, 1); dataFile.print(",");
    } else {
      dataFile.print(",,"); 
    }
    
    dataFile.print(sensor.luxOK ? sensor.lux : -1); dataFile.print(",");
    dataFile.print(sensor.soil1); dataFile.print(",");
    dataFile.print(sensor.soil2); dataFile.print(",");
    dataFile.print(sensor.tds); dataFile.print(",");
    dataFile.print(sensor.r1 ? 1 : 0); dataFile.print(",");
    dataFile.println(sensor.r2 ? 1 : 0);

    dataFile.close();
  }
}

// =============================================================
//  MODUL: SERIAL HANDLER
// =============================================================
void cekSerialJSON() {
  if (!Serial.available()) return;
  String raw = Serial.readStringUntil('\n');
  raw.trim();
  if (raw.length() == 0 || raw[0] != '{') return;

  StaticJsonDocument<384> doc;
  if (deserializeJson(doc, raw)) return;
  if (doc.containsKey("pong")) { lastPongMs = millis(); return; }
  if (doc.containsKey("ping")) { lastPongMs = millis(); Serial.println(F("{\"pong\":1}")); return; }
  
  if (doc.containsKey("setdate") && rtcOK) {
    JsonObject dt = doc["setdate"];
    rtc.adjust(DateTime(dt["y"]|0, dt["m"]|0, dt["d"]|0, dt["h"]|0, dt["i"]|0, dt["s"]|0));
    Serial.println(F("{\"status\":\"date_set\"}"));
    return;
  }

  if (doc.containsKey("cal")) {
    JsonObject c = doc["cal"];
    if (c.containsKey("s1_dry")) cal.s1_dry = c["s1_dry"];
    if (c.containsKey("s1_wet")) cal.s1_wet = c["s1_wet"];
    if (c.containsKey("s2_dry")) cal.s2_dry = c["s2_dry"];
    if (c.containsKey("s2_wet")) cal.s2_wet = c["s2_wet"];
    EEPROM.put(EEPROM_CAL_ADDR, cal);
    Serial.println(F("{\"status\":\"cal_saved\"}"));
  }

  if (doc.containsKey("set")) {
    JsonObject s = doc["set"];
    if (s.containsKey("relay_type")) cfg.relay_type = s["relay_type"];
    if (s.containsKey("loop_delay")) cfg.loop_delay_ms = s["loop_delay"];
    if (s.containsKey("send_interval")) cfg.send_interval_ms = s["send_interval"];
    EEPROM.put(EEPROM_SETTINGS_ADDR, cfg);
    applyRelay(RELAY1_PIN, sensor.r1); applyRelay(RELAY2_PIN, sensor.r2);
    Serial.println(F("{\"status\":\"settings_saved\"}"));
  }

  if (doc.containsKey("get_settings")) {
    char buf[150];
    snprintf(buf, sizeof(buf), "{\"settings\":{\"relay_type\":%d,\"loop_delay\":%lu,\"send_interval\":%lu}}",
      cfg.relay_type, cfg.loop_delay_ms, cfg.send_interval_ms);
    Serial.println(buf);
  }
}

// =============================================================
//  MODUL: SENSOR & LOGIC
// =============================================================
void bacaDHT() {
  delay(10); 
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  if (!isnan(t) && !isnan(h)) {
    sensor.temp = t;
    sensor.hum = h;
    sensor.dhtOK = true;
    dhtFailCount = 0;
  } else {
    dhtFailCount++;
    if (dhtFailCount >= 3) {
      sensor.dhtOK = false;
    }
  }
}

void bacaSensorCepat() {
  if (rtcOK) {
    DateTime now = rtc.now();
    snprintf(sensor.tanggal, sizeof(sensor.tanggal), "%02d/%02d/%04d", now.day(), now.month(), now.year());
    snprintf(sensor.waktu, sizeof(sensor.waktu), "%02d:%02d:%02d", now.hour(), now.minute(), now.second());
  }

  if (sensor.luxOK) {
    float l = lightMeter.readLightLevel();
    if (l >= 0) sensor.lux = l;
  }

  sensor.soil1 = 1023 - analogRead(SOIL1_PIN);
  sensor.soil2 = 1023 - analogRead(SOIL2_PIN);
  sensor.tds = analogRead(TDS_PIN);
}

void kontrolRelay() {
  bool siram1 = (sensor.soil1 > cal.s1_dry && sensor.soil1 < cal.s1_wet);
  bool siram2 = (sensor.soil2 > cal.s2_dry && sensor.soil2 < cal.s2_wet);

  sensor.r1 = siram1;
  sensor.r2 = siram2;
  applyRelay(RELAY1_PIN, sensor.r1);
  applyRelay(RELAY2_PIN, sensor.r2);
}

// =============================================================
//  MODUL: DISPLAY & OUTPUT
// =============================================================
void tampilOLED() {
  if (!oledOK) return;
  if (millis() - lastOledPage > 3000) {
    oledPage = (oledPage + 1) % 3;
    lastOledPage = millis();
  }

  display.clearDisplay(); display.setCursor(0, 0);

  if (oledPage == 0) {
    display.print(sensor.tanggal); display.setCursor(68, 0); display.print(sensor.waktu);
    display.setCursor(0, 12);
    if (sensor.dhtOK) { display.print(F("T:")); display.print(sensor.temp, 1); display.print(F("C H:")); display.print((int)sensor.hum); display.print(F("%")); } 
    else display.print(F("T:-- H:--"));
    display.setCursor(0, 24);
    display.print(F("Lux:")); if (sensor.luxOK) display.print((int)sensor.lux); else display.print(F("---"));
    display.setCursor(68, 24); display.print(F("TDS:")); display.print((int)sensor.tds);
    display.drawLine(0, 34, 127, 34, WHITE);
    display.setCursor(0, 38); display.print(F("S1:")); display.print(sensor.soil1);
    display.setCursor(68, 38); display.print(F("S2:")); display.print(sensor.soil2);
    display.setCursor(0, 50); display.print(F("R1:")); display.print(sensor.r1 ? F("ON ") : F("OFF")); display.setCursor(68, 50); display.print(F("R2:"));
    display.print(sensor.r2 ? F("ON ") : F("OFF"));
  } else if (oledPage == 1) {
    display.print(F("STATUS KONEKSI\n\n")); 
    display.setTextSize(2);
    if (linuxOnline) { display.print(F("ONLINE")); } else { display.print(F("OFFLINE")); }
    display.setTextSize(1);
    display.setCursor(0, 40); display.print(F("Ping: ")); display.print(cfg.loop_delay_ms); display.print(F("ms"));
    display.setCursor(0, 52); display.print(F("Data: ")); display.print(cfg.send_interval_ms / 1000); display.print(F("s"));
  } else {
    display.print(F("SYSTEM SETTINGS\n\n"));
    display.print(F("Relay: "));
    display.print(cfg.relay_type == 1 ? F("HIGH-ACT") : F("LOW-ACT\n"));
    display.setCursor(0, 28); display.print(F("Delay: ")); display.print(cfg.loop_delay_ms); display.print(F("ms"));
    display.setCursor(0, 40); display.print(F("SndIn: ")); display.print(cfg.send_interval_ms); display.print(F("ms"));
  }
  display.display();
}

void kirimDataSensor() {
  StaticJsonDocument<512> doc;
  doc["date"]["tanggal"] = sensor.tanggal; doc["date"]["waktu"] = sensor.waktu;
  if (sensor.dhtOK) { doc["dht"]["temp"] = sensor.temp; doc["dht"]["hum"] = sensor.hum; } 
  else { doc["dht"]["temp"] = nullptr; doc["dht"]["hum"] = nullptr; }
  doc["light"]["lux"] = sensor.luxOK ? sensor.lux : -1;
  doc["tds"]["value"] = sensor.tds;
  doc["soil"]["soil1"] = sensor.soil1; doc["soil"]["soil2"] = sensor.soil2;
  doc["relay"]["relay1"] = sensor.r1; doc["relay"]["relay2"] = sensor.r2;
  
  doc["cal"]["s1_dry"] = cal.s1_dry; doc["cal"]["s1_wet"] = cal.s1_wet;
  doc["cal"]["s2_dry"] = cal.s2_dry; doc["cal"]["s2_wet"] = cal.s2_wet;
  doc["cfg"]["relay_type"] = cfg.relay_type; doc["cfg"]["loop_delay"] = cfg.loop_delay_ms; doc["cfg"]["send_interval"] = cfg.send_interval_ms;
  
  doc["ok"]["rtc"] = rtcOK; 
  doc["ok"]["dht"] = sensor.dhtOK; 
  doc["ok"]["lux"] = sensor.luxOK;
  doc["ok"]["sd"]  = sdOK;         // Tambahan info SD Card di JSON
  doc["ok"]["linux"] = linuxOnline;
  
  serializeJson(doc, Serial); Serial.println();
}