"""Flask receiver and dashboard for Smart Room ESP32 readings."""

import json
import os
import sqlite3
from contextlib import contextmanager
from datetime import datetime
from pathlib import Path

from flask import Flask, jsonify, render_template, request

BASE_DIR = Path(__file__).resolve().parent
DB_PATH = Path(os.environ.get("SMART_ROOM_DB", BASE_DIR / "smart_room.db"))
READING_FIELDS = (
    "temperature_c", "humidity_pct", "gas_level", "gas_threshold", "ldr_value",
    "is_dark", "fan_pct", "light_on", "occupied", "gas_alarm",
)

app = Flask(__name__)
app.config["MAX_CONTENT_LENGTH"] = 1024 * 1024


def connect_db():
    db = sqlite3.connect(DB_PATH, timeout=10)
    db.row_factory = sqlite3.Row
    db.execute("PRAGMA busy_timeout = 10000")
    return db


@contextmanager
def database():
    db = connect_db()
    try:
        with db:
            yield db
    finally:
        db.close()


def initialize_db():
    DB_PATH.parent.mkdir(parents=True, exist_ok=True)
    with database() as db:
        db.execute("""
            CREATE TABLE IF NOT EXISTS readings (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                ts TEXT NOT NULL,
                received_at TEXT NOT NULL,
                temperature_c REAL,
                humidity_pct REAL,
                gas_level INTEGER,
                gas_threshold INTEGER,
                ldr_value INTEGER,
                is_dark INTEGER,
                fan_pct INTEGER,
                light_on INTEGER,
                occupied INTEGER,
                gas_alarm INTEGER
            )
        """)
        db.execute("""
            CREATE TABLE IF NOT EXISTS events (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                ts TEXT NOT NULL,
                received_at TEXT NOT NULL,
                message TEXT NOT NULL
            )
        """)

        # Keep older logger tables and their rows. Add the columns used by the ESP32 receiver.
        existing = {row[1] for row in db.execute("PRAGMA table_info(readings)")}
        column_types = {
            "received_at": "TEXT", "temperature_c": "REAL", "humidity_pct": "REAL",
            "gas_level": "INTEGER", "gas_threshold": "INTEGER", "ldr_value": "INTEGER",
            "is_dark": "INTEGER", "fan_pct": "INTEGER", "light_on": "INTEGER",
            "occupied": "INTEGER", "gas_alarm": "INTEGER",
        }
        for name, sql_type in column_types.items():
            if name not in existing:
                db.execute(f"ALTER TABLE readings ADD COLUMN {name} {sql_type}")

        existing = {row[1] for row in db.execute("PRAGMA table_info(readings)")}
        if "sensor_id" in existing and db.execute(
                "SELECT 1 FROM sqlite_master WHERE type='table' AND name='sensors'").fetchone():
            db.execute(
                "INSERT OR IGNORE INTO sensors (sensor_id, name, unit) VALUES (?, ?, ?)",
                ("PC-RECEIVER", "ESP32 room readings", "mixed"),
            )
        db.execute("CREATE INDEX IF NOT EXISTS idx_readings_ts ON readings(ts)")


def current_time():
    return datetime.now().isoformat(sep=" ", timespec="seconds")


def save_item(db, item):
    received_at = current_time()
    ts = item.get("ts") or received_at
    if str(ts).startswith("uptime"):
        ts = received_at

    if item.get("type") == "event":
        db.execute(
            "INSERT INTO events (ts, received_at, message) VALUES (?, ?, ?)",
            (str(ts), received_at, str(item.get("message", ""))),
        )
        return

    values = [item.get(field) for field in READING_FIELDS]
    columns = {row[1] for row in db.execute("PRAGMA table_info(readings)")}
    if "sensor_id" in columns:
        db.execute(
            f"INSERT INTO readings (ts, received_at, sensor_id, {', '.join(READING_FIELDS)}) "
            f"VALUES (?, ?, ?, {', '.join('?' for _ in READING_FIELDS)})",
            [str(ts), received_at, "PC-RECEIVER", *values],
        )
    else:
        db.execute(
            f"INSERT INTO readings (ts, received_at, {', '.join(READING_FIELDS)}) "
            f"VALUES (?, ?, {', '.join('?' for _ in READING_FIELDS)})",
            [str(ts), received_at, *values],
        )


