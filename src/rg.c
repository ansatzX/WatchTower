#define _GNU_SOURCE
#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <math.h>

#define MAX_DOCS 256
#define MAX_PATH 1024

// BM25 IDF lookup
#define MAX_IDF_TOKENS 32768

typedef struct {
    char* token;
    int df;
    float idf;
} IdfEntry;

static IdfEntry* idf_table = NULL;
static int idf_count = 0;
static double avg_doc_len = 0;

static float bm25_idf(const char* token);

typedef struct {
    char path[MAX_PATH];
    char* content;
} DocEntry;

static char* kb_base_path = NULL;
static DocEntry* docs = NULL;
static int doc_count = 0;
static int doc_capacity = 0;

// Check if a token is safe for passing to shell (no metacharacters)
static int is_safe_token(const char* s) {
    if (!s || !s[0]) return 0;
    for (const char* p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!isalnum(c) && c != '_' && c != '-')
            return 0;
    }
    return 1;
}


static void add_doc(const char* filepath) {
    if (doc_count >= doc_capacity) {
        doc_capacity = doc_capacity ? doc_capacity * 2 : 64;
        if (doc_capacity > MAX_DOCS) doc_capacity = MAX_DOCS;
        docs = (DocEntry*)realloc_safe(docs, doc_capacity * sizeof(DocEntry));
    }

    char* content = read_file_content(filepath);
    if (content) {
        strncpy(docs[doc_count].path, filepath, MAX_PATH - 1);
        docs[doc_count].path[MAX_PATH - 1] = '\0';
        docs[doc_count].content = content;
        doc_count++;
    }
}

static void scan_dir(const char* dirpath) {
    DIR* dir = opendir(dirpath);
    if (!dir) return;

    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;

        char fullpath[MAX_PATH];
        snprintf(fullpath, sizeof(fullpath), "%s/%s", dirpath, entry->d_name);

        if (entry->d_type == DT_DIR) {
            scan_dir(fullpath);
        } else if (entry->d_type == DT_REG && is_text_file(entry->d_name)) {
            add_doc(fullpath);
        }
    }

    closedir(dir);
}

int rg_init(const char* kb_path) {
    if (!kb_path || !kb_path[0]) {
        kb_path = "./kb";
    }
    kb_base_path = (char*)strdup_safe(kb_path);

    docs = NULL;
    doc_count = 0;
    doc_capacity = 0;

    scan_dir(kb_base_path);

    // Compute average doc length for BM25
    size_t total_len = 0;
    for (int i = 0; i < doc_count; i++)
        total_len += strlen(docs[i].content);
    avg_doc_len = doc_count > 0 ? (double)total_len / doc_count : 1.0;

    // Build IDF table
    for (int i = 0; i < doc_count; i++) {
        char* content_copy = strdup_safe(docs[i].content);
        char* token = strtok(content_copy, " \t\n\r.,;:-_()[]{}\"'");
        while (token) {
            if (strlen(token) >= 2) {
                int found = -1;
                for (int j = 0; j < idf_count; j++) {
                    if (strcmp(idf_table[j].token, token) == 0) {
                        found = j;
                        break;
                    }
                }
                if (found < 0 && idf_count < MAX_IDF_TOKENS) {
                    idf_table = (IdfEntry*)realloc_safe(idf_table, (idf_count + 1) * sizeof(IdfEntry));
                    idf_table[idf_count].token = strdup_safe(token);
                    idf_table[idf_count].df = 0;
                    idf_count++;
                }
            }
            token = strtok(NULL, " \t\n\r.,;:-_()[]{}\"'");
        }
        free(content_copy);
    }

    // Count actual DFs
    for (int j = 0; j < idf_count; j++) {
        int df = 0;
        for (int i = 0; i < doc_count; i++) {
            if (strcasestr(docs[i].content, idf_table[j].token))
                df++;
        }
        idf_table[j].df = df;
        float N = (float)doc_count;
        float d = (float)df;
        idf_table[j].idf = logf((N - d + 0.5f) / (d + 0.5f) + 1.0f);
    }

    fprintf(stderr, "RG: Built IDF table with %d terms over %d docs\n", idf_count, doc_count);

    fprintf(stderr, "RG: Initialized with path: %s, loaded %d docs\n", kb_base_path, doc_count);
    return 0;
}


