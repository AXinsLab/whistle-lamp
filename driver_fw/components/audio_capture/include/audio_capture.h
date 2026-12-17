#pragma once
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "esp_err.h"
#include <stdint.h>

/**
 * Initialize the ZTS6672 I2S right-channel input and allocate the PSRAM ring buffer.
 * Must be called before audio_capture_start().
 */
esp_err_t audio_capture_init(void);

/**
 * Start the Core 0 capture task. The task enables I2S and immediately reads it,
 * then writes mono PCM chunks to the ring buffer without blocking on overflow.
 */
esp_err_t audio_capture_start(void);

/** Stop and delete the capture task. */
void audio_capture_stop(void);

/** Return ring buffer handle for the WS send task to consume. */
RingbufHandle_t audio_capture_get_ringbuf(void);

/** Return the number of RX queue overflow events since capture started. */
uint32_t audio_capture_get_rx_queue_overflows(void);
