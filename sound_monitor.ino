// Smart Sound Monitoring for Ceremonial Events: Authority Alert System
// ESP32 sensing node. Libraries: RTClib, TinyGPSPlus, Adafruit GFX, Adafruit SSD1306
#include <Wire.h>
#include <RTClib.h>
#include <TinyGPSPlus.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <driver/i2s.h>
#include <math.h>

// ---------- Clock setting ----------
// 0 = normal use. The RTC keeps its own time, and gateway.py sets it from the laptop
//     every time it starts (SETTIME command over USB serial).
// 1 = force the RTC to this PC's compile time on every boot (only for a quick manual set).
#define SET_RTC_NOW 0

// ---------- Pins ----------
#define I2S_WS   25
#define I2S_SCK  26
#define I2S_SD   33
#define LED_R    18
#define LED_G    19
#define LED_B    23
#define BUZZER   27

// ---------- Settings ----------
// Zone: 0 = Industrial, 1 = Commercial, 2 = Residential, 3 = Silence zone
const int   ZONE = 2;
const float LIMIT_DAY[4]   = {75, 65, 55, 50};   // 6am-10pm, dB(A)
const float LIMIT_NIGHT[4] = {70, 55, 45, 40};   // 10pm-6am, dB(A)
const float CAL_OFFSET = -45.0;    // calibration offset in dB (tune against a reference meter or phone app)
const int   VIOLATION_WINDOWS = 5; // consecutive 1-second windows above limit before alert
const float WARN_MARGIN = 5.0;     // yellow when within this many dB of the limit

RTC_DS3231 rtc;
TinyGPSPlus gps;
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
int violationCount = 0;

void feedGps() {
  while (Serial2.available()) gps.encode(Serial2.read());
}

// Laptop sends: SETTIME,YYYY-MM-DD HH:MM:SS
void checkTimeSync() {
  while (Serial.available()) {
    String line = Serial.readStringUntil('\n');
    line.trim();
    if (line.startsWith("SETTIME,") && line.length() >= 27) {
      int Y = line.substring(8, 12).toInt();
      int M = line.substring(13, 15).toInt();
      int D = line.substring(16, 18).toInt();
      int h = line.substring(19, 21).toInt();
      int m = line.substring(22, 24).toInt();
      int s = line.substring(25, 27).toInt();
      if (Y >= 2024 && M >= 1 && M <= 12 && D >= 1 && D <= 31 && h < 24 && m < 60 && s < 60) {
        rtc.adjust(DateTime(Y, M, D, h, m, s));
        Serial.println("INFO,RTC set from laptop");
      } else {
        Serial.println("INFO,SETTIME ignored (bad values)");
      }
    }
  }
}

void i2sInit() {
  i2s_config_t cfg = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate = 16000,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
    .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,   // INMP441 L/R pin on GND = left
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 4,
    .dma_buf_len = 256,
  };
  i2s_pin_config_t pins = {
    .bck_io_num = I2S_SCK,
    .ws_io_num = I2S_WS,
    .data_out_num = I2S_PIN_NO_CHANGE,
    .data_in_num = I2S_SD
  };
  i2s_driver_install(I2S_NUM_0, &cfg, 0, NULL);
  i2s_set_pin(I2S_NUM_0, &pins);
}

// Returns the 1-second level in dB (approx., unweighted, calibrated by CAL_OFFSET)
float readDb() {
  static int32_t buf[256];
  static double prevX = 0, prevY = 0;
  double sumSq = 0;
  long n = 0;
  unsigned long t0 = millis();
  while (millis() - t0 < 1000) {
    size_t bytesRead = 0;
    i2s_read(I2S_NUM_0, buf, sizeof(buf), &bytesRead, portMAX_DELAY);
    int cnt = bytesRead / 4;
    for (int i = 0; i < cnt; i++) {
      double x = (double)(buf[i] >> 8);       // 24-bit sample
      double y = x - prevX + 0.995 * prevY;   // high-pass: removes DC offset and slow drift
      prevX = x;
      prevY = y;
      sumSq += y * y;
      n++;
    }
    feedGps();
  }
  if (n == 0) return 0;
  double rms = sqrt(sumSq / n);
  if (rms < 1) rms = 1;
  return 20.0 * log10(rms / 8388608.0) + 120.0 + CAL_OFFSET;
}

