#include <Arduino.h>
#include <cstring>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoOTA.h>
#include <WebServer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

#include "temperature_sensor.h"
#include "ph_sensor.h"
#include "ec_sensor.h"
#include "hcsr04_ultrasonic.h"
#include "readings_store.h"
#include <LittleFS.h>

#ifndef DISABLE_L9110_BOOT_DEMO
#include "motor_l9110.h"
#include "clock_servo.h"
#endif

#ifndef SAMPLING_WINDOW_MS
#define SAMPLING_WINDOW_MS  180000UL
#endif
/** Auto boot: sampling window after preset forward; manual `s` uses SAMPLING_WINDOW_MS. */
#ifndef POWERON_SAMPLING_WINDOW_MS
#define POWERON_SAMPLING_WINDOW_MS  180000UL
#endif

static constexpr int kPondIdDb      = 1;
static const char* kPondNameDb = "PND-001";

/** Posted reading quality (ammonia excluded). Restart motor→sample sequence at most once per boot when POST would be bad. */
static constexpr float kIdealTempMinC     = 26.0f;
static constexpr float kIdealTempMaxC     = 30.0f;
static constexpr float kIdealPhMin        = 7.5f;
static constexpr float kIdealPhMax        = 8.5f;
static constexpr float kIdealSalinityMinPpt = 15.0f;
static constexpr float kIdealSalinityMaxPpt = 25.0f;
static constexpr float kIdealWaterLevelMinIn = 25.0f;
static constexpr float kIdealWaterLevelMaxIn = 30.0f;

static inline float round2(float x) { return roundf(x * 100.f) / 100.f; }

/** Exact 2 decimal JSON numbers for backend POST (avoids 8.059999 after deserialize+serialize). */
static void backendJsonQuantize2dp(JsonDocument& doc) {
    static const char* const keys[] = {
        "temperature", "pH", "salinity", "ec_us_cm", "ammonia",
        "water_level", "water_level_in", "distance_in",
    };
    constexpr size_t nk = sizeof(keys) / sizeof(keys[0]);
    char bufs[nk][16];

    for (size_t i = 0; i < nk; ++i) {
        const char* k = keys[i];
        JsonVariant v = doc[k];
        if (v.isNull())
            continue;

        double d = 0.0;
        if (v.is<double>() || v.is<float>())
            d = v.as<double>();
        else if (v.is<long>() || v.is<int>())
            d = (double)v.as<long>();
        else
            continue;

        snprintf(bufs[i], sizeof(bufs[i]), "%.2f", round(d * 100.0) / 100.0);
        doc[k] = serialized(bufs[i]);
    }
}

/** JSON number literal with exactly two fractional digits (e.g. 0 -> 0.00). C++11-safe (no `auto` return). */
#define JSON_FIXED2(v) serialized(String(round2(v), 2))

static bool readingsWouldFailQualityGate(float tempC, float ph, float salPpt, float ecUsCm, float waterLevelInIn,
                                          bool waterLevelValid) {
    if (!waterLevelValid || waterLevelInIn <= 0.f)
        return true;
    if (tempC <= 0.f || ph <= 0.f || salPpt <= 0.f || ecUsCm <= 0.f)
        return true;
    if (tempC < kIdealTempMinC || tempC > kIdealTempMaxC)
        return true;
    if (ph < kIdealPhMin || ph > kIdealPhMax)
        return true;
    if (salPpt < kIdealSalinityMinPpt || salPpt > kIdealSalinityMaxPpt)
        return true;
    if (waterLevelInIn < kIdealWaterLevelMinIn || waterLevelInIn > kIdealWaterLevelMaxIn)
        return true;
    return false;
}

/** Backend POST runs on Core 0; gear/servo timing runs in `motorServiceTask` on Core 1 (not loop). */
#ifndef BACKEND_POST_BODY_MAX
/** Must fit full JSON (pond_name + many fields + `new_reading`) after sanitize; 1024 was truncating bodies. */
#define BACKEND_POST_BODY_MAX  2048
#endif
static QueueHandle_t s_backendPostQueue;
static TaskHandle_t  s_httpPostTaskHandle;
/** INSERT still in flight on worker — httpPostWorkerTask; used if queue bookkeeping needs it. */
static volatile int s_pendingInsertPostCount = 0;

bool postReadingToBackend(const String& jsonBody, bool fromFlushQueue);

/** PHP: `new_reading` truthy → INSERT (new id); no `id`/`new_reading` → update latest (ammonia ESP). Strip row `id` here. */
static void backendJsonEnsureInsertOnly(String& body) {
    if (body.length() == 0 || body[0] != '{')
        return;
    JsonDocument doc;
    const DeserializationError err = deserializeJson(doc, body);
    if (err) {
        Serial.println(F("[HTTP] POST JSON sanitize skipped (parse error) — server may UPDATE if body had id"));
        return;
    }
    doc.remove("id");
    doc.remove("update_latest");
    doc["new_reading"] = true;
    backendJsonQuantize2dp(doc);
    body = "";
    serializeJson(doc, body);
}

static void httpPostWorkerTask(void* /*param*/) {
    char buf[BACKEND_POST_BODY_MAX];
    for (;;) {
        /* FIFO: drain offline queue on flash before live POSTs — never block loop() with this. */
        if (WiFi.status() == WL_CONNECTED && readings_pending_nonempty()) {
            readings_flush_pending_up_to(1);
            continue;
        }
        if (xQueueReceive(s_backendPostQueue, buf, pdMS_TO_TICKS(250)) != pdTRUE)
            continue;
        if (WiFi.status() == WL_CONNECTED)
            (void)postReadingToBackend(String(buf), false);
        else {
            String pending = String(buf);
            backendJsonEnsureInsertOnly(pending);
            readings_append_pending_json(pending);
        }
    }
}

static void queueBackendPost(const String& body) {
    if (!s_backendPostQueue || body.length() == 0)
        return;
    String cleaned = body;
    backendJsonEnsureInsertOnly(cleaned);
    const size_t n = cleaned.length();
    if (n >= BACKEND_POST_BODY_MAX) {
        Serial.printf("[HTTP] POST JSON %u bytes >= BACKEND_POST_BODY_MAX — truncated, server may reject\n",
                      (unsigned)n);
    }
    char buf[BACKEND_POST_BODY_MAX];
    if (n >= BACKEND_POST_BODY_MAX) {
        cleaned.toCharArray(buf, BACKEND_POST_BODY_MAX);
        buf[BACKEND_POST_BODY_MAX - 1] = '\0';
    } else {
        cleaned.toCharArray(buf, sizeof(buf));
    }
    if (xQueueSend(s_backendPostQueue, buf, 0) != pdTRUE) {
        char drop[BACKEND_POST_BODY_MAX];
        (void)xQueueReceive(s_backendPostQueue, drop, 0);
        /* Dropped message never reaches postReadingToBackend — release INSERT refcount if needed. */
        if (strstr(drop, "\"update_latest\"") == nullptr && strstr(drop, "\"id\"") == nullptr &&
            s_pendingInsertPostCount > 0)
            s_pendingInsertPostCount--;
        (void)xQueueSend(s_backendPostQueue, buf, 0);
    }
}

