#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoOTA.h>
#include <WebServer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "temperature_sensor.h"
#include "ph_sensor.h"
#include "ec_sensor.h"
#include "hcsr04_ultrasonic.h"

#ifndef DISABLE_L9110_BOOT_DEMO
#include "motor_l9110.h"
#include "clock_servo.h"
#endif

#define SAMPLING_WINDOW_MS  180000UL
/** Auto boot: sampling window after preset forward; manual `s` uses SAMPLING_WINDOW_MS. */
#define POWERON_SAMPLING_WINDOW_MS  180000UL

static constexpr int kPondIdDb      = 1;
static const char* kPondNameDb = "PND-001";

#ifndef BACKEND_POST_URL
#define BACKEND_POST_URL "http://192.168.1.178/smartprawn/backend/smart_prawn_parameters.php"
#endif

const char* WIFI_SSID     = "THESIS";
const char* WIFI_PASSWORD = "Thesis123";

IPAddress local_IP(192, 168, 1, 25);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);

WebServer server(80);

WiFiClient sseClient;
bool       sseConnected = false;

static bool          samplingActive      = false;
static float         _cachedTemp         = 25.0f;
static unsigned long _windowStart        = 0;
static unsigned long _lastHeartbeat     = 0;
static unsigned long _lastPrintMs       = 0;
static unsigned long _lastSseMs         = 0;
static unsigned long _windowDurationMs  = SAMPLING_WINDOW_MS;
static float         _hcsr04In           = -1.0f;
static unsigned long _lastHcsr04Ms      = 0;

#ifndef DISABLE_L9110_BOOT_DEMO
enum class PwMotorPhase : uint8_t {
    Wait5s,
    RevServoCcw,
    PauseAfterRevServoCcw,
    Fwd2,
    SamplingAuto,
    Rev3,
    PauseAfterRev3,
    ServoCw,
    PauseAfterServoCw,
    Fwd1,
    Done
};
static PwMotorPhase  s_pwPhase              = PwMotorPhase::Wait5s;
static unsigned long s_pwPhaseStart         = 0;
static bool          s_expectPostWindowMotorTail = false;
static void          poweronMotorAbort();
static void          beginSamplingWindow(unsigned long windowMs, bool autoPostWindowMotorTail);
static void          poweronMotorSequenceTick();
#endif

void addLog(const String& line);
void startSampling(unsigned long windowMs = SAMPLING_WINDOW_MS);
void pauseSampling();
void sendJsonToLog();
void postReadingToBackend(const String& jsonBody);
String backendPostUrl();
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

void pushSse(const String& event, const String& data) {
    if (!sseConnected) return;
    if (!sseClient.connected()) {
        sseConnected = false;
        return;
    }
    sseClient.print("event: " + event + "\ndata: " + data + "\n\n");
}

void pushSseData() {
    if (!sseConnected || !sseClient.connected()) return;

    unsigned long elapsed   = millis() - _windowStart;
    unsigned long remaining = (samplingActive && elapsed < _windowDurationMs)
                              ? (_windowDurationMs - elapsed) / 1000UL : 0;
    unsigned int  progress  = samplingActive
                              ? (unsigned int)min(100UL, elapsed * 100UL / _windowDurationMs) : 0;

    String json = "{";
    json += "\"temperature\":"  + String(_cachedTemp,           2) + ",";
    json += "\"pH\":"           + String(get_stable_ph(),       2) + ",";
    json += "\"ec\":"           + String(get_ec_value(),        1) + ",";
    json += "\"ec_mv\":"        + String(get_ec_voltage(),      2) + ",";
    json += "\"salinity\":"     + String(get_ec_salinity(),     2) + ",";
    if (_hcsr04In < 0.0f)
        json += "\"distance_in\":null,";
    else
        json += "\"distance_in\":" + String(_hcsr04In, 2) + ",";
    json += "\"remaining\":"    + String(remaining)                + ",";
    json += "\"progress\":"     + String(progress)                 + ",";
    json += "\"sampling\":"     + (samplingActive ? String("true") : String("false"));
    json += "}";

    pushSse("sensors", json);
}

