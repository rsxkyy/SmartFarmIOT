"""Data DUMMY untuk mencoba tampilan. Jalankan hanya dengan DB terpisah:
   Windows : set DB_PATH=demo.db && python seed_demo.py
   Linux/Mac: DB_PATH=demo.db python seed_demo.py"""
import random
from datetime import datetime, timedelta
from app.main import db, now
c = db(); random.seed(1)
for code in [f"{g}{i}" for g in "AB" for i in range(1, 6)]:
    pid = c.execute("SELECT id FROM plants WHERE sample_code=?", (code,)).fetchone()["id"]
    k = 1.15 if code[0] == "A" else 1.0
    for hst in range(3, 31, 2):
        c.execute("INSERT OR REPLACE INTO growth_measurements(plant_id,hst,measured_at,height_cm,leaf_count) VALUES(?,?,?,?,?)",
                  (pid, hst, now(), round(k * (2 + 0.9 * hst) + random.gauss(0, 1), 1), int(k * (2 + hst / 4) + random.randint(-1, 1))))
    c.execute("INSERT OR REPLACE INTO harvests(plant_id,harvested_at,fresh_weight_g) VALUES(?,?,?)", (pid, now(), round(k * 18 + random.gauss(0, 2), 1)))
for m in range(0, 24 * 60, 10):
    t = (datetime.now() - timedelta(minutes=m)).strftime("%Y-%m-%d %H:%M:%S")
    c.execute("INSERT INTO sensor_readings(recorded_at,air_temp_c,air_humidity_pct,soil_moisture_pct,light_status) VALUES(?,?,?,?,?)",
              (t, round(27 + random.gauss(0, .5), 1), round(70 + random.gauss(0, 2), 1), round(60 + random.gauss(0, 3), 1), "ON"))
c.commit(); print("Data demo dimasukkan.")
