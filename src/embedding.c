#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_RETRIES 3
#define RETRY_BASE_MS 1000

// Simple JSON parsing for embedding response
static float* parse_embedding_response(const char* json, int* dim) {
    if (!json || !dim) return NULL;

    // Look for "embedding": [ ... ]
    const char* emb_tag = "\"embedding\":[";
    const char* start = strstr(json, emb_tag);
    if (!start) {
        // Also try "data": [{"embedding": ...}]
        const char* data_tag = "\"data\":[";
        start = strstr(json, data_tag);
        if (start) {
            start = strstr(start, emb_tag);
        }
    }

    if (!start) return NULL;
    start += strlen(emb_tag);

    // Count floats
    int count = 0;
    int in_number = 0;
    for (const char* p = start; *p && *p != ']'; p++) {
        if (*p == ',' || *p == ']') {
            if (in_number) {
                count++;
                in_number = 0;
            }
        } else if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
            in_number = 1;
        }
    }
    if (in_number) count++;

    if (count == 0) return NULL;

    float* vec = (float*)malloc_safe(count * sizeof(float));
    int idx = 0;

    // Parse floats
    char* copy = strdup_safe(start);
    char* p = copy;

    // Skip to end
    char* end_bracket = strchr(copy, ']');
    if (end_bracket) *end_bracket = '\0';

    // Tokenize by commas
    char* token = strtok(copy, ", \t\n\r");
    while (token && idx < count) {
        vec[idx++] = atof(token);
        token = strtok(NULL, ", \t\n\r");
    }

    free(copy);
    *dim = count;
    return vec;
}

Vector* embedding_create(const char* text) {
    if (!text || !text[0]) return NULL;

    // Read embedding-specific config, fall back to api.* settings
    const char* emb_url = config_get("embedding.url");
    const char* emb_key = config_get("embedding.key");
    const char* emb_model = config_get("embedding.model");

    if (!emb_url || !emb_url[0]) {
        // Fallback: derive from api.url
        const char* api_url = config_get("api.url");
        if (api_url && strstr(api_url, "chat/completions")) {
            static char derived[512];
            strncpy(derived, api_url, sizeof(derived) - 1);
            derived[sizeof(derived) - 1] = '\0';
            char* chat_part = strstr(derived, "chat/completions");
            if (chat_part) strcpy(chat_part, "embeddings");
            emb_url = derived;
        }
    }
    if (!emb_url || !emb_url[0]) {
        fprintf(stderr, "Embedding: No embedding URL configured\n");
        return NULL;
    }

    if (!emb_key || !emb_key[0]) {
        emb_key = config_get("api.key");  // fallback to chat API key
    }
    if (!emb_key || !emb_key[0]) {
        fprintf(stderr, "Embedding: No API key configured\n");
        return NULL;
    }

    if (!emb_model || !emb_model[0]) {
        emb_model = "text-embedding-3-small";  // default model
    }

    // Build JSON request
    char escaped_text[8192];
    json_escape_string(text, escaped_text, sizeof(escaped_text));

    // Check if escaped text fits in our buffer
    size_t need = strlen(escaped_text) + 64;
    if (need > 32768) {
        fprintf(stderr, "Embedding: Input too long (%zu chars after escaping)\n", strlen(escaped_text));
        return NULL;
    }

    char* request = (char*)malloc_safe(need);
    snprintf(request, need,
             "{\"model\":\"%s\",\"input\":\"%s\"}",
             emb_model, escaped_text);

    // Build headers
    char auth[1024];
    snprintf(auth, sizeof(auth), "Bearer %s", emb_key);
    const char* headers[] = {
        "Content-Type", "application/json",
        "Authorization", auth,
        NULL
    };

    fprintf(stderr, "Embedding: Creating embedding for %zu chars...\n", strlen(text));

    // Retry loop with exponential backoff
    for (int attempt = 0; attempt < MAX_RETRIES; attempt++) {
        if (attempt > 0) {
            int delay_ms = RETRY_BASE_MS * (1 << (attempt - 1));
            fprintf(stderr, "Embedding: Retry %d/%d after %dms...\n", attempt, MAX_RETRIES - 1, delay_ms);
            usleep(delay_ms * 1000);
        }

        char* response = http_post(emb_url, headers, request, strlen(request));
        if (!response) {
            fprintf(stderr, "Embedding: HTTP request failed (attempt %d)\n", attempt + 1);
            continue;
        }

        // Parse response
        int dim = 0;
        float* data = parse_embedding_response(response, &dim);
        http_free(response);

        if (!data || dim == 0) {
            fprintf(stderr, "Embedding: Failed to parse response (attempt %d)\n", attempt + 1);
            continue;
        }

        Vector* vec = (Vector*)malloc_safe(sizeof(Vector));
        vec->data = data;
        vec->dim = dim;

        free(request);
        fprintf(stderr, "Embedding: Created %d-dimensional vector\n", dim);
        return vec;
    }

    free(request);
    fprintf(stderr, "Embedding: All %d attempts failed\n", MAX_RETRIES);
    return NULL;
}

void vec_free(Vector* vec) {
    if (vec) {
        free(vec->data);
        free(vec);
    }
}
