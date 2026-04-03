#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <ArduinoOTA.h>
#include <WebServer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "temperature_sensor.h"
#include "ph_sensor.h"
#include "ec_sensor.h"

// ── Configuration ─────────────────────────────────────────────────────────────
#define SAMPLING_WINDOW_MS  120000UL    // 2 minutes

// ── WiFi ──────────────────────────────────────────────────────────────────────
const char* WIFI_SSID     = "THESIS";
const char* WIFI_PASSWORD = "Thesis123";

IPAddress local_IP(192, 168, 1, 25);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);

// ── Web Server ────────────────────────────────────────────────────────────────
WebServer server(80);

// ── SSE: raw client held open manually ───────────────────────────────────────
WiFiClient sseClient;
bool       sseConnected = false;

// ── Sampling State ────────────────────────────────────────────────────────────
static bool          samplingActive = false;
static float         _cachedTemp    = 25.0f;
static unsigned long _windowStart   = 0;
static unsigned long _lastHeartbeat = 0;
static unsigned long _lastPrintMs   = 0;
static unsigned long _lastSseMs     = 0;

// ── Forward Declarations ──────────────────────────────────────────────────────
void addLog(const String& line);
void startSampling();
void pauseSampling();
void sendJsonToLog();
void handleSerialCommands();
void initWiFi();
void maintainWiFi();
void initOTA();
void initWebServer();
void handleRoot();
void handleJsonEndpoint();
void handleCommand();
void handleEvents();
void pushSse(const String& event, const String& data);
void pushSseData();

// ─────────────────────────────────────────────────────────────────────────────
// SSE helpers
// ─────────────────────────────────────────────────────────────────────────────

// Send a named SSE event to the connected client
void pushSse(const String& event, const String& data) {
    if (!sseConnected) return;
    if (!sseClient.connected()) {
        sseConnected = false;
        return;
    }
    sseClient.print("event: " + event + "\ndata: " + data + "\n\n");
}

// Push sensor readings + progress
void pushSseData() {
    if (!sseConnected || !sseClient.connected()) return;

    unsigned long elapsed   = millis() - _windowStart;
    unsigned long remaining = (samplingActive && elapsed < SAMPLING_WINDOW_MS)
                              ? (SAMPLING_WINDOW_MS - elapsed) / 1000UL : 0;
    unsigned int  progress  = samplingActive
                              ? (unsigned int)min(100UL, elapsed * 100UL / SAMPLING_WINDOW_MS)
                              : 0;

    String json = "{";
    json += "\"temperature\":"  + String(_cachedTemp, 2)      + ",";
    json += "\"pH\":"           + String(get_stable_ph(), 2)  + ",";
    json += "\"ec\":"           + String(get_ec_value(), 1)   + ",";
    json += "\"ec_mv\":"        + String(get_ec_voltage(), 2) + ",";
    json += "\"remaining\":"    + String(remaining)           + ",";
    json += "\"progress\":"     + String(progress)            + ",";
    json += "\"sampling\":"     + (samplingActive ? String("true") : String("false"));
    json += "}";

    pushSse("sensors", json);
}

// ─────────────────────────────────────────────────────────────────────────────
// Logging — also streams each line to SSE instantly
// ─────────────────────────────────────────────────────────────────────────────
void addLog(const String& line) {
    Serial.println(line);
    // Escape for JSON string (handle quotes and backslashes)
    String escaped = line;
    escaped.replace("\\", "\\\\");
    escaped.replace("\"", "\\\"");
    pushSse("log", "\"" + escaped + "\"");
}

// ─────────────────────────────────────────────────────────────────────────────
// Setup
// ─────────────────────────────────────────────────────────────────────────────
void setup() {
    Serial.begin(115200);
    delay(1000);

    Serial.println("=== Pond Monitor Booting ===");
    initWiFi();
    initOTA();
    initWebServer();

    temperature_init();
    ph_init();
    ec_init();

    startSampling();
}

