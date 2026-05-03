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

// ============================================================
// Stateful streaming markdown renderer
// ============================================================

struct MdStreamRenderer {
    int   in_code_block;
    int   in_list;
    char* buf;       // partial-line buffer
    size_t buf_len;
    size_t buf_cap;
};

MdStreamRenderer* md_stream_renderer_new(void) {
    MdStreamRenderer* r = (MdStreamRenderer*)malloc_safe(sizeof(MdStreamRenderer));
    r->in_code_block = 0;
    r->in_list = 0;
    r->buf_cap = 4096;
    r->buf = malloc_safe(r->buf_cap);
    r->buf[0] = '\0';
    r->buf_len = 0;
    return r;
}

// Render a single complete line through the same logic as md_render.
// r->in_code_block and r->in_list are updated across calls.
// Returns allocated string, or NULL if nothing to output.
static char* md_render_line(MdStreamRenderer* r, const char* line_start, size_t line_len) {
    size_t cap = 4096;
    size_t len = 0;
    char* out = malloc_safe(cap);
    out[0] = '\0';

    const char* p = line_start;
    const char* end = line_start + line_len;

    // Code fence
    if (line_len >= 3 && p[0] == '`' && p[1] == '`' && p[2] == '`') {
        if (!r->in_code_block) {
            append(&out, &cap, &len, ANSI_BG_GRAY ANSI_FG_CYAN);
            r->in_code_block = 1;
        } else {
            append(&out, &cap, &len, ANSI_RESET);
            r->in_code_block = 0;
        }
        append(&out, &cap, &len, "\n");
        return out;
    }

    if (r->in_code_block) {
        if (line_len > 0)
            append_range(&out, &cap, &len, line_start, line_len);
        append(&out, &cap, &len, "\n");
        return out;
    }

    // Heading
    int hlevel = 0;
    const char* hp = p;
    while (hp < end && *hp == '#') { hlevel++; hp++; }
    if (hlevel >= 1 && hlevel <= 6 && hp < end && *hp == ' ') {
        append(&out, &cap, &len, ANSI_BOLD ANSI_UNDERLINE ANSI_FG_YELLOW);
        p = hp + 1;
        while (p < end) {
            if (p + 1 < end && p[0] == '*' && p[1] == '*') {
                p += 2;
            } else if (*p == '`') {
                append(&out, &cap, &len, ANSI_FG_CYAN);
                p++;
                const char* cs = p;
                while (p < end && *p != '`') p++;
                if (p > cs) append_range(&out, &cap, &len, cs, p - cs);
                append(&out, &cap, &len, ANSI_BOLD ANSI_UNDERLINE ANSI_FG_YELLOW);
                if (p < end && *p == '`') p++;
            } else {
                const char* ps = p;
                while (p < end && *p != '`' && !(p[0] == '*' && p + 1 < end && p[1] == '*')) p++;
                if (p > ps) append_range(&out, &cap, &len, ps, p - ps);
            }
        }
        append(&out, &cap, &len, ANSI_RESET "\n");
        return out;
    }

    // List item — render bullet then inline-format the rest
    if ((*p == '-' || *p == '*' || *p == '+') && p + 1 < end && p[1] == ' ') {
        r->in_list = 1;
        append(&out, &cap, &len, ANSI_FG_GREEN "  " ANSI_FG_YELLOW "●" ANSI_RESET " ");
        p += 2;
        goto inline_format;
    }

    // Blockquote — render prefix then inline-format the rest
    int is_blockquote = 0;
    if (*p == '>' && (p + 1 >= end || p[1] == ' ' || p[1] == '>')) {
        append(&out, &cap, &len, ANSI_DIM ANSI_ITALIC ANSI_FG_GRAY);
        int nested_quote = (p + 1 < end && p[1] == '>');
        p += nested_quote ? 2 : 1;
        if (p < end && *p == ' ') p++;
        is_blockquote = 1;
        goto inline_format;
    }

    // Horizontal rule
    if ((*p == '-' || *p == '*' || *p == '_')) {
        int hr_count = 0;
        while (p + hr_count < end && p[hr_count] == *p) hr_count++;
        if (hr_count >= 3 && p + hr_count >= end) {
            append(&out, &cap, &len, ANSI_DIM "────────────────────────────────\n" ANSI_RESET);
            return out;
        }
    }

    // Inline formatting
inline_format:
    while (p < end) {
        if (p + 1 < end && p[0] == '*' && p[1] == '*') {
            p += 2;
            append(&out, &cap, &len, ANSI_BOLD);
            const char* bs = p;
            while (p < end && !(p[0] == '*' && p + 1 < end && p[1] == '*')) p++;
            if (p > bs) append_range(&out, &cap, &len, bs, p - bs);
            append(&out, &cap, &len, ANSI_RESET);
            if (p + 1 < end && p[0] == '*' && p[1] == '*') p += 2;
        } else if (p[0] == '*' && (p + 1 >= end || p[1] != '*')) {
            p++;
            append(&out, &cap, &len, ANSI_ITALIC);
            const char* is_ = p;
            while (p < end && *p != '*') p++;
            if (p > is_) append_range(&out, &cap, &len, is_, p - is_);
            append(&out, &cap, &len, ANSI_RESET);
            if (p < end && *p == '*') p++;
        } else if (p[0] == '`' && (p + 1 >= end || p[1] != '`')) {
            p++;
            append(&out, &cap, &len, ANSI_FG_CYAN);
            const char* cs = p;
            while (p < end && *p != '`') p++;
            if (p > cs) append_range(&out, &cap, &len, cs, p - cs);
            append(&out, &cap, &len, ANSI_RESET);
            if (p < end && *p == '`') p++;
        } else {
            const char* ps = p;
            while (p < end && *p != '*' && *p != '`') p++;
            if (p > ps) append_range(&out, &cap, &len, ps, p - ps);
        }
    }
    if (is_blockquote) append(&out, &cap, &len, ANSI_RESET);
    append(&out, &cap, &len, "\n");
    return out;
}

