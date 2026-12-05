#include <DHT.h>
#include <math.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>

// ============================================================
// ESP32 SMART FARMING - FUZZY SUGENO
// Board     : ESP32 klasik (mis. ESP32 DevKit V1)
// Sensor    : DHT22, LDR, Capacitive Soil Moisture, DMS soil pH
// Aktuator  : 2 modul relay 2-channel (kipas, pompa air, pompa dolomit, lampu)
//
// Catatan:
// 1. Soil moisture dikalibrasi relatif: ADC kering 2800,
//    ADC basah 1500 berdasarkan pengukuran pengguna.
// 2. Sensor pH memakai persamaan kalibrasi dua titik buffer
//    pH 4.01 dan 9.18 dari hasil pengukuran pengguna.
// 3. DMS Enable memakai GPIO13: LOW aktif, HIGH nonaktif
//    (sesuai sketch kalibrasi DMS yang digunakan).
// 4. Pompa pH memakai suspensi dolomit satu arah (pH-UP), dengan penghitung dosis NVS.
// 5. AUTO pH dikunci sampai sensor tanah, konsentrasi suspensi, dan debit suspensi divalidasi.
// 6. AUTO lampu memakai fuzzy LDR, histeresis, dan filter EMA; bukan pengatur fotoperiode.
// 7. Uji seluruh relay tanpa beban terlebih dahulu.
// ============================================================

// ---------------- WIFI ACCESS POINT + WEB SERVER ----------------

// HP terhubung langsung ke Wi-Fi ESP32, lalu buka http://192.168.4.1
const char* WIFI_AP_SSID = "SmartFarming-ESP32";
const char* WIFI_AP_PASSWORD = "smartfarm123"; // Minimal 8 karakter; silakan ganti.
WebServer server(80);

// ---------------- PIN ----------------
#define PIN_DHT          21
#define DHT_TYPE         DHT22
#define PIN_LDR          32
#define PIN_SOIL         33
#define PIN_PH_ANALOG    34
#define PIN_DMS_ENABLE   13
#define PIN_RELAY_FAN       25  // Modul relay 1, CH1: kipas
#define PIN_RELAY_PUMP      27  // Modul relay 1, CH2: pompa air
#define PIN_RELAY_PH_PUMP   26  // Modul relay 2, CH1: pompa larutan pH
#define PIN_RELAY_LAMP      14  // Modul relay 2, CH2: lampu tanaman

// ---------------- KALIBRASI SOIL ----------------
const float SOIL_ADC_DRY = 2800.0; // hasil ukur tanah kering
const float SOIL_ADC_WET = 1500.0; // hasil ukur tanah basah

// ---------------- KALIBRASI pH DMS ----------------
// Hasil kalibrasi terbaru dari pengguna (buffer cair pH 4.01 dan 9.18).
// Persamaan: pH = A * ADC + B.
// PENTING: hasil buffer cair wajib divalidasi lagi terhadap uji pH media tanah.
const float PH_CAL_A = -0.01631773;
const float PH_CAL_B = 18.56922150;
const float PH_CAL_ADC_MIN = 575.40; // buffer pH 9.18
const float PH_CAL_ADC_MAX = 892.23; // buffer pH 4.01
const unsigned long PH_WARMUP_MS = 10000;
const unsigned long PH_READ_INTERVAL_MS = 30UL * 60UL * 1000UL; // 30 menit
const int PH_ADC_SAMPLES = 30;
const float PH_ADC_MAX_SPREAD = 12.0; // P90-P10; sekitar 0,20 pH pada slope kalibrasi ini
const float PH_FILTER_ALPHA = 0.25;   // EMA untuk meredam noise
const int PH_LOW_CONFIRM_SAMPLES = 2; // dua pembacaan rendah stabil sebelum dosis

// ---------------- KONTROL DOLOMIT (SATU ARAH: MENAIKKAN pH) ----------------
enum PhPumpDirection { PH_PUMP_DISABLED = 0, PH_PUMP_UP = 1 };
const PhPumpDirection PH_PUMP_DIRECTION = PH_PUMP_UP;
// Tetap false sampai sensor divalidasi pada media tanah DAN konsentrasi/debit
// suspensi dolomit sudah diukur. Jangan aktifkan hanya karena sketch berhasil upload.
const bool PH_SENSOR_SOIL_VALIDATED = false;
const bool PH_PUMP_AUTO_CONFIRMED = false;

// Kangkung darat: rentang media yang dituju 5.5-6.5.
// Ambang kerja pH-UP dibuat 5.8 agar tetap ada margin terhadap batas bawah 5.5.
const float PH_DOSE_TRIGGER = 5.8;
const float PH_TARGET_UPPER_LIMIT = 6.5;

// HARUS diisi berdasarkan campuran dan pompa NYATA, bukan ditebak:
// konsentrasi = gram dolomit kering yang tersuspensi per liter larutan akhir.
// debit = mL/menit yang benar-benar keluar saat memompa suspensi dolomit.
// Default 0 mengunci AUTO agar pompa tidak aktif sebelum kalibrasi dosis.
const float DOLOMITE_SLURRY_G_PER_L = 0.0;
const float PH_PUMP_FLOW_ML_PER_MIN = 0.0;

// Sugeno menghasilkan kebutuhan massa per pulsa, bukan angka detik sembarang.
// Dosis pulsa kecil agar kenaikan pH dilakukan bertahap.
const float PH_DOSE_SMALL_G = 0.10;
const float PH_DOSE_MEDIUM_G = 0.15;
const float PH_DOSE_LARGE_G = 0.25;
const float PH_MANUAL_DOSE_G = 0.10;

// Batas uji awal satu pot: pot diameter 25 cm, media 10 cm.
// Ini batas pengaman awal dari estimasi sebelumnya, BUKAN pengganti uji kebutuhan kapur.
const float PH_MAX_TOTAL_DOLOMITE_G = 2.0;
const unsigned long PH_MIXING_WAIT_MS = 7UL * 24UL * 60UL * 60UL * 1000UL; // evaluasi ulang setelah 7 hari
const unsigned long PH_MAX_DOSE_PULSE_MS = 10000UL; // satu pulsa tidak boleh lebih dari 10 detik
const bool RESET_DOSE_COUNTER_ON_STARTUP = false; // set true sekali untuk pot/percobaan baru, lalu kembalikan false

// ---------------- KALIBRASI LDR (HASIL PENGUKURAN PENGGUNA) ----------------
// Kondisi gelap  : ADC 4095.00
// Kondisi terang : ADC rata-rata 682.53 (hasil kalibrasi terbaru)
// Persentase ini adalah indeks cahaya relatif, BUKAN satuan lux.
// ADC 4095 merupakan batas maksimum ADC 12-bit sehingga kondisi gelap
// ekstrem dapat mengalami saturasi pembacaan.
const float LDR_ADC_DARK = 4095.00;
const float LDR_ADC_BRIGHT = 682.53;
const bool LDR_CALIBRATION_CONFIRMED = true;

// ---------------- PENGATURAN RELAY ----------------
// Banyak modul relay 2-channel aktif LOW.
// Ubah menjadi false jika pengujian modul Anda menunjukkan aktif HIGH.
const bool RELAY_ACTIVE_LOW = true;

// ---------------- INTERVAL ----------------
const unsigned long SENSOR_INTERVAL_MS = 2500; // DHT22 perlu jeda pembacaan
const unsigned long PUMP_SOAK_MS       = 180000; // beri waktu air meresap 3 menit
const unsigned long FAN_MIN_OFF_MS     = 120000; // hindari kipas terlalu sering ON/OFF
const unsigned long LAMP_MIN_OFF_MS = 30000UL; // jeda minimum sebelum lampu boleh ON lagi
const unsigned long LAMP_MIN_ON_MS  = 60000UL; // cegah lampu cepat berkedip; minimum ON 60 detik
const float LAMP_AUTO_ON_DEMAND = 65.0f;       // kebutuhan fuzzy >= 65%: lampu ON
const float LAMP_AUTO_OFF_DEMAND = 35.0f;       // kebutuhan fuzzy <= 35%: lampu OFF
const float LDR_FILTER_ALPHA = 0.25f;          // EMA untuk meredam noise LDR
const unsigned long PUMP_MAX_AUTO_ON_MS = 10000; // pembatas pulsa pompa air
const unsigned long PUMP_MANUAL_MAX_ON_MS = 10000;
const unsigned long PUMP_RATE_WINDOW_MS = 60UL * 60UL * 1000UL;
const int PUMP_MAX_CYCLES_PER_HOUR = 4;
const float SOIL_FILTER_ALPHA = 0.25;
const int ADC_SAMPLES = 20;

DHT dht(PIN_DHT, DHT_TYPE);
Preferences smartFarmPrefs;

// ---------------- STATUS SENSOR TERAKHIR ----------------
int soilADC = 0;
int ldrADC = 0;
float phADC = NAN;
int phMilliVolts = 0;
float phValue = NAN;
bool phDataValid = false;
bool phInCalibrationRange = false;
bool phSensorStable = false;
bool phFilterInitialized = false;
bool phNewSampleAvailable = false;
float phADCSpread = NAN;
bool phMeasuring = false;
unsigned long phMeasurementStartedAt = 0;
unsigned long lastPHMeasurementAt = 0;
float soilPercent = 0.0;
float soilPercentRaw = 0.0;
bool soilFilterInitialized = false;
float lightPercent = NAN;       // indeks cahaya relatif setelah filter EMA
float lightPercentRaw = NAN;    // indeks cahaya relatif sebelum filter
bool lightFilterInitialized = false;
float temperatureC = NAN;
float humidityAir = NAN;

// ---------------- STATUS AKTUATOR ----------------
bool fanIsOn = false;
bool pumpIsOn = false;
bool phPumpIsOn = false;
bool lampIsOn = false;