// ─────────────────────────────────────────────────────────────────────────────
// Sampling Control
// ─────────────────────────────────────────────────────────────────────────────
void startSampling() {
    samplingActive = true;
    _windowStart   = millis();
    _lastHeartbeat = millis();
    _lastPrintMs   = millis();
    addLog("[CMD] Sampling STARTED (2 min window)");
}

void pauseSampling() {
    samplingActive = false;
    addLog("[CMD] Sampling PAUSED.");
}

// ─────────────────────────────────────────────────────────────────────────────
// Main Loop
// ─────────────────────────────────────────────────────────────────────────────
void loop() {
    // OTA is handled by its own FreeRTOS task on Core 0 — do NOT call here
    server.handleClient();
    maintainWiFi();
    yield();

    handleSerialCommands();

    // Always tick sensors
    temperature_tick();
    ph_tick();
    _cachedTemp = temperature_has_data() ? get_stable_temperature() : 25.0f;
    ec_tick(_cachedTemp);

    if (!samplingActive) {
        delay(50);
        return;
    }

    unsigned long now = millis();

    // Log readings every second
    if (now - _lastPrintMs >= 1000UL) {
        _lastPrintMs = now;
        addLog(temperature_has_data()
            ? "[TEMP] " + String(_cachedTemp, 2) + " C"
            : "[TEMP] Warming up...");
        addLog(ph_has_data()
            ? "[PH]   " + String(get_stable_ph(), 3)
            : "[PH]   Warming up...");
        addLog("[EC]   " + String(get_ec_voltage(), 2) + " mV | "
                         + String(get_ec_value(), 1)   + " uS/cm");
    }

    // Heartbeat every 10s
    if (now - _lastHeartbeat >= 10000UL) {
        _lastHeartbeat = now;
        unsigned long elapsed   = now - _windowStart;
        unsigned long remaining = (elapsed < SAMPLING_WINDOW_MS)
                                  ? (SAMPLING_WINDOW_MS - elapsed) / 1000UL : 0;
        addLog("[MAIN] " + String(remaining) + "s remaining");
    }

    // Push sensor SSE every 500ms
    if (now - _lastSseMs >= 500UL) {
        _lastSseMs = now;
        pushSseData();
    }

    // End of sampling window
    if (now - _windowStart >= SAMPLING_WINDOW_MS) {
        sendJsonToLog();
        addLog("[MAIN] Window complete. Send 's' to restart.");
        samplingActive = false;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// WiFi
// ─────────────────────────────────────────────────────────────────────────────
void initWiFi() {
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.config(local_IP, gateway, subnet);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    Serial.print("Connecting to WiFi");
    unsigned long t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
        Serial.print('.');
        delay(500);
    }
    if (WiFi.status() == WL_CONNECTED) {
        Serial.println("\nConnected! IP: " + WiFi.localIP().toString());
    } else {
        Serial.println("\nWiFi FAILED.");
    }
}

void maintainWiFi() {
    static unsigned long lastCheck = 0;
    if (millis() - lastCheck >= 10000) {
        lastCheck = millis();
        if (WiFi.status() != WL_CONNECTED) {
            Serial.println("[WiFi] Lost -> Reconnecting...");
            WiFi.reconnect();
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// OTA
// ─────────────────────────────────────────────────────────────────────────────
// ── OTA task — runs on Core 0, never starved by loop() on Core 1 ─────────────
void otaTask(void* pvParameters) {
    for (;;) {
        ArduinoOTA.handle();
        vTaskDelay(10 / portTICK_PERIOD_MS);   // yield every 10 ms
    }
}

void initOTA() {
    ArduinoOTA.setHostname("pond-monitor");
    ArduinoOTA.setRebootOnSuccess(true);
    ArduinoOTA.onStart([]() {
        String t = (ArduinoOTA.getCommand() == U_FLASH) ? "sketch" : "filesystem";
        Serial.println("[OTA] Updating " + t);
    });
    ArduinoOTA.onEnd([]()   { Serial.println("[OTA] Done. Rebooting..."); });
    ArduinoOTA.onProgress([](unsigned int p, unsigned int t) {
        static int last = -1;
        int pct = p / (t / 100);
        if (pct != last && pct % 10 == 0) { last = pct; Serial.printf("[OTA] %d%%\n", pct); }
    });
    ArduinoOTA.onError([](ota_error_t e) { Serial.printf("[OTA] Error[%u]\n", e); });
    ArduinoOTA.begin();

    // Pin OTA to Core 0 at high priority so loop() can never block it
    xTaskCreatePinnedToCore(
        otaTask,        // function
        "OTA",          // name
        8192,           // stack size
        NULL,           // parameter
        5,              // priority (5 = high, above loop's 1)
        NULL,           // handle
        0               // core 0
    );
    Serial.println("[OTA] Task running on Core 0");
}

// ─────────────────────────────────────────────────────────────────────────────
// Web Server
// ─────────────────────────────────────────────────────────────────────────────
void initWebServer() {
    server.on("/",        handleRoot);
    server.on("/json",    handleJsonEndpoint);
    server.on("/command", handleCommand);
    server.on("/events",  handleEvents);
    server.begin();
    Serial.println("[HTTP] Server at http://" + WiFi.localIP().toString());
}

// ── SSE endpoint — grab the raw client and keep it open ──────────────────────
void handleEvents() {
    // Steal the client before WebServer can close it
    sseClient    = server.client();
    sseConnected = true;

    // Write HTTP headers manually — do NOT call server.send()
    sseClient.print(
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/event-stream\r\n"
        "Cache-Control: no-cache\r\n"
        "Connection: keep-alive\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "\r\n"
    );
    sseClient.flush();

    // Send a hello comment so the browser knows the stream is alive
    sseClient.print(": connected\n\n");
    Serial.println("[SSE] Client connected");
}

// ── JSON endpoint ─────────────────────────────────────────────────────────────
void handleJsonEndpoint() {
    JsonDocument doc;
    doc["temperature"] = serialized(String(get_stable_temperature(), 2));
    doc["pH"]          = serialized(String(get_stable_ph(), 2));
    doc["ec_us_cm"]    = serialized(String(get_ec_value(), 1));
    doc["ec_raw_mv"]   = serialized(String(get_ec_voltage(), 2));
    doc["uptime_ms"]   = millis();
    doc["sampling"]    = samplingActive;

    String out;
    serializeJson(doc, out);
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.send(200, "application/json", out);
}

// ── Command endpoint ──────────────────────────────────────────────────────────
void handleCommand() {
    if (!server.hasArg("cmd")) { server.send(400, "text/plain", "Missing ?cmd="); return; }
    String cmd = server.arg("cmd");
    if      (cmd == "s" || cmd == "start")                   { startSampling();  server.send(200, "text/plain", "Started."); }
    else if (cmd == "p" || cmd == "pause" || cmd == "stop")  { pauseSampling();  server.send(200, "text/plain", "Paused.");  }
    else                                                      { server.send(400, "text/plain", "Unknown: " + cmd); }
}

// ── Serial commands ───────────────────────────────────────────────────────────
void handleSerialCommands() {
    ec_calibrate(_cachedTemp);
    if (!Serial.available()) return;
    char cmd = Serial.read();
    if      (cmd == 's' || cmd == 'S' || cmd == 'r') startSampling();
    else if (cmd == 'p' || cmd == 'P')               pauseSampling();
}

// ── Final JSON log at window end ──────────────────────────────────────────────
void sendJsonToLog() {
    float temp = get_stable_temperature();
    float ph   = get_stable_ph();
    if (temp == -127.0f || ph < 0.0f) { addLog("{\"error\":\"Sensors not ready\"}"); return; }

    JsonDocument doc;
    doc["temperature"] = serialized(String(temp, 2));
    doc["pH"]          = serialized(String(ph, 2));
    doc["ec_us_cm"]    = serialized(String(get_ec_value(), 1));
    doc["ec_raw_mv"]   = serialized(String(get_ec_voltage(), 2));

    String out;
    serializeJson(doc, out);
    addLog(out);
}

// ─────────────────────────────────────────────────────────────────────────────
// Dashboard HTML
// ─────────────────────────────────────────────────────────────────────────────
void handleRoot() {
    server.send(200, "text/html", R"rawhtml(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Pond Monitor</title>
<link rel="preconnect" href="https://fonts.googleapis.com">
<link href="https://fonts.googleapis.com/css2?family=DM+Mono:wght@300;400;500&family=Syne:wght@700;800&display=swap" rel="stylesheet">
<style>
:root {
  --bg:      #07090f;
  --surface: #0e1420;
  --border:  rgba(255,255,255,0.06);
  --t-blue:  #5eb3f7;
  --t-green: #4ef0a8;
  --t-amber: #f0a84e;
  --t-dim:   #3d5068;
  --text:    #d6e8ff;
  --radius:  14px;
}
*, *::before, *::after { box-sizing: border-box; margin: 0; padding: 0; }
body {
  background: var(--bg);
  color: var(--text);
  font-family: 'DM Mono', monospace;
  font-weight: 300;
  padding: 28px 20px 40px;
  max-width: 900px;
  margin: 0 auto;
}
header {
  display: flex;
  align-items: center;
  gap: 14px;
  margin-bottom: 32px;
}
header h1 {
  font-family: 'Syne', sans-serif;
  font-weight: 800;
  font-size: clamp(1.5rem, 4vw, 2rem);
  color: #fff;
  letter-spacing: -0.02em;
}
.pill {
  display: flex; align-items: center; gap: 7px;
  font-size: 0.62rem; letter-spacing: 0.12em;
  color: var(--t-green);
  background: rgba(78,240,168,0.08);
  border: 1px solid rgba(78,240,168,0.2);
  padding: 4px 11px; border-radius: 20px;
}
.pill.off { color: var(--t-amber); background: rgba(240,168,78,0.08); border-color: rgba(240,168,78,0.2); }
.pill .dot {
  width: 6px; height: 6px; border-radius: 50%;
  background: currentColor;
  animation: blink 1.8s ease-in-out infinite;
}
@keyframes blink { 0%,100%{opacity:1} 50%{opacity:0.2} }

.sensor-grid {
  display: grid;
  grid-template-columns: repeat(auto-fit, minmax(230px,1fr));
  gap: 14px;
  margin-bottom: 16px;
}
.card {
  background: var(--surface);
  border: 1px solid var(--border);
  border-radius: var(--radius);
  padding: 22px 24px 20px;
  position: relative;
}
.card-accent {
  position: absolute; top: 0; left: 24px; right: 24px;
  height: 1.5px; border-radius: 2px;
}
.temp .card-accent { background: var(--t-blue); }
.ph   .card-accent { background: var(--t-green); }
.ec   .card-accent { background: var(--t-amber); }
.card-label {
  font-size: 0.6rem; letter-spacing: 0.16em;
  color: var(--t-dim); text-transform: uppercase;
  margin-bottom: 12px;
}
.card-val {
  font-family: 'Syne', sans-serif; font-weight: 700;
  font-size: 2.8rem; line-height: 1;
  letter-spacing: -0.03em;
}
.temp .card-val { color: var(--t-blue); }
.ph   .card-val { color: var(--t-green); }
.ec   .card-val { color: var(--t-amber); }
.card-val.flash { animation: flash 0.3s ease; }
@keyframes flash { 0%{opacity:0.3;transform:scale(0.96)} 100%{opacity:1;transform:scale(1)} }
.card-unit { font-size: 0.68rem; color: var(--t-dim); margin-top: 8px; }
.card-sub  { font-size: 0.65rem; color: var(--t-dim); margin-top: 3px; }

.progress-card {
  background: var(--surface);
  border: 1px solid var(--border);
  border-radius: var(--radius);
  padding: 18px 24px;
  margin-bottom: 16px;
}
.progress-header {
  display: flex; justify-content: space-between; align-items: center;
  margin-bottom: 12px;
}
.progress-title { font-size: 0.6rem; letter-spacing: 0.16em; color: var(--t-dim); text-transform: uppercase; }
.progress-time  { font-size: 0.72rem; color: var(--text); }
.bar-bg   { background: rgba(255,255,255,0.04); border-radius: 6px; height: 5px; overflow: hidden; }
.bar-fill {
  height: 5px; border-radius: 6px;
  background: linear-gradient(90deg, var(--t-blue), var(--t-green));
  transition: width 0.7s cubic-bezier(0.4,0,0.2,1);
  width: 0%;
}

.btn-row { display: flex; gap: 10px; margin-bottom: 16px; flex-wrap: wrap; }
button {
  font-family: 'DM Mono', monospace; font-size: 0.72rem;
  letter-spacing: 0.08em; padding: 9px 18px;
  border-radius: 8px; cursor: pointer; border: 1px solid;
  transition: all 0.15s ease;
}
.btn-start { background: transparent; border-color: var(--t-green); color: var(--t-green); }
.btn-start:hover { background: var(--t-green); color: var(--bg); }
.btn-pause { background: transparent; border-color: var(--t-amber); color: var(--t-amber); }
.btn-pause:hover { background: var(--t-amber); color: var(--bg); }
.btn-json  { background: transparent; border-color: rgba(255,255,255,0.12); color: var(--t-dim); }
.btn-json:hover { border-color: rgba(255,255,255,0.3); color: var(--text); }

.log-card { background: var(--surface); border: 1px solid var(--border); border-radius: var(--radius); overflow: hidden; }
.log-header {
  padding: 13px 20px;
  border-bottom: 1px solid var(--border);
  font-size: 0.6rem; letter-spacing: 0.16em;
  color: var(--t-dim); text-transform: uppercase;
  display: flex; justify-content: space-between; align-items: center;
}
.log-status { font-size: 0.6rem; }
#logFeed {
  height: 220px; overflow-y: auto;
  padding: 12px 20px;
  font-size: 0.67rem; line-height: 1.85;
  scrollbar-width: thin; scrollbar-color: var(--border) transparent;
}
#logFeed::-webkit-scrollbar { width: 3px; }
#logFeed::-webkit-scrollbar-thumb { background: var(--border); border-radius: 3px; }
.l-temp { color: var(--t-blue); }
.l-ph   { color: var(--t-green); }
.l-ec   { color: #a78bfa; }
.l-main { color: var(--t-dim); }
.l-cmd  { color: var(--t-amber); }
.l-err  { color: #f07e4e; }
</style>
</head>
<body>

<header>
  <h1>Pond Monitor</h1>
  <span class="pill" id="statusPill"><span class="dot"></span><span id="statusText">CONNECTING</span></span>
</header>

<div class="sensor-grid">
  <div class="card temp">
    <div class="card-accent"></div>
    <div class="card-label">Temperature</div>
    <div class="card-val" id="temp">--</div>
    <div class="card-unit">°C</div>
  </div>
  <div class="card ph">
    <div class="card-accent"></div>
    <div class="card-label">pH Level</div>
    <div class="card-val" id="ph">--</div>
    <div class="card-unit">pH units</div>
  </div>
  <div class="card ec">
    <div class="card-accent"></div>
    <div class="card-label">Conductivity</div>
    <div class="card-val" id="ec">--</div>
    <div class="card-unit">µS/cm</div>
    <div class="card-sub" id="ecmv">-- mV raw</div>
  </div>
</div>

<div class="progress-card">
  <div class="progress-header">
    <span class="progress-title">Sampling Window</span>
    <span class="progress-time" id="timeLeft">--</span>
  </div>
  <div class="bar-bg"><div class="bar-fill" id="barFill"></div></div>
</div>

<div class="btn-row">
  <button class="btn-start" onclick="sendCmd('s')">▶ Start</button>
  <button class="btn-pause" onclick="sendCmd('p')">⏸ Pause</button>
  <button class="btn-json"  onclick="window.open('/json','_blank')">{ } JSON</button>
</div>

<div class="log-card">
  <div class="log-header">
    <span>Serial Log</span>
    <span class="log-status" id="logStatus" style="color:var(--t-dim)">● LIVE</span>
  </div>
  <div id="logFeed"></div>
</div>

<script>
const MAX_LOG_LINES = 200;
const logLines = [];

function colorLine(line) {
  if (line.includes('[TEMP]')) return `<div class="l-temp">${line}</div>`;
  if (line.includes('[PH]'))   return `<div class="l-ph">${line}</div>`;
  if (line.includes('[EC]'))   return `<div class="l-ec">${line}</div>`;
  if (line.includes('[CMD]'))  return `<div class="l-cmd">${line}</div>`;
  if (line.includes('[MAIN]')) return `<div class="l-main">${line}</div>`;
  if (line.includes('error') || line.includes('Error')) return `<div class="l-err">${line}</div>`;
  return `<div class="l-main">${line}</div>`;
}

function appendLog(line) {
  logLines.push(line);
  if (logLines.length > MAX_LOG_LINES) logLines.shift();
  const feed = document.getElementById('logFeed');
  const atBottom = feed.scrollHeight - feed.clientHeight - feed.scrollTop < 40;
  feed.innerHTML = logLines.map(colorLine).join('');
  if (atBottom) feed.scrollTop = feed.scrollHeight;
}

function flash(el) {
  el.classList.remove('flash');
  void el.offsetWidth;
  el.classList.add('flash');
}

function setStatus(connected, sampling) {
  const pill = document.getElementById('statusPill');
  const txt  = document.getElementById('statusText');
  if (!connected) {
    pill.className = 'pill off'; txt.textContent = 'OFFLINE';
  } else if (sampling) {
    pill.className = 'pill'; txt.textContent = 'LIVE';
  } else {
    pill.className = 'pill off'; txt.textContent = 'PAUSED';
  }
}

// ── SSE ───────────────────────────────────────────────────────────────────────
function connectSSE() {
  const src = new EventSource('/events');

  src.addEventListener('sensors', function(e) {
    const d = JSON.parse(e.data);

    const setVal = (id, val) => {
      const el = document.getElementById(id);
      if (el && el.textContent !== String(val)) { el.textContent = val; flash(el); }
    };

    setVal('temp', parseFloat(d.temperature).toFixed(2));
    setVal('ph',   parseFloat(d.pH).toFixed(2));
    setVal('ec',   parseFloat(d.ec).toFixed(1));

    const mv = document.getElementById('ecmv');
    if (mv) mv.textContent = parseFloat(d.ec_mv).toFixed(2) + ' mV raw';

    document.getElementById('barFill').style.width = d.progress + '%';

    const tl = document.getElementById('timeLeft');
    if (d.sampling) {
      tl.textContent = d.remaining + 's remaining';
    } else {
      tl.textContent = 'Paused';
    }

    setStatus(true, d.sampling);
    document.getElementById('logStatus').style.color = 'var(--t-green)';
  });

  src.addEventListener('log', function(e) {
    try {
      const line = JSON.parse(e.data); // comes as a JSON string
      appendLog(line);
    } catch(err) {
      appendLog(e.data);
    }
  });

  src.onerror = function() {
    setStatus(false, false);
    document.getElementById('timeLeft').textContent = 'Reconnecting...';
    document.getElementById('logStatus').style.color = 'var(--t-amber)';
    src.close();
    // Auto-reconnect after 3s
    setTimeout(connectSSE, 3000);
  };
}

connectSSE();

// ── Commands ──────────────────────────────────────────────────────────────────
async function sendCmd(cmd) {
  try { await fetch('/command?cmd=' + cmd); }
  catch(e) { appendLog('[ERR] Command failed'); }
}
</script>
</body>
</html>
)rawhtml");
}