void addLog(const String& line) {
    Serial.println(line);
    String escaped = line;
    escaped.replace("\\", "\\\\");
    escaped.replace("\"", "\\\"");
    pushSse("log", "\"" + escaped + "\"");
}

void setup() {
    Serial.begin(115200);
#ifndef DISABLE_L9110_BOOT_DEMO
    clock_servo_init();
    l9110_init();
#endif
    delay(300);
    Serial.println("=== Pond Monitor Booting ===");
    Serial.println("EC cal: ENTEREC → buffer 12.88 mS/cm → EXITEC | RESETEC | CALSTATUS");
#ifndef DISABLE_L9110_BOOT_DEMO
    Serial.printf("Seq: %lus motor-off idle → preset moves → %lus sample window → post-sample tail | f/b/m\n",
                  (unsigned long)(L9110_POWERON_WAIT_MS / 1000UL),
                  (unsigned long)(POWERON_SAMPLING_WINDOW_MS / 1000UL));
#endif
    initWiFi();
    initWebServer();
    initOTA();
    temperature_init();
    ph_init();
    ec_init();
    hcsr04_init();

#ifndef DISABLE_L9110_BOOT_DEMO
    s_pwPhase       = PwMotorPhase::Wait5s;
    s_pwPhaseStart  = millis();
#else
    startSampling();
#endif
    Serial.println(F("[MAIN] Setup complete. HTTP live if WiFi connected."));
}

void startSampling(unsigned long windowMs) {
#ifndef DISABLE_L9110_BOOT_DEMO
    poweronMotorAbort();
#endif
    _windowDurationMs = windowMs;
    samplingActive    = true;
    _windowStart      = millis();
    _lastHeartbeat    = millis();
    _lastPrintMs      = millis();
    addLog("[CMD] Sampling STARTED (" + String(_windowDurationMs / 1000UL) + " s window)");
}

void pauseSampling() {
    samplingActive = false;
#ifndef DISABLE_L9110_BOOT_DEMO
    s_expectPostWindowMotorTail = false;
#endif
    addLog("[CMD] Sampling PAUSED.");
}

#ifndef DISABLE_L9110_BOOT_DEMO
static void poweronMotorAbort() {
    if (s_pwPhase != PwMotorPhase::Wait5s && s_pwPhase != PwMotorPhase::Done)
        l9110_stop();
    clock_servo_abort_to_home();
    s_pwPhase = PwMotorPhase::Done;
    s_expectPostWindowMotorTail = false;
}

static void restartBootMotorSequence() {
    l9110_stop();
    clock_servo_abort_to_home();
    samplingActive              = false;
    s_expectPostWindowMotorTail = false;
    s_pwPhase       = PwMotorPhase::Wait5s;
    s_pwPhaseStart  = millis();
    addLog("[CMD] Motor sequence restarted (" + String((unsigned long)(L9110_POWERON_WAIT_MS / 1000UL))
           + "s idle, then full automatic run).");
}

static void beginSamplingWindow(unsigned long windowMs, bool autoPostWindowMotorTail) {
    _windowDurationMs = windowMs;
    samplingActive    = true;
    _windowStart      = millis();
    _lastHeartbeat    = millis();
    _lastPrintMs      = millis();
    s_expectPostWindowMotorTail = autoPostWindowMotorTail;
    addLog("[CMD] Sampling STARTED (" + String(_windowDurationMs / 1000UL) + " s window)");
}

static void poweronMotorAdvance(PwMotorPhase next) {
    s_pwPhaseStart = millis();
    s_pwPhase      = next;
}