unsigned long fanStartedAt = 0;
unsigned long pumpStartedAt = 0;
unsigned long phPumpStartedAt = 0;
unsigned long lampStartedAt = 0;
unsigned long fanDurationMs = 0;
unsigned long pumpDurationMs = 0;
unsigned long phPumpDurationMs = 0;
unsigned long lastFanOffAt = 0;
unsigned long lastPumpOffAt = 0;
unsigned long lastPHPumpOffAt = 0;
unsigned long lastLampOffAt = 0;
unsigned long lastSensorReadAt = 0;
float phTotalDolomiteGrams = 0.0;
bool phDosingLockoutPending = false;
int phLowConfirmCount = 0;
unsigned long pumpRateWindowStartedAt = 0;
int pumpCyclesThisHour = 0;

// Mode tiap aktuator berdiri sendiri: true=AUTO, false=MANUAL.
bool fanAutoMode = true;
bool pumpAutoMode = true;
// Dua aktuator tambahan dimulai dalam MANUAL demi keamanan.
bool phPumpAutoMode = false;
bool lampAutoMode = false;
// Timer untuk operasi otomatis; pompa pH manual juga diberi batas waktu.
bool fanTimedRun = false;
bool pumpTimedRun = false;
bool phPumpTimedRun = false;
float lastFanFuzzySeconds = 0.0;
float lastPumpFuzzySeconds = 0.0;
float lastPHPumpFuzzySeconds = 0.0;
float lastPHPumpFuzzyGrams = 0.0;
float lastLampFuzzyDemand = NAN;
bool dhtLastValid = false;

// ============================================================
// FUNGSI DASAR
// ============================================================

float clampFloat(float value, float minValue, float maxValue) {
  if (value < minValue) return minValue;
  if (value > maxValue) return maxValue;
  return value;
}

int readAnalogAverage(int pin, int samples = ADC_SAMPLES) {
  unsigned long total = 0;
  for (int i = 0; i < samples; i++) {
    total += analogRead(pin);
    delayMicroseconds(200);
  }
  return (int)(total / samples);
}

float calibrateSoilPercent(int adcValue) {
  // 2800 -> 0% (kering), 1500 -> 100% (basah)
  if (fabs(SOIL_ADC_DRY - SOIL_ADC_WET) < 1.0) {
    return 0.0;
  }

  float percent = (SOIL_ADC_DRY - (float)adcValue) * 100.0 /
                  (SOIL_ADC_DRY - SOIL_ADC_WET);
  return clampFloat(percent, 0.0, 100.0);
}

float calibrateLightPercent(int adcValue) {
  if (!LDR_CALIBRATION_CONFIRMED || fabs(LDR_ADC_BRIGHT - LDR_ADC_DARK) < 1.0) {
    return NAN;
  }
  float percent = ((float)adcValue - LDR_ADC_DARK) * 100.0 /
                  (LDR_ADC_BRIGHT - LDR_ADC_DARK);
  return clampFloat(percent, 0.0, 100.0);
}

void writeRelay(int pin, bool turnOn) {
  int level;
  if (RELAY_ACTIVE_LOW) {
    level = turnOn ? LOW : HIGH;
  } else {
    level = turnOn ? HIGH : LOW;
  }
  digitalWrite(pin, level);
}

bool elapsed(unsigned long now, unsigned long since, unsigned long duration) {
  return (unsigned long)(now - since) >= duration;
}

// Membaca rata-rata ADC dalam bentuk float untuk mempertahankan
// pecahan hasil rata-rata seperti yang digunakan saat kalibrasi.
float readAnalogAverageFloat(int pin, int samples) {
  unsigned long total = 0;
  for (int i = 0; i < samples; i++) {
    total += analogRead(pin);
    delay(2);
  }
  return (float)total / (float)samples;
}

// Median + P90/P10 spread: resists short spikes better than a plain mean.
float readAnalogMedianFloat(int pin, int samples, float &spread) {
  if (samples < 3) samples = 3;
  if (samples > 41) samples = 41;
  int values[41];
  for (int i = 0; i < samples; i++) {
    values[i] = analogRead(pin);
    delay(2);
  }
  for (int i = 1; i < samples; i++) {
    int key = values[i];
    int j = i - 1;
    while (j >= 0 && values[j] > key) {
      values[j + 1] = values[j];
      j--;
    }
    values[j + 1] = key;
  }
  int p10 = (int)(0.10f * (samples - 1));
  int p90 = (int)(0.90f * (samples - 1));
  spread = (float)(values[p90] - values[p10]);
  if (samples % 2 == 0) {
    return ((float)values[samples / 2 - 1] + (float)values[samples / 2]) / 2.0f;
  }
  return (float)values[samples / 2];
}

bool dolomitePumpConfigReady() {
  return PH_PUMP_DIRECTION == PH_PUMP_UP &&
         DOLOMITE_SLURRY_G_PER_L > 0.0f &&
         PH_PUMP_FLOW_ML_PER_MIN > 0.0f;
}

bool dolomiteAutoReady() {
  return dolomitePumpConfigReady() &&
         PH_SENSOR_SOIL_VALIDATED && PH_PUMP_AUTO_CONFIRMED;
}

float calculateDolomitePumpSeconds(float doseGrams) {
  if (doseGrams <= 0.0f || DOLOMITE_SLURRY_G_PER_L <= 0.0f ||
      PH_PUMP_FLOW_ML_PER_MIN <= 0.0f) return 0.0f;
  float concentrationGPerMl = DOLOMITE_SLURRY_G_PER_L / 1000.0f;
  float volumeMl = doseGrams / concentrationGPerMl;
  float seconds = (volumeMl / PH_PUMP_FLOW_ML_PER_MIN) * 60.0f;
  if (!isfinite(seconds) || seconds <= 0.0f || seconds * 1000.0f > PH_MAX_DOSE_PULSE_MS) return 0.0f;
  return seconds;
}

bool pumpRateLimitAllows(unsigned long now) {
  if (pumpRateWindowStartedAt == 0 || elapsed(now, pumpRateWindowStartedAt, PUMP_RATE_WINDOW_MS)) {
    pumpRateWindowStartedAt = now;
    pumpCyclesThisHour = 0;
  }
  return pumpCyclesThisHour < PUMP_MAX_CYCLES_PER_HOUR;
}

int readMilliVoltsAverage(int pin, int samples) {
  unsigned long total = 0;
  for (int i = 0; i < samples; i++) {
    total += analogReadMilliVolts(pin);
    delay(2);
  }
  return (int)(total / samples);
}

// Pembacaan DMS dibuat non-blocking:
// - GPIO13 LOW mengaktifkan DMS.
// - Tunggu 10 detik sambil WebServer dan sensor lain tetap berjalan.
// - Pembacaan berkala setiap 30 menit; dosis hanya setelah dua sampel rendah stabil.
// - Ambil ADC/mV, hitung estimasi pH, lalu GPIO13 HIGH.
void updatePHSensor() {
  unsigned long now = millis();
  if (phPumpIsOn) return;

  if (!phMeasuring && elapsed(now, lastPHMeasurementAt, PH_READ_INTERVAL_MS)) {
    digitalWrite(PIN_DMS_ENABLE, LOW);
    phMeasurementStartedAt = now;
    phMeasuring = true;
    Serial.println("DMS pH aktif; stabilisasi 10 detik...");
    return;
  }

  if (phMeasuring && elapsed(now, phMeasurementStartedAt, PH_WARMUP_MS)) {
    float spread = NAN;
    float medianADC = readAnalogMedianFloat(PIN_PH_ANALOG, PH_ADC_SAMPLES, spread);
    phADC = medianADC;
    phADCSpread = spread;
    phMilliVolts = readMilliVoltsAverage(PIN_PH_ANALOG, PH_ADC_SAMPLES);

    bool adcValid = isfinite(phADC) && phADC > 0.0f && phADC < 4095.0f;
    phSensorStable = adcValid && isfinite(phADCSpread) && phADCSpread <= PH_ADC_MAX_SPREAD;
    phDataValid = adcValid;

    if (phDataValid) {
      float measuredPH = PH_CAL_A * phADC + PH_CAL_B;
      if (!phFilterInitialized) {
        phValue = measuredPH;
        phFilterInitialized = true;
      } else {
        phValue = PH_FILTER_ALPHA * measuredPH + (1.0f - PH_FILTER_ALPHA) * phValue;
      }
      phInCalibrationRange =
        (phADC >= PH_CAL_ADC_MIN && phADC <= PH_CAL_ADC_MAX) &&
        (phValue >= 4.01f && phValue <= 9.18f);
    } else {
      phValue = NAN;
      phInCalibrationRange = false;
      phSensorStable = false;
    }

    digitalWrite(PIN_DMS_ENABLE, HIGH);
    phMeasuring = false;
    lastPHMeasurementAt = millis();
    phNewSampleAvailable = true;

    Serial.println("========== HASIL SENSOR pH DMS ==========");
    if (phDataValid) {
      Serial.print("ADC median      : "); Serial.println(phADC, 2);
      Serial.print("ADC P90-P10     : "); Serial.println(phADCSpread, 1);
      Serial.print("Tegangan        : "); Serial.print(phMilliVolts); Serial.println(" mV");
      Serial.print("pH EMA          : "); Serial.println(phValue, 2);
      Serial.print("Stabilitas      : "); Serial.println(phSensorStable ? "STABIL" : "TIDAK STABIL - dosis dikunci");
      Serial.print("Rentang buffer  : "); Serial.println(phInCalibrationRange ? "DALAM RENTANG" : "DI LUAR RENTANG - dosis dikunci");
    } else {
      Serial.println("ADC tidak valid; periksa kabel, supply DMS, dan probe.");
    }
    Serial.println("DMS dinonaktifkan.");
    Serial.println("=========================================");
  }
}

// ============================================================
// FUNGSI KEANGGOTAAN FUZZY
// ============================================================

