#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef USE_CURL

#define MAX_RESPONSE_SIZE (10 * 1024 * 1024)

char* http_post(const char* url, const char* headers[], const char* body, size_t body_len) {
    (void)body_len;

    char tmp_filename[] = "/tmp/watchtower_http_XXXXXX";
    int fd = mkstemp(tmp_filename);
    if (fd == -1) {
        perror("mkstemp");
        return NULL;
    }
    close(fd);

    char cmd[8192];
    size_t cmd_offset = 0;

    cmd_offset += snprintf(cmd + cmd_offset, sizeof(cmd) - cmd_offset,
        "curl -s -X POST");

    for (int i = 0; headers && headers[i]; i += 2) {
        if (headers[i + 1]) {
            cmd_offset += snprintf(cmd + cmd_offset, sizeof(cmd) - cmd_offset,
                " -H \"%s: %s\"", headers[i], headers[i + 1]);
        }
    }

    cmd_offset += snprintf(cmd + cmd_offset, sizeof(cmd) - cmd_offset,
        " -d @- -o \"%s\" \"%s\"", tmp_filename, url);

    FILE* curl = popen(cmd, "w");
    if (!curl) {
        perror("popen");
        unlink(tmp_filename);
        return NULL;
    }

    fwrite(body, 1, strlen(body), curl);
    int status = pclose(curl);

    if (status == -1) {
        perror("pclose");
        unlink(tmp_filename);
        return NULL;
    }

    FILE* fp = fopen(tmp_filename, "r");
    if (!fp) {
        perror("fopen");
        unlink(tmp_filename);
        return NULL;
    }

    char* response = malloc_safe(MAX_RESPONSE_SIZE);
    size_t size = 0;
    char buffer[4096];

    while (fgets(buffer, sizeof(buffer), fp) && size < MAX_RESPONSE_SIZE - 1) {
        size_t len = strlen(buffer);
        memcpy(response + size, buffer, len);
        size += len;
    }

    response[size] = '\0';
    fclose(fp);
    unlink(tmp_filename);

    return response;
}

void http_free(char* response) {
    free(response);
}

#else

char* http_post(const char* url, const char* headers[], const char* body, size_t body_len) {
    (void)url;
    (void)headers;
    (void)body;
    (void)body_len;
    fprintf(stderr, "HTTP not compiled in\n");
    return NULL;
}

void http_free(char* response) {
    free(response);
}

#endif