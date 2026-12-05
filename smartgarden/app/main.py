import csv, io, os, sqlite3
from datetime import date, datetime, timedelta
from typing import Optional

import numpy as np
from fastapi import FastAPI, Header, HTTPException
from fastapi.responses import FileResponse, StreamingResponse
from pydantic import BaseModel
from scipy import stats

BASE = os.path.dirname(os.path.abspath(__file__))
DB = os.getenv("DB_PATH", "smartgarden.db")
API_KEY = os.getenv("API_KEY", "ganti-api-key-ini")
PLANTING_DATE = os.getenv("PLANTING_DATE", date.today().isoformat())

SCHEMA = """
CREATE TABLE IF NOT EXISTS plant_groups(id INTEGER PRIMARY KEY, code TEXT UNIQUE NOT NULL, name TEXT NOT NULL, location TEXT);
CREATE TABLE IF NOT EXISTS plants(id INTEGER PRIMARY KEY, group_id INTEGER NOT NULL REFERENCES plant_groups(id), sample_code TEXT UNIQUE NOT NULL, planting_date DATE NOT NULL);
CREATE TABLE IF NOT EXISTS growth_measurements(id INTEGER PRIMARY KEY, plant_id INTEGER NOT NULL REFERENCES plants(id), hst INTEGER NOT NULL, measured_at DATETIME NOT NULL, height_cm REAL NOT NULL, leaf_count INTEGER NOT NULL, UNIQUE(plant_id, hst));
CREATE TABLE IF NOT EXISTS group_growth(id INTEGER PRIMARY KEY, group_id INTEGER NOT NULL REFERENCES plant_groups(id), hst INTEGER NOT NULL, measured_at DATETIME NOT NULL, height_cm REAL NOT NULL, leaf_count REAL NOT NULL, n_measured INTEGER, UNIQUE(group_id, hst));
CREATE TABLE IF NOT EXISTS harvests(id INTEGER PRIMARY KEY, plant_id INTEGER UNIQUE NOT NULL REFERENCES plants(id), harvested_at DATETIME NOT NULL, fresh_weight_g REAL NOT NULL);
CREATE TABLE IF NOT EXISTS sensor_readings(id INTEGER PRIMARY KEY, recorded_at DATETIME NOT NULL, air_temp_c REAL, air_humidity_pct REAL, soil_moisture_pct REAL, light_status TEXT, light_lux REAL);
CREATE INDEX IF NOT EXISTS idx_sensor_time ON sensor_readings(recorded_at);
CREATE TABLE IF NOT EXISTS field_observations(id INTEGER PRIMARY KEY, group_id INTEGER NOT NULL REFERENCES plant_groups(id), observed_date DATE NOT NULL, air_temp_c REAL, air_humidity_pct REAL, rainfall_mm REAL, pest_notes TEXT, event_notes TEXT);
CREATE TABLE IF NOT EXISTS analysis_results(id INTEGER PRIMARY KEY, parameter TEXT NOT NULL,
 mean_a REAL, sd_a REAL, min_a REAL, max_a REAL, mean_b REAL, sd_b REAL, min_b REAL, max_b REAL,
 diff REAL, diff_pct REAL, shapiro_p_a REAL, shapiro_p_b REAL, levene_p REAL, test_used TEXT,
 statistic REAL, p_value REAL, effect_size REAL, effect_type TEXT, significant INTEGER, computed_at DATETIME NOT NULL);
"""

def db():
    c = sqlite3.connect(DB)
    c.row_factory = sqlite3.Row
    c.execute("PRAGMA foreign_keys=ON")
    return c

def now():
    return datetime.now().strftime("%Y-%m-%d %H:%M:%S")

def init():
    c = db()
    c.executescript(SCHEMA)
    if not c.execute("SELECT 1 FROM plant_groups").fetchone():
        c.executemany("INSERT INTO plant_groups(id,code,name,location) VALUES(?,?,?,?)",
                      [(1, "A", "Smart Garden Indoor IoT", "Dalam ruangan"), (2, "B", "Konvensional", "Luar ruangan")])
        for gid, code in ((1, "A"), (2, "B")):
            for i in range(1, 6):
                c.execute("INSERT INTO plants(group_id,sample_code,planting_date) VALUES(?,?,?)", (gid, f"{code}{i}", PLANTING_DATE))
    c.commit(); c.close()

init()
app = FastAPI(title="Smart Garden Kangkung")

class SensorIn(BaseModel):
    air_temp_c: Optional[float] = None
    air_humidity_pct: Optional[float] = None
    soil_moisture_pct: Optional[float] = None
    light_status: Optional[str] = None
    light_lux: Optional[float] = None
    recorded_at: Optional[str] = None

class GrowthIn(BaseModel):
    sample_code: str
    hst: int
    height_cm: float
    leaf_count: int
    measured_at: Optional[str] = None

