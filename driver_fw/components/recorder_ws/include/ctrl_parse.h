#pragma once
#include <stddef.h>

typedef enum {
    REC_CMD_NONE  = 0,
    REC_CMD_START = 1,
    REC_CMD_PAUSE = 2,
    REC_CMD_STOP  = 3,
    REC_CMD_HEARTBEAT = 4,
} rec_cmd_t;

/**
 * Parse a WebSocket control frame JSON payload.
 * Expected format: {"cmd": "start"|"pause"|"stop"|"heartbeat"}
 * Returns REC_CMD_NONE for invalid/unknown input.
 */
rec_cmd_t ctrl_parse(const char *json, size_t len);
