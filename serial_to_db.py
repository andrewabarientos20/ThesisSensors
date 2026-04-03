import json
import sys
import time

import requests
import serial

SERIAL_PORT = "COM13"
BAUD_RATE   = 115200
SERVER_URL  = "http://136.112.99.103/smart_prawn_parameters.php"
POND_ID     = 1
POND_NAME   = "PND-001"


def _as_float(v, default=None):
    if v is None:
        return default
    if isinstance(v, (int, float)):
        return float(v)
    try:
        return float(v)
    except (TypeError, ValueError):
        return default


def open_serial(port, baud, retries=5, delay=3):
    for attempt in range(1, retries + 1):
        try:
            s = serial.Serial(port, baud, timeout=2)
            print(f"[OK] Opened {port} at {baud} baud", flush=True)
            return s
        except serial.SerialException as e:
            print(f"[WARN] Attempt {attempt}/{retries} failed: {e}", flush=True)
            if attempt < retries:
                time.sleep(delay)
    print(f"[ERROR] Could not open {port}.", flush=True)
    sys.exit(1)


def post_payload(payload: dict):
    print(f"\n{'='*50}", flush=True)
    print(f"→ POST {SERVER_URL}", flush=True)
    print(f"  Payload : {json.dumps(payload)}", flush=True)

    try:
        response = requests.post(
            SERVER_URL,
            json=payload,
            headers={"Content-Type": "application/json"},
            timeout=30,
        )
        print(f"  HTTP Status : {response.status_code}", flush=True)
        print(f"  Raw Response: {response.text.strip()}", flush=True)

        try:
            rj = response.json()
            if rj.get("success"):
                print(f"  [✓] INSERT OK — {rj.get('message', '')}", flush=True)
            else:
                print(f"  [✗] PHP rejected: {rj.get('message', 'no message')}", flush=True)
        except Exception:
            print(f"  [!] Could not parse response as JSON", flush=True)

    except requests.exceptions.ConnectionError:
        print("  [✗] CONNECTION ERROR — is XAMPP/Apache running?", flush=True)
    except requests.exceptions.Timeout:
        print("  [✗] TIMEOUT — server took too long", flush=True)
    except requests.RequestException as e:
        print(f"  [✗] HTTP ERROR: {e}", flush=True)

    print('='*50, flush=True)


def main():
    print(f"serial_bridge.py starting", flush=True)
    print(f"  Port     : {SERIAL_PORT}", flush=True)
    print(f"  Server   : {SERVER_URL}", flush=True)
    print(f"  Pond ID  : {POND_ID}  ({POND_NAME})", flush=True)
    print(f"  Waiting for end-of-window JSON...\n", flush=True)

    ser = open_serial(SERIAL_PORT, BAUD_RATE)
    line = ""

    while True:
        try:
            raw = ser.readline()
            if not raw:
                continue

            line = raw.decode("utf-8", errors="replace").strip()
            if not line:
                continue

            # Show every single line received
            print(f"[RAW] {repr(line[:200])}", flush=True)

            # Must start with { to be JSON
            if not line.startswith("{"):
                continue

            print(f"[JSON?] Attempting parse...", flush=True)

            try:
                data = json.loads(line)
            except json.JSONDecodeError as e:
                print(f"[BAD JSON] {e} — raw: {repr(line[:120])}", flush=True)
                continue

            print(f"[JSON KEYS] {list(data.keys())}", flush=True)

            # Skip error frames
            if "error" in data:
                print(f"[SKIP] Error frame: {data['error']}", flush=True)
                continue

            # Must be the final window summary (has pond_id + temperature + pH)
            required = {"pond_id", "temperature", "pH"}
            if not required.issubset(data.keys()):
                print(f"[SKIP] Missing required keys. Has: {list(data.keys())}", flush=True)
                continue

            print(f"[FINAL] End-of-window reading detected!", flush=True)

            sal = _as_float(data.get("salinity")) or _as_float(data.get("salinity_ppt")) or 0.0
            payload = {
                "pond_id":     POND_ID,
                "pond_name":   POND_NAME,
                "temperature": _as_float(data.get("temperature"), 0.0),
                "pH":          _as_float(data.get("pH"), 0.0),
                "salinity":    sal,
                "ammonia":     0.0,
            }

            post_payload(payload)

        except serial.SerialException as e:
            print(f"[SERIAL ERROR] {e} — reconnecting in 5 s…", flush=True)
            time.sleep(5)
            ser = open_serial(SERIAL_PORT, BAUD_RATE)
        except KeyboardInterrupt:
            print("\n[EXIT] Stopped by user.", flush=True)
            ser.close()
            sys.exit(0)
        except Exception as e:
            import traceback
            print(f"[UNHANDLED ERROR] {e}", flush=True)
            traceback.print_exc()


if __name__ == "__main__":
    main()