class GroupGrowthIn(BaseModel):
    group_code: str
    hst: int
    height_cm: float
    leaf_count: float
    n_measured: Optional[int] = 5
    measured_at: Optional[str] = None

class HarvestIn(BaseModel):
    sample_code: str
    fresh_weight_g: float
    harvested_at: Optional[str] = None

class ObsIn(BaseModel):
    group_code: str
    observed_date: str
    air_temp_c: Optional[float] = None
    air_humidity_pct: Optional[float] = None
    rainfall_mm: Optional[float] = None
    pest_notes: Optional[str] = None
    event_notes: Optional[str] = None

def plant_id(c, code):
    r = c.execute("SELECT id FROM plants WHERE sample_code=?", (code,)).fetchone()
    if not r:
        raise HTTPException(404, f"Kode sampel '{code}' tidak ditemukan")
    return r["id"]

@app.get("/")
def index():
    return FileResponse(os.path.join(BASE, "index.html"))

@app.get("/api/plants")
def plants():
    c = db()
    return [dict(r) for r in c.execute("SELECT p.sample_code, g.code grp FROM plants p JOIN plant_groups g ON g.id=p.group_id ORDER BY p.sample_code")]

# ---- sensor ----
@app.post("/api/sensor")
def post_sensor(s: SensorIn, x_api_key: str = Header(None)):
    if x_api_key != API_KEY:
        raise HTTPException(401, "API key salah")
    c = db()
    c.execute("INSERT INTO sensor_readings(recorded_at,air_temp_c,air_humidity_pct,soil_moisture_pct,light_status,light_lux) VALUES(?,?,?,?,?,?)",
              (s.recorded_at or now(), s.air_temp_c, s.air_humidity_pct, s.soil_moisture_pct, s.light_status, s.light_lux))
    c.commit()
    return {"ok": True}

@app.get("/api/sensor/latest")
def sensor_latest():
    r = db().execute("SELECT * FROM sensor_readings ORDER BY recorded_at DESC LIMIT 1").fetchone()
    return dict(r) if r else {}

@app.get("/api/sensor")
def sensor_history(hours: int = 24):
    cut = (datetime.now() - timedelta(hours=hours)).strftime("%Y-%m-%d %H:%M:%S")
    rows = db().execute("SELECT * FROM sensor_readings WHERE recorded_at>=? ORDER BY recorded_at DESC LIMIT 2000", (cut,)).fetchall()
    return [dict(r) for r in reversed(rows)]

# ---- data tanaman ----
@app.post("/api/growth")
def post_growth(g: GrowthIn):
    c = db()
    c.execute("""INSERT INTO growth_measurements(plant_id,hst,measured_at,height_cm,leaf_count) VALUES(?,?,?,?,?)
                 ON CONFLICT(plant_id,hst) DO UPDATE SET height_cm=excluded.height_cm, leaf_count=excluded.leaf_count, measured_at=excluded.measured_at""",
              (plant_id(c, g.sample_code), g.hst, g.measured_at or now(), g.height_cm, g.leaf_count))
    c.commit()
    return {"ok": True}

@app.get("/api/growth")
def get_growth():
    return [dict(r) for r in db().execute("""SELECT g.code grp, p.sample_code, m.hst, m.height_cm, m.leaf_count, m.measured_at
        FROM growth_measurements m JOIN plants p ON p.id=m.plant_id JOIN plant_groups g ON g.id=p.group_id ORDER BY m.id DESC LIMIT 200""")]

@app.delete("/api/growth/{sample_code}/{hst}")
def delete_growth(sample_code: str, hst: int):
    c = db()
    cur = c.execute("DELETE FROM growth_measurements WHERE plant_id=? AND hst=?", (plant_id(c, sample_code), hst))
    c.commit()
    if cur.rowcount == 0:
        raise HTTPException(404, "Data tidak ditemukan")
    return {"ok": True}

def group_id(c, code):
    r = c.execute("SELECT id FROM plant_groups WHERE code=?", (code.upper(),)).fetchone()
    if not r:
        raise HTTPException(404, "Kelompok tidak ditemukan")
    return r["id"]

@app.post("/api/group-growth")
def post_group_growth(g: GroupGrowthIn):
    c = db()
    c.execute("""INSERT INTO group_growth(group_id,hst,measured_at,height_cm,leaf_count,n_measured) VALUES(?,?,?,?,?,?)
                 ON CONFLICT(group_id,hst) DO UPDATE SET height_cm=excluded.height_cm, leaf_count=excluded.leaf_count,
                 n_measured=excluded.n_measured, measured_at=excluded.measured_at""",
              (group_id(c, g.group_code), g.hst, g.measured_at or now(), g.height_cm, g.leaf_count, g.n_measured))
    c.commit()
    return {"ok": True}

