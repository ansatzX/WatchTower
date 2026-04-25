#define _GNU_SOURCE
#include "watchtower.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

char* strdup_safe(const char* s) {
    if (!s) return NULL;
    char* p = strdup(s);
    if (!p) {
        fprintf(stderr, "Out of memory\n");
        exit(1);
    }
    return p;
}

char* malloc_safe(size_t size) {
    char* p = malloc(size);
    if (!p) {
        fprintf(stderr, "Out of memory\n");
        exit(1);
    }
    return p;
}

void* realloc_safe(void* ptr, size_t size) {
    void* p = realloc(ptr, size);
    if (!p) {
        fprintf(stderr, "Out of memory\n");
        exit(1);
    }
    return p;
}

// Duplicate up to max_len chars from text, null-terminated.
char* snippet_dup(const char* text, size_t max_len) {
    if (!text) return NULL;
    size_t len = strlen(text);
    if (len > max_len) len = max_len;
    char* buf = malloc_safe(len + 1);
    memcpy(buf, text, len);
    buf[len] = '\0';
    return buf;
}

int is_text_file(const char* name) {
    const char* ext = strrchr(name, '.');
    if (!ext) return 0;
    return strcmp(ext, ".md") == 0 || strcmp(ext, ".txt") == 0 || strcmp(ext, ".rst") == 0;
}

// Read entire file into a malloc'd string. Returns NULL on error or if file > 1MB.
char* read_file_content(const char* filepath) {
    FILE* fp = fopen(filepath, "r");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (size <= 0 || size > 1024 * 1024) { fclose(fp); return NULL; }
    char* content = malloc_safe(size + 1);
    size_t n = fread(content, 1, size, fp);
    content[n] = '\0';
    fclose(fp);
    return content;
}

// Execute a shell command and return the output as a malloc'd string.
char* exec_shell_cmd(const char* cmd, size_t initial_cap) {
    FILE* fp = popen(cmd, "r");
    if (!fp) return NULL;

    size_t cap = initial_cap > 0 ? initial_cap : 4096;
    size_t len = 0;
    char* buf = malloc_safe(cap);

    char line[4096];
    while (fgets(line, sizeof(line), fp)) {
        size_t l = strlen(line);
        if (len + l + 1 > cap) {
            cap *= 2;
            buf = realloc_safe(buf, cap);
        }
        memcpy(buf + len, line, l);
        len += l;
    }
    buf[len] = '\0';
    pclose(fp);
    return buf;
}
