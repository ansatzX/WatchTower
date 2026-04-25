#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>
#include <time.h>

#define BUFFER_SIZE 4096
#define MAX_TOOLS 32

typedef struct {
    const char* name;
    const char* cmd;
} ToolEntry;

static const ToolEntry ALLOWED_TOOLS[] = {
    {"disk",    "df -h 2>/dev/null || true"},
    {"quota",   "quota -s 2>/dev/null || true"},
    {NULL, NULL}
};

static char* read_pipe_output(FILE* fp) {
    char* output = NULL;
    size_t capacity = 0;
    size_t size = 0;
    char buffer[BUFFER_SIZE];

    while (fgets(buffer, sizeof(buffer), fp)) {
        size_t len = strlen(buffer);
        if (size + len + 1 > capacity) {
            capacity = capacity ? capacity * 2 : BUFFER_SIZE;
            output = realloc_safe(output, capacity);
        }
        memcpy(output + size, buffer, len);
        size += len;
    }

    if (output) {
        output[size] = '\0';
    }
    return output;
}

char* tool_exec(const char* tool_name) {
    const ToolEntry* tool = NULL;
    for (int i = 0; ALLOWED_TOOLS[i].name; i++) {
        if (strcmp(ALLOWED_TOOLS[i].name, tool_name) == 0) {
            tool = &ALLOWED_TOOLS[i];
            break;
        }
    }

    if (!tool) {
        fprintf(stderr, "Unknown tool: %s\n", tool_name);
        return NULL;
    }

    FILE* fp = popen(tool->cmd, "r");
    if (!fp) {
        perror("popen");
        return NULL;
    }

    char* output = read_pipe_output(fp);
    int status = pclose(fp);

    if (status == -1) {
        perror("pclose");
        free(output);
        return NULL;
    }

    return output;
}

void tool_free(char* output) {
    free(output);
}
