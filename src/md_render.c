/**
 * @file md_render.c
 * @brief Lightweight Markdown to ANSI Terminal Renderer
 *
 * Converts common Markdown syntax to ANSI escape sequences
 * for beautiful terminal display.
 */

#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define ANSI_BOLD       "\033[1m"
#define ANSI_DIM        "\033[2m"
#define ANSI_ITALIC     "\033[3m"
#define ANSI_UNDERLINE  "\033[4m"
#define ANSI_FG_GREEN   "\033[32m"
#define ANSI_FG_YELLOW  "\033[33m"
#define ANSI_FG_BLUE    "\033[34m"
#define ANSI_FG_CYAN    "\033[36m"
#define ANSI_FG_GRAY    "\033[90m"
#define ANSI_BG_GRAY    "\033[48;5;236m"
#define ANSI_RESET      "\033[0m"

static size_t append(char** buf, size_t* cap, size_t* len, const char* s) {
    size_t slen = strlen(s);
    if (*len + slen + 1 > *cap) {
        *cap = *cap ? *cap * 2 : 4096;
        while (*len + slen + 1 > *cap) *cap *= 2;
        *buf = realloc_safe(*buf, *cap);
    }
    memcpy(*buf + *len, s, slen + 1);
    *len += slen;
    return slen;
}

// Append a range of raw characters (no strlen, no per-char overhead)
static void append_range(char** buf, size_t* cap, size_t* len, const char* start, size_t n) {
    if (*len + n + 1 > *cap) {
        *cap = *cap ? *cap * 2 : 4096;
        while (*len + n + 1 > *cap) *cap *= 2;
        *buf = realloc_safe(*buf, *cap);
    }
    memcpy(*buf + *len, start, n);
    *len += n;
    (*buf)[*len] = '\0';
}

static int is_heading(const char* p) {
    int n = 0;
    while (*p == '#') { n++; p++; }
    return (n >= 1 && n <= 6 && *p == ' ') ? n : 0;
}

static int is_code_fence(const char* p) {
    return (p[0] == '`' && p[1] == '`' && p[2] == '`');
}

static int count_leading_spaces(const char* p) {
    int n = 0;
    while (*p == ' ') { n++; p++; }
    return n;
}