static void poweronMotorSequenceTick() {
    if (s_pwPhase == PwMotorPhase::Done || s_pwPhase == PwMotorPhase::SamplingAuto)
        return;

    const unsigned long now = millis();
    const unsigned long dt  = now - s_pwPhaseStart;

    switch (s_pwPhase) {
    case PwMotorPhase::Wait5s:
        if (dt >= L9110_POWERON_WAIT_MS) {
            Serial.printf("[MOTOR] %lu s idle after setup — starting pre-sample moves\n",
                          (unsigned long)(L9110_POWERON_WAIT_MS / 1000UL));
            l9110_reverse();
            clock_servo_begin_to_12();
            poweronMotorAdvance(PwMotorPhase::RevServoCcw);
            Serial.println(F("[MOTOR+SERVO] reverse 1s + CCW 1s together"));
        }
        break;
    case PwMotorPhase::RevServoCcw:
        l9110_reverse();
        clock_servo_tick();
        if (dt >= CLOCK_SERVO_CR_CCW_MS)
            clock_servo_abort_to_home();
        if (dt >= L9110_POWERON_REV1_MS) {
            l9110_stop();
            clock_servo_abort_to_home();
            poweronMotorAdvance(PwMotorPhase::PauseAfterRevServoCcw);
            Serial.println(F("[MOTOR] pause 2s"));
        }
        break;
    case PwMotorPhase::PauseAfterRevServoCcw:
        if (dt >= L9110_POWERON_PAUSE_MS) {
            l9110_forward();
            poweronMotorAdvance(PwMotorPhase::Fwd2);
            Serial.println(F("[MOTOR] forward 2.1s"));
        }
        break;
    case PwMotorPhase::Fwd2:
        if (dt >= L9110_POWERON_FWD2_MS) {
            l9110_stop();
            s_pwPhase = PwMotorPhase::SamplingAuto;
            beginSamplingWindow(POWERON_SAMPLING_WINDOW_MS, true);
            Serial.println(F("[MOTOR] sampling started"));
        }
        break;
    case PwMotorPhase::Rev3:
        l9110_reverse();
        if (dt >= L9110_POWERON_REV3_MS) {
            l9110_stop();
            poweronMotorAdvance(PwMotorPhase::PauseAfterRev3);
            Serial.println(F("[MOTOR] reverse 2.5s done — pause 1s"));
        }
        break;
    case PwMotorPhase::PauseAfterRev3:
        if (dt >= L9110_POWERON_PAUSE_AFTER_REV3_MS) {
            clock_servo_begin_to_2();
            poweronMotorAdvance(PwMotorPhase::ServoCw);
            Serial.println(F("[SERVO] CW 1s"));
        }
        break;
    case PwMotorPhase::ServoCw:
        if (!clock_servo_tick()) {
            poweronMotorAdvance(PwMotorPhase::PauseAfterServoCw);
            Serial.println(F("[MOTOR] pause 2s"));
        }
        break;
    case PwMotorPhase::PauseAfterServoCw:
        if (dt >= L9110_POWERON_PAUSE_AFTER_SERVO_MS) {
            l9110_forward();
            poweronMotorAdvance(PwMotorPhase::Fwd1);
            Serial.println(F("[MOTOR] forward 0.5s (final)"));
        }
        break;
    case PwMotorPhase::Fwd1:
        if (dt >= L9110_POWERON_FWD1_MS) {
            l9110_stop();
            s_pwPhase = PwMotorPhase::Done;
            Serial.println(F("[MOTOR] sequence complete"));
        }
        break;
    default:
        break;
    }
}
#endif

