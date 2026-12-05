// Contoh pengirim data ESP32 -> web. Library: "DHT sensor library" (Adafruit). Sesuaikan pin & kalibrasi.
#include <WiFi.h>
#include <HTTPClient.h>
#include <DHT.h>

const char* WIFI_SSID = "NAMA_WIFI";
const char* WIFI_PASS = "PASSWORD_WIFI";
const char* URL = "http://192.168.1.10:8000/api/sensor";   // IP laptop/server + port
const char* API_KEY = "ganti-api-key-ini";                  // harus sama dengan API_KEY di server

#define DHT_PIN 4
#define SOIL_PIN 34
#define LAMP_PIN 26          // pin yang mengendalikan lampu grow light (dibaca ON/OFF)
const int SOIL_DRY = 3200, SOIL_WET = 1300;   // kalibrasi: nilai ADC saat kering & basah
DHT dht(DHT_PIN, DHT22);

void setup() {
  Serial.begin(115200);
  dht.begin();
  pinMode(LAMP_PIN, INPUT);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) { delay(500); Serial.print("."); }
}

void loop() {
  float t = dht.readTemperature(), h = dht.readHumidity();
  int raw = analogRead(SOIL_PIN);
  float soil = constrain((SOIL_DRY - raw) * 100.0 / (SOIL_DRY - SOIL_WET), 0, 100);
  if (!isnan(t) && !isnan(h) && WiFi.status() == WL_CONNECTED) {
    String body = "{\"air_temp_c\":" + String(t, 1) + ",\"air_humidity_pct\":" + String(h, 1) +
                  ",\"soil_moisture_pct\":" + String(soil, 1) + ",\"light_status\":\"" +
                  (digitalRead(LAMP_PIN) ? "ON" : "OFF") + "\"}";
    HTTPClient http;
    http.begin(URL);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("X-API-Key", API_KEY);
    Serial.println(http.POST(body));
    http.end();
  }
  delay(60000);   // kirim tiap 1 menit
}