// Left shoulder: nilai 1 di bawah/titik a, turun menjadi 0 di b.
float leftShoulder(float x, float a, float b) {
  if (x <= a) return 1.0;
  if (x >= b) return 0.0;
  return (b - x) / (b - a);
}

// Right shoulder: nilai 0 sampai a, naik menjadi 1 di b.
float rightShoulder(float x, float a, float b) {
  if (x <= a) return 0.0;
  if (x >= b) return 1.0;
  return (x - a) / (b - a);
}

// Segitiga: titik (a,b,c) = (kaki kiri, puncak, kaki kanan).
float triangle(float x, float a, float b, float c) {
  if (x <= a || x >= c) return 0.0;
  if (x == b) return 1.0;
  if (x < b) return (x - a) / (b - a);
  return (c - x) / (c - b);
}

// Sugeno orde-nol: z = jumlah(mu_i * output_i) / jumlah(mu_i)
float sugenoWeightedAverage(const float memberships[],
                            const float consequents[],
                            int count) {
  float numerator = 0.0;
  float denominator = 0.0;

  for (int i = 0; i < count; i++) {
    numerator += memberships[i] * consequents[i];
    denominator += memberships[i];
  }

  if (denominator <= 0.0001) return 0.0;
  return numerator / denominator;
}

// ============================================================
// FUZZY 1: KELEMBAPAN TANAH -> DURASI POMPA (detik)
// Himpunan input:
// Sangat Kering: left shoulder (25, 35)
// Kering       : triangle (25, 40, 55)
// Lembap       : triangle (45, 60, 75)
// Basah        : right shoulder (70, 85)
// Konsekuen Sugeno: 10, 5, 0, 0 detik
// ============================================================
float fuzzyPumpDuration(float moisture) {
  // Indeks 0-100 relatif dari kalibrasi tanah kering/basah pengguna,
  // BUKAN kadar air volumetrik atau % field capacity.
  float mu[4] = {
    leftShoulder(moisture, 25.0, 35.0),       // sangat kering
    triangle(moisture, 25.0, 40.0, 55.0),    // kering
    triangle(moisture, 45.0, 60.0, 75.0),    // cukup lembap
    rightShoulder(moisture, 70.0, 85.0)      // terlalu basah
  };
  const float outputSeconds[4] = {10.0, 5.0, 0.0, 0.0};
  return sugenoWeightedAverage(mu, outputSeconds, 4);
}

// Suhu target operasional kangkung darat sekitar 25-30 C.
// Kipas mulai diberi durasi ketika suhu melewati zona hangat.
float fuzzyFanDuration(float tempC) {
  float mu[4] = {
    leftShoulder(tempC, 22.0, 25.0),
    triangle(tempC, 24.0, 27.5, 30.0),
    triangle(tempC, 29.0, 32.0, 35.0),
    rightShoulder(tempC, 33.0, 36.0)
  };
  const float outputSeconds[4] = {0.0, 0.0, 30.0, 60.0};
  return sugenoWeightedAverage(mu, outputSeconds, 4);
}

// Fuzzy Sugeno mengeluarkan massa dolomit (gram) per aplikasi.
// Satu jalur pompa hanya boleh menaikkan pH dan berhenti saat pH >= 5.8.
float fuzzyDolomiteDoseGrams(float measuredPH) {
  if (PH_PUMP_DIRECTION != PH_PUMP_UP || !phDataValid || !phSensorStable ||
      !phInCalibrationRange || !isfinite(measuredPH)) return 0.0f;
  if (measuredPH >= PH_DOSE_TRIGGER || measuredPH > PH_TARGET_UPPER_LIMIT) return 0.0f;

  float deviation = PH_DOSE_TRIGGER - measuredPH;
  float mu[3] = {
    leftShoulder(deviation, 0.0, 0.30),
    triangle(deviation, 0.10, 0.50, 1.00),
    rightShoulder(deviation, 0.75, 1.50)
  };
  const float outputGrams[3] = {
    PH_DOSE_SMALL_G,
    PH_DOSE_MEDIUM_G,
    PH_DOSE_LARGE_G
  };
  float dose = sugenoWeightedAverage(mu, outputGrams, 3);
  return clampFloat(dose, 0.0f, PH_DOSE_LARGE_G);
}

// Deklarasi awal agar fungsi kontrol lampu dapat memanggil stopLamp().
void stopLamp();

// ============================================================
// FUZZY 4: INDEKS CAHAYA LDR -> KEBUTUHAN LAMPU (0..100%)
// lightPercent: 0% sangat gelap, 100% terang berdasarkan kalibrasi LDR.
// Himpunan input: GELAP, REDUP, TERANG.
// Konsekuen Sugeno: 100%, 50%, 0% kebutuhan lampu.
// Output dipakai bersama histeresis agar relay tidak berkedip di ambang.
// ============================================================
float fuzzyLampDemand(float light) {
  if (!LDR_CALIBRATION_CONFIRMED || !isfinite(light)) return NAN;

  float mu[3] = {
    leftShoulder(light, 15.0f, 40.0f),
    triangle(light, 30.0f, 55.0f, 80.0f),
    rightShoulder(light, 65.0f, 90.0f)
  };
  const float outputDemand[3] = {100.0f, 70.0f, 0.0f};
  return clampFloat(sugenoWeightedAverage(mu, outputDemand, 3), 0.0f, 100.0f);
}

// ============================================================
// KONTROL LAMPU OTOMATIS DENGAN HISTERESIS
// ON jika kebutuhan fuzzy >= 60%; OFF jika <= 35%.
// Di antara kedua ambang, status lampu dipertahankan.
// ============================================================
void updateLampAutomaticControl(float demand, bool sensorValid, unsigned long now) {
  if (!lampAutoMode) return; // mode MANUAL tidak boleh dioverride fuzzy

  if (!sensorValid || !isfinite(demand)) {
    // Fail-safe: jika LDR/kalibrasi tidak valid, matikan lampu AUTO.
    if (lampIsOn) stopLamp();
    Serial.println("Lampu AUTO: sensor LDR tidak valid, lampu dipadamkan.");
    return;
  }

  if (!lampIsOn) {
    if (demand >= LAMP_AUTO_ON_DEMAND &&
        elapsed(now, lastLampOffAt, LAMP_MIN_OFF_MS)) {
      lampIsOn = true;
      lampStartedAt = now;
      writeRelay(PIN_RELAY_LAMP, true);
      Serial.println("LAMPU ON - AUTO: kebutuhan cahaya tinggi.");
    }
  } else {
    if (demand <= LAMP_AUTO_OFF_DEMAND &&
        elapsed(now, lampStartedAt, LAMP_MIN_ON_MS)) {
      stopLamp();
      Serial.println("LAMPU OFF - AUTO: cahaya lingkungan sudah cukup.");
    }
  }
}

// ============================================================
// AKTUATOR: START / STOP DENGAN TIMER NON-BLOCKING
// ============================================================

void startPump(unsigned long durationMs) {
  if (durationMs == 0 || pumpIsOn) return;
  if (durationMs > PUMP_MAX_AUTO_ON_MS && pumpAutoMode) durationMs = PUMP_MAX_AUTO_ON_MS;

  pumpIsOn = true;
  pumpCyclesThisHour++;
  pumpStartedAt = millis();
  pumpDurationMs = durationMs;
  pumpTimedRun = true;
  writeRelay(PIN_RELAY_PUMP, true);

  Serial.print("POMPA ON selama ");
  Serial.print(durationMs / 1000.0, 1);
  Serial.println(" detik");
}

void stopPump() {
  writeRelay(PIN_RELAY_PUMP, false);
  pumpIsOn = false;
  pumpTimedRun = false;
  lastPumpOffAt = millis();
  Serial.println("POMPA OFF - jeda peresapan minimum 3 menit");
}

void startFan(unsigned long durationMs) {
  if (durationMs == 0 || fanIsOn) return;

  fanIsOn = true;
  fanStartedAt = millis();
  fanDurationMs = durationMs;
  fanTimedRun = true;
  writeRelay(PIN_RELAY_FAN, true);

  Serial.print("KIPAS ON selama ");
  Serial.print(durationMs / 1000.0, 1);
  Serial.println(" detik");
}

void stopFan() {
  writeRelay(PIN_RELAY_FAN, false);
  fanIsOn = false;
  fanTimedRun = false;
  lastFanOffAt = millis();
  Serial.println("KIPAS OFF");
}

void startPHPump(unsigned long durationMs) {
  if (durationMs == 0 || durationMs > PH_MAX_DOSE_PULSE_MS || phPumpIsOn) return;
  if (phMeasuring) {
    digitalWrite(PIN_DMS_ENABLE, HIGH);
    phMeasuring = false;
  }
  lastPHMeasurementAt = millis();
  phPumpIsOn = true;
  phPumpStartedAt = millis();
  phPumpDurationMs = durationMs;
  phPumpTimedRun = true;
  writeRelay(PIN_RELAY_PH_PUMP, true);
  Serial.print("POMPA DOLOMIT ON selama ");
  Serial.print(durationMs / 1000.0f, 2);
  Serial.println(" detik");
}

bool startDolomiteDose(float requestedGrams) {
  if (!dolomiteAutoReady() || phPumpIsOn || phDosingLockoutPending) return false;
  float remaining = PH_MAX_TOTAL_DOLOMITE_G - phTotalDolomiteGrams;
  if (remaining <= 0.001f) return false;
  float doseGrams = fminf(requestedGrams, remaining);
  if (doseGrams <= 0.0f) return false;

  float seconds = calculateDolomitePumpSeconds(doseGrams);
  if (seconds <= 0.0f) {
    Serial.println("DOSIS DIBATALKAN: konsentrasi/debit belum valid atau durasi > batas 10 detik.");
    return false;
  }

  // Simpan estimasi dosis dan status lockout SEBELUM relay aktif.
  // Jika listrik mati saat pulsa, sistem memilih aman (menganggap dosis sudah terpakai).
  phTotalDolomiteGrams += doseGrams;
  phLowConfirmCount = 0;
  phDosingLockoutPending = true;
  smartFarmPrefs.putFloat("phDoseG", phTotalDolomiteGrams);
  smartFarmPrefs.putBool("phLock", true);
  lastPHPumpFuzzyGrams = doseGrams;
  lastPHPumpFuzzySeconds = seconds;

  Serial.print("Perkiraan dolomit diperintahkan: ");
  Serial.print(doseGrams, 3);
  Serial.println(" gram");
  Serial.print("Akumulasi dosis perintah: ");
  Serial.print(phTotalDolomiteGrams, 3);
  Serial.println(" gram");

  startPHPump((unsigned long)(seconds * 1000.0f + 0.5f));
  return phPumpIsOn;
}

