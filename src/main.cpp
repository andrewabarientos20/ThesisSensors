#include <Arduino.h>
#include <ArduinoJson.h>
#include <math.h> 
#include "temperature_sensor.h"
#include "ph_sensor.h"
#include "ammonia_sensor.h"

#define SAMPLING_WINDOW_MS  120000UL   // 2 minutes

static unsigned long _windowStart   = 0;
static unsigned long _lastHeartbeat = 0;
static bool          _done          = false; 

// REMOVED: struct DissolvedAmmonia (It is now pulled from ammonia_sensor.h)

void sendJson() {
    Serial.println("\n--- Checking stability of last 5 readings per sensor ---");

    float temp    = get_stable_temperature(); 
    float ph      = get_stable_ph();
    
    // Ensure this matches the name in ammonia_sensor.h
    float gas_ppm = get_stable_ammonia_gas(); 

    // Use the conversion function defined in ammonia_sensor.cpp
    DissolvedAmmonia results = calculate_dissolved_ammonia(gas_ppm, temp, ph);

    Serial.println("--- Sending JSON ---");

    if (!temperature_has_data() || temp == -127.0) {
        Serial.println("{\"error\":\"temperature sensor disconnected\"}");
        return;
    }
    if (!ph_has_data() || ph < 0) {
        Serial.println("{\"error\":\"ph sensor no reading\"}");
        return;
    }
    if (!ammonia_has_data() || gas_ppm < 0) {
        Serial.println("{\"error\":\"ammonia sensor error\"}");
        return;
    }

    JsonDocument doc;
    doc["pond_name"]        = "system pond";
    doc["temperature"]      = serialized(String(temp, 2));
    doc["pH"]               = serialized(String(ph, 2));
    doc["salinity"]         = 0;
    doc["ammonia_gas_ppm"]  = serialized(String(gas_ppm, 4));
    doc["nh3_toxic_mgL"]    = serialized(String(results.nh3_toxic, 4));
    doc["total_ammonia_mgL"] = serialized(String(results.tan, 4));

    serializeJson(doc, Serial);
    Serial.println();
}

void setup() {
    Serial.begin(115200);
    delay(1000);
    Serial.println("=== SYSTEM START ===");

    temperature_init();
    ph_init();
    ammonia_init();

    _windowStart   = millis();
    _lastHeartbeat = millis();
    Serial.println("=== SAMPLING WINDOW START (2 minutes) ===");
}

void loop() {
    if (_done) return;

    handleSerialCommands();

    unsigned long now = millis();

    temperature_tick();
    ph_tick();
    ammonia_tick();

    if (now - _lastHeartbeat >= 10000UL) {
        _lastHeartbeat = now;
        unsigned long elapsed   = now - _windowStart;
        unsigned long remaining = (elapsed < SAMPLING_WINDOW_MS)
                                  ? (SAMPLING_WINDOW_MS - elapsed) / 1000
                                  : 0;
        Serial.print("[MAIN] Sampling... ");
        Serial.print(remaining);
        Serial.println("s remaining");
    }

    if (now - _windowStart >= SAMPLING_WINDOW_MS) {
        Serial.println("=== SAMPLING WINDOW END ===");
        sendJson();
        _done = true;
        Serial.println("[MAIN] Done. Reset the device to run again.");
    }
}