static float bm25_idf(const char* token) {
    for (int i = 0; i < idf_count; i++) {
        if (strcmp(idf_table[i].token, token) == 0)
            return idf_table[i].idf;
    }
    float N = (float)doc_count;
    return logf((N + 0.5f) / 0.5f + 1.0f);
}

// BM25 scoring: Σ IDF(term) * tf * (k1+1) / (tf + k1*(1-b + b*dl/avgdl))
static float bm25_score(const char* content, const char* query, double avgdl) {
    if (!content || !query) return 0;
    size_t doc_len = strlen(content);
    if (doc_len == 0) return 0;

    float score = 0;
    char* query_copy = strdup_safe(query);
    char* token = strtok(query_copy, " \t\n\r.,;:-_()[]{}");

    while (token) {
        if (strlen(token) >= 2) {
            float idf = bm25_idf(token);
            int tf = 0;
            const char* p = content;
            size_t tlen = strlen(token);
            while ((p = strcasestr(p, token))) {
                tf++;
                p += tlen;
            }
            if (tf > 0) {
                float k1 = 1.5f, b = 0.75f;
                float dl = (float)doc_len;
                float numerator = (float)tf * (k1 + 1.0f);
                float denominator = (float)tf + k1 * (1.0f - b + b * dl / (float)avgdl);
                score += idf * numerator / denominator;
            }
        }
        token = strtok(NULL, " \t\n\r.,;:-_()[]{}");
    }

    free(query_copy);
    return score;
}

// Score docs type for qsort
typedef struct {
    int idx;
    int score;
} DocScore;

static int compare_scores(const void* a, const void* b) {
    const DocScore* sa = (const DocScore*)a;
    const DocScore* sb = (const DocScore*)b;
    return sb->score - sa->score; // Descending order
}

static const char* get_filename(const char* path) {
    const char* last_slash = strrchr(path, '/');
    return last_slash ? last_slash + 1 : path;
}

