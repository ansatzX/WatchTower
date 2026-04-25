/**
 * @file chat_history.c
 * @brief In-memory Chat Conversation History
 *
 * Maintains a scrollable record of all messages in the
 * current session. Supports formatting for display.
 */

#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_HISTORY_ENTRIES 256

typedef struct {
    char* role;
    char* content;
    time_t timestamp;
} HistoryEntry;

static HistoryEntry history[MAX_HISTORY_ENTRIES];
static int history_count = 0;

void chat_history_add(const char* role, const char* content) {
    if (!role || !content) return;

    // If at capacity, shift everything down (FIFO)
    if (history_count >= MAX_HISTORY_ENTRIES) {
        free(history[0].role);
        free(history[0].content);
        memmove(&history[0], &history[1],
                (MAX_HISTORY_ENTRIES - 1) * sizeof(HistoryEntry));
        history_count = MAX_HISTORY_ENTRIES - 1;
    }

    HistoryEntry* e = &history[history_count++];
    e->role = strdup_safe(role);
    e->content = strdup_safe(content);
    e->timestamp = time(NULL);
}

void chat_history_clear(void) {
    for (int i = 0; i < history_count; i++) {
        free(history[i].role);
        free(history[i].content);
    }
    history_count = 0;
}

char* chat_history_format(void) {
    if (history_count == 0) return NULL;

    size_t cap = 4096;
    size_t off = 0;
    char* buf = malloc_safe(cap);

    for (int i = 0; i < history_count; i++) {
        HistoryEntry* e = &history[i];
        const char* color = "";
        const char* reset = "\033[0m";

        if (strcmp(e->role, "user") == 0) {
            color = "\033[1m\033[36m"; // bold cyan
        } else if (strcmp(e->role, "assistant") == 0) {
            color = "\033[1m\033[32m"; // bold green
        } else if (strcmp(e->role, "system") == 0) {
            color = "\033[1m\033[33m"; // bold yellow
        }

        int needed = snprintf(NULL, 0, "%s%s:%s\n%s\n\n",
                              color, e->role, reset, e->content);
        while (off + needed + 1 > cap) {
            cap *= 2;
            buf = realloc_safe(buf, cap);
        }
        off += snprintf(buf + off, cap - off, "%s%s:%s\n%s\n\n",
                        color, e->role, reset, e->content);
    }

    return buf;
}

void chat_history_free(char* formatted) {
    free(formatted);
}