static void initBackendPostTask() {
    s_backendPostQueue = xQueueCreate(8, BACKEND_POST_BODY_MAX);
    if (!s_backendPostQueue) {
        Serial.println(F("[HTTP] backend queue alloc failed — POST will not run"));
        return;
    }
    if (xTaskCreatePinnedToCore(httpPostWorkerTask, "httpPost", 8192, nullptr, 5, &s_httpPostTaskHandle, 0) != pdPASS)
        Serial.println(F("[HTTP] httpPost task create failed"));
}

#ifndef BACKEND_POST_URL
#define BACKEND_POST_URL "http://192.168.1.178/smartprawn/backend/smart_prawn_parameters.php"
#endif
#ifndef WATER_LEVEL_POST_URL
#define WATER_LEVEL_POST_URL "http://136.112.99.103/water_level.php"
#endif
#ifndef WATER_LEVEL_POST_INTERVAL_MS
#define WATER_LEVEL_POST_INTERVAL_MS 60000UL
#endif
/** Moving average depth for remote APIs: last N valid HCSR04 samples (~350 ms apart). */
#ifndef WATER_LEVEL_POST_RING_SIZE
#define WATER_LEVEL_POST_RING_SIZE 5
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
/** Water depth (in) = HCSR04_SENSOR_HEIGHT_INCHES − air gap; −1 if no echo. */
static float         _hcsr04WaterIn      = -1.0f;
static unsigned long _lastHcsr04Ms      = 0;
/** Sums of valid HCSR04 samples during the current sampling window (for POST/CSV average). */
static float         s_windowHcsr04AirSumIn   = 0.0f;
static float         s_windowHcsr04WaterSumIn = 0.0f;
static unsigned      s_windowHcsr04Count      = 0;

static portMUX_TYPE  s_wlPostRingMux = portMUX_INITIALIZER_UNLOCKED;
static float         s_wlPostRingWater[WATER_LEVEL_POST_RING_SIZE];
static float         s_wlPostRingAir[WATER_LEVEL_POST_RING_SIZE];
static uint8_t       s_wlPostRingNext  = 0;
static uint8_t       s_wlPostRingCount = 0;

static void waterLevelPostRingPush(float waterIn, float airIn) {
    portENTER_CRITICAL(&s_wlPostRingMux);
    s_wlPostRingWater[s_wlPostRingNext] = waterIn;
    s_wlPostRingAir[s_wlPostRingNext]   = airIn;
    s_wlPostRingNext                    = (uint8_t)((s_wlPostRingNext + 1) % WATER_LEVEL_POST_RING_SIZE);
    if (s_wlPostRingCount < WATER_LEVEL_POST_RING_SIZE)
        s_wlPostRingCount++;
    portEXIT_CRITICAL(&s_wlPostRingMux);
}

/** Average of last up to WATER_LEVEL_POST_RING_SIZE valid readings (for both backend JSON and water_level.php). */
static bool waterLevelAverageForPost(float& outWaterIn, float& outAirIn) {
    portENTER_CRITICAL(&s_wlPostRingMux);
    const uint8_t n = s_wlPostRingCount;
    if (n == 0) {
        portEXIT_CRITICAL(&s_wlPostRingMux);
        return false;
    }
    float sw = 0.0f, sa = 0.0f;
    for (uint8_t i = 0; i < n; i++) {
        sw += s_wlPostRingWater[i];
        sa += s_wlPostRingAir[i];
    }
    portEXIT_CRITICAL(&s_wlPostRingMux);
    outWaterIn = sw / (float)n;
    outAirIn   = sa / (float)n;
    return true;
}

#ifndef DISABLE_L9110_BOOT_DEMO
static void postBackendInsertFromTailSnapshot();
static void sendJsonToFlashOnlyArmIdeal();
/** Skip L9110_POWERON_WAIT_MS once after quality restart. */
static bool          s_skipBootWaitOnce            = false;
/** After INSERT POST, run ideal check when motor tail completes (not at sampling end). */
static bool          s_idealCheckPendingAfterTail  = false;
/** True once the single allowed restart has been triggered — never restart twice per boot. */
static bool          s_qualityRestartConsumed      = false;
/** Set when first sample was bad: next window end POSTs retry reading (always INSERT, new row). */
static bool          s_qualityRetrySamplePending   = false;
/** First-sample snapshot for ideal check / deferred DB POST (ultrasonic: ring avg for API fields). */
static float         s_tailPostedTemp, s_tailPostedPh, s_tailPostedSal, s_tailPostedEc, s_tailPostedWaterIn,
                     s_tailPostedAirIn;
static bool          s_tailPostedWaterValid;
#endif

#ifndef DISABLE_L9110_BOOT_DEMO
enum class PwMotorPhase : uint8_t {
    Wait5s,
    RevServoCcw,
    PauseAfterRevServoCcw,
    Fwd2,
    SamplingAuto,
    Rev3,
    PauseAfterRev3,
    /** Servo CW 2s full only (no gear). */
    ServoCwPostSample,
    /** Pause before final gear forward. */
    PauseAfterServoPostSample,
    /** Gear forward 0.4s then Done. */
    FwdTailEnd,
    Done
};
static PwMotorPhase  s_pwPhase              = PwMotorPhase::Wait5s;
static unsigned long s_pwPhaseStart         = 0;
static bool          s_expectPostWindowMotorTail = false;
/** True after serial `f`/`b` or HTTP mf/mb until `m`/`mn` or abort — skips idle hold so manual drive works. */
static bool          s_manualMotorDriveActive    = false;

/** Async motor commands — all L9110/servo work runs in `motorServiceTask` so slow WiFi/HTTP cannot stretch phases. */
enum class MotorMsgType : uint8_t {
    AbortSequence,
    WindowEndStop,
    WindowEndPostTail,
    PauseHold,
    RestartBoot,
    /** Same as RestartBoot but first motor phase skips L9110_POWERON_WAIT_MS (quality retry). */
    RestartBootNoWait,
    ManualFwd,
    ManualRev,
    ManualStop,
};
static QueueHandle_t s_motorMsgQueue;
static void          applyMotorMsg(MotorMsgType m);
static void          motorServiceTask(void* param);
static void          initMotorServiceTask();

static void          poweronMotorAbort();
static void          beginSamplingWindow(unsigned long windowMs, bool autoPostWindowMotorTail);
static void          poweronMotorSequenceTick();
#endif

