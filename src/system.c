#include "watchtower.h"

char* system_get_disk_usage(const char* path) {
    (void)path;
    return tool_exec("disk");
}

char* system_get_quota(void) {
    return tool_exec("quota");
}

void system_free(char* info) {
    tool_free(info);
}