@app.get("/api/group-growth")
def get_group_growth():
    return [dict(r) for r in db().execute("""SELECT g.code grp, gg.hst, gg.height_cm, gg.leaf_count, gg.n_measured, gg.measured_at
        FROM group_growth gg JOIN plant_groups g ON g.id=gg.group_id ORDER BY gg.measured_at DESC, gg.id DESC LIMIT 200""")]

@app.delete("/api/group-growth/{group_code}/{hst}")
def delete_group_growth(group_code: str, hst: int):
    c = db()
    cur = c.execute("DELETE FROM group_growth WHERE group_id=? AND hst=?", (group_id(c, group_code), hst))
    c.commit()
    if cur.rowcount == 0:
        raise HTTPException(404, "Data tidak ditemukan")
    return {"ok": True}

@app.get("/api/growth/summary")
def growth_summary():
    c = db(); d = {}
    for r in c.execute("""SELECT g.code grp, m.hst, m.height_cm h, m.leaf_count l FROM growth_measurements m
        JOIN plants p ON p.id=m.plant_id JOIN plant_groups g ON g.id=p.group_id"""):
        d.setdefault((r["grp"], r["hst"]), []).append((r["h"], r["l"]))
    out = {}
    sd = lambda x: float(x.std(ddof=1)) if len(x) > 1 else None
    for (grp, hst), v in d.items():   # data individu diutamakan bila ada
        a = np.array(v, float)
        out[(grp, hst)] = {"grp": grp, "hst": hst, "n": len(v), "h_mean": float(a[:, 0].mean()), "h_sd": sd(a[:, 0]),
                           "l_mean": float(a[:, 1].mean()), "l_sd": sd(a[:, 1]), "src": "individu"}
    for r in c.execute("""SELECT g.code grp, gg.hst, gg.height_cm h, gg.leaf_count l, gg.n_measured n FROM group_growth gg
        JOIN plant_groups g ON g.id=gg.group_id"""):
        out.setdefault((r["grp"], r["hst"]), {"grp": r["grp"], "hst": r["hst"], "n": r["n"], "h_mean": r["h"], "h_sd": None,
                                              "l_mean": r["l"], "l_sd": None, "src": "ringkasan"})
    return sorted(out.values(), key=lambda x: (x["grp"], x["hst"]))

@app.post("/api/harvest")
def post_harvest(h: HarvestIn):
    c = db()
    c.execute("""INSERT INTO harvests(plant_id,harvested_at,fresh_weight_g) VALUES(?,?,?)
                 ON CONFLICT(plant_id) DO UPDATE SET fresh_weight_g=excluded.fresh_weight_g, harvested_at=excluded.harvested_at""",
              (plant_id(c, h.sample_code), h.harvested_at or now(), h.fresh_weight_g))
    c.commit()
    return {"ok": True}

@app.post("/api/observations")
def post_obs(o: ObsIn):
    c = db()
    g = c.execute("SELECT id FROM plant_groups WHERE code=?", (o.group_code,)).fetchone()
    if not g:
        raise HTTPException(404, "Kelompok tidak ditemukan")
    c.execute("INSERT INTO field_observations(group_id,observed_date,air_temp_c,air_humidity_pct,rainfall_mm,pest_notes,event_notes) VALUES(?,?,?,?,?,?,?)",
              (g["id"], o.observed_date, o.air_temp_c, o.air_humidity_pct, o.rainfall_mm, o.pest_notes, o.event_notes))
    c.commit()
    return {"ok": True}

# ---- analisis statistik ----
def clean(x):
    if isinstance(x, str) or x is None:
        return x
    return float(x) if np.isfinite(x) else None

def compare(a, b):
    a, b = np.array(a, float), np.array(b, float)
    r = {}
    for k, v in (("a", a), ("b", b)):
        r[f"mean_{k}"], r[f"sd_{k}"] = v.mean(), v.std(ddof=1)
        r[f"min_{k}"], r[f"max_{k}"] = v.min(), v.max()
        r[f"shapiro_p_{k}"] = stats.shapiro(v).pvalue if len(v) >= 3 else None
    r["levene_p"] = stats.levene(a, b).pvalue
    r["diff"] = r["mean_a"] - r["mean_b"]
    r["diff_pct"] = r["diff"] / r["mean_b"] * 100 if r["mean_b"] else None
    n1, n2 = len(a), len(b)
    normal = all(r[f"shapiro_p_{k}"] is not None and r[f"shapiro_p_{k}"] >= 0.05 for k in "ab")
    if normal:
        welch = bool(r["levene_p"] < 0.05)
        t = stats.ttest_ind(a, b, equal_var=not welch)
        r["test_used"] = "Welch's t-Test" if welch else "Independent Samples t-Test"
        r["statistic"], r["p_value"] = t.statistic, t.pvalue
        sp = np.sqrt(((n1 - 1) * r["sd_a"] ** 2 + (n2 - 1) * r["sd_b"] ** 2) / (n1 + n2 - 2))
        r["effect_size"], r["effect_type"] = (r["diff"] / sp if sp else None), "Cohen's d"
    else:
        u = stats.mannwhitneyu(a, b, alternative="two-sided")
        mu, sd = n1 * n2 / 2, np.sqrt(n1 * n2 * (n1 + n2 + 1) / 12)
        r["test_used"], r["statistic"], r["p_value"] = "Mann-Whitney U", u.statistic, u.pvalue
        r["effect_size"], r["effect_type"] = abs(u.statistic - mu) / sd / np.sqrt(n1 + n2), "r"
    r = {k: clean(v) for k, v in r.items()}
    r["significant"] = int(r["p_value"] is not None and r["p_value"] < 0.05)
    return r