void addLog(const String& line);
void startSampling(unsigned long windowMs = SAMPLING_WINDOW_MS, bool notifySse = true);
void pauseSampling(bool notifySse = true);
void sendJsonToLog();
String backendPostUrl();
void handleSerialCommands();
void initWiFi();
void maintainWiFi();
void initOTA();
void initWebServer();
void handleRoot();
void handleDownloadReadingsLogCsv();
void handleDownloadBackendMirrorCsv();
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

    unsigned long boot_wait_remaining = 0;
    unsigned int  boot_wait_progress  = 0;
#ifndef DISABLE_L9110_BOOT_DEMO
    if (!samplingActive && s_pwPhase == PwMotorPhase::Wait5s) {
        const unsigned long dt = millis() - s_pwPhaseStart;
        if (dt < L9110_POWERON_WAIT_MS) {
            boot_wait_remaining = (L9110_POWERON_WAIT_MS - dt) / 1000UL;
            boot_wait_progress  = (unsigned int)min(100UL, dt * 100UL / L9110_POWERON_WAIT_MS);
        }
    }
#endif

    String json = "{";
    json += "\"temperature\":"  + String(_cachedTemp,           2) + ",";
    json += "\"pH\":"           + String(get_stable_ph(),       2) + ",";
    json += "\"ec\":"           + String(get_ec_value(),        1) + ",";
    json += "\"ec_mv\":"        + String(get_ec_voltage(),      2) + ",";
    json += "\"salinity\":"     + String(get_ec_salinity(),     2) + ",";
    if (_hcsr04In < 0.0f) {
        json += "\"distance_in\":null,";
        json += "\"water_level_in\":null,";
    } else {
        json += "\"distance_in\":" + String(_hcsr04In, 2) + ",";
        json += "\"water_level_in\":" + String(_hcsr04WaterIn, 2) + ",";
    }
    json += "\"remaining\":"    + String(remaining)                + ",";
    json += "\"progress\":"     + String(progress)                 + ",";
    json += "\"sampling\":"     + (samplingActive ? String("true") : String("false")) + ",";
    json += "\"sampling_window_sec\":" + String(_windowDurationMs / 1000UL) + ",";
    json += "\"boot_wait_total_sec\":";
#ifndef DISABLE_L9110_BOOT_DEMO
    json += String(L9110_POWERON_WAIT_MS / 1000UL);
#else
    json += "0";
#endif
    json += ",";
    json += "\"boot_wait_remaining\":" + String(boot_wait_remaining) + ",";
    json += "\"boot_wait_progress\":"   + String(boot_wait_progress);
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

