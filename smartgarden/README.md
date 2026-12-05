# Web Monitoring & Analisis — Smart Garden Kangkung

FastAPI + SQLite + HTML (Chart.js). Fitur: monitoring sensor, input dan hapus data tanaman, uji statistik (SciPy), Q-Q plot (unduh PNG), ekspor CSV.

## Cara menjalankan
Butuh **Python 3.10+** (https://www.python.org/downloads/ — centang "Add Python to PATH" di Windows).

1. Ekstrak zip, buka terminal/CMD di folder `smartgarden`.
2. Buat virtual environment dan pasang paket:
   - Windows : `python -m venv venv` lalu `venv\Scripts\activate` lalu `pip install -r requirements.txt`
   - Linux/Mac: `python3 -m venv venv` lalu `source venv/bin/activate` lalu `pip install -r requirements.txt`
3. (Disarankan) atur API key dan tanggal tanam sebelum pertama kali jalan:
   - Windows : `set API_KEY=kunci-rahasia-anda` dan `set PLANTING_DATE=2026-12-01`
   - Linux/Mac: `export API_KEY=kunci-rahasia-anda PLANTING_DATE=2026-12-01`
4. Jalankan: `uvicorn app.main:app --host 0.0.0.0 --port 8000`
5. Buka http://localhost:8000 di browser. Dokumentasi API otomatis: http://localhost:8000/docs
   (Grafik memakai Chart.js dari CDN, jadi browser perlu internet.)

## Coba dengan data dummy (opsional)
Pakai database terpisah agar data asli tidak tercampur:
- Windows : `set DB_PATH=demo.db` lalu `python seed_demo.py` lalu `uvicorn app.main:app --port 8000`
- Linux/Mac: `DB_PATH=demo.db python seed_demo.py && DB_PATH=demo.db uvicorn app.main:app --port 8000`
Lalu tab Analisis → "Hitung analisis". Untuk data asli, jalankan tanpa `DB_PATH` (file `smartgarden.db`).

## Menghubungkan ESP32
1. Buka `esp32/esp32_sender.ino` di Arduino IDE, isi WiFi, `URL` (IP komputer server, cek dengan `ipconfig` / `ip a`), dan `API_KEY` (sama dengan server).
2. Sesuaikan pin dan kalibrasi sensor tanah (`SOIL_DRY`, `SOIL_WET`). Contoh memakai DHT22 + soil moisture analog + status lampu ON/OFF.
3. ESP32 dan komputer harus satu jaringan; izinkan port 8000 di firewall.
4. Tes tanpa ESP32:
   `curl -X POST http://localhost:8000/api/sensor -H "Content-Type: application/json" -H "X-API-Key: kunci-rahasia-anda" -d "{\"air_temp_c\":27.5,\"air_humidity_pct\":70,\"soil_moisture_pct\":60,\"light_status\":\"ON\"}"`

## Catatan
- **Data pertumbuhan dicatat ringkasan:** satu nilai per kelompok per HST (tinggi dan jumlah daun, mis. rata-rata tanaman yang diukur). Angka 5 tanaman hanya acuan. Form data individu per tanaman bersifat opsional.
- **Uji statistik** butuh minimal 2 data individu per kelompok. Bobot panen tetap per tanaman, jadi uji bobot segar bisa dihitung. Tinggi dan daun hanya diuji bila data individu (mis. pengukuran akhir 30 HST) diisi; jika tidak, tampil "Belum dapat diuji" dan grafik pertumbuhan hanya memuat rata-rata tanpa SD.
- Sampel otomatis dibuat: A1–A5 (Smart Garden) dan B1–B5 (Konvensional) saat database pertama dibuat.
- Analisis memakai nilai terakhir tiap tanaman (tinggi, daun) dan bobot panen, n = 5 per kelompok. Hasil bersifat indikatif karena 1 pot per kelompok (sesuai subbab 2.4.2).
- Input data dan analisis tidak memakai login; API key hanya melindungi pengiriman sensor. Jangan buka ke internet tanpa tambahan keamanan.
