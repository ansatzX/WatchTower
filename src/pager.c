/**
 * @file pager.c
 * @brief Terminal Pager with Scroll Support
 *
 * Automatically pipes long output through `less -R` for
 * scrolling with scrollbar support. Falls back to direct
 * printf for short output.
 */

#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>

static int get_terminal_height(void) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0) {
        return ws.ws_row;
    }
    return 24; // fallback
}

static int count_lines(const char* text) {
    int lines = 1;
    for (const char* p = text; *p; p++) {
        if (*p == '\n') lines++;
    }
    return lines;
}

void pager_display(const char* text) {
    if (!text || !text[0]) return;

    int term_h = get_terminal_height();
    int text_lines = count_lines(text);

    // If text fits in terminal (leaving 3 lines for prompt), just print
    if (text_lines <= term_h - 3) {
        printf("%s", text);
        return;
    }

    // Otherwise pipe through less -R (preserves ANSI colors, adds scrollbar)
    FILE* less = popen("less -R -S", "w");
    if (!less) {
        // Fallback: just print
        printf("%s", text);
        return;
    }

    fputs(text, less);
    pclose(less);
}

// ============================================================
// Progressive / streaming pager
// ============================================================

struct PagerStream {
    char _; // placeholder (streaming writes directly to stdout)
};

PagerStream* pager_stream_open(void) {
    return (PagerStream*)malloc_safe(sizeof(PagerStream));
}

void pager_stream_write(PagerStream* ps, const char* text) {
    (void)ps;
    if (!text || !text[0]) return;
    printf("%s", text);
    fflush(stdout);
}

void pager_stream_close(PagerStream* ps) {
    free(ps);
}