/** Water-level-only API: fixed interval, separate URL, does not use readings queue or motor/sampling state. */
static void waterLevelApiPostTask(void* /*param*/) {
    for (;;) {
        if (WiFi.status() == WL_CONNECTED) {
            float wlAvg = 0.0f, airAvgForWlApi = 0.0f;
            const bool wlValid = waterLevelAverageForPost(wlAvg, airAvgForWlApi);
            (void)airAvgForWlApi;
            const float wlIn   = wlValid ? wlAvg : 0.0f;
            /* water_level.php expects form POST, not JSON — JSON returns {"message":"Invalid input"}. */
            String body = "pond_id=";
            body += String(kPondIdDb);
            body += "&water_level=";
            body += String(wlIn, 2);
            body += "&pond_name=";
            body += kPondNameDb;

            HTTPClient http;
            http.setTimeout(5000);
            if (!http.begin(WATER_LEVEL_POST_URL)) {
                Serial.println(F("[WL-API] begin() failed"));
            } else {
                http.addHeader("Content-Type", "application/x-www-form-urlencoded");
                const int code = http.POST(body);
                if (code > 0) {
                    String resp = http.getString();
                    if (resp.length() > 200) resp = resp.substring(0, 200) + "...";
                    Serial.printf("[WL-API] POST %d %s\n", code, resp.c_str());
                } else {
                    const String err = HTTPClient::errorToString(code);
                    Serial.printf("[WL-API] POST error %d %s\n", code, err.c_str());
                }
                http.end();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(WATER_LEVEL_POST_INTERVAL_MS));
    }
}

static void initWaterLevelApiPostTask() {
    if (xTaskCreatePinnedToCore(waterLevelApiPostTask, "wlApiPost", 4096, nullptr, 3, nullptr, 0) != pdPASS)
        Serial.println(F("[WL-API] task create failed"));
}

void setup() {
#ifndef DISABLE_L9110_BOOT_DEMO
    /* Brake L9110 pins before Serial or servo delay — floating inputs can drive the bridge at boot. */
    l9110_brake_pins_immediate();
#endif
    Serial.begin(115200);
#ifndef DISABLE_L9110_BOOT_DEMO
    l9110_init();
    clock_servo_init();
    initMotorServiceTask();
#endif
    delay(300);
    readings_store_init();
    Serial.println("=== Pond Monitor Booting ===");
    Serial.println("EC cal: ENTEREC → buffer 12.88 mS/cm → EXITEC | RESETEC | CALSTATUS");
    Serial.println(F("pH cal (Atlas EZO): type +PHCAL then Enter — lines go to probe UART; +PHEND to exit."));
#ifndef DISABLE_L9110_BOOT_DEMO
    Serial.println(F("Seq: idle→rev+CCW→pause→fwd→sample→rev→… | f/b/m"));
    Serial.printf(
        "  %lu s idle → 3s rev+CCW → 2s pause → 2s fwd → %lu s sample → 2.2s rev → "
        "1s pause → CW 2s full → pause 2s → fwd 0.4s → done\n"
        "  (motor/servo step durations: motor_l9110.h / clock_servo.h)\n",
        (unsigned long)(L9110_POWERON_WAIT_MS / 1000UL),
        (unsigned long)(POWERON_SAMPLING_WINDOW_MS / 1000UL));
#endif
    initWiFi();
    if (WiFi.status() == WL_CONNECTED) {
        const unsigned n = readings_pending_line_count();
        if (n > 0)
            Serial.printf("[FS] WiFi up — %u queued reading(s) will upload in background (HTTP task).\n", n);
    }
    initBackendPostTask();
    initWaterLevelApiPostTask();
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

void startSampling(unsigned long windowMs, bool notifySse) {
#ifndef DISABLE_L9110_BOOT_DEMO
    poweronMotorAbort();
#endif
    _windowDurationMs = windowMs;
    samplingActive    = true;
    _windowStart      = millis();
    _lastHeartbeat    = millis();
    _lastPrintMs      = millis();
    s_windowHcsr04AirSumIn   = 0.0f;
    s_windowHcsr04WaterSumIn = 0.0f;
    s_windowHcsr04Count      = 0;
    if (notifySse)
        addLog("[CMD] Sampling STARTED (" + String(_windowDurationMs / 1000UL) + " s window)");
}

void pauseSampling(bool notifySse) {
    samplingActive = false;
#ifndef DISABLE_L9110_BOOT_DEMO
    if (s_motorMsgQueue) {
        MotorMsgType m = MotorMsgType::PauseHold;
        (void)xQueueSend(s_motorMsgQueue, &m, portMAX_DELAY);
    }
#endif
    if (notifySse)
        addLog("[CMD] Sampling PAUSED.");
}

#ifndef DISABLE_L9110_BOOT_DEMO
static void poweronMotorAbort() {
    if (!s_motorMsgQueue)
        return;
    MotorMsgType m = MotorMsgType::AbortSequence;
    (void)xQueueSend(s_motorMsgQueue, &m, portMAX_DELAY);
}

static void restartBootMotorSequence() {
    if (s_motorMsgQueue) {
        MotorMsgType m = MotorMsgType::RestartBoot;
        (void)xQueueSend(s_motorMsgQueue, &m, portMAX_DELAY);
    }
    /* Log from HTTP handler after server.send — addLog(SSE) before send blocks /command and hangs the UI. */
}

static void restartBootMotorSequenceNoWait() {
    if (s_motorMsgQueue) {
        MotorMsgType m = MotorMsgType::RestartBootNoWait;
        (void)xQueueSend(s_motorMsgQueue, &m, portMAX_DELAY);
    }
}

static void beginSamplingWindow(unsigned long windowMs, bool autoPostWindowMotorTail) {
    _windowDurationMs = windowMs;
    samplingActive    = true;
    _windowStart      = millis();
    _lastHeartbeat    = millis();
    _lastPrintMs      = millis();
    s_windowHcsr04AirSumIn   = 0.0f;
    s_windowHcsr04WaterSumIn = 0.0f;
    s_windowHcsr04Count      = 0;
    s_expectPostWindowMotorTail = autoPostWindowMotorTail;
    addLog("[CMD] Sampling STARTED (" + String(_windowDurationMs / 1000UL) + " s window)");
}

static void poweronMotorAdvance(PwMotorPhase next) {
    s_pwPhaseStart = millis();
    s_pwPhase      = next;
}

/** True while boot/post-sample sequence is actively driving the gear motor (refresh PWM every tick). */
static bool motorSequenceDcMotorDriving() {
    switch (s_pwPhase) {
    case PwMotorPhase::RevServoCcw:
    case PwMotorPhase::Fwd2:
    case PwMotorPhase::Rev3:
        return true;
    case PwMotorPhase::FwdTailEnd:
        return true;
    default:
        return false;
    }
}

/* Durations are only the *_MS defines below; each phase advances when elapsed time >= that (minimum hold). */
static void poweronMotorSequenceTick() {
    if (s_pwPhase == PwMotorPhase::Done || s_pwPhase == PwMotorPhase::SamplingAuto)
        return;

    const unsigned long now = millis();
    const unsigned long dt  = now - s_pwPhaseStart;

    switch (s_pwPhase) {
    case PwMotorPhase::Wait5s:
        if (s_skipBootWaitOnce || dt >= L9110_POWERON_WAIT_MS) {
            if (s_skipBootWaitOnce)
                s_skipBootWaitOnce = false;
            Serial.printf("[MOTOR] %lu s idle after setup — starting pre-sample moves\n",
                          (unsigned long)(L9110_POWERON_WAIT_MS / 1000UL));
            l9110_reverse();
            clock_servo_begin_to_12_ms((uint16_t)L9110_POWERON_BOOT_SERVO_CCW_MS);
            poweronMotorAdvance(PwMotorPhase::RevServoCcw);
            Serial.println(F("[MOTOR+SERVO] reverse 3s + CCW 3s together"));
        }
        break;
    case PwMotorPhase::RevServoCcw:
        l9110_reverse();
        clock_servo_tick();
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
            Serial.println(F("[MOTOR] forward 2s"));
        }
        break;
    case PwMotorPhase::Fwd2:
        l9110_forward();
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
            Serial.println(F("[MOTOR] reverse 2.2s done — 1s pause then servo"));
        }
        break;
    case PwMotorPhase::PauseAfterRev3:
        if (dt >= L9110_POWERON_PAUSE_AFTER_REV3_MS) {
            clock_servo_begin_to_2_full_ms((uint16_t)L9110_POST_SAMPLE_SERVO_CW_MS);
            poweronMotorAdvance(PwMotorPhase::ServoCwPostSample);
            Serial.println(F("[SERVO] CW 2s full (post-sample, gear off)"));
        }
        break;
    case PwMotorPhase::ServoCwPostSample:
        if (!clock_servo_tick()) {
            poweronMotorAdvance(PwMotorPhase::PauseAfterServoPostSample);
            Serial.println(F("[MOTOR] pause 2s"));
        }
        break;
    case PwMotorPhase::PauseAfterServoPostSample:
        if (dt >= L9110_POST_SAMPLE_PAUSE_AFTER_SERVO_MS) {
            l9110_forward();
            poweronMotorAdvance(PwMotorPhase::FwdTailEnd);
            Serial.println(F("[MOTOR] fwd 0.4s (final)"));
        }
        break;
    case PwMotorPhase::FwdTailEnd:
        l9110_forward();
        if (dt >= L9110_POST_SAMPLE_FINAL_FWD_MS) {
            l9110_stop();
            s_manualMotorDriveActive = false;
            Serial.println(F("[MOTOR] sequence complete"));
            if (s_idealCheckPendingAfterTail) {
                s_idealCheckPendingAfterTail = false;
                const bool bad =
                    readingsWouldFailQualityGate(s_tailPostedTemp, s_tailPostedPh, s_tailPostedSal, s_tailPostedEc,
                                                 s_tailPostedWaterIn, s_tailPostedWaterValid);
                if (!bad) {
                    postBackendInsertFromTailSnapshot();
                    s_pwPhase = PwMotorPhase::Done;
                } else if (!s_qualityRestartConsumed) {
                    s_qualityRestartConsumed        = true;
                    s_qualityRetrySamplePending     = true;
                    clock_servo_abort_to_home();
                    samplingActive                  = false;
                    s_expectPostWindowMotorTail     = false;
                    s_pwPhase                       = PwMotorPhase::Wait5s;
                    s_pwPhaseStart                  = millis();
                    s_skipBootWaitOnce              = true;
                    addLog("[POST] First sample out of ideal range — one full retry (no boot wait); "
                           "second sample POSTs as a new DB row (INSERT, never overwrite).");
                    addLog("[POST] Ideal: temp " + String(kIdealTempMinC, 0) + "-" + String(kIdealTempMaxC, 0) +
                           " C, pH " + String(kIdealPhMin, 1) + "-" + String(kIdealPhMax, 1) + ", salinity " +
                           String(kIdealSalinityMinPpt, 0) + "-" + String(kIdealSalinityMaxPpt, 0) + " ppt, water " +
                           String(kIdealWaterLevelMinIn, 0) + "-" + String(kIdealWaterLevelMaxIn, 0) +
                           " in (ammonia N/A).");
                } else {
                    postBackendInsertFromTailSnapshot();
                    addLog("[POST] Still out of ideal after retry already used — posting first sample anyway "
                           "(new INSERT row).");
                    s_pwPhase = PwMotorPhase::Done;
                }
            } else
                s_pwPhase = PwMotorPhase::Done;
        }
        break;
    default:
        break;
    }
}