def dashboard_data():
    with database() as db:
        columns = {row[1] for row in db.execute("PRAGMA table_info(readings)")}
        if "sensor_id" in columns:
            rows = db.execute("""
                SELECT ts,
                    COALESCE(MAX(temperature_c), MAX(CASE WHEN sensor_id='DHT11-TEMP-01'
                        THEN COALESCE(value_cal, value) END)) AS temperature_c,
                    COALESCE(MAX(humidity_pct), MAX(CASE WHEN sensor_id='DHT11-HUM-01'
                        THEN COALESCE(value_cal, value) END)) AS humidity_pct,
                    COALESCE(MAX(gas_level), MAX(CASE WHEN sensor_id='MQ2-01'
                        THEN COALESCE(value_cal, value) END)) AS gas_level,
                    COALESCE(MAX(ldr_value), MAX(CASE WHEN sensor_id='LDR-01'
                        THEN COALESCE(value_cal, value) END)) AS ldr_value,
                    MAX(fan_pct) AS fan_pct, MAX(light_on) AS light_on,
                    MAX(occupied) AS occupied, MAX(gas_alarm) AS gas_alarm,
                    MAX(gas_threshold) AS gas_threshold
                FROM (SELECT * FROM readings ORDER BY id DESC LIMIT 1000)
                GROUP BY ts ORDER BY MAX(id) DESC LIMIT 120
            """).fetchall()[::-1]
        else:
            rows = db.execute("""
                SELECT ts, temperature_c, humidity_pct, gas_level, ldr_value, fan_pct,
                       light_on, occupied, gas_alarm, gas_threshold
                FROM (SELECT * FROM readings ORDER BY id DESC LIMIT 120) ORDER BY id
            """).fetchall()

        total = db.execute("SELECT COUNT(DISTINCT ts) FROM readings").fetchone()[0]
        events = db.execute(
            "SELECT ts, message FROM events ORDER BY id DESC LIMIT 10").fetchall()

    points = [dict(row) for row in rows]
    latest = list(reversed(points[-20:]))
    return {"total": total, "points": points, "latest": latest,
            "events": [dict(row) for row in events]}


@app.get("/")
def index():
    return render_template("dashboard.html", data=dashboard_data())


@app.get("/api/readings")
def readings_api():
    return jsonify(dashboard_data())


@app.get("/health")
def health():
    return jsonify(status="ok", database=str(DB_PATH))


@app.post("/log")
def receive_readings():
    try:
        payload = request.get_json(force=False, silent=False)
    except Exception:
        return jsonify(error="Expected valid JSON"), 400
    if not isinstance(payload, (dict, list)):
        return jsonify(error="Expected a reading object or list of readings"), 400

    items = payload if isinstance(payload, list) else [payload]
    try:
        with database() as db:
            for item in items:
                if isinstance(item, dict):
                    save_item(db, item)
    except (sqlite3.Error, ValueError, TypeError) as exc:
        app.logger.exception("Could not save ESP32 readings")
        return jsonify(error="Could not save readings", detail=str(exc)), 500
    return jsonify(saved=sum(isinstance(item, dict) for item in items))


initialize_db()


if __name__ == "__main__":
    host = os.environ.get("HOST", "0.0.0.0")
    port = int(os.environ.get("PORT", "5003"))
    print(f"Database: {DB_PATH}")
    print(f"Dashboard: http://localhost:{port}/")
    print(f"ESP32 URL: http://<this-PC-IP>:{port}/log")
    app.run(host=host, port=port, debug=False, threaded=True)
