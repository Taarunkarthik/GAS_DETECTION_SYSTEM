# Emberwatch ESP-IDF C firmware

This directory is the **pure C** ESP32 firmware project. It uses ESP-IDF; it is not an Arduino IDE sketch. The former Arduino C++ files are kept separately in `firmware/esp32_fire_alert_arduino_legacy/` for reference.

## Hardware

| Part | ESP32 pin |
| --- | ---: |
| DHT11 data | GPIO 4 |
| MQ-2 analog output | GPIO 34 / ADC1 channel 6 |
| Red alert LED | GPIO 18 |
| Green safe LED | GPIO 19 |
| Buzzer driver | GPIO 26 |

Use a 220–330 Ω resistor in series with each LED. The DHT11 data line needs a 4.7–10 kΩ pull-up to 3.3 V if the sensor module does not include one. Do not feed more than 3.3 V into GPIO 34; use a voltage divider if your MQ-2 board's analog output can exceed that.

Smoke thresholds are raw MQ-2 ADC counts: warning at **400**, critical at **500**. Temperature thresholds are warning at **30 °C**, critical at **35 °C**.

## Configure, build, and flash

1. Install ESP-IDF 5.3 or later for the original ESP32 and open the ESP-IDF PowerShell terminal.
2. Change to this directory and select the target:

   ```powershell
   cd D:\GAS_DETECTION_SYSTEM\firmware\esp32_fire_alert
   idf.py set-target esp32
   ```

3. Open project settings:

   ```powershell
   idf.py menuconfig
   ```

   In **Emberwatch Fire System**, enter the exact 2.4 GHz Wi-Fi SSID/password, full readings URL, and the same device key as `DEVICE_API_KEY` in the backend `.env`. The URL must end in `/api/readings`. Set a device ID containing only letters, digits, `_`, or `-`.

4. Build and flash. Replace `COM3` if Windows assigned the board another port:

   ```powershell
   idf.py build
   idf.py -p COM3 flash monitor
   ```

   ESP-IDF's serial monitor uses **115200 baud**. A successful upload should log `Dashboard update sent (HTTP 201)` after Wi-Fi and time synchronization complete. Press `Ctrl+]` to exit the monitor.

The project enables ESP-IDF's certificate bundle for HTTPS verification and starts SNTP before sending HTTPS readings. It does not disable TLS certificate checks. `sdkconfig` contains local Wi-Fi and API credentials and is ignored by Git; do not commit or share it.

## Dashboard URL

For a local Docker backend, use `http://<computer-LAN-IP>:3001/api/readings` when the ESP32 and computer share the same network. For a Cloudflare Quick Tunnel, use `https://<current-tunnel-host>/api/readings`. Quick Tunnel hosts change when restarted; update this project setting in `idf.py menuconfig` and flash the board again when the host changes.

## Alert behavior

- **Safe:** green LED on; red LED and buzzer off.
- **Warning:** green off; red LED on; one short buzzer beep.
- **Critical:** green off; red LED flashes four times and remains on; buzzer pulses with the flashes.

Sensor readings and local alerts continue when Wi-Fi or the API is unavailable.
