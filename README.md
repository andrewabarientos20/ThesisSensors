# Smart Prawn Pond Monitor

ESP32 firmware that automatically dips water-quality probes into a prawn pond, records readings, and uploads them to a PHP/MySQL server. Built with [PlatformIO](https://platformio.org/) (Arduino on ESP32).

The device runs on its own: a motor and servo lower the probes, sensors sample for ~3 minutes, then results are saved locally and sent over Wi‑Fi. If the network is down, readings queue on flash and upload later.

---

## What it measures

| Reading     | Sensor                    |
|-------------|---------------------------|
| Temperature | DS18B20                   |
| pH          | Atlas EZO (UART)          |
| Salinity    | EC probe (ADC)            |
| Water level | HC-SR04 ultrasonic        |

Ammonia (I²C) is in the code but disabled in the default build.

---

## Sampling cycle

```
Boot → 2 min idle → motor/servo into water → ~3 min sample → retract → POST (or queue offline)
```

Manual sampling: serial `s` or web UI **Start**.

---

## Hardware & pins

| Part        | GPIO / notes                          |
|-------------|---------------------------------------|
| Temp        | 4                                     |
| pH UART     | RX 16, TX 17                          |
| EC          | 34 (ADC)                              |
| HC-SR04     | Trig 19, Echo 18 (use voltage divider)|
| Servo       | 25                                    |
| L9110 motor | 26, 27                                |

HC-SR04 wiring: [`docs/hc-sr04-esp32-wiring.txt`](docs/hc-sr04-esp32-wiring.txt)

---

## Setup

1. Install [PlatformIO](https://platformio.org/install).
2. Edit **`platformio.ini`**: COM port, `BACKEND_POST_URL`, timing flags.
3. Edit **`src/main.cpp`**: Wi‑Fi SSID/password, static IP, pond ID/name.
4. Upload firmware and filesystem:

```bash
pio run -t upload
pio run -t uploadfs
```

5. Open the IP shown in serial log (e.g. `http://192.168.1.25/`).

Do not commit real passwords or production URLs to a public repo.

---

## Controls

**Serial (115200 baud)**

| Key | Action |
|-----|--------|
| `s` | Start sampling |
| `p` | Pause |
| `f` / `b` / `m` | Motor forward / reverse / stop |
| `ENTEREC` / `EXITEC` | EC calibrate (12.88 mS/cm standard) |
| `+PHCAL` / `+PHEND` | pH calibration via USB |

**Web (on the ESP32)**

| URL | Purpose |
|-----|---------|
| `/` | Live dashboard |
| `/json` | Current readings |
| `/command?cmd=s` | Start (`p` pause, `mf`/`mb`/`mn` motor) |
| `/readings_log.csv` | Download local log |

OTA hostname: `pond-monitor`

---

## Backend

Deploy [`backend/smart_prawn_parameters.php`](backend/smart_prawn_parameters.php) to your web host. Set DB credentials via `SMARTPRAWN_DB_*` env vars. The ESP32 only needs the HTTP URL in `platformio.ini`.

---

## Project layout

```
src/          Firmware
backend/      PHP API
docs/         Wiring notes
platformio.ini
```

---

## Troubleshooting

| Issue | Check |
|-------|-------|
| No Wi‑Fi | SSID/password, static IP settings |
| POST fails | `BACKEND_POST_URL`, server reachable |
| Bad water level | Echo divider, height in `hcsr04_ultrasonic.h` |
| Queued readings | Normal offline; uploads when Wi‑Fi returns |
