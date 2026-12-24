"""Read Smart Room sensor lines from the ESP32 USB serial port into SQLite."""

import argparse
import re
import sys
from datetime import datetime

import serial
from serial.tools import list_ports

from app import DB_PATH, connect_db, initialize_db

LINE = re.compile(
    r"T=(?P<temperature>[-+\d.]+|nan)\s+H=(?P<humidity>[-+\d.]+|nan)\s+"
    r"Gas=(?P<gas>-?\d+)\s+\(thr=(?P<threshold>[^)]*)\)\s+"
    r"LDR=(?P<ldr>\d+)\s+(?P<dark>dark|bright)\s+Fan=(?P<fan>\d+)%.*?"
    r"Light=(?P<light>\d+)\s+Occ=(?P<occupied>\d+)\s+Alarm=(?P<alarm>\d+)"
)


def optional_float(value):
    try:
        number = float(value)
        return number if number == number else None
    except ValueError:
        return None


def parse_line(line):
    match = LINE.search(line)
    if not match:
        return None
    fields = match.groupdict()
    threshold_match = re.search(r"\d+", fields["threshold"])
    return {
        "temperature_c": optional_float(fields["temperature"]),
        "humidity_pct": optional_float(fields["humidity"]),
        "gas_level": int(fields["gas"]),
        "gas_threshold": int(threshold_match.group()) if threshold_match else None,
        "ldr_value": int(fields["ldr"]),
        "is_dark": int(fields["dark"] == "dark"),
        "fan_pct": int(fields["fan"]),
        "light_on": int(fields["light"]),
        "occupied": int(fields["occupied"]),
        "gas_alarm": int(fields["alarm"]),
    }


def choose_port(requested):
    ports = list(list_ports.comports())
    if requested:
        return requested
    if not ports:
        raise SystemExit("No serial ports found. Connect the ESP32 by USB and try again.")
    if len(ports) == 1:
        print(f"Using {ports[0].device}: {ports[0].description}")
        return ports[0].device
    print("Available serial ports:")
    for number, port in enumerate(ports, 1):
        print(f"  {number}. {port.device} - {port.description}")
    while True:
        try:
            choice = int(input("Choose a port number: "))
            if 1 <= choice <= len(ports):
                return ports[choice - 1].device
        except ValueError:
            pass
        print("Enter one of the listed numbers.")


def save_reading(db, fields, has_sensor_id):
    ts = datetime.now().isoformat(sep=" ", timespec="milliseconds")
    received_at = datetime.now().isoformat(sep=" ", timespec="seconds")
    names = list(fields)
    values = [fields[name] for name in names]
    if has_sensor_id:
        db.execute(
            f"INSERT INTO readings (ts, received_at, sensor_id, {', '.join(names)}) "
            f"VALUES (?, ?, ?, {', '.join('?' for _ in names)})",
            [ts, received_at, "PC-SERIAL", *values],
        )
    else:
        db.execute(
            f"INSERT INTO readings (ts, received_at, {', '.join(names)}) "
            f"VALUES (?, ?, {', '.join('?' for _ in names)})",
            [ts, received_at, *values],
        )
    db.commit()
    return ts


def main():
    parser = argparse.ArgumentParser(description="Load ESP32 readings from USB serial into smart_room.db")
    parser.add_argument("--port", help="serial port, for example COM5; prompts if omitted")
    parser.add_argument("--baud", type=int, default=115200)
    args = parser.parse_args()
    port = choose_port(args.port)

    initialize_db()
    db = connect_db()
    columns = {row[1] for row in db.execute("PRAGMA table_info(readings)")}
    has_sensor_id = "sensor_id" in columns
    if has_sensor_id and db.execute(
            "SELECT 1 FROM sqlite_master WHERE type='table' AND name='sensors'").fetchone():
        db.execute(
            "INSERT OR IGNORE INTO sensors (sensor_id, name, unit) VALUES (?, ?, ?)",
            ("PC-SERIAL", "ESP32 USB serial reading", "mixed"),
        )
        db.commit()

    print(f"Saving USB readings to {DB_PATH}; Ctrl+C stops the loader.")
    try:
        with serial.Serial(port, args.baud, timeout=1) as device:
            print(f"Connected to {port} at {args.baud} baud.")
            while True:
                line = device.readline().decode("utf-8", errors="replace").strip()
                reading = parse_line(line)
                if reading is None:
                    continue
                ts = save_reading(db, reading, has_sensor_id)
                print(
                    f"[saved] {ts} T={reading['temperature_c']}C "
                    f"H={reading['humidity_pct']}% Gas={reading['gas_level']} "
                    f"Fan={reading['fan_pct']}%"
                )
    except KeyboardInterrupt:
        print("\nLoader stopped.")
    except serial.SerialException as exc:
        raise SystemExit(f"Could not use {port}: {exc}\nClose Arduino Serial Monitor/Plotter first.") from exc
    finally:
        db.close()


if __name__ == "__main__":
    main()
