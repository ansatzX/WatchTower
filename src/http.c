#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef USE_CURL

#include <curl/curl.h>
#include <cJSON.h>

#define MAX_RESPONSE_SIZE (10 * 1024 * 1024)
#define DEFAULT_HTTP_TIMEOUT_MS 60000L

typedef struct {
    char* data;
    size_t len;
    size_t cap;
} ByteBuffer;

typedef struct {
    ByteBuffer full;
    ByteBuffer pending;
    HttpSseCallback on_delta;
    void* user_data;
    int has_tool_calls;
} SseContext;

static void buffer_init(ByteBuffer* b) {
    b->cap = 4096;
    b->len = 0;
    b->data = malloc_safe(b->cap);
    b->data[0] = '\0';
}

static void buffer_free(ByteBuffer* b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int buffer_append(ByteBuffer* b, const char* data, size_t len) {
    if (!data || len == 0) return 1;
    if (b->len + len + 1 > MAX_RESPONSE_SIZE) return 0;

    while (b->len + len + 1 > b->cap) {
        b->cap *= 2;
        b->data = realloc_safe(b->data, b->cap);
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
    b->data[b->len] = '\0';
    return 1;
}

static char* buffer_take(ByteBuffer* b) {
    char* out = b->data;
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    return out;
}

static long http_timeout_ms(void) {
    const char* raw = config_get("security.timeout_ms");
    if (!raw || !raw[0]) return DEFAULT_HTTP_TIMEOUT_MS;

    char* end = NULL;
    long value = strtol(raw, &end, 10);
    if (end == raw || value <= 0) return DEFAULT_HTTP_TIMEOUT_MS;
    return value;
}

static size_t write_response_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    size_t len = size * nmemb;
    ByteBuffer* b = (ByteBuffer*)userdata;
    return buffer_append(b, ptr, len) ? len : 0;
}

static struct curl_slist* build_curl_headers(const char* headers[]) {
    struct curl_slist* list = NULL;
    char line[2048];

    for (int i = 0; headers && headers[i]; i += 2) {
        if (!headers[i + 1]) break;
        snprintf(line, sizeof(line), "%s: %s", headers[i], headers[i + 1]);
        list = curl_slist_append(list, line);
    }
    return list;
}

static int ensure_curl_init(void) {
    static int initialized = 0;
    if (!initialized) {
        CURLcode rc = curl_global_init(CURL_GLOBAL_DEFAULT);
        if (rc != CURLE_OK) {
            fprintf(stderr, "HTTP: curl_global_init failed: %s\n",
                    curl_easy_strerror(rc));
            return 0;
        }
        initialized = 1;
    }
    return 1;
}

static char* duplicate_json_string(cJSON* item) {
    const char* s = cJSON_GetStringValue(item);
    return s ? strdup_safe(s) : NULL;
}

static void handle_sse_payload(const char* payload, SseContext* ctx) {
    if (!payload || !ctx) return;
    while (*payload == ' ' || *payload == '\t') payload++;
    if (strcmp(payload, "[DONE]") == 0) return;

    cJSON* root = cJSON_Parse(payload);
    if (!root) return;

    cJSON* choices = cJSON_GetObjectItemCaseSensitive(root, "choices");
    if (!cJSON_IsArray(choices)) {
        cJSON_Delete(root);
        return;
    }

    cJSON* choice = NULL;
    cJSON_ArrayForEach(choice, choices) {
        cJSON* delta = cJSON_GetObjectItemCaseSensitive(choice, "delta");
        if (!cJSON_IsObject(delta)) continue;

        cJSON* tool_calls = cJSON_GetObjectItemCaseSensitive(delta, "tool_calls");
        if (tool_calls) ctx->has_tool_calls = 1;

        char* content = duplicate_json_string(
            cJSON_GetObjectItemCaseSensitive(delta, "content"));
        if (content && content[0]) {
            size_t len = strlen(content);
            if (buffer_append(&ctx->full, content, len) && ctx->on_delta) {
                ctx->on_delta(content, ctx->user_data);
            }
        }
        free(content);
    }

    cJSON_Delete(root);
}

static void process_sse_line(char* line, SseContext* ctx) {
    if (!line || !ctx) return;

    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
        line[--len] = '\0';
    }

    if (strncmp(line, "data:", 5) == 0) {
        handle_sse_payload(line + 5, ctx);
    }
}

