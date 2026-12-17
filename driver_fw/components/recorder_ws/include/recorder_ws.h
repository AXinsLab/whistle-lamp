#pragma once
#include "esp_err.h"
#include "esp_http_server.h"
#include "freertos/ringbuf.h"
#include <stdbool.h>
#include <stdint.h>

/**
 * Start a standalone HTTP server and register the WebSocket endpoint at APP_WS_URI
 * ("/audio"). Used by MODE_RECORDING boot path.
 * ringbuf: PSRAM ring buffer produced by audio_capture (consumed here on Core1).
 */
esp_err_t recorder_ws_start(RingbufHandle_t ringbuf);

/**
 * Register the WebSocket endpoint on an EXISTING shared server (http_server).
 * Used by MODE_NORMAL so the device can enter recording mode at runtime (P5.6).
 */
esp_err_t recorder_ws_register(httpd_handle_t server, RingbufHandle_t ringbuf);

/** Begin/stop streaming PCM over the WS connection (runtime record toggle). */
void recorder_ws_set_streaming(bool on);

/**
 * True while the recorder owns the shared audio ring buffer (recording or paused).
 * The NORMAL-mode whistle consumer must not read the ring buffer in this state.
 */
bool recorder_ws_is_active(void);

/** User preference for whistle control. It defaults to enabled at boot and
 * cannot be changed while a recorder owns the shared PCM stream. */
esp_err_t recorder_ws_set_whistle_enabled(bool enabled);
bool recorder_ws_whistle_enabled(void);

/** Runtime availability/effective state used by Core 0 and the Web UI. */
bool recorder_ws_whistle_available(void);
bool recorder_ws_whistle_should_process(void);

/** Release a stale recording reservation at the supplied monotonic time.
 * Public to keep the lease transition deterministic in QEMU tests. */
bool recorder_ws_expire_lease_at(int64_t timestamp_ms);

/** Stop standalone HTTP server and WS send task. */
void recorder_ws_stop(void);
