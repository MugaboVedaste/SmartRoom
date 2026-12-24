# USB serial loader (no Wi-Fi required)

The loader reads the ESP32 sensor status lines over USB and writes them to the same `smart_room.db` used by the Flask dashboard.

1. Install dependencies once:

   ```powershell
   .\.venv\Scripts\python.exe -m pip install -r requirements.txt
   ```

2. Connect the ESP32 by USB. Close Arduino Serial Monitor/Plotter so the loader can open the COM port.
3. Start the loader (it lists available ports if more than one is connected):

   ```powershell
   .\.venv\Scripts\python.exe .\serial_loader.py
   ```

   Or choose a port directly, for example:

   ```powershell
   .\.venv\Scripts\python.exe .\serial_loader.py --port COM5
   ```

4. Leave Flask running for the dashboard at `http://localhost:5003/`. Stop the serial loader with Ctrl+C.

The ready-to-upload sketch is `arduino/SmartRoom/SmartRoom.ino`. It prints the sensor line beginning `T=... H=... Gas=...` at 115200 baud. Its Wi-Fi and Blynk startup attempts time out, so serial sensing continues without Wi-Fi. Blynk and HTTP delivery work when Wi-Fi is available.

When using a fresh clone, copy `arduino/SmartRoom/arduino_secrets.h.example` to `arduino/SmartRoom/arduino_secrets.h` and fill in your own Blynk token and Wi-Fi details. The real secrets header is ignored by Git.

The sketch's Wi-Fi/Blynk startup uses this bounded connection attempt:

```cpp
WiFi.mode(WIFI_STA);
WiFi.begin(ssid, pass);
unsigned long wifiStart = millis();
while (WiFi.status() != WL_CONNECTED && millis() - wifiStart < 10000) {
  delay(100);
}
if (WiFi.status() == WL_CONNECTED) {
  Blynk.config(BLYNK_AUTH_TOKEN);
  Blynk.connect(1000);
} else {
  Serial.println("WiFi unavailable; continuing with USB serial logging");
}
```

Keep the main loop servicing the timers even when Blynk is disconnected:

```cpp
void loop() {
  if (Blynk.connected()) Blynk.run();
  timer.run();
}
```

This lets the USB loader work offline. The Blynk and PC-over-Wi-Fi features only work when Wi-Fi is available.
