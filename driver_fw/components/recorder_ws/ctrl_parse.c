#include "ctrl_parse.h"
#include "cJSON.h"
#include <string.h>

rec_cmd_t ctrl_parse(const char *json, size_t len)
{
    rec_cmd_t result = REC_CMD_NONE;
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) return result;

    const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(root, "cmd");
    if (cJSON_IsString(cmd) && cmd->valuestring) {
        if      (strcmp(cmd->valuestring, "start") == 0) result = REC_CMD_START;
        else if (strcmp(cmd->valuestring, "pause") == 0) result = REC_CMD_PAUSE;
        else if (strcmp(cmd->valuestring, "stop")  == 0) result = REC_CMD_STOP;
        else if (strcmp(cmd->valuestring, "heartbeat") == 0) result = REC_CMD_HEARTBEAT;
    }
    cJSON_Delete(root);
    return result;
}