static void applyMotorMsg(MotorMsgType m) {
    switch (m) {
    case MotorMsgType::AbortSequence:
        s_idealCheckPendingAfterTail = false;
        if (s_pwPhase != PwMotorPhase::Wait5s && s_pwPhase != PwMotorPhase::Done)
            l9110_stop();
        clock_servo_abort_to_home();
        s_pwPhase                   = PwMotorPhase::Done;
        s_expectPostWindowMotorTail = false;
        s_manualMotorDriveActive    = false;
        break;
    case MotorMsgType::WindowEndStop:
        l9110_stop();
        clock_servo_abort_to_home();
        break;
    case MotorMsgType::WindowEndPostTail:
        l9110_stop();
        clock_servo_abort_to_home();
        l9110_reverse();
        s_pwPhaseStart = millis();
        s_pwPhase      = PwMotorPhase::Rev3;
        addLog("[MOTOR] Sample window done — post-sample sequence running.");
        break;
    case MotorMsgType::PauseHold:
        s_expectPostWindowMotorTail = false;
        l9110_stop();
        clock_servo_abort_to_home();
        break;
    case MotorMsgType::RestartBoot:
        l9110_stop();
        clock_servo_abort_to_home();
        samplingActive              = false;
        s_manualMotorDriveActive    = false;
        s_expectPostWindowMotorTail = false;
        s_pwPhase       = PwMotorPhase::Wait5s;
        s_pwPhaseStart  = millis();
        break;
    case MotorMsgType::RestartBootNoWait:
        l9110_stop();
        clock_servo_abort_to_home();
        samplingActive              = false;
        s_manualMotorDriveActive    = false;
        s_expectPostWindowMotorTail = false;
        s_pwPhase       = PwMotorPhase::Wait5s;
        s_pwPhaseStart  = millis();
        s_skipBootWaitOnce = true;
        break;
    case MotorMsgType::ManualFwd:
        if (s_pwPhase != PwMotorPhase::Wait5s && s_pwPhase != PwMotorPhase::Done)
            l9110_stop();
        clock_servo_abort_to_home();
        s_pwPhase                   = PwMotorPhase::Done;
        s_expectPostWindowMotorTail = false;
        s_manualMotorDriveActive    = false;
        l9110_forward();
        s_manualMotorDriveActive = true;
        break;
    case MotorMsgType::ManualRev:
        if (s_pwPhase != PwMotorPhase::Wait5s && s_pwPhase != PwMotorPhase::Done)
            l9110_stop();
        clock_servo_abort_to_home();
        s_pwPhase                   = PwMotorPhase::Done;
        s_expectPostWindowMotorTail = false;
        s_manualMotorDriveActive    = false;
        l9110_reverse();
        s_manualMotorDriveActive = true;
        break;
    case MotorMsgType::ManualStop:
        if (s_pwPhase != PwMotorPhase::Wait5s && s_pwPhase != PwMotorPhase::Done)
            l9110_stop();
        clock_servo_abort_to_home();
        s_pwPhase                   = PwMotorPhase::Done;
        s_expectPostWindowMotorTail = false;
        s_manualMotorDriveActive    = false;
        l9110_stop();
        break;
    default:
        break;
    }
}

