#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PROMPT_SIZE 65536

char* prompt_load_file(const char* name) {
    char path[512];
    snprintf(path, sizeof(path), "config/%s.prompt", name);

    FILE* fp = fopen(path, "r");
    if (!fp) {
        snprintf(path, sizeof(path), "%s.prompt", name);
        fp = fopen(path, "r");
    }

    if (!fp) {
        return NULL;
    }

    char* content = malloc_safe(MAX_PROMPT_SIZE);
    size_t size = 0;

    char buffer[4096];
    while (fgets(buffer, sizeof(buffer), fp) && size < MAX_PROMPT_SIZE - 1) {
        size_t len = strlen(buffer);
        memcpy(content + size, buffer, len);
        size += len;
    }

    content[size] = '\0';
    fclose(fp);

    return content;
}

char* prompt_build(const char* system_prompt, const char* context, const char* user_question) {
    char* prompt = malloc_safe(MAX_PROMPT_SIZE);
    size_t offset = 0;

    if (system_prompt) {
        offset += snprintf(prompt + offset, MAX_PROMPT_SIZE - offset,
            "System: %s\n\n", system_prompt);
    }

    if (context) {
        offset += snprintf(prompt + offset, MAX_PROMPT_SIZE - offset,
            "Context:\n%s\n\n", context);
    }

    if (user_question) {
        offset += snprintf(prompt + offset, MAX_PROMPT_SIZE - offset,
            "User: %s", user_question);
    }

    return prompt;
}

void prompt_free(char* prompt) {
    free(prompt);
}