KBResult* rg_search_results(const char* query, int top_k, int* out_count) {
    if (!kb_base_path || !query || !query[0] || doc_count == 0) {
        if (out_count) *out_count = 0;
        return NULL;
    }

    if (top_k <= 0) top_k = 3;
    if (top_k > 10) top_k = 10;

    // Pre-filter: use ripgrep to find candidate files when available.
    // This avoids scanning every document with strcasestr.
    int* candidate_idx = NULL;
    int candidate_count = 0;

#ifdef RG_PATH
    {
        // Tokenize query and build safe -e patterns for rg -F (fixed-string) search
        char* query_copy = strdup_safe(query);
        char safe_tokens[4096] = {0};
        int st_off = 0;
        int safe_token_count = 0;

        char* token = strtok(query_copy, " \t\n\r.,;:-_()[]{}\"'");
        while (token) {
            if (strlen(token) >= 2 && is_safe_token(token)) {
                if (st_off + strlen(token) + 8 < (int)sizeof(safe_tokens)) {
                    st_off += snprintf(safe_tokens + st_off,
                                       sizeof(safe_tokens) - st_off,
                                       " -e %s", token);
                    safe_token_count++;
                }
            }
            token = strtok(NULL, " \t\n\r.,;:-_()[]{}\"'");
        }
        free(query_copy);

        if (safe_token_count > 0) {
            char cmd[PATH_MAX + 8192];
            snprintf(cmd, sizeof(cmd),
                RG_PATH " -l -F --ignore-case --no-heading%s -- %s 2>/dev/null",
                safe_tokens, kb_base_path);
            char* out = exec_shell_cmd(cmd, 65536);
            if (out && out[0]) {
                // Map rg output (file paths) to doc indices
                char* line = out;
                while (*line && candidate_count < doc_count) {
                    char* end = strchr(line, '\n');
                    if (end) *end = '\0';
                    if (line[0]) {
                        for (int i = 0; i < doc_count; i++) {
                            if (strcmp(docs[i].path, line) == 0) {
                                candidate_idx = (int*)realloc_safe(candidate_idx,
                                    (candidate_count + 1) * sizeof(int));
                                candidate_idx[candidate_count++] = i;
                                break;
                            }
                        }
                    }
                    if (!end) break;
                    line = end + 1;
                }
            }
            free(out);
        }
    }
#endif

    DocScore* scores = (DocScore*)malloc_safe(doc_count * sizeof(DocScore));
    int scored_count = 0;
    int max_score = 0;

    if (candidate_count > 0) {
        // Only score candidate files found by ripgrep
        for (int j = 0; j < candidate_count; j++) {
            int i = candidate_idx[j];
            float s = bm25_score(docs[i].content, query, avg_doc_len);
            scores[scored_count].idx = i;
            scores[scored_count].score = (int)(s * 100);
            if (scores[scored_count].score > max_score) max_score = scores[scored_count].score;
            scored_count++;
        }
    } else {
        // No ripgrep or no candidates found — score all docs (original path)
        for (int i = 0; i < doc_count; i++) {
            float s = bm25_score(docs[i].content, query, avg_doc_len);
            scores[scored_count].idx = i;
            scores[scored_count].score = (int)(s * 100);
            if (scores[scored_count].score > max_score) max_score = scores[scored_count].score;
            if (scores[scored_count].score > 0) scored_count++;
        }
    }

    free(candidate_idx);

    if (scored_count == 0) {
        free(scores);
        if (out_count) *out_count = 0;
        return NULL;
    }

    qsort(scores, scored_count, sizeof(DocScore), compare_scores);

    int result_count = scored_count < top_k ? scored_count : top_k;
    KBResult* results = (KBResult*)malloc_safe(result_count * sizeof(KBResult));

    for (int i = 0; i < result_count; i++) {
        DocEntry* doc = &docs[scores[i].idx];
        float norm_score = max_score > 0 ? (float)scores[i].score / (float)max_score : 0.0f;
        results[i].score = norm_score;
        results[i].source = strdup_safe(get_filename(doc->path));
        results[i].text = snippet_dup(doc->content, 2000);
    }

    free(scores);
    if (out_count) *out_count = result_count;
    return results;
}

void rg_free_results(KBResult* results, int count) {
    if (!results) return;
    for (int i = 0; i < count; i++) {
        free(results[i].text);
        free(results[i].source);
    }
    free(results);
}

// Legacy: return formatted string (wraps structured search)
char* rg_search(const char* query, int top_k) {
    int count = 0;
    KBResult* results = rg_search_results(query, top_k, &count);
    if (!results || count == 0) return NULL;

    char* buf = (char*)malloc_safe(65536);
    size_t offset = 0;

    for (int i = 0; i < count; i++) {
        offset += snprintf(buf + offset, 65536 - offset,
            "--- %s ---\n"
            "%s\n\n",
            results[i].source,
            results[i].text);
    }

    rg_free_results(results, count);
    return buf;
}

void rg_free(void) {
    for (int i = 0; i < doc_count; i++) {
        free(docs[i].content);
    }
    free(docs);
    free(kb_base_path);
    docs = NULL;
    kb_base_path = NULL;
    doc_count = 0;
    doc_capacity = 0;

    for (int i = 0; i < idf_count; i++)
        free(idf_table[i].token);
    free(idf_table);
    idf_table = NULL;
    idf_count = 0;
}
