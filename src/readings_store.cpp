#include "readings_store.h"
#include <LittleFS.h>
#include <WiFi.h>
#include <string.h>

bool postReadingToBackend(const String& jsonBody, bool fromFlushQueue);

#ifndef READINGS_PENDING_MAX_BYTES
#define READINGS_PENDING_MAX_BYTES (256 * 1024UL)
#endif

static SemaphoreHandle_t s_fsMutex;
static bool              s_mounted = false;
static const char*       kCsvHeader =
    "timestamp_ms,pond_id,pond_name,temp_c,ph,salinity_ppt,ec_us_cm,water_level_in,distance_in\n";
static const char*       kMirrorCsvHeader = "timestamp_ms,backend_post_json\n";

static bool fs_lock() {
    if (!s_fsMutex) return true;
    return xSemaphoreTake(s_fsMutex, pdMS_TO_TICKS(5000)) == pdTRUE;
}

static void fs_unlock() {
    if (s_fsMutex)
        xSemaphoreGive(s_fsMutex);
}

void readings_store_init() {
    s_fsMutex = xSemaphoreCreateMutex();
    s_mounted = LittleFS.begin(true);
    if (!s_mounted) {
        Serial.println(F("[FS] LittleFS mount failed — CSV/pending queue disabled"));
        return;
    }
    /* Empty queue file must exist: exists()+open(r) on missing file spams VFS every ~250ms from httpPostWorker. */
    {
        File t = LittleFS.open(READINGS_PENDING_PATH, "a");
        if (t)
            t.close();
    }
    Serial.println(F("[FS] LittleFS OK — readings_log.csv + backend_post_mirror.csv + pending_post.jsonl"));
}

static bool csv_header_needed() {
    if (!LittleFS.exists(READINGS_CSV_PATH))
        return true;
    File f = LittleFS.open(READINGS_CSV_PATH, "r");
    if (!f)
        return true;
    const bool empty = (f.size() == 0);
    f.close();
    return empty;
}

void readings_append_csv_row(unsigned long ts_ms, int pond_id, const char* pond_name, float temp_c,
                             float ph, float salinity_ppt, float ec_us_cm, float water_level_in,
                             float distance_in, bool distance_valid) {
    if (!s_mounted || !fs_lock())
        return;
    File f = LittleFS.open(READINGS_CSV_PATH, "a");
    if (!f) {
        fs_unlock();
        return;
    }
    if (csv_header_needed())
        f.print(kCsvHeader);
    f.print(ts_ms);
    f.print(',');
    f.print(pond_id);
    f.print(',');
    f.print(pond_name);
    f.print(',');
    f.print(temp_c, 2);
    f.print(',');
    f.print(ph, 2);
    f.print(',');
    f.print(salinity_ppt, 2);
    f.print(',');
    f.print(ec_us_cm, 2);
    f.print(',');
    if (distance_valid) {
        f.print(water_level_in, 2);
        f.print(',');
        f.println(distance_in, 2);
    } else {
        f.println(F(",,"));
    }
    f.close();
    fs_unlock();
}

static bool mirror_csv_header_needed() {
    if (!LittleFS.exists(READINGS_POST_MIRROR_CSV_PATH))
        return true;
    File f = LittleFS.open(READINGS_POST_MIRROR_CSV_PATH, "r");
    if (!f)
        return true;
    const bool empty = (f.size() == 0);
    f.close();
    return empty;
}

/** RFC4180-ish: escape " as "" and wrap field in quotes. */
static void print_csv_quoted_json_field(File& f, const String& s) {
    f.print('"');
    const size_t n = s.length();
    for (size_t i = 0; i < n; ++i) {
        const char c = s[(int)i];
        if (c == '"')
            f.print(F("\"\""));
        else if (c == '\n' || c == '\r')
            f.print(' ');
        else
            f.print(c);
    }
    f.print('"');
}

void readings_append_backend_post_mirror_csv(unsigned long ts_ms, const String& backend_json) {
    if (!s_mounted || backend_json.length() == 0 || !fs_lock())
        return;
    File f = LittleFS.open(READINGS_POST_MIRROR_CSV_PATH, "a");
    if (!f) {
        fs_unlock();
        return;
    }
    if (mirror_csv_header_needed())
        f.print(kMirrorCsvHeader);
    f.print(ts_ms);
    f.print(',');
    print_csv_quoted_json_field(f, backend_json);
    f.println();
    f.close();
    fs_unlock();
}

