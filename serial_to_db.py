import serial
import requests
import json

SERIAL_PORT = "COM13"       # your ESP32's port
BAUD_RATE = 115200
SERVER_URL = "http://localhost/smartprawn/backend/smart_prawn_parameters.php"

ser = serial.Serial(SERIAL_PORT, BAUD_RATE, timeout=2)
print(f"Listening on {SERIAL_PORT}...")

while True:
    try:
        line = ser.readline().decode("utf-8").strip()

        if not line:
            continue

        # Only process lines that start with { (valid JSON)
        if not line.startswith("{"):
            print(f"Skipping: {line}")
            continue

        print(f"Received: {line}")

        data = json.loads(line)

        response = requests.post(SERVER_URL, json=data)
        print(f"Server: {response.status_code} - {response.text}")

    except json.JSONDecodeError:
        print(f"Skipping non-JSON: {line}")
    except Exception as e:
        print(f"Error: {e}")