void stopPHPump() {
  writeRelay(PIN_RELAY_PH_PUMP, false);
  phPumpIsOn = false;
  phPumpTimedRun = false;
  lastPHPumpOffAt = millis();
  lastPHMeasurementAt = millis();
  phDosingLockoutPending = true;
  smartFarmPrefs.putBool("phLock", true);
  Serial.println("POMPA DOLOMIT OFF - pH tetap dipantau, dosis berikutnya dikunci minimal 7 hari.");
}

void updateDolomiteLockout() {
  if (phDosingLockoutPending && !phPumpIsOn &&
      elapsed(millis(), lastPHPumpOffAt, PH_MIXING_WAIT_MS)) {
    phDosingLockoutPending = false;
    smartFarmPrefs.putBool("phLock", false);
    Serial.println("Jeda reaksi selesai. Sistem boleh mengevaluasi dosis berikutnya pada pembacaan pH baru.");
  }
}

void stopLamp() {
  writeRelay(PIN_RELAY_LAMP, false);
  lampIsOn = false;
  lastLampOffAt = millis();
  Serial.println("LAMPU OFF");
}

void processActuatorTimers() {
  unsigned long now = millis();

  if (pumpIsOn && pumpTimedRun && elapsed(now, pumpStartedAt, pumpDurationMs)) {
    stopPump();
  }

  if (fanIsOn && fanTimedRun && elapsed(now, fanStartedAt, fanDurationMs)) {
    stopFan();
  }
  if (phPumpIsOn && phPumpTimedRun && elapsed(now, phPumpStartedAt, phPumpDurationMs)) {
    stopPHPump();
  }
}

// ============================================================
// KONTROL MODE MANUAL / OTOMATIS
// ============================================================
void setPumpMode(bool automatic) {
  if (pumpAutoMode == automatic) return;
  // Saat berpindah mode, matikan aktuator agar tidak ada status lama terbawa.
  if (pumpIsOn) stopPump();
  pumpAutoMode = automatic;
  Serial.println(automatic ? "Mode pompa: OTOMATIS" : "Mode pompa: MANUAL");
}

void setFanMode(bool automatic) {
  if (fanAutoMode == automatic) return;
  if (fanIsOn) stopFan();
  fanAutoMode = automatic;
  Serial.println(automatic ? "Mode kipas: OTOMATIS" : "Mode kipas: MANUAL");
}

bool setPumpManual(bool turnOn) {
  if (pumpAutoMode) return false;
  if (!turnOn) {
    if (pumpIsOn) stopPump();
    return true;
  }
  if (pumpIsOn || !pumpRateLimitAllows(millis())) return false;
  startPump(PUMP_MANUAL_MAX_ON_MS); // manual juga dibatasi timer 10 detik
  return pumpIsOn;
}

void setFanManual(bool turnOn) {
  if (fanAutoMode) return;
  if (turnOn && !fanIsOn) {
    fanIsOn = true;
    fanTimedRun = false; // Manual ON sampai pengguna menekan OFF.
    writeRelay(PIN_RELAY_FAN, true);
    Serial.println("KIPAS ON - kontrol manual");
  } else if (!turnOn && fanIsOn) {
    stopFan();
    Serial.println("KIPAS OFF - kontrol manual");
  }
}

void setPHPumpMode(bool automatic) {
  if (phPumpAutoMode == automatic) return;
  if (phPumpIsOn) stopPHPump();
  phPumpAutoMode = automatic;
  Serial.println(automatic ? "Mode pompa pH: OTOMATIS" : "Mode pompa pH: MANUAL");
}

void setLampMode(bool automatic) {
  if (lampAutoMode == automatic) return;
  if (lampIsOn) stopLamp();
  lampAutoMode = automatic;
  Serial.println(automatic ? "Mode lampu: OTOMATIS" : "Mode lampu: MANUAL");
}

bool setPHPumpManual(bool turnOn) {
  if (phPumpAutoMode) return false;
  if (!turnOn) {
    if (phPumpIsOn) stopPHPump();
    return true;
  }
  if (!dolomitePumpConfigReady() || phDosingLockoutPending ||
      phTotalDolomiteGrams >= PH_MAX_TOTAL_DOLOMITE_G) return false;
  return startDolomiteDose(PH_MANUAL_DOSE_G);
}

void setLampManual(bool turnOn) {
  if (lampAutoMode) return;
  if (turnOn && !lampIsOn) {
    lampIsOn = true;
    lampStartedAt = millis();
    writeRelay(PIN_RELAY_LAMP, true); // manual lampu sampai switch OFF
    Serial.println("LAMPU ON - kontrol manual");
  } else if (!turnOn && lampIsOn) {
    stopLamp();
    Serial.println("LAMPU OFF - kontrol manual");
  }
}