char* md_stream_renderer_feed(MdStreamRenderer* r, const char* chunk) {
    if (!chunk || !chunk[0]) return NULL;

    // Append chunk to buffer
    append(&r->buf, &r->buf_cap, &r->buf_len, chunk);

    // Output accumulator for rendered complete lines
    size_t ocap = 4096;
    size_t olen = 0;
    char* out = malloc_safe(ocap);
    out[0] = '\0';

    // Process complete lines
    size_t pos = 0;
    while (pos < r->buf_len) {
        // Find next newline
        size_t nl = pos;
        while (nl < r->buf_len && r->buf[nl] != '\n') nl++;
        if (nl >= r->buf_len) break; // no complete line yet

        // Render this line
        char* rendered = md_render_line(r, r->buf + pos, nl - pos);
        if (rendered) {
            append(&out, &ocap, &olen, rendered);
            free(rendered);
        }
        pos = nl + 1; // skip newline
    }

    // Keep remaining partial line
    if (pos > 0 && pos < r->buf_len) {
        memmove(r->buf, r->buf + pos, r->buf_len - pos);
        r->buf_len -= pos;
        r->buf[r->buf_len] = '\0';
    } else if (pos >= r->buf_len) {
        r->buf_len = 0;
        r->buf[0] = '\0';
    }

    if (olen == 0) { free(out); return NULL; }
    return out;
}

char* md_stream_renderer_flush(MdStreamRenderer* r) {
    if (r->buf_len == 0) return NULL;

    // Render whatever remains as a line
    char* rendered = md_render_line(r, r->buf, r->buf_len);
    r->buf_len = 0;
    r->buf[0] = '\0';

    // Close any open code block
    if (r->in_code_block) {
        r->in_code_block = 0;
        if (rendered) {
            size_t rl = strlen(rendered);
            size_t nl = strlen(ANSI_RESET "\n");
            rendered = realloc_safe(rendered, rl + nl + 1);
            memcpy(rendered + rl, ANSI_RESET "\n", nl + 1);
        } else {
            rendered = strdup_safe(ANSI_RESET "\n");
        }
    }
    return rendered;
}

void md_stream_renderer_free(MdStreamRenderer* r) {
    if (!r) return;
    free(r->buf);
    free(r);
}