char* md_render(const char* markdown) {
    if (!markdown) return NULL;

    size_t cap = 4096;
    size_t len = 0;
    char* out = malloc_safe(cap);
    out[0] = '\0';

    const char* p = markdown;
    int in_code_block = 0;
    int in_list = 0;

    while (*p) {
        // Code block ```...```
        if (is_code_fence(p)) {
            if (!in_code_block) {
                append(&out, &cap, &len, ANSI_BG_GRAY ANSI_FG_CYAN);
                in_code_block = 1;
            } else {
                append(&out, &cap, &len, ANSI_RESET);
                in_code_block = 0;
            }
            // Skip to end of line
            while (*p && *p != '\n') p++;
            if (*p == '\n') {
                append(&out, &cap, &len, "\n");
                p++;
            }
            continue;
        }

        if (in_code_block) {
            // Inside code block: just copy verbatim, but handle line-by-line
            const char* line_start = p;
            while (*p && *p != '\n') p++;
            size_t line_len = p - line_start;
            if (line_len > 0) {
                if (len + line_len + 1 > cap) {
                    cap = cap * 2;
                    while (len + line_len + 1 > cap) cap *= 2;
                    out = realloc_safe(out, cap);
                }
                memcpy(out + len, line_start, line_len);
                len += line_len;
                out[len] = '\0';
            }
            if (*p == '\n') {
                append(&out, &cap, &len, "\n");
                p++;
            }
            continue;
        }

        // Heading
        int hlevel = is_heading(p);
        if (hlevel > 0) {
            append(&out, &cap, &len, ANSI_BOLD ANSI_UNDERLINE ANSI_FG_YELLOW);
            p += hlevel + 1; // Skip "# " etc
            while (*p && *p != '\n') {
                if (p[0] == '*' && p[1] == '*') {
                    p += 2;
                } else if (p[0] == '`') {
                    append(&out, &cap, &len, ANSI_FG_CYAN);
                    p++;
                    const char* code_start = p;
                    while (*p && *p != '`' && *p != '\n') p++;
                    append_range(&out, &cap, &len, code_start, p - code_start);
                    append(&out, &cap, &len, ANSI_BOLD ANSI_UNDERLINE ANSI_FG_YELLOW);
                    if (*p == '`') p++;
                } else {
                    const char* plain_start = p;
                    while (*p && *p != '\n' && !(p[0] == '*' && p[1] == '*') && p[0] != '`') p++;
                    append_range(&out, &cap, &len, plain_start, p - plain_start);
                }
            }
            append(&out, &cap, &len, ANSI_RESET);
            if (*p == '\n') { append(&out, &cap, &len, "\n"); p++; }
            continue;
        }

        // List item
        if ((*p == '-' || *p == '*' || *p == '+') && p[1] == ' ') {
            if (!in_list) {
                in_list = 1;
            }
            append(&out, &cap, &len, ANSI_FG_GREEN "  " ANSI_FG_YELLOW "●" ANSI_RESET " ");
            p += 2;
            continue;
        }

        // Blockquote
        if (*p == '>' && (p[1] == ' ' || p[1] == '>')) {
            append(&out, &cap, &len, ANSI_DIM ANSI_ITALIC ANSI_FG_GRAY);
            const char* q_start = p;
            while (*p && *p != '\n') p++;
            append_range(&out, &cap, &len, q_start, p - q_start);
            append(&out, &cap, &len, ANSI_RESET);
            if (*p == '\n') { append(&out, &cap, &len, "\n"); p++; }
            continue;
        }

        // Horizontal rule
        if ((*p == '-' || *p == '*' || *p == '_')) {
            const char* q = p;
            int count = 0;
            while (*q == *p) { count++; q++; }
            if (count >= 3 && (*q == '\n' || *q == '\0' || count_leading_spaces(q) > 0)) {
                append(&out, &cap, &len, ANSI_DIM "────────────────────────────────\n" ANSI_RESET);
                p = q;
                if (*p == '\n') p++;
                continue;
            }
        }

        // Inline formatting within a line
        while (*p && *p != '\n') {
            // Bold **text**
            if (p[0] == '*' && p[1] == '*') {
                p += 2;
                append(&out, &cap, &len, ANSI_BOLD);
                const char* bold_start = p;
                while (*p && !(p[0] == '*' && p[1] == '*') && *p != '\n') p++;
                append_range(&out, &cap, &len, bold_start, p - bold_start);
                append(&out, &cap, &len, ANSI_RESET);
                if (p[0] == '*' && p[1] == '*') p += 2;
            }
            // Italic *text* (but not **)
            else if (p[0] == '*' && p[1] != '*') {
                p++;
                append(&out, &cap, &len, ANSI_ITALIC);
                const char* italic_start = p;
                while (*p && *p != '*' && *p != '\n') p++;
                append_range(&out, &cap, &len, italic_start, p - italic_start);
                append(&out, &cap, &len, ANSI_RESET);
                if (*p == '*') p++;
            }
            // Inline code `code`
            else if (p[0] == '`' && p[1] != '`') {
                p++;
                append(&out, &cap, &len, ANSI_FG_CYAN);
                const char* code_start = p;
                while (*p && *p != '`' && *p != '\n') p++;
                append_range(&out, &cap, &len, code_start, p - code_start);
                append(&out, &cap, &len, ANSI_RESET);
                if (*p == '`') p++;
            }
            // Regular text — batch consecutive plain chars
            else {
                const char* plain_start = p;
                while (*p && *p != '\n' && !(p[0] == '*' && (p[1] == '*' || p[1] != '*')) && p[0] != '`') {
                    // Need to stop at * or `, but also check for ** vs *
                    if (p[0] == '*') break;
                    if (p[0] == '`') break;
                    p++;
                }
                append_range(&out, &cap, &len, plain_start, p - plain_start);
            }
        }

        if (*p == '\n') {
            append(&out, &cap, &len, "\n");
            p++;
        }

        // Reset list state on blank line
        if (in_list && (*p == '\n' || *p == '\0')) {
            in_list = 0;
        }
    }

    return out;
}

void md_render_free(char* rendered) {
    free(rendered);
}