void loop() {
    ArduinoOTA.handle();
    server.handleClient();
    maintainWiFi();
    yield();

    handleSerialCommands();

    temperature_tick();
    ph_tick();
    _cachedTemp = temperature_has_data() ? get_stable_temperature() : 25.0f;
    ec_tick(_cachedTemp);

    const unsigned long _now = millis();
    if (_now - _lastHcsr04Ms >= 350UL) {
        _lastHcsr04Ms = _now;
        hcsr04_set_air_temp_c(_cachedTemp);
        const float cm = hcsr04_read_cm_median(3);
        _hcsr04In    = (cm < 0.0f) ? -1.0f : (cm / 2.54f);
    }

#ifndef DISABLE_L9110_BOOT_DEMO
    poweronMotorSequenceTick();
#endif

    if (_now - _lastSseMs >= 500UL) {
        _lastSseMs = _now;
        pushSseData();
    }

    if (!samplingActive) {
        delay(50);
        return;
    }

    unsigned long now = millis();

    if (now - _lastPrintMs >= 1000UL) {
        _lastPrintMs = now;
        addLog(temperature_has_data()
            ? "[TEMP] " + String(_cachedTemp, 2) + " C"
            : "[TEMP] Warming up...");
        addLog(ph_has_data()
            ? "[PH]   " + String(get_stable_ph(), 3)
            : "[PH]   Warming up...");
        addLog("[EC]   " + String(get_ec_voltage(),  2) + " mV | "
                         + String(get_ec_value(),    1) + " uS/cm | "
                         + String(get_ec_salinity(), 2) + " ppt");
        if (_hcsr04In < 0.0f)
            addLog("[HCSR04] no echo (check Trig/Echo/divider/GND, target in range)");
        else
            addLog("[HCSR04] " + String(_hcsr04In, 2) + " in");
    }

    if (now - _lastHeartbeat >= 10000UL) {
        _lastHeartbeat = now;
        unsigned long elapsed   = now - _windowStart;
        unsigned long remaining = (elapsed < _windowDurationMs)
                                  ? (_windowDurationMs - elapsed) / 1000UL : 0;
        addLog("[MAIN] " + String(remaining) + "s remaining");
    }

    if (now - _windowStart >= _windowDurationMs) {
        sendJsonToLog();
        addLog("[MAIN] Window complete. Send 's' to restart.");
        samplingActive = false;
#ifndef DISABLE_L9110_BOOT_DEMO
        if (s_expectPostWindowMotorTail) {
            s_expectPostWindowMotorTail = false;
            clock_servo_abort_to_home();
            l9110_reverse();
            /* After sendJsonToLog(), `now` is stale — use fresh millis() so Rev3 runs a full L9110_POWERON_REV3_MS. */
            s_pwPhaseStart = millis();
            s_pwPhase      = PwMotorPhase::Rev3;
            addLog("[MOTOR] Sample window done — post-sample sequence running.");
        }
#endif
    }
}

void initWiFi() {
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.config(local_IP, gateway, subnet);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    Serial.print("Connecting to WiFi");
    unsigned long t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
        Serial.print('.'); delay(500);
    }
    if (WiFi.status() == WL_CONNECTED) {
        Serial.println("\nConnected! IP: " + WiFi.localIP().toString());
        Serial.println("[BACKEND] POST → " + backendPostUrl());
    } else
        Serial.println("\nWiFi FAILED.");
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

void otaTask(void* pvParameters) {
    for (;;) { ArduinoOTA.handle(); vTaskDelay(10 / portTICK_PERIOD_MS); }
}

void initOTA() {
    ArduinoOTA.setHostname("pond-monitor");
    ArduinoOTA.setRebootOnSuccess(true);
    ArduinoOTA.onStart([]() {
        String t = (ArduinoOTA.getCommand() == U_FLASH) ? "sketch" : "filesystem";
        Serial.println("[OTA] Updating " + t);
    });
    ArduinoOTA.onEnd([]()  { Serial.println("[OTA] Done. Rebooting..."); });
    ArduinoOTA.onProgress([](unsigned int p, unsigned int t) {
        static int last = -1;
        int pct = p / (t / 100);
        if (pct != last && pct % 10 == 0) { last = pct; Serial.printf("[OTA] %d%%\n", pct); }
    });
    ArduinoOTA.onError([](ota_error_t e) { Serial.printf("[OTA] Error[%u]\n", e); });
    ArduinoOTA.begin();
    xTaskCreatePinnedToCore(otaTask, "OTA", 8192, NULL, 5, NULL, 0);
    Serial.println("[OTA] Task running on Core 0");
}

void initWebServer() {
    server.on("/",        handleRoot);
    server.on("/json",    handleJsonEndpoint);
    server.on("/command", handleCommand);
    server.on("/events",  handleEvents);
    server.begin();
    Serial.println("[HTTP] Server at http://" + WiFi.localIP().toString());
}