/** ~5 ms cadence on APP CPU, priority above `loopTask`, so TCP/WiFi/WebServer stalls do not extend timed motor phases. */
static void motorServiceTask(void* /*param*/) {
    MotorMsgType msg;
    static unsigned long s_lastServoHomeMs = 0;
    for (;;) {
        while (s_motorMsgQueue && xQueueReceive(s_motorMsgQueue, &msg, 0) == pdTRUE)
            applyMotorMsg(msg);

        poweronMotorSequenceTick();

        if (!motorSequenceDcMotorDriving() && !s_manualMotorDriveActive) {
            l9110_stop();
            const unsigned long mh = millis();
            if ((s_pwPhase == PwMotorPhase::Done || s_pwPhase == PwMotorPhase::Wait5s) &&
                mh - s_lastServoHomeMs >= 50UL) {
                s_lastServoHomeMs = mh;
                clock_servo_abort_to_home();
            }
        }

        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

static void initMotorServiceTask() {
    s_motorMsgQueue = xQueueCreate(16, sizeof(MotorMsgType));
    if (!s_motorMsgQueue) {
        Serial.println(F("[MOTOR] msg queue alloc failed — motor timing tied to loop()"));
        return;
    }
    if (xTaskCreatePinnedToCore(motorServiceTask, "motorSvc", 8192, nullptr, 18, nullptr, 1) != pdPASS)
        Serial.println(F("[MOTOR] service task create failed — motor timing tied to loop()"));
}
#endif

void loop() {
    /* L9110 + servo: see `motorServiceTask` (FreeRTOS, priority 18 on core 1). */

    ArduinoOTA.handle();
    server.handleClient();
    maintainWiFi();
    yield();

    ph_serial_monitor_calibration_poll();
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
        if (cm < 0.0f) {
            _hcsr04In     = -1.0f;
            _hcsr04WaterIn = -1.0f;
        } else {
            _hcsr04In = cm / 2.54f;
            const float w = HCSR04_SENSOR_HEIGHT_INCHES - _hcsr04In;
            _hcsr04WaterIn = (w < 0.0f) ? 0.0f : w;
            waterLevelPostRingPush(_hcsr04WaterIn, _hcsr04In);
            if (samplingActive) {
                s_windowHcsr04AirSumIn += _hcsr04In;
                s_windowHcsr04WaterSumIn += _hcsr04WaterIn;
                ++s_windowHcsr04Count;
            }
        }
    }

    if (_now - _lastSseMs >= 500UL) {
        _lastSseMs = _now;
        pushSseData();
    }

    if (!samplingActive) {
        yield();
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
            addLog("[HCSR04] air " + String(_hcsr04In, 2) + " in | water " + String(_hcsr04WaterIn, 2) + " in (sensor "
                   + String(HCSR04_SENSOR_HEIGHT_INCHES, 0) + " in above bottom)");
    }

    if (now - _lastHeartbeat >= 10000UL) {
        _lastHeartbeat = now;
        unsigned long elapsed   = now - _windowStart;
        unsigned long remaining = (elapsed < _windowDurationMs)
                                  ? (_windowDurationMs - elapsed) / 1000UL : 0;
        addLog("[MAIN] " + String(remaining) + "s remaining");
    }

    if (now - _windowStart >= _windowDurationMs) {
        samplingActive = false;
#ifndef DISABLE_L9110_BOOT_DEMO
        const bool hadPostTail = s_expectPostWindowMotorTail;
        if (s_expectPostWindowMotorTail)
            s_expectPostWindowMotorTail = false;

        /* Bad first sample → flash/CSV only; retry window POST is always INSERT (never UPDATE latest). */
        if (s_qualityRetrySamplePending) {
            if (temperature_has_data() && ph_has_data()) {
                float wli = -1.0f, airA = 0.0f;
                const bool wv = waterLevelAverageForPost(wli, airA);
                if (readingsWouldFailQualityGate(get_stable_temperature(), get_stable_ph(), get_ec_salinity(),
                                                 get_ec_value(), wli, wv))
                    addLog("[POST] Retry sample still out of ideal — posting to DB once anyway.");
            }
            sendJsonToLog();
            s_qualityRetrySamplePending = false;
        } else if (hadPostTail)
            sendJsonToFlashOnlyArmIdeal();
        else
            sendJsonToLog();
        if (s_motorMsgQueue) {
            const MotorMsgType wmsg =
                hadPostTail ? MotorMsgType::WindowEndPostTail : MotorMsgType::WindowEndStop;
            (void)xQueueSend(s_motorMsgQueue, &wmsg, portMAX_DELAY);
        }
#else
        sendJsonToLog();
#endif
        addLog("[MAIN] Window complete. Send 's' to restart.");
    }
}

void initWiFi() {
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.config(local_IP, gateway, subnet);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    /* Do not block here waiting for AP — a missing router used to stall setup up to 20s and shifted
       s_pwPhaseStart / motor sequence vs when WiFi connected quickly. STA connects in background. */
    Serial.println(F("[WiFi] STA started (background connect; motor & sampling timing unchanged by WiFi)."));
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
    server.on("/",                        handleRoot);
    server.on("/json",                    handleJsonEndpoint);
    server.on("/command",                 handleCommand);
    server.on("/events",                  handleEvents);
    server.on("/readings_log.csv",        HTTP_GET, handleDownloadReadingsLogCsv);
    server.on("/backend_post_mirror.csv", HTTP_GET, handleDownloadBackendMirrorCsv);
    server.begin();
    Serial.println("[HTTP] Server at http://" + WiFi.localIP().toString()
                   + "  CSV: /readings_log.csv  /backend_post_mirror.csv");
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
    unsigned long boot_wait_remaining = 0;
    unsigned int  boot_wait_progress  = 0;
#ifndef DISABLE_L9110_BOOT_DEMO
    if (!samplingActive && s_pwPhase == PwMotorPhase::Wait5s) {
        const unsigned long dt = millis() - s_pwPhaseStart;
        if (dt < L9110_POWERON_WAIT_MS) {
            boot_wait_remaining = (L9110_POWERON_WAIT_MS - dt) / 1000UL;
            boot_wait_progress  = (unsigned int)min(100UL, dt * 100UL / L9110_POWERON_WAIT_MS);
        }
    }
#endif

    JsonDocument doc;
    doc["temperature"] = serialized(String(get_stable_temperature(), 2));
    doc["pH"]          = serialized(String(get_stable_ph(),          2));
    doc["ec_us_cm"]    = serialized(String(get_ec_value(),           1));
    doc["ec_raw_mv"]   = serialized(String(get_ec_voltage(),         2));
    doc["salinity_ppt"]= serialized(String(get_ec_salinity(),        2));
    if (_hcsr04In >= 0.0f) {
        doc["distance_in"]    = serialized(String(_hcsr04In, 2));
        doc["water_level_in"] = serialized(String(_hcsr04WaterIn, 2));
    } else {
        doc["distance_in"]    = nullptr;
        doc["water_level_in"] = nullptr;
    }
    doc["uptime_ms"]   = millis();
    doc["sampling"]    = samplingActive;
    doc["sampling_window_sec"] = _windowDurationMs / 1000UL;
#ifndef DISABLE_L9110_BOOT_DEMO
    doc["boot_wait_total_sec"] = L9110_POWERON_WAIT_MS / 1000UL;
#else
    doc["boot_wait_total_sec"] = 0;
#endif
    doc["boot_wait_remaining"] = boot_wait_remaining;
    doc["boot_wait_progress"]  = boot_wait_progress;

    String out;
    serializeJson(doc, out);
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.send(200, "application/json", out);
}

static void serveLittleFsCsvAttachment(const char* fsPath, const char* attachmentName) {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    if (!LittleFS.exists(fsPath)) {
        server.send(404, "text/plain", "File not found — complete at least one sampling window first.");
        return;
    }
    File f = LittleFS.open(fsPath, "r");
    if (!f) {
        server.send(500, "text/plain", "Could not open CSV");
        return;
    }
    server.sendHeader("Content-Disposition", String("attachment; filename=\"") + attachmentName + "\"");
    server.streamFile(f, "text/csv; charset=utf-8");
    f.close();
}

void handleDownloadReadingsLogCsv() {
    serveLittleFsCsvAttachment(READINGS_CSV_PATH, "readings_log.csv");
}

void handleDownloadBackendMirrorCsv() {
    serveLittleFsCsvAttachment(READINGS_POST_MIRROR_CSV_PATH, "backend_post_mirror.csv");
}

void handleCommand() {
    if (!server.hasArg("cmd")) { server.send(400, "text/plain", "Missing ?cmd="); return; }
    String cmd = server.arg("cmd");
    if (cmd == "s" || cmd == "start") {
        startSampling(SAMPLING_WINDOW_MS, false);
        server.send(200, "text/plain", "Started.");
        addLog("[CMD] Sampling STARTED (" + String(_windowDurationMs / 1000UL) + " s window)");
    } else if (cmd == "p" || cmd == "pause" || cmd == "stop") {
        pauseSampling(false);
        server.send(200, "text/plain", "Paused.");
        addLog("[CMD] Sampling PAUSED.");
#ifndef DISABLE_L9110_BOOT_DEMO
    } else if (cmd == "mf" || cmd == "motor_fwd") {
        if (s_motorMsgQueue) {
            MotorMsgType m = MotorMsgType::ManualFwd;
            (void)xQueueSend(s_motorMsgQueue, &m, portMAX_DELAY);
        }
        server.send(200, "text/plain", "Motor forward.");
    } else if (cmd == "mb" || cmd == "motor_rev") {
        if (s_motorMsgQueue) {
            MotorMsgType m = MotorMsgType::ManualRev;
            (void)xQueueSend(s_motorMsgQueue, &m, portMAX_DELAY);
        }
        server.send(200, "text/plain", "Motor reverse.");
    } else if (cmd == "mn" || cmd == "motor_off") {
        if (s_motorMsgQueue) {
            MotorMsgType m = MotorMsgType::ManualStop;
            (void)xQueueSend(s_motorMsgQueue, &m, portMAX_DELAY);
        }
        server.send(200, "text/plain", "Motor stop.");
    } else if (cmd == "seq_restart" || cmd == "restart_sequence") {
        restartBootMotorSequence();
        server.send(200, "text/plain", "Sequence restarted.");
        addLog("[CMD] Motor sequence restarted (" + String((unsigned long)(L9110_POWERON_WAIT_MS / 1000UL))
               + "s idle, then full automatic run).");
#endif
    } else {
        server.send(400, "text/plain", "Unknown: " + cmd);
    }
}

void handleSerialCommands() {
    if (ph_serial_calibration_active())
        return;
    ec_calibrate(_cachedTemp);
    if (!Serial.available()) return;
    char cmd = Serial.read();
#ifndef DISABLE_L9110_BOOT_DEMO
    if      (cmd == 'f' || cmd == 'F') {
        if (s_motorMsgQueue) { MotorMsgType m = MotorMsgType::ManualFwd; (void)xQueueSend(s_motorMsgQueue, &m, portMAX_DELAY); }
        Serial.println(F("[MOTOR] FWD")); return;
    }
    else if (cmd == 'b' || cmd == 'B') {
        if (s_motorMsgQueue) { MotorMsgType m = MotorMsgType::ManualRev; (void)xQueueSend(s_motorMsgQueue, &m, portMAX_DELAY); }
        Serial.println(F("[MOTOR] REV")); return;
    }
    else if (cmd == 'm' || cmd == 'M') {
        if (s_motorMsgQueue) { MotorMsgType m = MotorMsgType::ManualStop; (void)xQueueSend(s_motorMsgQueue, &m, portMAX_DELAY); }
        Serial.println(F("[MOTOR] STOP")); return;
    }
#endif
    if      (cmd == 's' || cmd == 'S' || cmd == 'r') startSampling();
    else if (cmd == 'p' || cmd == 'P')               pauseSampling();
}

String backendPostUrl() {
    return String(BACKEND_POST_URL);
}

bool postReadingToBackend(const String& jsonBody, bool fromFlushQueue) {
    String postBody = jsonBody;
    backendJsonEnsureInsertOnly(postBody);

    if (WiFi.status() != WL_CONNECTED) {
        if (!fromFlushQueue) {
            readings_append_pending_json(postBody);
            addLog("[HTTP] Skip POST: WiFi not connected");
        }
        return false;
    }
    const String url = backendPostUrl();
    HTTPClient http;
    /* Shorter than default — runs off loop() in httpPostWorkerTask; slow server still won't block motor. */
    http.setTimeout(5000);
    if (!http.begin(url)) {
        addLog("[HTTP] begin() failed for " + url);
        if (!fromFlushQueue)
            readings_append_pending_json(postBody);
        return false;
    }
    http.addHeader("Content-Type", "application/json");
    yield();
    const int code = http.POST(postBody);
    if (code > 0) {
        String resp = http.getString();
        if (resp.length() > 240) resp = resp.substring(0, 240) + "...";
        addLog("[HTTP] POST code " + String(code) + " " + resp);
    } else {
        addLog("[HTTP] POST error " + String(code) + " " + HTTPClient::errorToString(code));
    }
    http.end();
    const bool ok = (code >= 200 && code < 300);
    if (!ok && !fromFlushQueue) {
        readings_append_pending_json(postBody);
    }
    if (ok) {
        readings_truncate_backend_mirror_csv();
    }
    if (s_pendingInsertPostCount > 0)
        s_pendingInsertPostCount--;
    return ok;
}

#ifndef DISABLE_L9110_BOOT_DEMO
static void postBackendInsertFromTailSnapshot() {
    const unsigned long tsMs = millis();
    JsonDocument doc;
    doc["pond_id"]       = kPondIdDb;
    doc["pond_name"]     = kPondNameDb;
    doc["reading_ms"]    = tsMs;
    doc["temperature"]   = JSON_FIXED2(s_tailPostedTemp);
    doc["pH"]            = JSON_FIXED2(s_tailPostedPh);
    doc["salinity"]      = JSON_FIXED2(s_tailPostedSal);
    doc["ec_us_cm"]      = JSON_FIXED2(s_tailPostedEc);
    doc["ammonia"]       = JSON_FIXED2(0.0f);
    if (s_tailPostedWaterValid) {
        doc["water_level"]    = JSON_FIXED2(s_tailPostedWaterIn);
        doc["water_level_in"] = JSON_FIXED2(s_tailPostedWaterIn);
        doc["distance_in"]    = JSON_FIXED2(s_tailPostedAirIn);
    } else {
        doc["water_level"]    = JSON_FIXED2(0.0f);
        doc["water_level_in"] = nullptr;
        doc["distance_in"]    = nullptr;
    }
    String out;
    serializeJson(doc, out);
    readings_append_backend_post_mirror_csv(tsMs, out);
    addLog(out);
    addLog(F("[HTTP] POST to database (new row INSERT)."));
    if (WiFi.status() == WL_CONNECTED) {
        s_pendingInsertPostCount++;
        queueBackendPost(out);
    } else {
        backendJsonEnsureInsertOnly(out);
        readings_append_pending_json(out);
        addLog(F("[HTTP] WiFi offline — POST queued on flash"));
        addLog(F("[HTTP] Will sync when connected"));
    }
}

/** First sample of full motor cycle: CSV + serial log only; DB POST after tail ideal check or retry window. */
static void sendJsonToFlashOnlyArmIdeal() {
    if (!temperature_has_data() || !ph_has_data()) {
        addLog("{\"error\":\"Sensors not ready\"}");
        addLog("[MAIN] No flash log — need temp + pH samples.");
        return;
    }
    const float temp = get_stable_temperature();
    const float ph   = get_stable_ph();
    const float ecUs = get_ec_value();
    const float sal  = get_ec_salinity();
    float postWaterIn = -1.0f;
    float postAirIn   = -1.0f;
    const bool waterValid = waterLevelAverageForPost(postWaterIn, postAirIn);
    s_tailPostedTemp       = round2(temp);
    s_tailPostedPh         = round2(ph);
    s_tailPostedSal        = round2(sal);
    s_tailPostedEc         = round2(ecUs);
    s_tailPostedWaterIn    = waterValid ? round2(postWaterIn) : -1.0f;
    s_tailPostedAirIn      = waterValid ? round2(postAirIn) : -1.0f;
    s_tailPostedWaterValid = waterValid;

    const unsigned long tsMs = millis();
    JsonDocument doc;
    doc["pond_id"]    = kPondIdDb;
    doc["pond_name"]  = kPondNameDb;
    doc["reading_ms"] = tsMs;
    doc["temperature"]   = JSON_FIXED2(temp);
    doc["pH"]            = JSON_FIXED2(ph);
    doc["salinity"]      = JSON_FIXED2(sal);
    doc["ec_us_cm"]      = JSON_FIXED2(ecUs);
    doc["ammonia"]       = JSON_FIXED2(0.0f);
    if (waterValid) {
        doc["water_level"]    = JSON_FIXED2(postWaterIn);
        doc["water_level_in"] = JSON_FIXED2(postWaterIn);
        doc["distance_in"]    = JSON_FIXED2(postAirIn);
    } else {
        doc["water_level"]    = JSON_FIXED2(0.0f);
        doc["water_level_in"] = nullptr;
        doc["distance_in"]    = nullptr;
    }
    String out;
    serializeJson(doc, out);
    readings_append_csv_row(tsMs, kPondIdDb, kPondNameDb, round2(temp), round2(ph), round2(sal), round2(ecUs),
                            waterValid ? round2(postWaterIn) : postWaterIn,
                            waterValid ? round2(postAirIn) : postAirIn, waterValid);
    addLog(out);
    addLog(F("[FS] First sample on flash only — DB after sequence if in ideal range (else one retry)."));
    s_idealCheckPendingAfterTail = true;
}
#endif

void sendJsonToLog() {
    if (!temperature_has_data() || !ph_has_data()) {
        addLog("{\"error\":\"Sensors not ready\"}");
        addLog("[MAIN] No HTTP POST — need temp + pH samples.");
        return;
    }
    const float temp = get_stable_temperature();
    const float ph   = get_stable_ph();
    const float ecUs = get_ec_value();
    const float sal  = get_ec_salinity();

    float postWaterIn = -1.0f;
    float postAirIn   = -1.0f;
    const bool waterValid = waterLevelAverageForPost(postWaterIn, postAirIn);

    const unsigned long tsMs = millis();

    JsonDocument doc;
    doc["pond_id"]       = kPondIdDb;
    doc["pond_name"]     = kPondNameDb;
    doc["reading_ms"]    = tsMs;
    doc["temperature"]   = JSON_FIXED2(temp);
    doc["pH"]            = JSON_FIXED2(ph);
    doc["salinity"]      = JSON_FIXED2(sal);
    doc["ec_us_cm"]      = JSON_FIXED2(ecUs);
    doc["ammonia"]       = JSON_FIXED2(0.0f);

    if (waterValid) {
        doc["water_level"]    = JSON_FIXED2(postWaterIn);
        doc["water_level_in"] = JSON_FIXED2(postWaterIn);
        doc["distance_in"]    = JSON_FIXED2(postAirIn);
    } else {
        doc["water_level"]    = JSON_FIXED2(0.0f);
        doc["water_level_in"] = nullptr;
        doc["distance_in"]    = nullptr;
    }

    String out;
    serializeJson(doc, out);

    readings_append_csv_row(tsMs, kPondIdDb, kPondNameDb, round2(temp), round2(ph), round2(sal), round2(ecUs),
                            waterValid ? round2(postWaterIn) : postWaterIn,
                            waterValid ? round2(postAirIn) : postAirIn, waterValid);
    readings_append_backend_post_mirror_csv(tsMs, out);

    addLog(out);
    if (WiFi.status() == WL_CONNECTED) {
        s_pendingInsertPostCount++;
        queueBackendPost(out);
    } else {
        backendJsonEnsureInsertOnly(out);
        readings_append_pending_json(out);
        addLog(F("[HTTP] WiFi offline — POST queued on flash"));
        addLog(F("[HTTP] Will sync when connected"));
    }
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
.pill.wait { color: #7ec8e8; background: rgba(126,200,232,0.1); border-color: rgba(126,200,232,0.28); }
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
    <div class="card-label">Water level</div>
    <div class="card-val" id="water">--</div>
    <div class="card-unit">inches depth</div>
    <div class="card-sub" id="distsub">Air gap: -- in · Trig 19 · Echo 18</div>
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
  <button class="btn-json" onclick="window.location='/readings_log.csv'">⬇ readings_log.csv</button>
  <button class="btn-json" onclick="window.location='/backend_post_mirror.csv'">⬇ post mirror CSV</button>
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
function setStatus(connected, sampling, bootWait) {
  const pill = document.getElementById('statusPill');
  const txt  = document.getElementById('statusText');
  if (!connected)      { pill.className = 'pill off'; txt.textContent = 'OFFLINE'; }
  else if (sampling)   { pill.className = 'pill';     txt.textContent = 'LIVE';    }
  else if (bootWait)   { pill.className = 'pill wait'; txt.textContent = 'BOOT WAIT'; }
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
    const waterEl = document.getElementById('water');
    const distSub = document.getElementById('distsub');
    if (waterEl) {
      if (d.water_level_in == null || d.water_level_in === undefined || !isFinite(Number(d.water_level_in))) {
        if (waterEl.textContent !== '--') { waterEl.textContent = '--'; flash(waterEl); }
        if (distSub) distSub.textContent = 'Air gap: -- in · Trig 19 · Echo 18';
      } else {
        const wv = Number(d.water_level_in).toFixed(2);
        if (waterEl.textContent !== wv) { waterEl.textContent = wv; flash(waterEl); }
        const air = (d.distance_in != null && isFinite(Number(d.distance_in)))
          ? Number(d.distance_in).toFixed(2) : '--';
        if (distSub) distSub.textContent = 'Air gap: ' + air + ' in · Trig 19 · Echo 18';
      }
    }
    const barFill = document.getElementById('barFill');
    const tl = document.getElementById('timeLeft');
    const bootRem = Number(d.boot_wait_remaining) || 0;
    const sw = Number(d.sampling_window_sec) || 20;
    if (bootRem > 0) {
      barFill.style.width = (Number(d.boot_wait_progress) || 0) + '%';
      const bt = Number(d.boot_wait_total_sec) || 10;
      tl.textContent = 'Initial idle: ' + bootRem + 's left of ' + bt + 's before motors';
    } else if (d.sampling) {
      barFill.style.width = d.progress + '%';
      tl.textContent = d.remaining + 's / ' + sw + ' s sampling';
    } else {
      barFill.style.width = '0%';
      tl.textContent = 'Paused';
    }
    setStatus(true, d.sampling, bootRem > 0);
    document.getElementById('logStatus').style.color = 'var(--t-green)';
  });
  src.addEventListener('log', function(e) {
    try { appendLog(JSON.parse(e.data)); } catch { appendLog(e.data); }
  });
  src.onerror = function() {
    setStatus(false, false, false);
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
