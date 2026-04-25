#define _GNU_SOURCE
#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_RESULTS 64
#define FUSION_OVERFETCH 3

typedef struct {
    char* text;
    float score;
    char* source;
} FusedResult;

static int compare_fused_scores(const void* a, const void* b) {
    float diff = ((const FusedResult*)b)->score - ((const FusedResult*)a)->score;
    return (diff > 0) ? 1 : (diff < 0) ? -1 : 0;
}


// Core hybrid search: fuses vector and keyword results
static FusedResult* hybrid_search(const char* query, int top_k, int* out_count) {
    if (!query || !query[0]) {
        *out_count = 0;
        return NULL;
    }

    // 1. Expand query with extracted keywords for better vector retrieval
    QueryTokens* keywords = query_extract_keywords(query);
    char expanded_query[4096];
    strncpy(expanded_query, query, sizeof(expanded_query) - 1);
    expanded_query[sizeof(expanded_query) - 1] = '\0';

    if (keywords && keywords->count > 0) {
        size_t len = strlen(expanded_query);
        for (int i = 0; i < keywords->count && len < sizeof(expanded_query) - 100; i++) {
            // Only add keyword if not already present in query
            if (!strcasestr(expanded_query, keywords->tokens[i])) {
                len += snprintf(expanded_query + len, sizeof(expanded_query) - len,
                                " %s", keywords->tokens[i]);
            }
        }
    }
    if (keywords) query_tokens_free(keywords);

    // 2. Run both searches (retrieve more than top_k for fusion)
    int vec_count = 0, kw_count = 0;
    KBResult* vec_results = vec_db_search_results(expanded_query, top_k * FUSION_OVERFETCH, &vec_count, NULL);
    KBResult* kw_results = rg_search_results(query, top_k * FUSION_OVERFETCH, &kw_count);

    // 3. Find max scores for per-batch normalization
    float max_vec = 0.0f, max_kw = 0.0f;
    for (int i = 0; i < vec_count; i++)
        if (vec_results[i].score > max_vec) max_vec = vec_results[i].score;
    for (int i = 0; i < kw_count; i++)
        if (kw_results[i].score > max_kw)  max_kw  = kw_results[i].score;

    // 4. Weighted fusion (α=0.4 semantic, β=0.6 keyword)
    FusedResult* fused = (FusedResult*)malloc_safe(MAX_RESULTS * sizeof(FusedResult));
    int fused_count = 0;

    // Add vector results
    for (int i = 0; i < vec_count && fused_count < MAX_RESULTS; i++) {
        fused[fused_count].text = strdup_safe(vec_results[i].text);
        fused[fused_count].score = vec_results[i].score;
        fused[fused_count].source = strdup_safe(vec_results[i].source);
        fused_count++;
    }

    // Merge keyword results with normalized weighted scoring
    for (int i = 0; i < kw_count && fused_count < MAX_RESULTS; i++) {
        float v_norm = (max_vec > 0) ? kw_results[i].score / max_vec : 0;
        float k_norm = (max_kw  > 0) ? kw_results[i].score / max_kw  : 0;
        float score = 0.4f * v_norm + 0.6f * k_norm;

        int found = -1;
        for (int j = 0; j < fused_count; j++) {
            if (strcmp(fused[j].source, kw_results[i].source) == 0) {
                found = j;
                break;
            }
        }

        if (found >= 0) {
            fused[found].score += score + 0.2f;  // cross-source bonus
        } else {
            fused[fused_count].text = strdup_safe(kw_results[i].text);
            fused[fused_count].score = score;
            fused[fused_count].source = strdup_safe(kw_results[i].source);
            fused_count++;
        }
    }

    // Cleanup raw results
    vec_db_free_results(vec_results, vec_count);
    rg_free_results(kw_results, kw_count);

    if (fused_count == 0) {
        free(fused);
        *out_count = 0;
        return NULL;
    }

    // 4. Sort by fused score (descending)
    qsort(fused, fused_count, sizeof(FusedResult), compare_fused_scores);


    // 6. Take top_k
    if (fused_count > top_k) fused_count = top_k;

    *out_count = fused_count;
    return fused;
}

// Format results into a string, respecting max_chars budget
static char* format_results(FusedResult* results, int count, int max_chars) {
    if (!results || count == 0) return NULL;

    if (max_chars <= 0) max_chars = 6000;

    char* buf = (char*)malloc_safe(max_chars + 1024);
    size_t offset = 0;

    for (int i = 0; i < count; i++) {
        // Check if adding this result would exceed budget
        int needed = snprintf(NULL, 0, "--- %s [%.2f] ---\n%s\n\n",
                              results[i].source, results[i].score, results[i].text);
        if (offset + needed + 1 >= (size_t)max_chars) break;

        offset += snprintf(buf + offset, max_chars - offset,
                           "--- %s [%.2f] ---\n%s\n\n",
                           results[i].source, results[i].score, results[i].text);
    }

    if (offset == 0) {
        free(buf);
        return NULL;
    }

    return buf;
}

char* kb_search(const char* query, int top_k) {
    return kb_search_budget(query, top_k, 0);
}

char* kb_search_budget(const char* query, int top_k, int max_chars) {
    if (!query || !query[0]) return NULL;
    if (top_k <= 0) top_k = 3;
    if (top_k > 10) top_k = 10;

    int count = 0;
    FusedResult* results = hybrid_search(query, top_k, &count);
    if (!results) return NULL;

    char* formatted = format_results(results, count, max_chars);

    for (int i = 0; i < count; i++) {
        free(results[i].text);
        free(results[i].source);
    }
    free(results);

    return formatted;
}

char* kb_multisearch(char** queries, int n_queries, int top_k, const char* filter) {
    if (!queries || n_queries <= 0) return NULL;
    if (top_k <= 0) top_k = 5;
    if (top_k > 10) top_k = 10;

    int total_count = 0;
    FusedResult* pool = (FusedResult*)malloc_safe(MAX_RESULTS * sizeof(FusedResult));

    for (int q = 0; q < n_queries; q++) {
        if (!queries[q] || !queries[q][0]) continue;

        int count = 0;
        FusedResult* results = hybrid_search(queries[q], top_k * 3, &count);
        if (!results) continue;

        for (int i = 0; i < count && total_count < MAX_RESULTS; i++) {
            int found = -1;
            for (int j = 0; j < total_count; j++) {
                if (strcmp(pool[j].source, results[i].source) == 0) {
                    found = j;
                    break;
                }
            }

            if (found >= 0) {
                if (results[i].score > pool[found].score)
                    pool[found].score = results[i].score;
                pool[found].score += 0.1f;  // cross-query bonus
                free(results[i].text);
            } else {
                pool[total_count].text = results[i].text;
                pool[total_count].score = results[i].score;
                pool[total_count].source = strdup_safe(results[i].source);
                total_count++;
            }
        }
        free(results);
    }

    (void)filter;  // filter reserved for future use

    qsort(pool, total_count, sizeof(FusedResult), compare_fused_scores);

    if (total_count > top_k) total_count = top_k;

    char* formatted = format_results(pool, total_count, 0);

    for (int i = 0; i < total_count; i++) {
        free(pool[i].text);
        free(pool[i].source);
    }
    free(pool);

    return formatted;
}

int kb_init(const char* kb_path) {
    rg_init(kb_path);
    vec_db_init(kb_path);
    return 0;
}

void kb_free(void) {
    rg_free();
    vec_db_free();
}