void readings_append_pending_json(const String& json) {
    if (!s_mounted || json.length() == 0)
        return;
    if (!fs_lock())
        return;
    File chk = LittleFS.open(READINGS_PENDING_PATH, "r");
    if (chk && chk.size() > (long)READINGS_PENDING_MAX_BYTES) {
        chk.close();
        fs_unlock();
        Serial.println(F("[FS] pending queue full — drop oldest not implemented; skip append"));
        return;
    }
    if (chk)
        chk.close();

    File f = LittleFS.open(READINGS_PENDING_PATH, "a");
    if (!f) {
        fs_unlock();
        return;
    }
    for (size_t i = 0; i < json.length(); ++i) {
        const char c = json[(int)i];
        if (c == '\n' || c == '\r') {
            f.close();
            fs_unlock();
            return;
        }
    }
    f.println(json);
    f.close();
    fs_unlock();
}

void readings_truncate_backend_mirror_csv() {
    if (!s_mounted || !fs_lock())
        return;
    if (LittleFS.exists(READINGS_POST_MIRROR_CSV_PATH))
        LittleFS.remove(READINGS_POST_MIRROR_CSV_PATH);
    fs_unlock();
}

unsigned readings_pending_line_count() {
    if (!s_mounted || !fs_lock())
        return 0;
    File f = LittleFS.open(READINGS_PENDING_PATH, "r");
    if (!f) {
        fs_unlock();
        return 0;
    }
    unsigned n = 0;
    while (f.available()) {
        if (f.read() == '\n')
            ++n;
    }
    f.close();
    fs_unlock();
    return n;
}

static bool peek_first_pending_line(String& out) {
    out = "";
    File f = LittleFS.open(READINGS_PENDING_PATH, "r");
    if (!f || f.size() == 0)
        return false;
    out = f.readStringUntil('\n');
    f.close();
    out.trim();
    return out.length() > 0;
}

bool readings_pending_nonempty() {
    if (!s_mounted || !fs_lock())
        return false;
    String line;
    const bool ok = peek_first_pending_line(line);
    fs_unlock();
    return ok;
}

static void pop_first_pending_line() {
    File src = LittleFS.open(READINGS_PENDING_PATH, "r");
    if (!src)
        return;
    (void)src.readStringUntil('\n');
    const String tmpPath = String(READINGS_PENDING_PATH) + ".tmp";
    File dst = LittleFS.open(tmpPath.c_str(), "w");
    if (!dst) {
        src.close();
        return;
    }
    while (src.available()) {
        const String line = src.readStringUntil('\n');
        if (line.length() > 0)
            dst.println(line);
    }
    src.close();
    dst.close();
    LittleFS.remove(READINGS_PENDING_PATH);
    LittleFS.rename(tmpPath.c_str(), READINGS_PENDING_PATH);
    /* Keep empty file — deleting it makes exists/open fail and VFS logs every pending poll. */
}

void readings_flush_pending_up_to(unsigned max_lines) {
    if (!s_mounted || WiFi.status() != WL_CONNECTED || max_lines == 0)
        return;
    for (unsigned k = 0; k < max_lines; ++k) {
        String line;
        if (!fs_lock())
            return;
        const bool okPeek = peek_first_pending_line(line);
        fs_unlock();
        if (!okPeek)
            return;
        String body = line;
        /** Legacy: lines prefixed with PATCH\t — strip only; always INSERT (no update_latest). */
        static const char kLegacyPatchPref[] = "PATCH\t";
        if (body.startsWith(kLegacyPatchPref)) {
            body = body.substring((int)strlen(kLegacyPatchPref));
            body.trim();
        }
        if (body.length() == 0) {
            if (!fs_lock())
                return;
            pop_first_pending_line();
            fs_unlock();
            continue;
        }
        if (postReadingToBackend(body, true)) {
            if (!fs_lock())
                return;
            pop_first_pending_line();
            fs_unlock();
        } else {
            break;
        }
    }
}

void readings_flush_pending() {
    readings_flush_pending_up_to(READINGS_FLUSH_POLL_LINES);
}