void handleEvents() {
    sseClient    = server.client();
    sseConnected = true;
    sseClient.print(
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/event-stream\r\n"
        "Cache-Control: no-cache\r\n"
        "Connection: keep-alive\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "\r\n"
    );
    sseClient.flush();
    sseClient.print(": connected\n\n");
    pushSseData();
    Serial.println("[SSE] Client connected");
}

void handleJsonEndpoint() {
    JsonDocument doc;
    doc["temperature"] = serialized(String(get_stable_temperature(), 2));
    doc["pH"]          = serialized(String(get_stable_ph(),          2));
    doc["ec_us_cm"]    = serialized(String(get_ec_value(),           1));
    doc["ec_raw_mv"]   = serialized(String(get_ec_voltage(),         2));
    doc["salinity_ppt"]= serialized(String(get_ec_salinity(),        2));
    if (_hcsr04In >= 0.0f)
        doc["distance_in"] = serialized(String(_hcsr04In, 2));
    else
        doc["distance_in"] = nullptr;
    doc["uptime_ms"]   = millis();
    doc["sampling"]    = samplingActive;

    String out;
    serializeJson(doc, out);
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.send(200, "application/json", out);
}

void handleCommand() {
    if (!server.hasArg("cmd")) { server.send(400, "text/plain", "Missing ?cmd="); return; }
    String cmd = server.arg("cmd");
    if      (cmd == "s" || cmd == "start")                  { startSampling(); server.send(200, "text/plain", "Started."); }
    else if (cmd == "p" || cmd == "pause" || cmd == "stop") { pauseSampling(); server.send(200, "text/plain", "Paused.");  }
#ifndef DISABLE_L9110_BOOT_DEMO
    else if (cmd == "mf" || cmd == "motor_fwd") {
        poweronMotorAbort();
        l9110_forward();
        server.send(200, "text/plain", "Motor forward.");
    } else if (cmd == "mb" || cmd == "motor_rev") {
        poweronMotorAbort();
        l9110_reverse();
        server.send(200, "text/plain", "Motor reverse.");
    } else if (cmd == "mn" || cmd == "motor_off") {
        poweronMotorAbort();
        l9110_stop();
        server.send(200, "text/plain", "Motor stop.");
    } else if (cmd == "seq_restart" || cmd == "restart_sequence") {
        restartBootMotorSequence();
        server.send(200, "text/plain", "Sequence restarted.");
    }
#endif
    else                                                     { server.send(400, "text/plain", "Unknown: " + cmd); }
}

void handleSerialCommands() {
    ec_calibrate(_cachedTemp);
    if (!Serial.available()) return;
    char cmd = Serial.read();
#ifndef DISABLE_L9110_BOOT_DEMO
    if      (cmd == 'f' || cmd == 'F') { poweronMotorAbort(); l9110_forward(); Serial.println(F("[MOTOR] FWD")); return; }
    else if (cmd == 'b' || cmd == 'B') { poweronMotorAbort(); l9110_reverse(); Serial.println(F("[MOTOR] REV")); return; }
    else if (cmd == 'm' || cmd == 'M') { poweronMotorAbort(); l9110_stop();    Serial.println(F("[MOTOR] STOP")); return; }
#endif
    if      (cmd == 's' || cmd == 'S' || cmd == 'r') startSampling();
    else if (cmd == 'p' || cmd == 'P')               pauseSampling();
}

String backendPostUrl() {
    return String(BACKEND_POST_URL);
}

void postReadingToBackend(const String& jsonBody) {
    if (WiFi.status() != WL_CONNECTED) {
        addLog("[HTTP] Skip POST: WiFi not connected");
        return;
    }
    const String url = backendPostUrl();
    HTTPClient http;
    http.setTimeout(20000);
    if (!http.begin(url)) {
        addLog("[HTTP] begin() failed for " + url);
        return;
    }
    http.addHeader("Content-Type", "application/json");
    const int code = http.POST(jsonBody);
    if (code > 0) {
        String resp = http.getString();
        if (resp.length() > 240) resp = resp.substring(0, 240) + "...";
        addLog("[HTTP] POST code " + String(code) + " " + resp);
    } else {
        addLog("[HTTP] POST error " + String(code) + " " + HTTPClient::errorToString(code));
    }
    http.end();
}

