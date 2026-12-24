# Smart Room

ESP32 room monitor with a Flask dashboard and SQLite storage. Run it in either of these modes:

- **Wi-Fi:** the ESP32 sends readings to the PC and can update Blynk.
- **USB serial:** the PC reads sensor lines over USB and saves them locally without Wi-Fi.

Both modes write to `smart_room.db`, and the dashboard is available at `http://localhost:5003/`.

## Requirements

- Windows PC with Python 3.13 (or another compatible Python 3 version).
- Arduino IDE with the ESP32 board package and the sketch libraries: Blynk, DHT sensor library, and their dependencies.
- For USB mode: a USB data cable and the USB-to-serial driver for your ESP32 board.

## 1. Set up the PC app

Open PowerShell in the project folder and create the virtual environment and install packages:

```powershell
py -3.13 -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r requirements.txt
```

Start the Flask app:

```powershell
.\.venv\Scripts\python.exe .\app.py
```

Keep this window open. Open the dashboard at `http://localhost:5003/`. The app creates `smart_room.db` automatically if it does not exist.

## 2. Configure Arduino secrets

Copy the example secrets header and edit it with your values:

```powershell
Copy-Item .\arduino\SmartRoom\arduino_secrets.h.example .\arduino\SmartRoom\arduino_secrets.h
```

Set `BLYNK_AUTH_TOKEN`, `WIFI_SSID`, and `WIFI_PASS` in `arduino_secrets.h`. This file is ignored by Git so your credentials stay local. Open `arduino/SmartRoom/SmartRoom.ino` in Arduino IDE, select the ESP32 board and its USB port, then upload.

The sketch tries Wi-Fi for 10 seconds and Blynk for up to 1 second. If either is unavailable, sensor readings still run and print to USB serial. Blynk features require Wi-Fi and internet access.

## 3. Wi-Fi mode

Keep the PC app running. Connect the PC and ESP32 to the same Wi-Fi network. Find the PC's IPv4 address with `ipconfig`, then set `PC_SERVER_URL` in `SmartRoom.ino` to:

```text
http://<PC-IPv4-address>:5003/log
```

Upload the sketch after changing the URL. The ESP32 sends readings about once a minute. The dashboard refreshes every 30 seconds. If Windows Firewall prompts for Python, allow access on your private network.

## 4. USB serial mode (no Wi-Fi)

Connect the ESP32 by USB and close Arduino Serial Monitor/Plotter. Find the board's COM port in Windows Device Manager, then run the loader in a second PowerShell window:

```powershell
.\.venv\Scripts\python.exe .\serial_loader.py --port COM10
```

Replace `COM10` with the ESP32's port. You can omit `--port` to have the loader list available ports or select the only detected port. Leave the Flask app running to view saved readings. Stop the loader with Ctrl+C.

## Files

- `app.py` — Flask receiver, database setup, and dashboard routes.
- `templates/dashboard.html` — charts and latest readings.
- `serial_loader.py` — USB serial reader that saves to the same database.
- `arduino/SmartRoom/SmartRoom.ino` — ESP32 firmware.
- `arduino/SmartRoom/arduino_secrets.h.example` — safe template for local credentials.
- `SERIAL_LOADER.md` and `Smart_Room_Run_Guide.pdf` — short run instructions.
