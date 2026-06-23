CSV tracking in this project folder
====================================

1) From the ESP32 (same Wi‑Fi as the board)
   • Open the pond web UI: http://192.168.1.25/ (IP may differ; see Serial/WebServer banner.)
   • Click "readings_log.csv" or "post mirror CSV" — browser downloads the LittleFS logs.
   • Save or move into this `data/` folder (e.g. `data/readings_log.csv`).

2) From your public API (full history from the database)
   • From repo root run:
       python tools/sync_readings_to_data_csv.py
   • Writes/overwrites `data/readings_tracking.csv` (override URL with SMARTPRAWN_API_URL).

3) Server CSV (deploy backend/smart_prawn_parameters.php on the host)
   • Each POST appends `readings_tracking.csv` beside that PHP file.
   • Download via FTP/host panel and drop into `data/` if you want it here.