// ============================================================
// DASHBOARD WEB RESPONSIF UNTUK HP
// ============================================================
const char DASHBOARD_HTML[] PROGMEM = R"SMARTFARMHTML(
<!DOCTYPE html>
<html lang="id">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1, maximum-scale=1">
<meta name="theme-color" content="#10251d">
<title>Smart Farming ESP32</title>
<style>
:root{--bg:#0b1712;--panel:#14251d;--panel2:#1b3026;--line:#294638;--text:#edf7ef;--muted:#9db5a5;--green:#65d98b;--green2:#1e9b59;--orange:#ffbe62;--red:#ff7777;--blue:#77c8ef;--shadow:0 12px 35px #0005}
*{box-sizing:border-box}body{margin:0;background:radial-gradient(ellipse at top right,#1e4935 0,#0b1712 48%,#08110d 100%);color:var(--text);font-family:Inter,ui-sans-serif,system-ui,-apple-system,Segoe UI,Roboto,Arial,sans-serif;min-height:100vh}
.wrap{max-width:1100px;margin:auto;padding:22px 16px 42px}.top{display:flex;justify-content:space-between;align-items:center;gap:12px;margin-bottom:22px}.brand{display:flex;align-items:center;gap:12px}.logo{width:48px;height:48px;border-radius:16px;background:linear-gradient(145deg,#8af0a7,#238b55);display:grid;place-items:center;color:#082012;font-size:25px;box-shadow:0 8px 25px #38bb7040}.eyebrow{font-size:11px;letter-spacing:2px;color:var(--green);font-weight:800;text-transform:uppercase}.brand h1{font-size:22px;margin:2px 0 0;letter-spacing:-.6px}.online{border:1px solid var(--line);background:#14281e;padding:9px 12px;border-radius:999px;font-size:12px;color:var(--muted);white-space:nowrap}.dot{display:inline-block;width:8px;height:8px;background:var(--green);border-radius:50%;margin-right:7px;box-shadow:0 0 10px #65d98b}
.hero{background:linear-gradient(120deg,#1c4b34,#173325 65%,#172a21);border:1px solid #356748;border-radius:24px;padding:22px;box-shadow:var(--shadow);display:flex;justify-content:space-between;align-items:center;gap:14px;margin-bottom:20px}.hero h2{font-size:23px;margin:0 0 6px}.hero p{margin:0;color:#bdd6c5;font-size:13px;line-height:1.6}.heroIcon{font-size:48px;opacity:.95}.sectionTitle{font-size:15px;margin:22px 2px 12px;color:#d9ecdf;font-weight:750;letter-spacing:.2px}.grid{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:12px}.card{background:linear-gradient(160deg,#172b21,#112019);border:1px solid var(--line);border-radius:18px;padding:16px;box-shadow:var(--shadow);min-width:0}.metricHead{display:flex;justify-content:space-between;align-items:center;gap:8px;color:var(--muted);font-size:12px}.metricIcon{font-size:20px}.metric{font-size:29px;font-weight:800;letter-spacing:-1px;margin:14px 0 3px}.unit{font-size:13px;color:var(--muted);font-weight:600}.sub{font-size:11px;color:var(--muted);margin-top:7px;overflow-wrap:anywhere}.bar{height:7px;background:#263d30;border-radius:20px;overflow:hidden;margin-top:13px}.bar>i{display:block;height:100%;width:0;background:linear-gradient(90deg,#2fa565,#9be6a7);border-radius:20px;transition:width .3s}.status{font-size:11px;padding:5px 8px;border-radius:999px;background:#203b2b;color:#9de8b4;font-weight:700}.status.warn{background:#47351d;color:#ffd38e}.status.bad{background:#472424;color:#ffaaaa}
.actGrid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:14px}.act{padding:19px}.actTop{display:flex;justify-content:space-between;align-items:center}.actName{font-size:17px;font-weight:800}.actEmoji{font-size:28px}.actState{display:flex;align-items:center;gap:9px;margin:18px 0}.stateLamp{width:12px;height:12px;border-radius:50%;background:#53645a}.stateLamp.on{background:var(--green);box-shadow:0 0 14px #65d98b}.stateText{font-size:20px;font-weight:850}.modeLabel{font-size:11px;color:var(--muted);margin-bottom:8px}.seg{display:flex;gap:6px;background:#0b1711;padding:5px;border-radius:12px;border:1px solid #294638}.seg button{flex:1;border:0;background:transparent;color:var(--muted);padding:10px 8px;border-radius:9px;font-weight:750;font-size:12px;cursor:pointer}.seg button.active{background:#286c43;color:#effff2;box-shadow:0 3px 10px #0003}.manual{display:flex;align-items:center;justify-content:space-between;gap:12px;margin-top:12px;padding:12px 13px;border:1px solid var(--line);border-radius:13px;background:#0d1c14}.switchInfo{display:flex;flex-direction:column;gap:4px;min-width:0}.switchTitle{font-size:12px;font-weight:800;color:#d8eade}.switchCaption{font-size:11px;color:var(--muted);line-height:1.4}.toggle{position:relative;display:inline-block;width:56px;height:32px;flex:0 0 56px}.toggle input{opacity:0;width:0;height:0;position:absolute}.slider{position:absolute;inset:0;cursor:pointer;background:#46564b;border:1px solid #617466;border-radius:999px;transition:.2s}.slider:before{content:"";position:absolute;width:24px;height:24px;left:3px;top:3px;background:#f2f7f3;border-radius:50%;transition:.2s;box-shadow:0 2px 5px #0005}.toggle input:checked+.slider{background:linear-gradient(135deg,#21894e,#36b86a);border-color:#51d17e}.toggle input:checked+.slider:before{transform:translateX(24px)}.toggle input:disabled+.slider{opacity:.45;cursor:not-allowed}.toggle input:focus-visible+.slider{outline:2px solid var(--green);outline-offset:3px}.hint{font-size:11px;line-height:1.5;color:var(--muted);margin:10px 1px 0}.footer{color:#789282;text-align:center;font-size:11px;margin-top:23px;line-height:1.7}.toast{position:fixed;left:50%;bottom:22px;transform:translate(-50%,20px);opacity:0;background:#e5fff0;color:#12301f;padding:11px 16px;border-radius:12px;font-size:13px;font-weight:750;box-shadow:var(--shadow);transition:.25s;pointer-events:none}.toast.show{opacity:1;transform:translate(-50%,0)}button:focus-visible{outline:2px solid var(--green);outline-offset:2px}
@media(max-width:780px){.grid{grid-template-columns:repeat(2,minmax(0,1fr))}.wrap{padding:16px 12px 32px}.hero{padding:18px}.hero h2{font-size:20px}}
@media(max-width:480px){.brand h1{font-size:18px}.logo{width:42px;height:42px}.online{font-size:10px;padding:8px}.actGrid{grid-template-columns:1fr}.metric{font-size:25px}.card{padding:14px}.heroIcon{font-size:38px}}
</style>
</head>
<body>
<div class="wrap">
  <header class="top">
    <div class="brand"><div class="logo">🌱</div><div><div class="eyebrow">IoT Greenhouse</div><h1>Smart Farming</h1></div></div>
    <div class="online"><span class="dot" id="connectionDot"></span><span id="connectionText">Menghubungkan...</span></div>
  </header>
  <section class="hero"><div><div class="eyebrow">ESP32 Control Center</div><h2>Greenhouse Dashboard</h2><p>Monitoring lingkungan dan kendali perangkat secara langsung melalui jaringan Wi-Fi ESP32.</p></div><div class="heroIcon">🌿</div></section>

  <div class="sectionTitle">Monitoring Sensor</div>
  <section class="grid">
    <article class="card"><div class="metricHead"><span>Suhu Udara</span><span class="metricIcon">🌡️</span></div><div class="metric" id="temp">--<span class="unit"> °C</span></div><div class="sub" id="tempState">DHT22 menunggu data</div></article>
    <article class="card"><div class="metricHead"><span>Kelembapan Udara</span><span class="metricIcon">💧</span></div><div class="metric" id="humidity">--<span class="unit"> %</span></div><div class="sub">Sensor DHT22</div></article>
    <article class="card"><div class="metricHead"><span>Kelembapan Tanah</span><span class="metricIcon">🌱</span></div><div class="metric" id="soil">--<span class="unit"> %</span></div><div class="bar"><i id="soilBar"></i></div><div class="sub" id="soilAdc">ADC: --</div></article>
    <article class="card"><div class="metricHead"><span>Intensitas Cahaya</span><span class="metricIcon">☀️</span></div><div class="metric" id="ldr">--<span class="unit"> ADC</span></div><div class="sub" id="ldrState">Rentang ADC 0–4095</div></article>
    <article class="card"><div class="metricHead"><span>Estimasi pH Tanah</span><span class="metricIcon">🧪</span></div><div class="metric" id="phValue">--<span class="unit"> pH</span></div><div class="sub" id="phAdc">Menunggu pembacaan DMS</div></article>
    <article class="card"><div class="metricHead"><span>Status Kalibrasi pH</span><span class="metricIcon">📊</span></div><div class="metric" id="phStatus" style="font-size:17px">Menunggu</div><div class="sub" id="phVolt">Kalibrasi buffer 4.01–9.18 · validasi tanah tetap diperlukan</div></article>
    <article class="card"><div class="metricHead"><span>Output Fuzzy Pompa</span><span class="metricIcon">🚿</span></div><div class="metric" id="pumpFuzzy">--<span class="unit"> detik</span></div><div class="sub">Durasi rekomendasi Sugeno</div></article>
    <article class="card"><div class="metricHead"><span>Output Fuzzy Kipas</span><span class="metricIcon">🌀</span></div><div class="metric" id="fanFuzzy">--<span class="unit"> detik</span></div><div class="sub">Durasi rekomendasi Sugeno</div></article>
    <article class="card"><div class="metricHead"><span>Output Fuzzy Pompa pH</span><span class="metricIcon">🧪</span></div><div class="metric" id="phPumpFuzzy">--<span class="unit"> gram</span></div><div class="sub" id="phPumpFuzzyHint">Estimasi massa per pulsa Sugeno; AUTO terkunci sampai sensor dan debit suspensi divalidasi</div></article>
    <article class="card"><div class="metricHead"><span>Kebutuhan Lampu (Fuzzy)</span><span class="metricIcon">💡</span></div><div class="metric" id="lampFuzzy">--<span class="unit"> %</span></div><div class="sub" id="lampFuzzyHint">Menunggu pembacaan LDR</div></article>
  </section>

  <div class="sectionTitle">Kontrol Aktuator</div>
  <section class="actGrid">
    <article class="card act">
      <div class="actTop"><div class="actName">Pompa Air</div><div class="actEmoji">🚿</div></div>
      <div class="actState"><span class="stateLamp" id="pumpLamp"></span><span class="stateText" id="pumpState">OFF</span><span class="status" id="pumpModeBadge">OTOMATIS</span></div>
      <div class="modeLabel">Pilih mode pengoperasian</div>
      <div class="seg"><button id="pumpAuto" onclick="setMode('pump','auto')">AUTO</button><button id="pumpManual" onclick="setMode('pump','manual')">MANUAL</button></div>
      <div class="manual">
        <div class="switchInfo"><span class="switchTitle">Kontrol Manual</span><span class="switchCaption" id="pumpSwitchText">OFF · pilih mode MANUAL</span></div>
        <label class="toggle" aria-label="Switch pompa air"><input type="checkbox" id="pumpSwitch" onchange="setManualSwitch('pump',this.checked)"><span class="slider"></span></label>
      </div>
      <div class="hint" id="pumpHint">Pompa dikendalikan otomatis oleh fuzzy berdasarkan kelembapan tanah.</div>
    </article>
    <article class="card act">
      <div class="actTop"><div class="actName">Kipas Pendingin</div><div class="actEmoji">🌀</div></div>
      <div class="actState"><span class="stateLamp" id="fanLamp"></span><span class="stateText" id="fanState">OFF</span><span class="status" id="fanModeBadge">OTOMATIS</span></div>
      <div class="modeLabel">Pilih mode pengoperasian</div>
      <div class="seg"><button id="fanAuto" onclick="setMode('fan','auto')">AUTO</button><button id="fanManual" onclick="setMode('fan','manual')">MANUAL</button></div>
      <div class="manual">
        <div class="switchInfo"><span class="switchTitle">Kontrol Manual</span><span class="switchCaption" id="fanSwitchText">OFF · pilih mode MANUAL</span></div>
        <label class="toggle" aria-label="Switch kipas"><input type="checkbox" id="fanSwitch" onchange="setManualSwitch('fan',this.checked)"><span class="slider"></span></label>
      </div>
      <div class="hint" id="fanHint">Kipas dikendalikan otomatis oleh fuzzy berdasarkan suhu DHT22.</div>
    </article>
    <article class="card act">
      <div class="actTop"><div class="actName">Pompa Larutan pH</div><div class="actEmoji">🧪</div></div>
      <div class="actState"><span class="stateLamp" id="phpumpLamp"></span><span class="stateText" id="phpumpState">OFF</span><span class="status warn" id="phpumpModeBadge">MANUAL</span></div>
      <div class="modeLabel">Pilih mode pengoperasian</div>
      <div class="seg"><button id="phpumpAuto" onclick="setMode('phpump','auto')">AUTO</button><button id="phpumpManual" onclick="setMode('phpump','manual')">MANUAL</button></div>
      <div class="manual"><div class="switchInfo"><span class="switchTitle">Kontrol Manual</span><span class="switchCaption" id="phpumpSwitchText">OFF · kontrol manual</span></div><label class="toggle" aria-label="Switch pompa pH"><input type="checkbox" id="phpumpSwitch" onchange="setManualSwitch('phpump',this.checked)"><span class="slider"></span></label></div>
      <div class="hint" id="phpumpHint">AUTO terkunci. Tentukan larutan pH-up atau pH-down, target tanaman, dan dosis terlebih dahulu. Manual ON dibatasi 5 detik.</div>
    </article>
    <article class="card act">
      <div class="actTop"><div class="actName">Lampu Tanaman</div><div class="actEmoji">💡</div></div>
      <div class="actState"><span class="stateLamp" id="lampLamp"></span><span class="stateText" id="lampState">OFF</span><span class="status warn" id="lampModeBadge">MANUAL</span></div>
      <div class="modeLabel">Pilih mode pengoperasian</div>
      <div class="seg"><button id="lampAuto" onclick="setMode('lamp','auto')">AUTO</button><button id="lampManual" onclick="setMode('lamp','manual')">MANUAL</button></div>
      <div class="manual"><div class="switchInfo"><span class="switchTitle">Kontrol Manual</span><span class="switchCaption" id="lampSwitchText">OFF · kontrol manual</span></div><label class="toggle" aria-label="Switch lampu"><input type="checkbox" id="lampSwitch" onchange="setManualSwitch('lamp',this.checked)"><span class="slider"></span></label></div>
      <div class="hint" id="lampHint">AUTO memakai fuzzy LDR: lampu menyala saat kebutuhan cahaya tinggi dan padam saat cahaya cukup. Sensor LDR harus tidak terkena langsung cahaya lampu.</div>
    </article>
  </section>
  <div class="footer">SMART FARMING · ESP32 · FUZZY SUGENO<br>Data diperbarui otomatis setiap 2 detik · Hubungkan HP ke Wi-Fi ESP32</div>
</div>
<div class="toast" id="toast">Perintah dikirim</div>
<script>
const $=id=>document.getElementById(id);
let toastTimer;
function showToast(msg){const t=$('toast');t.textContent=msg;t.classList.add('show');clearTimeout(toastTimer);toastTimer=setTimeout(()=>t.classList.remove('show'),2100)}
function fmt(v,n=1){return (v===null||v===undefined||Number.isNaN(Number(v)))?'--':Number(v).toFixed(n)}
async function api(path,body){const opt=body?{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams(body)}:{};const r=await fetch(path,opt);if(!r.ok){let msg=await r.text();try{const j=JSON.parse(msg);msg=j.message||msg}catch(e){}throw new Error(msg)}return r.json()}
async function setMode(device,mode){try{await api('/api/mode',{device,mode});showToast('Mode '+device+' diubah ke '+mode.toUpperCase());await refresh()}catch(e){showToast(e.message||'Gagal mengubah mode');await refresh()}}
async function setManual(device,state){try{const j=await api('/api/manual',{device,state});if(!j.ok){showToast(j.message||'Pilih mode MANUAL terlebih dahulu');await refresh();return}showToast(device+' '+state.toUpperCase());await refresh()}catch(e){showToast(e.message||'Perintah gagal dikirim');await refresh()}}
async function setManualSwitch(device,checked){await setManual(device,checked?'on':'off')}
function renderAct(device,on,auto){
  $(device+'State').textContent=on?'ON':'OFF';
  $(device+'Lamp').classList.toggle('on',!!on);
  $(device+'ModeBadge').textContent=auto?'OTOMATIS':'MANUAL';
  $(device+'ModeBadge').classList.toggle('warn',!auto);
  $(device+'Auto').classList.toggle('active',!!auto);
  $(device+'Manual').classList.toggle('active',!auto);
  $(device+'Switch').checked=!!on;
  $(device+'Switch').disabled=!!auto;
  $(device+'SwitchText').textContent=auto?(on?'ON · dikendalikan otomatis':'OFF · dikendalikan otomatis'):(on?'ON · manual aktif':'OFF · manual nonaktif');
  const hints={
    pump:['Pompa dikendalikan fuzzy berdasarkan kelembapan tanah. Switch terkunci dalam mode otomatis.','Mode manual: geser switch untuk menyalakan atau mematikan pompa.'],
    fan:['Kipas dikendalikan fuzzy berdasarkan suhu DHT22. Switch terkunci dalam mode otomatis.','Mode manual: geser switch untuk menyalakan atau mematikan kipas.'],
    phpump:['Pompa dolomit satu arah: AUTO memerlukan validasi probe tanah, konsentrasi suspensi, dan debit pompa.','Mode manual: pulsa 0,10 g; tetap perlu setelan suspensi/debit dan dibatasi total dosis serta jeda 7 hari.'],
    lamp:['Mode AUTO: fuzzy LDR menyalakan lampu saat gelap dan mematikannya saat terang. Indeks LDR bukan lux/PPFD.','Mode manual: geser switch untuk menyalakan atau mematikan lampu.']
  };
  $(device+'Hint').textContent=auto?hints[device][0]:hints[device][1];
}
async function refresh(){
  try{
    const d=await api('/api/status');
    $('connectionText').textContent='ESP32 Terhubung';$('connectionDot').style.background='var(--green)';
    $('temp').innerHTML=d.dhtValid?fmt(d.temperature,1)+'<span class="unit"> °C</span>':'--<span class="unit"> °C</span>';
    $('humidity').innerHTML=d.dhtValid?fmt(d.humidity,1)+'<span class="unit"> %</span>':'--<span class="unit"> %</span>';
    $('tempState').textContent=d.dhtValid?'DHT22 aktif · GPIO 21':'DHT22 belum terbaca';$('tempState').style.color=d.dhtValid?'var(--muted)':'var(--orange)';
    $('soil').innerHTML=fmt(d.soilPercent,1)+'<span class="unit"> %</span>';$('soilBar').style.width=Math.max(0,Math.min(100,d.soilPercent))+'%';$('soilAdc').textContent='ADC: '+d.soilADC+' · relatif';
    $('ldr').innerHTML=d.ldrADC+'<span class="unit"> ADC</span>';$('ldrState').textContent=d.ldrCalibrated?('Cahaya relatif: '+fmt(d.lightPercent,1)+' %'):'Kalibrasi ADC gelap/terang belum disetel';
    $('phValue').innerHTML=d.phValid?fmt(d.phValue,2)+'<span class="unit"> pH</span>':'--<span class="unit"> pH</span>';
    $('phAdc').textContent=d.phValid?('ADC median: '+fmt(d.phADC,1)+' · sebaran: '+fmt(d.phSpread,1)+' · '+d.phMilliVolts+' mV'):(d.phMeasuring?'DMS aktif · stabilisasi 10 detik':'Menunggu pembacaan DMS');
    $('phStatus').textContent=!d.phValid?(d.phMeasuring?'Mengukur':'Menunggu'):(!d.phInRange?'Di luar rentang':(d.phStable?'Stabil':'Tidak stabil'));
    $('phStatus').style.color=d.phValid?(d.phInRange&&d.phStable?'var(--green)':'var(--orange)'):'var(--muted)';
    $('phVolt').textContent=d.phInRange?'Rentang kalibrasi buffer 4.01–9.18':'Hasil di luar rentang kalibrasi perlu validasi';
    $('pumpFuzzy').innerHTML=fmt(d.pumpFuzzySeconds,2)+'<span class="unit"> detik</span>';
    $('fanFuzzy').innerHTML=d.dhtValid?fmt(d.fanFuzzySeconds,2)+'<span class="unit"> detik</span>':'--<span class="unit"> detik</span>';
    $('phPumpFuzzy').innerHTML=fmt(d.phPumpFuzzyGrams,2)+'<span class="unit"> gram</span>';
    $('phPumpFuzzyHint').textContent=(d.phPumpAutoAvailable?'AUTO siap jika pH stabil dan jeda selesai':'AUTO terkunci: validasi sensor tanah, konsentrasi, dan debit')+' · pH rendah '+d.phLowConfirmCount+'/'+d.phLowConfirmRequired+' sampel · total perintah '+fmt(d.phTotalDolomiteGrams,2)+'/'+fmt(d.phMaxDolomiteGrams,1)+' g'+(d.phDosingLockout?' · jeda 7 hari':'');
    $('lampFuzzy').innerHTML=d.lampFuzzyDemand===null?'--<span class="unit"> %</span>':fmt(d.lampFuzzyDemand,1)+'<span class="unit"> %</span>';
    $('lampFuzzyHint').textContent=d.ldrCalibrated?('Cahaya relatif: '+fmt(d.lightPercent,1)+'% · kebutuhan fuzzy ON ≥ 65%, OFF ≤ 35%'):'Kalibrasi LDR gelap/terang diperlukan';
    renderAct('pump',d.pumpOn,d.pumpAuto);
    renderAct('fan',d.fanOn,d.fanAuto);
    renderAct('phpump',d.phPumpOn,d.phPumpAuto);
    renderAct('lamp',d.lampOn,d.lampAuto);
  }catch(e){$('connectionText').textContent='ESP32 Terputus';$('connectionDot').style.background='var(--red)'}
}
refresh();setInterval(refresh,2000);
</script>
</body>
</html>
)SMARTFARMHTML";

void sendJsonStatus() {
  String json = "{";
  json += "\"soilADC\":" + String(soilADC) + ",";
  json += "\"soilPercent\":" + String(soilPercent, 1) + ",";
  json += "\"ldrADC\":" + String(ldrADC) + ",";
  json += "\"phADC\":" + (phDataValid ? String(phADC, 2) : String("null")) + ",";
  json += "\"phMilliVolts\":" + (phDataValid ? String(phMilliVolts) : String("null")) + ",";
  json += "\"phValue\":" + (phDataValid ? String(phValue, 2) : String("null")) + ",";
  json += "\"phValid\":" + String(phDataValid ? "true" : "false") + ",";
  json += "\"phInRange\":" + String(phInCalibrationRange ? "true" : "false") + ",";
  json += "\"phStable\":" + String(phSensorStable ? "true" : "false") + ",";
  json += "\"phSpread\":" + (isfinite(phADCSpread) ? String(phADCSpread, 1) : String("null")) + ",";
  json += "\"phMeasuring\":" + String(phMeasuring ? "true" : "false") + ",";
  json += "\"dhtValid\":" + String(dhtLastValid ? "true" : "false") + ",";
  json += "\"temperature\":" + String(isnan(temperatureC) ? 0.0 : temperatureC, 1) + ",";
  json += "\"humidity\":" + String(isnan(humidityAir) ? 0.0 : humidityAir, 1) + ",";
  json += "\"pumpFuzzySeconds\":" + String(lastPumpFuzzySeconds, 2) + ",";
  json += "\"fanFuzzySeconds\":" + String(lastFanFuzzySeconds, 2) + ",";
  json += "\"pumpOn\":" + String(pumpIsOn ? "true" : "false") + ",";
  json += "\"fanOn\":" + String(fanIsOn ? "true" : "false") + ",";
  json += "\"pumpAuto\":" + String(pumpAutoMode ? "true" : "false") + ",";
  json += "\"fanAuto\":" + String(fanAutoMode ? "true" : "false") + ",";
  json += "\"lightPercent\":" + (LDR_CALIBRATION_CONFIRMED && !isnan(lightPercent) ? String(lightPercent, 1) : String("null")) + ",";
  json += "\"ldrCalibrated\":" + String(LDR_CALIBRATION_CONFIRMED ? "true" : "false") + ",";
  json += "\"phPumpFuzzyGrams\":" + String(lastPHPumpFuzzyGrams, 3) + ",";
  json += "\"phTotalDolomiteGrams\":" + String(phTotalDolomiteGrams, 3) + ",";
  json += "\"phMaxDolomiteGrams\":" + String(PH_MAX_TOTAL_DOLOMITE_G, 1) + ",";
  json += "\"phDosingLockout\":" + String(phDosingLockoutPending ? "true" : "false") + ",";
  json += "\"phLowConfirmCount\":" + String(phLowConfirmCount) + ",";
  json += "\"phLowConfirmRequired\":" + String(PH_LOW_CONFIRM_SAMPLES) + ",";
  json += "\"lampFuzzyDemand\":" + (LDR_CALIBRATION_CONFIRMED && isfinite(lastLampFuzzyDemand) ? String(lastLampFuzzyDemand, 1) : String("null")) + ",";
  json += "\"phPumpOn\":" + String(phPumpIsOn ? "true" : "false") + ",";
  json += "\"lampOn\":" + String(lampIsOn ? "true" : "false") + ",";
  json += "\"phPumpAuto\":" + String(phPumpAutoMode ? "true" : "false") + ",";
  json += "\"lampAuto\":" + String(lampAutoMode ? "true" : "false") + ",";
  json += "\"phPumpAutoAvailable\":" + String(dolomiteAutoReady() ? "true" : "false");
  json += "}";
  server.send(200, "application/json", json);
}

void handleModeRequest() {
  String device = server.arg("device");
  String mode = server.arg("mode");
  mode.toLowerCase();
  bool automatic = (mode == "auto");

  if (mode != "auto" && mode != "manual") {
    server.send(400, "application/json", "{\"ok\":false,\"message\":\"Mode tidak valid\"}");
    return;
  }

  if (device == "pump") {
    setPumpMode(automatic);
  } else if (device == "fan") {
    setFanMode(automatic);
  } else if (device == "phpump") {
    if (automatic && !dolomiteAutoReady()) {
      server.send(409, "application/json", "{\"ok\":false,\"message\":\"AUTO dolomit terkunci. Validasi probe pada media tanah, isi konsentrasi suspensi (g/L), ukur debit suspensi (mL/menit), lalu konfirmasi konfigurasi.\"}");
      return;
    }
    setPHPumpMode(automatic);
  } else if (device == "lamp") {
    if (automatic && !LDR_CALIBRATION_CONFIRMED) {
      server.send(409, "application/json", "{\"ok\":false,\"message\":\"AUTO lampu terkunci. Kalibrasi LDR pada kondisi gelap dan terang terlebih dahulu.\"}");
      return;
    }
    setLampMode(automatic);
  } else {
    server.send(400, "application/json", "{\"ok\":false,\"message\":\"Perangkat tidak valid\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleManualRequest() {
  String device = server.arg("device");
  String state = server.arg("state");
  state.toLowerCase();
  bool turnOn = state == "on";
  if (state != "on" && state != "off") {
    server.send(400, "application/json", "{\"ok\":false,\"message\":\"Status tidak valid\"}");
    return;
  }

  if (device == "pump") {
    if (pumpAutoMode) { server.send(409, "application/json", "{\"ok\":false,\"message\":\"Ubah pompa ke mode MANUAL terlebih dahulu\"}"); return; }
    if (!setPumpManual(turnOn)) {
      server.send(429, "application/json", "{\"ok\":false,\"message\":\"Pompa air sedang aktif atau batas 4 siklus per jam tercapai.\"}");
      return;
    }
  } else if (device == "fan") {
    if (fanAutoMode) { server.send(409, "application/json", "{\"ok\":false,\"message\":\"Ubah kipas ke mode MANUAL terlebih dahulu\"}"); return; }
    setFanManual(turnOn);
  } else if (device == "phpump") {
    if (phPumpAutoMode) { server.send(409, "application/json", "{\"ok\":false,\"message\":\"Ubah pompa pH ke mode MANUAL terlebih dahulu\"}"); return; }
    if (!setPHPumpManual(turnOn)) {
      server.send(409, "application/json", "{\"ok\":false,\"message\":\"Pompa dolomit terkunci: validasi konfigurasi, batas total dosis, dan jeda 7 hari wajib dipenuhi.\"}");
      return;
    }
  } else if (device == "lamp") {
    if (lampAutoMode) { server.send(409, "application/json", "{\"ok\":false,\"message\":\"Ubah lampu ke mode MANUAL terlebih dahulu\"}"); return; }
    setLampManual(turnOn);
  } else {
    server.send(400, "application/json", "{\"ok\":false,\"message\":\"Perangkat tidak valid\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true}");
}

void setupWebServer() {
  WiFi.mode(WIFI_AP);
  bool apStarted = WiFi.softAP(WIFI_AP_SSID, WIFI_AP_PASSWORD);
  Serial.println();
  Serial.println("===== WIFI SMART FARMING =====");
  Serial.print("Access Point: "); Serial.println(apStarted ? "AKTIF" : "GAGAL");
  Serial.print("SSID        : "); Serial.println(WIFI_AP_SSID);
  Serial.print("Password    : "); Serial.println(WIFI_AP_PASSWORD);
  Serial.print("Dashboard   : http://"); Serial.println(WiFi.softAPIP());

  server.on("/", HTTP_GET, []() {
    server.send_P(200, "text/html", DASHBOARD_HTML);
  });
  server.on("/api/status", HTTP_GET, sendJsonStatus);
  server.on("/api/mode", HTTP_POST, handleModeRequest);
  server.on("/api/manual", HTTP_POST, handleManualRequest);
  server.onNotFound([]() {
    server.send(404, "text/plain", "Halaman tidak ditemukan");
  });
  server.begin();
  Serial.println("Web server siap.");
}

// ============================================================
// BACA SENSOR, HITUNG FUZZY, DAN PUTUSKAN AKTUATOR
// ============================================================

void readSensorsAndControl() {
  unsigned long now = millis();

  // Sensor analog
  soilADC = readAnalogAverage(PIN_SOIL);
  ldrADC = readAnalogAverage(PIN_LDR);
  soilPercentRaw = calibrateSoilPercent(soilADC);
  if (!soilFilterInitialized) {
    soilPercent = soilPercentRaw;
    soilFilterInitialized = true;
  } else {
    soilPercent = SOIL_FILTER_ALPHA * soilPercentRaw +
                  (1.0f - SOIL_FILTER_ALPHA) * soilPercent;
  }
  lightPercentRaw = calibrateLightPercent(ldrADC);
  if (isfinite(lightPercentRaw)) {
    if (!lightFilterInitialized) {
      lightPercent = lightPercentRaw;
      lightFilterInitialized = true;
    } else {
      lightPercent = LDR_FILTER_ALPHA * lightPercentRaw +
                     (1.0f - LDR_FILTER_ALPHA) * lightPercent;
    }
  } else {
    lightPercent = NAN;
    lightFilterInitialized = false;
  }

  // DHT22
  float newHumidity = dht.readHumidity();
  float newTemperature = dht.readTemperature();

  bool dhtValid = !isnan(newHumidity) && !isnan(newTemperature);
  dhtLastValid = dhtValid;
  if (dhtValid) {
    humidityAir = newHumidity;
    temperatureC = newTemperature;
  }

  // Hasil monitoring
  Serial.println();
  Serial.println("================ SENSOR ================");
  Serial.print("Soil ADC             : "); Serial.println(soilADC);
  Serial.print("Kelembapan tanah     : "); Serial.print(soilPercent, 1); Serial.println(" % (relatif)");
  Serial.print("LDR ADC              : "); Serial.println(ldrADC);
  if (LDR_CALIBRATION_CONFIRMED && !isnan(lightPercent)) {
    Serial.print("Cahaya relatif       : "); Serial.print(lightPercent, 1); Serial.println(" %");
  } else {
    Serial.println("Cahaya relatif       : belum dikalibrasi (gelap/terang)");
  }
  if (phDataValid) {
    Serial.print("pH ADC rata-rata     : "); Serial.println(phADC, 2);
    Serial.print("pH tegangan          : "); Serial.print(phMilliVolts); Serial.println(" mV");
    Serial.print("Estimasi pH tanah    : "); Serial.println(phValue, 2);
    Serial.print("Rentang kalibrasi    : "); Serial.println(phInCalibrationRange ? "YA" : "TIDAK - perlu validasi");
  } else {
    Serial.println(phMeasuring ? "Sensor pH DMS sedang stabilisasi..." : "Sensor pH DMS menunggu pengukuran berkala.");
  }

  if (dhtValid) {
    Serial.print("Suhu udara           : "); Serial.print(temperatureC, 1); Serial.println(" C");
    Serial.print("Kelembapan udara     : "); Serial.print(humidityAir, 1); Serial.println(" %");
  } else {
    Serial.println("DHT22                : Gagal membaca; keputusan fuzzy kipas dilewati pada siklus ini.");
  }

  // Fuzzy pompa
  float pumpSeconds = fuzzyPumpDuration(soilPercent);
  lastPumpFuzzySeconds = pumpSeconds;
  Serial.print("Output fuzzy pompa   : "); Serial.print(pumpSeconds, 2); Serial.println(" detik");

  if (pumpAutoMode && !pumpIsOn && pumpSeconds >= 1.0 &&
      elapsed(now, lastPumpOffAt, PUMP_SOAK_MS) && pumpRateLimitAllows(now)) {
    unsigned long duration = (unsigned long)(pumpSeconds * 1000.0f + 0.5f);
    if (duration > PUMP_MAX_AUTO_ON_MS) duration = PUMP_MAX_AUTO_ON_MS;
    startPump(duration);
  }

  // Fuzzy kipas hanya dihitung jika pembacaan suhu DHT valid.
  if (dhtValid) {
    float fanSeconds = fuzzyFanDuration(temperatureC);
    lastFanFuzzySeconds = fanSeconds;
    Serial.print("Output fuzzy kipas   : "); Serial.print(fanSeconds, 2); Serial.println(" detik");

    if (fanAutoMode && !fanIsOn && fanSeconds >= 1.0 &&
        elapsed(now, lastFanOffAt, FAN_MIN_OFF_MS)) {
      unsigned long duration = (unsigned long)(fanSeconds * 1000.0 + 0.5);
      startFan(duration);
    }
  }

  // Fuzzy lampu: hasil berupa kebutuhan cahaya 0..100%, lalu mengendalikan relay.
  if (LDR_CALIBRATION_CONFIRMED && isfinite(lightPercent)) {
    lastLampFuzzyDemand = fuzzyLampDemand(lightPercent);
    Serial.print("Kebutuhan fuzzy lampu: "); Serial.print(lastLampFuzzyDemand, 1); Serial.println(" %");
    updateLampAutomaticControl(lastLampFuzzyDemand, true, now);
  } else {
    lastLampFuzzyDemand = NAN;
    Serial.println("Fuzzy lampu          : LDR tidak valid / belum dikalibrasi");
    updateLampAutomaticControl(NAN, false, now);
  }

  // Evaluasi fuzzy pH hanya saat ada sampel baru, stabil, dan dalam rentang kalibrasi.
  // Pompa pH-up tidak pernah bekerja pada pH >= 5.8 atau pH > 6.5.
  if (phNewSampleAvailable) {
    phNewSampleAvailable = false;
    updateDolomiteLockout();

    // Konfirmasi dua pembacaan rendah yang stabil. Sampel invalid, tidak stabil,
    // di luar kurva buffer, atau sudah mencapai target akan menghapus hitungan.
    bool lowPHConfirmedCandidate = phDataValid && phSensorStable &&
      phInCalibrationRange && isfinite(phValue) &&
      phValue < PH_DOSE_TRIGGER && !phDosingLockoutPending;
    if (lowPHConfirmedCandidate) {
      if (phLowConfirmCount < PH_LOW_CONFIRM_SAMPLES) phLowConfirmCount++;
    } else {
      phLowConfirmCount = 0;
    }

    lastPHPumpFuzzyGrams = fuzzyDolomiteDoseGrams(phValue);
    lastPHPumpFuzzySeconds = calculateDolomitePumpSeconds(lastPHPumpFuzzyGrams);
    Serial.print("Fuzzy dosis dolomit : "); Serial.print(lastPHPumpFuzzyGrams, 3); Serial.println(" gram");
    Serial.print("Konfirmasi pH rendah: "); Serial.print(phLowConfirmCount);
    Serial.print("/"); Serial.println(PH_LOW_CONFIRM_SAMPLES);
    Serial.print("Estimasi waktu pompa: "); Serial.print(lastPHPumpFuzzySeconds, 2); Serial.println(" detik");

    if (phPumpAutoMode && dolomiteAutoReady() && !phDosingLockoutPending &&
        phLowConfirmCount >= PH_LOW_CONFIRM_SAMPLES &&
        phTotalDolomiteGrams < PH_MAX_TOTAL_DOLOMITE_G) {
      if (startDolomiteDose(lastPHPumpFuzzyGrams)) phLowConfirmCount = 0;
    }
  }
  if (phDataValid && phValue >= PH_TARGET_UPPER_LIMIT) {
    Serial.println("PERINGATAN: pH di atas rentang kangkung. Pompa pH-UP tetap OFF.");
  }

  Serial.print("Status pompa         : "); Serial.println(pumpIsOn ? "ON" : "OFF");
  Serial.print("Status kipas         : "); Serial.println(fanIsOn ? "ON" : "OFF");
  Serial.print("Status pompa pH      : "); Serial.println(phPumpIsOn ? "ON" : "OFF");
  Serial.print("Status lampu         : "); Serial.println(lampIsOn ? "ON" : "OFF");
  Serial.print("Mode pompa           : "); Serial.println(pumpAutoMode ? "AUTO" : "MANUAL");
  Serial.print("Mode kipas           : "); Serial.println(fanAutoMode ? "AUTO" : "MANUAL");
  Serial.print("Mode pompa pH        : "); Serial.println(phPumpAutoMode ? "AUTO" : "MANUAL");
  Serial.print("Mode lampu           : "); Serial.println(lampAutoMode ? "AUTO" : "MANUAL");
  Serial.println("=========================================");
}

// ============================================================
// SETUP
// ============================================================
void setup() {
  Serial.begin(115200);
  dht.begin();

  smartFarmPrefs.begin("smartfarm", false);
  if (RESET_DOSE_COUNTER_ON_STARTUP) {
    smartFarmPrefs.putFloat("phDoseG", 0.0f);
    smartFarmPrefs.putBool("phLock", false);
    Serial.println("NVS: penghitung dosis dolomit direset untuk pot baru.");
  }
  phTotalDolomiteGrams = smartFarmPrefs.getFloat("phDoseG", 0.0f);
  if (!isfinite(phTotalDolomiteGrams) || phTotalDolomiteGrams < 0.0f) {
    phTotalDolomiteGrams = 0.0f;
    smartFarmPrefs.putFloat("phDoseG", 0.0f);
  }
  if (phTotalDolomiteGrams > PH_MAX_TOTAL_DOLOMITE_G) {
    phTotalDolomiteGrams = PH_MAX_TOTAL_DOLOMITE_G;
  }
  phDosingLockoutPending = smartFarmPrefs.getBool("phLock", false);

  // ADC ESP32 klasik: resolusi 12-bit (0-4095).
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_LDR, ADC_11db);
  analogSetPinAttenuation(PIN_SOIL, ADC_11db);
  analogSetPinAttenuation(PIN_PH_ANALOG, ADC_11db);

  pinMode(PIN_DMS_ENABLE, OUTPUT);
  digitalWrite(PIN_DMS_ENABLE, HIGH); // DMS nonaktif saat startup

  // Set relay ke kondisi OFF saat startup.
  digitalWrite(PIN_RELAY_FAN, RELAY_ACTIVE_LOW ? HIGH : LOW);
  digitalWrite(PIN_RELAY_PUMP, RELAY_ACTIVE_LOW ? HIGH : LOW);
  digitalWrite(PIN_RELAY_PH_PUMP, RELAY_ACTIVE_LOW ? HIGH : LOW);
  digitalWrite(PIN_RELAY_LAMP, RELAY_ACTIVE_LOW ? HIGH : LOW);
  pinMode(PIN_RELAY_FAN, OUTPUT);
  pinMode(PIN_RELAY_PUMP, OUTPUT);
  pinMode(PIN_RELAY_PH_PUMP, OUTPUT);
  pinMode(PIN_RELAY_LAMP, OUTPUT);
  writeRelay(PIN_RELAY_FAN, false);
  writeRelay(PIN_RELAY_PUMP, false);
  writeRelay(PIN_RELAY_PH_PUMP, false);
  writeRelay(PIN_RELAY_LAMP, false);

  unsigned long now = millis();
  // Izinkan keputusan aktuator pertama langsung setelah pembacaan pertama.
  lastPumpOffAt = now - PUMP_SOAK_MS;
  lastFanOffAt = now - FAN_MIN_OFF_MS;
  // Nilai lockout dipulihkan dari NVS setelah reboot.
  if (phDosingLockoutPending) lastPHPumpOffAt = now;
  else lastPHPumpOffAt = now - PH_MIXING_WAIT_MS;
  lastLampOffAt = now - LAMP_MIN_OFF_MS;
  lastSensorReadAt = now - SENSOR_INTERVAL_MS;
  lastPHMeasurementAt = now - PH_READ_INTERVAL_MS; // pengukuran pH pertama segera dimulai

  Serial.println();
  Serial.println("============================================");
  Serial.println(" ESP32 SMART FARMING - FUZZY SUGENO");
  Serial.println(" Pompa air: Soil moisture | Kipas: Suhu DHT22");
  Serial.println(" Pompa dolomit: pH-UP satu arah; AUTO terkunci sampai validasi sensor/debit");
  Serial.println(" Lampu: AUTO berbasis fuzzy LDR + histeresis; MANUAL tersedia");
  Serial.println(" DMS Enable: GPIO13 LOW aktif, HIGH nonaktif");
  Serial.print(" Total dosis dolomit tersimpan: "); Serial.print(phTotalDolomiteGrams, 3); Serial.println(" g");
  Serial.println(" Relay 1: GPIO25 kipas, GPIO27 pompa air");
  Serial.println(" Relay 2: GPIO26 pompa pH, GPIO14 lampu");
  Serial.println(" Dashboard: Wi-Fi AP, buka http://192.168.4.1");
  Serial.println("============================================");

  setupWebServer();
}

// ============================================================
// LOOP
// ============================================================
void loop() {
  server.handleClient();
  processActuatorTimers();
  updateDolomiteLockout();
  updatePHSensor();

  unsigned long now = millis();
  if (elapsed(now, lastSensorReadAt, SENSOR_INTERVAL_MS)) {
    lastSensorReadAt = now;
    readSensorsAndControl();
  }
}