static size_t write_sse_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    size_t len = size * nmemb;
    SseContext* ctx = (SseContext*)userdata;

    if (!buffer_append(&ctx->pending, ptr, len)) return 0;

    char* start = ctx->pending.data;
    char* newline = NULL;
    while ((newline = strchr(start, '\n')) != NULL) {
        *newline = '\0';
        process_sse_line(start, ctx);
        start = newline + 1;
    }

    size_t remaining = strlen(start);
    if (start != ctx->pending.data && remaining > 0) {
        memmove(ctx->pending.data, start, remaining + 1);
        ctx->pending.len = remaining;
    } else if (remaining == 0) {
        ctx->pending.len = 0;
        ctx->pending.data[0] = '\0';
    }

    return len;
}

char* http_post(const char* url, const char* headers[], const char* body, size_t body_len) {
    if (!url || !ensure_curl_init()) return NULL;

    CURL* curl = curl_easy_init();
    if (!curl) {
        fprintf(stderr, "HTTP: curl_easy_init failed\n");
        return NULL;
    }

    ByteBuffer response;
    buffer_init(&response);
    struct curl_slist* header_list = build_curl_headers(headers);
    char error[CURL_ERROR_SIZE] = {0};

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body ? body : "");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body_len);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_response_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, http_timeout_ms());

    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    curl_slist_free_all(header_list);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        fprintf(stderr, "HTTP: request failed: %s\n",
                error[0] ? error : curl_easy_strerror(rc));
        buffer_free(&response);
        return NULL;
    }

    if (status < 200 || status >= 300) {
        fprintf(stderr, "HTTP: server returned status %ld: %.400s\n",
                status, response.data ? response.data : "");
        buffer_free(&response);
        return NULL;
    }

    return buffer_take(&response);
}

char* http_post_sse(const char* url, const char* headers[], const char* body,
                    size_t body_len, HttpSseCallback on_delta, void* user_data) {
    if (!url || !ensure_curl_init()) return NULL;

    CURL* curl = curl_easy_init();
    if (!curl) {
        fprintf(stderr, "HTTP: curl_easy_init failed\n");
        return NULL;
    }

    SseContext ctx;
    buffer_init(&ctx.full);
    buffer_init(&ctx.pending);
    ctx.on_delta = on_delta;
    ctx.user_data = user_data;
    ctx.has_tool_calls = 0;

    struct curl_slist* header_list = build_curl_headers(headers);
    char error[CURL_ERROR_SIZE] = {0};

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body ? body : "");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body_len);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_sse_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, http_timeout_ms());

    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    if (ctx.pending.len > 0) {
        process_sse_line(ctx.pending.data, &ctx);
    }

    curl_slist_free_all(header_list);
    curl_easy_cleanup(curl);
    buffer_free(&ctx.pending);

    if (rc != CURLE_OK) {
        fprintf(stderr, "HTTP SSE: request failed: %s\n",
                error[0] ? error : curl_easy_strerror(rc));
        buffer_free(&ctx.full);
        return NULL;
    }

    if (status < 200 || status >= 300) {
        fprintf(stderr, "HTTP SSE: server returned status %ld\n", status);
        buffer_free(&ctx.full);
        return NULL;
    }

    if (ctx.has_tool_calls || ctx.full.len == 0) {
        buffer_free(&ctx.full);
        return NULL;
    }

    return buffer_take(&ctx.full);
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

char* http_post_sse(const char* url, const char* headers[], const char* body,
                    size_t body_len, HttpSseCallback on_delta, void* user_data) {
    (void)url; (void)headers; (void)body; (void)body_len; (void)on_delta; (void)user_data;
    fprintf(stderr, "HTTP not compiled in\n");
    return NULL;
}

void http_free(char* response) {
    free(response);
}

#endif
