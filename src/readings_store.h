#pragma once
#include <Arduino.h>

/**
 * Local storage on LittleFS (survives power cycle):
 *   /readings_log.csv           — spreadsheet-friendly log (one row per completed window).
 *   /backend_post_mirror.csv    — duplicate POST bodies; removed after each successful API upload.
 *   /pending_post.jsonl         — JSON per line for backend replay (always INSERT).
 *
 * Offline: each window appends CSV + mirror + a line to pending_post.jsonl (HTTP cannot run).
 * Online: pending lines POST first (FIFO), then the new reading — CSV is not re-parsed for POST.
 */
void readings_store_init();

void readings_append_csv_row(unsigned long ts_ms, int pond_id, const char* pond_name, float temp_c,
                             float ph, float salinity_ppt, float ec_us_cm, float water_level_in,
                             float distance_in, bool distance_valid);

void readings_append_pending_json(const String& json);

/** Same JSON POSTed to BACKEND_POST_URL; one CSV row per POST (timestamp_ms + quoted JSON). */
void readings_append_backend_post_mirror_csv(unsigned long ts_ms, const String& backend_json);

#ifndef READINGS_CSV_PATH
#define READINGS_CSV_PATH "/readings_log.csv"
#endif
#ifndef READINGS_POST_MIRROR_CSV_PATH
#define READINGS_POST_MIRROR_CSV_PATH "/backend_post_mirror.csv"
#endif
#ifndef READINGS_PENDING_PATH
#define READINGS_PENDING_PATH "/pending_post.jsonl"
#endif

#ifndef READINGS_FLUSH_POLL_LINES
#define READINGS_FLUSH_POLL_LINES  5
#endif
#ifndef READINGS_FLUSH_BURST_MAX
#define READINGS_FLUSH_BURST_MAX  100
#endif

/** Light drain for loop() — a few lines per call. */
void readings_flush_pending();

/** POST up to `max_lines` queued rows (oldest first); stops on failure. */
void readings_flush_pending_up_to(unsigned max_lines);

/** Truncate local mirror of POST bodies after a successful upload (server is source of truth). */
void readings_truncate_backend_mirror_csv();

unsigned readings_pending_line_count();

/** Fast check (no full line count) — for background worker to prefer FIFO pending replay. */
bool readings_pending_nonempty();