void setLed(bool r, bool g, bool b) {
  digitalWrite(LED_R, r);
  digitalWrite(LED_G, g);
  digitalWrite(LED_B, b);
}

void setup() {
  Serial.begin(115200);
  Serial2.begin(9600, SERIAL_8N1, 16, 17);   // GPS: RX2 = 16, TX2 = 17
  Wire.begin(21, 22);

  pinMode(LED_R, OUTPUT);
  pinMode(LED_G, OUTPUT);
  pinMode(LED_B, OUTPUT);
  pinMode(BUZZER, OUTPUT);

  if (!rtc.begin()) Serial.println("INFO,RTC not found");
#if SET_RTC_NOW
  rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));   // forced set to compile time
  Serial.println("INFO,RTC set from compile time");
#else
  // Only if the RTC battery died or was missing: start from compile time as a fallback
  if (rtc.lostPower()) {
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
    Serial.println("INFO,RTC lost power, set from compile time (check CR2032)");
  }
#endif

  if (!oled.begin(SSD1306_SWITCHCAPVCC, 0x3C)) Serial.println("INFO,OLED not found");
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.display();

  i2sInit();
  Serial.println("INFO,Sound monitor started");
}

void loop() {
  checkTimeSync();            // apply a SETTIME command from the laptop, if one arrived
  float db = readDb();

  DateTime now = rtc.now();
  bool night = (now.hour() >= 22 || now.hour() < 6);
  float limit = night ? LIMIT_NIGHT[ZONE] : LIMIT_DAY[ZONE];

  bool over = db > limit;
  violationCount = over ? violationCount + 1 : 0;

  if (over) { setLed(1, 0, 0); digitalWrite(BUZZER, HIGH); }
  else if (db > limit - WARN_MARGIN) { setLed(1, 1, 0); digitalWrite(BUZZER, LOW); }
  else { setLed(0, 1, 0); digitalWrite(BUZZER, LOW); }

  // A GPS fix counts only if it is recent. With no fix (for example indoors)
  // send 0,0 and the laptop uses the preset venue.
  bool fix = gps.location.isValid() && gps.location.age() < 5000;
  double lat = fix ? gps.location.lat() : 0.0;
  double lon = fix ? gps.location.lng() : 0.0;
  int sats = gps.satellites.isValid() ? gps.satellites.value() : 0;

  char ts[20];
  snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d",
           now.year(), now.month(), now.day(), now.hour(), now.minute(), now.second());

  oled.clearDisplay();
  oled.setTextSize(1);
  oled.setCursor(0, 0);
  oled.print(ts + 11);
  oled.print(night ? "  NIGHT" : "  DAY");
  oled.setTextSize(2);
  oled.setCursor(0, 16);
  oled.print(db, 1);
  oled.print(" dB");
  oled.setTextSize(1);
  oled.setCursor(0, 40);
  oled.print("Limit: ");
  oled.print(limit, 0);
  oled.print(" dB  ");
  oled.print(over ? "ALERT" : "OK");
  oled.setCursor(0, 54);
  oled.print("GPS sats: ");
  oled.print(sats);
  oled.print(fix ? "  fix" : "  no fix");
  oled.display();

  // Serial output for the laptop gateway
  // DATA,timestamp,db,limit,lat,lon,sats   (plus an ALERT line on sustained violation)
  Serial.printf("DATA,%s,%.1f,%.0f,%.6f,%.6f,%d\n", ts, db, limit, lat, lon, sats);
  if (violationCount >= VIOLATION_WINDOWS) {
    Serial.printf("ALERT,%s,%.1f,%.0f,%.6f,%.6f,%d\n", ts, db, limit, lat, lon, sats);
  }
}