void sendJsonToLog() {
    if (!temperature_has_data() || !ph_has_data()) {
        addLog("{\"error\":\"Sensors not ready\"}");
        addLog("[MAIN] No HTTP POST — need temp + pH samples.");
        return;
    }
    const float temp = get_stable_temperature();
    const float ph   = get_stable_ph();

    JsonDocument doc;
    doc["id"]          = nullptr;
    doc["pond_id"]     = kPondIdDb;
    doc["pond_name"]   = kPondNameDb;
    doc["temperature"] = roundf(temp * 100.f) / 100.f;
    doc["pH"]          = roundf(ph * 100.f) / 100.f;
    doc["salinity"]    = roundf(get_ec_salinity() * 100.f) / 100.f;
    doc["ammonia"]     = 0.0f;
    doc["updated_at"]  = nullptr;

    String out;
    serializeJson(doc, out);
    addLog(out);
    postReadingToBackend(out);
}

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
  --t-teal:  #4ef0e0;
  --t-dim:   #3d5068;
  --text:    #d6e8ff;
  --radius:  14px;
}
*, *::before, *::after { box-sizing: border-box; margin: 0; padding: 0; }
body {
  background: var(--bg); color: var(--text);
  font-family: 'DM Mono', monospace; font-weight: 300;
  padding: 28px 20px 40px; max-width: 900px; margin: 0 auto;
}
header { display: flex; align-items: center; gap: 14px; margin-bottom: 32px; }
header h1 {
  font-family: 'Syne', sans-serif; font-weight: 800;
  font-size: clamp(1.5rem, 4vw, 2rem); color: #fff; letter-spacing: -0.02em;
}
.pill {
  display: flex; align-items: center; gap: 7px;
  font-size: 0.62rem; letter-spacing: 0.12em; color: var(--t-green);
  background: rgba(78,240,168,0.08); border: 1px solid rgba(78,240,168,0.2);
  padding: 4px 11px; border-radius: 20px;
}
.pill.off { color: var(--t-amber); background: rgba(240,168,78,0.08); border-color: rgba(240,168,78,0.2); }
.pill .dot { width: 6px; height: 6px; border-radius: 50%; background: currentColor; animation: blink 1.8s ease-in-out infinite; }
@keyframes blink { 0%,100%{opacity:1} 50%{opacity:0.2} }
.sensor-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(200px,1fr)); gap: 14px; margin-bottom: 16px; }
.card { background: var(--surface); border: 1px solid var(--border); border-radius: var(--radius); padding: 22px 24px 20px; position: relative; }
.card-accent { position: absolute; top: 0; left: 24px; right: 24px; height: 1.5px; border-radius: 2px; }
.temp .card-accent { background: var(--t-blue); }
.ph   .card-accent { background: var(--t-green); }
.ec   .card-accent { background: var(--t-amber); }
.sal  .card-accent { background: var(--t-teal); }
.dist .card-accent { background: #c4b5fd; }
.card-label { font-size: 0.6rem; letter-spacing: 0.16em; color: var(--t-dim); text-transform: uppercase; margin-bottom: 12px; }
.card-val { font-family: 'Syne', sans-serif; font-weight: 700; font-size: 2.8rem; line-height: 1; letter-spacing: -0.03em; }
.temp .card-val { color: var(--t-blue); }
.ph   .card-val { color: var(--t-green); }
.ec   .card-val { color: var(--t-amber); }
.sal  .card-val { color: var(--t-teal); }
.dist .card-val { color: #c4b5fd; }
.card-val.flash { animation: flash 0.3s ease; }
@keyframes flash { 0%{opacity:0.3;transform:scale(0.96)} 100%{opacity:1;transform:scale(1)} }
.card-unit { font-size: 0.68rem; color: var(--t-dim); margin-top: 8px; }
.card-sub  { font-size: 0.65rem; color: var(--t-dim); margin-top: 3px; }
.progress-card { background: var(--surface); border: 1px solid var(--border); border-radius: var(--radius); padding: 18px 24px; margin-bottom: 16px; }
.progress-header { display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px; }
.progress-title { font-size: 0.6rem; letter-spacing: 0.16em; color: var(--t-dim); text-transform: uppercase; }
.progress-time  { font-size: 0.72rem; color: var(--text); }
.bar-bg   { background: rgba(255,255,255,0.04); border-radius: 6px; height: 5px; overflow: hidden; }
.bar-fill { height: 5px; border-radius: 6px; background: linear-gradient(90deg, var(--t-blue), var(--t-green)); transition: width 0.7s cubic-bezier(0.4,0,0.2,1); width: 0%; }
.btn-row { display: flex; gap: 10px; margin-bottom: 16px; flex-wrap: wrap; }
button { font-family: 'DM Mono', monospace; font-size: 0.72rem; letter-spacing: 0.08em; padding: 9px 18px; border-radius: 8px; cursor: pointer; border: 1px solid; transition: all 0.15s ease; }
.btn-start { background: transparent; border-color: var(--t-green); color: var(--t-green); }
.btn-start:hover { background: var(--t-green); color: var(--bg); }
.btn-pause { background: transparent; border-color: var(--t-amber); color: var(--t-amber); }
.btn-pause:hover { background: var(--t-amber); color: var(--bg); }
.btn-json  { background: transparent; border-color: rgba(255,255,255,0.12); color: var(--t-dim); }
.btn-json:hover { border-color: rgba(255,255,255,0.3); color: var(--text); }
.btn-seq { background: transparent; border-color: var(--t-teal); color: var(--t-teal); }
.btn-seq:hover { background: var(--t-teal); color: var(--bg); }
.log-card { background: var(--surface); border: 1px solid var(--border); border-radius: var(--radius); overflow: hidden; }
.log-header { padding: 13px 20px; border-bottom: 1px solid var(--border); font-size: 0.6rem; letter-spacing: 0.16em; color: var(--t-dim); text-transform: uppercase; display: flex; justify-content: space-between; align-items: center; }
#logFeed { height: 220px; overflow-y: auto; padding: 12px 20px; font-size: 0.67rem; line-height: 1.85; scrollbar-width: thin; scrollbar-color: var(--border) transparent; }
#logFeed::-webkit-scrollbar { width: 3px; }
#logFeed::-webkit-scrollbar-thumb { background: var(--border); border-radius: 3px; }
.l-temp { color: var(--t-blue); }
.l-ph   { color: var(--t-green); }
.l-ec   { color: #a78bfa; }
.l-hcsr04 { color: #c4b5fd; }
.l-main { color: var(--t-dim); }
.l-cmd  { color: var(--t-amber); }
.l-mot  { color: #e8b86d; }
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
  <div class="card sal">
    <div class="card-accent"></div>
    <div class="card-label">Salinity</div>
    <div class="card-val" id="sal">--</div>
    <div class="card-unit">ppt (‰)</div>
    <div class="card-sub" id="salpct">-- % NaCl equiv</div>
  </div>
  <div class="card dist">
    <div class="card-accent"></div>
    <div class="card-label">HC-SR04 distance</div>
    <div class="card-val" id="dist">--</div>
    <div class="card-unit">inches</div>
    <div class="card-sub">Trig 19 · Echo 18 (use divider for 5V echo)</div>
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
  <button class="btn-seq" onclick="sendCmd('seq_restart')">↻ Restart motor sequence</button>
  <button class="btn-json" onclick="window.open('/json','_blank')">{ } JSON</button>
</div>
<div class="btn-row">
  <button class="btn-start" onclick="sendCmd('mf')">Motor ▶ FWD</button>
  <button class="btn-pause" onclick="sendCmd('mb')">Motor ◀ REV</button>
  <button class="btn-json" onclick="sendCmd('mn')">Motor stop</button>
</div>
<div class="log-card">
  <div class="log-header">
    <span>Serial Log</span>
    <span id="logStatus" style="color:var(--t-dim)">● LIVE</span>
  </div>
  <div id="logFeed"></div>
</div>
<script>
const MAX_LOG_LINES = 200;
const logLines = [];
function colorLine(l) {
  if (l.includes('[TEMP]')) return `<div class="l-temp">${l}</div>`;
  if (l.includes('[PH]'))   return `<div class="l-ph">${l}</div>`;
  if (l.includes('[EC]'))   return `<div class="l-ec">${l}</div>`;
  if (l.includes('[HCSR04]')) return `<div class="l-hcsr04">${l}</div>`;
  if (l.includes('[CMD]'))  return `<div class="l-cmd">${l}</div>`;
  if (l.includes('[MOTOR]') || l.includes('[SERVO]')) return `<div class="l-mot">${l}</div>`;
  if (l.includes('[MAIN]')) return `<div class="l-main">${l}</div>`;
  if (l.includes('error') || l.includes('Error')) return `<div class="l-err">${l}</div>`;
  return `<div class="l-main">${l}</div>`;
}
function appendLog(line) {
  logLines.push(line);
  if (logLines.length > MAX_LOG_LINES) logLines.shift();
  const feed = document.getElementById('logFeed');
  const atBottom = feed.scrollHeight - feed.clientHeight - feed.scrollTop < 40;
  feed.innerHTML = logLines.map(colorLine).join('');
  if (atBottom) feed.scrollTop = feed.scrollHeight;
}
function flash(el) { el.classList.remove('flash'); void el.offsetWidth; el.classList.add('flash'); }
function setStatus(connected, sampling) {
  const pill = document.getElementById('statusPill');
  const txt  = document.getElementById('statusText');
  if (!connected)      { pill.className = 'pill off'; txt.textContent = 'OFFLINE'; }
  else if (sampling)   { pill.className = 'pill';     txt.textContent = 'LIVE';    }
  else                 { pill.className = 'pill off'; txt.textContent = 'PAUSED';  }
}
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
    setVal('sal',  parseFloat(d.salinity).toFixed(2));
    const mv  = document.getElementById('ecmv');
    if (mv)  mv.textContent  = parseFloat(d.ec_mv).toFixed(2) + ' mV raw';
    const sp  = document.getElementById('salpct');
    if (sp)  sp.textContent  = (parseFloat(d.salinity) / 10).toFixed(3) + '% NaCl equiv';
    const distEl = document.getElementById('dist');
    if (distEl) {
      if (d.distance_in == null || d.distance_in === undefined || !isFinite(Number(d.distance_in))) {
        if (distEl.textContent !== '--') { distEl.textContent = '--'; flash(distEl); }
      } else {
        const v = Number(d.distance_in).toFixed(2);
        if (distEl.textContent !== v) { distEl.textContent = v; flash(distEl); }
      }
    }
    document.getElementById('barFill').style.width = d.progress + '%';
    const tl = document.getElementById('timeLeft');
    tl.textContent = d.sampling ? d.remaining + 's remaining' : 'Paused';
    setStatus(true, d.sampling);
    document.getElementById('logStatus').style.color = 'var(--t-green)';
  });
  src.addEventListener('log', function(e) {
    try { appendLog(JSON.parse(e.data)); } catch { appendLog(e.data); }
  });
  src.onerror = function() {
    setStatus(false, false);
    document.getElementById('timeLeft').textContent = 'Reconnecting...';
    document.getElementById('logStatus').style.color = 'var(--t-amber)';
    src.close();
    setTimeout(connectSSE, 3000);
  };
}
connectSSE();
async function sendCmd(cmd) {
  try {
    const r = await fetch('/command?cmd=' + encodeURIComponent(cmd));
    if (!r.ok) { const t = await r.text().catch(() => ''); appendLog('[ERR] ' + cmd + ': ' + (t || r.status)); }
  } catch(e) { appendLog('[ERR] Command failed'); }
}
</script>
</body>
</html>
)rawhtml");
}