def final_values():
    c = db()
    out = {p: {"A": [], "B": []} for p in ("height", "leaf_count", "fresh_weight")}
    for r in c.execute("""SELECT g.code grp, m.height_cm h, m.leaf_count l FROM growth_measurements m
        JOIN plants p ON p.id=m.plant_id JOIN plant_groups g ON g.id=p.group_id
        WHERE m.hst=(SELECT MAX(hst) FROM growth_measurements WHERE plant_id=p.id)"""):
        out["height"][r["grp"]].append(r["h"]); out["leaf_count"][r["grp"]].append(r["l"])
    for r in c.execute("""SELECT g.code grp, h.fresh_weight_g w FROM harvests h JOIN plants p ON p.id=h.plant_id
        JOIN plant_groups g ON g.id=p.group_id"""):
        out["fresh_weight"][r["grp"]].append(r["w"])
    return out

@app.post("/api/analysis/run")
def run_analysis():
    results = []
    for param, g in final_values().items():
        if len(g["A"]) >= 2 and len(g["B"]) >= 2:
            r = compare(g["A"], g["B"])
            r["parameter"], r["computed_at"] = param, now()
            results.append(r)
    if not results:
        raise HTTPException(400, "Data belum cukup untuk uji: butuh minimal 2 data individu per kelompok (bobot panen per tanaman, atau tinggi/daun individu).")
    c = db()
    c.execute("DELETE FROM analysis_results")
    for r in results:
        c.execute(f"INSERT INTO analysis_results({','.join(r)}) VALUES({','.join('?' * len(r))})", list(r.values()))
    c.commit()
    return results

@app.get("/api/qq")
def qq_data():
    out = []
    for param, g in final_values().items():
        for grp in ("A", "B"):
            v = g[grp]
            if len(v) < 3:
                continue
            (osm, osr), (slope, intercept, r) = stats.probplot(np.array(v, float), dist="norm")
            out.append({"parameter": param, "group": grp, "n": len(v),
                        "x": [float(a) for a in osm], "y": [float(a) for a in osr],
                        "slope": clean(slope), "intercept": clean(intercept), "r": clean(r)})
    return out

@app.get("/api/analysis")
def get_analysis():
    return [dict(r) for r in db().execute("SELECT * FROM analysis_results ORDER BY id")]

EXPORTS = {
    "growth": "SELECT g.code grup, p.sample_code, m.hst, m.measured_at, m.height_cm, m.leaf_count FROM growth_measurements m JOIN plants p ON p.id=m.plant_id JOIN plant_groups g ON g.id=p.group_id ORDER BY g.code, p.sample_code, m.hst",
    "growth_group": "SELECT g.code grup, gg.hst, gg.measured_at, gg.height_cm, gg.leaf_count, gg.n_measured FROM group_growth gg JOIN plant_groups g ON g.id=gg.group_id ORDER BY g.code, gg.hst",
    "harvest": "SELECT g.code grup, p.sample_code, h.harvested_at, h.fresh_weight_g FROM harvests h JOIN plants p ON p.id=h.plant_id JOIN plant_groups g ON g.id=p.group_id ORDER BY g.code, p.sample_code",
    "sensor": "SELECT * FROM sensor_readings ORDER BY recorded_at",
    "observations": "SELECT g.code grup, o.* FROM field_observations o JOIN plant_groups g ON g.id=o.group_id ORDER BY o.observed_date",
}

@app.get("/api/export/{name}.csv")
def export(name: str):
    if name not in EXPORTS:
        raise HTTPException(404, "Tidak ada")
    cur = db().execute(EXPORTS[name])
    buf = io.StringIO()
    w = csv.writer(buf)
    w.writerow([d[0] for d in cur.description])
    w.writerows(cur.fetchall())
    return StreamingResponse(iter([buf.getvalue()]), media_type="text/csv",
                             headers={"Content-Disposition": f"attachment; filename={name}.csv"})
