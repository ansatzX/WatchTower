/**
 * @file vector_db.c
 * @brief Watchtower Vector Database
 *
 * Custom binary vector storage with cosine similarity search.
 * Features:
 * - Binary file format for fast loading
 * - Chunked document indexing with overlap
 * - Incremental index building (reuses unchanged files)
 * - Cosine similarity for relevance ranking
 * - Hybrid-ready structured search results
 */

#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <dirent.h>
#include <stdint.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

#define VECDB_MAGIC "VCDB"
#define VECDB_VERSION 2
#define META_MAGIC "VCMT"
#define META_VERSION 1

#define MAX_CHUNK_SIZE 1000     ///< Max characters per document chunk
#define CHUNK_OVERLAP 200       ///< Overlap between consecutive chunks
#define MAX_VEC_DOCS 4096       ///< Maximum chunks in index
#define MAX_PATH_LEN 1024       ///< Maximum file path length

typedef struct {
    char* text;
    char* source;
    float* vec;
} VecDoc;

static VecDoc* vec_docs = NULL;
static int vec_doc_count = 0;
static int vec_dim = 0;

static float cosine_similarity(const float* a, const float* b, int dim) {
    float dot = 0.0f, norm_a = 0.0f, norm_b = 0.0f;
    for (int i = 0; i < dim; i++) {
        dot += a[i] * b[i];
        norm_a += a[i] * a[i];
        norm_b += b[i] * b[i];
    }
    float denom = sqrtf(norm_a) * sqrtf(norm_b);
    return denom > 1e-8f ? dot / denom : 0.0f;
}

static int is_indexable_file(const char* name) { return is_text_file(name); }

static char* read_full_file(const char* path) { return read_file_content(path); }

// Read vecdb header, supporting v1 and v2 formats.
// Returns 0 on success, -1 on error. fp is left positioned after header.
static int read_vecdb_header(FILE* fp, uint32_t* version, uint32_t* dim, uint32_t* count) {
    char magic[4];
    if (fread(magic, 1, 4, fp) != 4 || memcmp(magic, VECDB_MAGIC, 4) != 0) {
        return -1;
    }

    uint32_t first_field;
    if (fread(&first_field, sizeof(uint32_t), 1, fp) != 1) return -1;

    if (first_field >= 1 && first_field <= 10) {
        *version = first_field;
        if (fread(dim, sizeof(uint32_t), 1, fp) != 1 ||
            fread(count, sizeof(uint32_t), 1, fp) != 1) return -1;
    } else {
        *version = 1;
        *dim = first_field;
        if (fread(count, sizeof(uint32_t), 1, fp) != 1) return -1;
    }
    return 0;
}

// Load vector DB from disk (supports v1 and v2 formats)
int vec_db_init(const char* kb_path) {
    if (!kb_path) kb_path = "./kb";

    char index_path[MAX_PATH_LEN];
    snprintf(index_path, sizeof(index_path), "%s/.vecdb", kb_path);

    FILE* fp = fopen(index_path, "rb");
    if (!fp) {
        fprintf(stderr, "Vector DB: No index at %s (using keyword search only)\n", index_path);
        return 0;
    }

    uint32_t version = 1, dim, count;
    if (read_vecdb_header(fp, &version, &dim, &count) != 0) {
        fprintf(stderr, "Vector DB: Invalid or corrupt header in %s\n", index_path);
        fclose(fp);
        return -1;
    }

    vec_dim = (int)dim;
    vec_docs = (VecDoc*)malloc_safe(count * sizeof(VecDoc));
    vec_doc_count = 0;

    for (uint32_t i = 0; i < count; i++) {
        uint32_t text_len;
        if (fread(&text_len, sizeof(uint32_t), 1, fp) != 1) break;

        char* text = (char*)malloc_safe(text_len + 1);
        if (fread(text, 1, text_len, fp) != text_len) { free(text); break; }
        text[text_len] = '\0';

        char* source = NULL;
        if (version >= 2) {
            uint32_t source_len;
            if (fread(&source_len, sizeof(uint32_t), 1, fp) != 1) {
                free(text); break;
            }
            source = (char*)malloc_safe(source_len + 1);
            if (fread(source, 1, source_len, fp) != source_len) {
                free(text); free(source); break;
            }
            source[source_len] = '\0';
        }

        float* vec = (float*)malloc_safe(dim * sizeof(float));
        if (fread(vec, sizeof(float), dim, fp) != dim) {
            free(text); free(source); free(vec); break;
        }

        if (vec_doc_count < MAX_VEC_DOCS) {
            vec_docs[vec_doc_count].text = text;
            vec_docs[vec_doc_count].source = source;
            vec_docs[vec_doc_count].vec = vec;
            vec_doc_count++;
        } else {
            free(text); free(source); free(vec);
        }
    }

    fclose(fp);
    fprintf(stderr, "Vector DB: Loaded %d documents (%d-dim vectors, format v%u)\n",
            vec_doc_count, vec_dim, version);
    return 0;
}

typedef struct {
    int idx;
    float score;
} VecScore;

static int compare_vec_scores(const void* a, const void* b) {
    float diff = ((const VecScore*)b)->score - ((const VecScore*)a)->score;
    return (diff > 0) ? 1 : (diff < 0) ? -1 : 0;
}

// New: return structured results for hybrid fusion
KBResult* vec_db_search_results(const char* query, int top_k, int* out_count, const char* filter) {
    if (vec_doc_count == 0 || vec_dim == 0 || !query || !query[0]) {
        if (out_count) *out_count = 0;
        return NULL;
    }

    if (top_k <= 0) top_k = 3;
    if (top_k > vec_doc_count) top_k = vec_doc_count;

    Vector* query_vec = embedding_create(query);
    if (!query_vec || query_vec->dim != vec_dim) {
        if (query_vec) vec_free(query_vec);
        if (out_count) *out_count = 0;
        return NULL;
    }

    VecScore* scores = (VecScore*)malloc_safe(vec_doc_count * sizeof(VecScore));
    float max_score = 0.0f;

    for (int i = 0; i < vec_doc_count; i++) {
        scores[i].idx = i;
        scores[i].score = cosine_similarity(query_vec->data, vec_docs[i].vec, vec_dim);
        if (scores[i].score > max_score) max_score = scores[i].score;
    }
    vec_free(query_vec);

    qsort(scores, vec_doc_count, sizeof(VecScore), compare_vec_scores);

    // Allocate results array for up to top_k filtered results
    int result_count = 0;
    KBResult* results = (KBResult*)malloc_safe(top_k * sizeof(KBResult));

    for (int i = 0; i < vec_doc_count && result_count < top_k; i++) {
        if (scores[i].score < 0.05f) break;

        VecDoc* doc = &vec_docs[scores[i].idx];

        // Filter by type tag in source string (format: "type:filename#section")
        if (filter && strcmp(filter, "all") != 0) {
            const char* src = doc->source ? doc->source : "";
            size_t filter_len = strlen(filter);
            if (strncmp(src, filter, filter_len) != 0 || src[filter_len] != ':')
                continue;
        }

        results[result_count].score = max_score > 0.0f ? scores[i].score / max_score : 0.0f;
        results[result_count].source = doc->source ? strdup_safe(doc->source) : strdup_safe("vector");
        results[result_count].text = snippet_dup(doc->text, 2000);
        result_count++;
    }

    free(scores);

    if (result_count == 0) {
        free(results);
        if (out_count) *out_count = 0;
        return NULL;
    }

    if (out_count) *out_count = result_count;
    return results;
}

void vec_db_free_results(KBResult* results, int count) {
    if (!results) return;
    for (int i = 0; i < count; i++) {
        free(results[i].text);
        free(results[i].source);
    }
    free(results);
}

// Legacy: return formatted string (wraps structured search)
char* vec_db_search(const char* query, int top_k) {
    int count = 0;
    KBResult* results = vec_db_search_results(query, top_k, &count, NULL);
    if (!results || count == 0) return NULL;

    char* buf = (char*)malloc_safe(65536);
    size_t offset = 0;

    for (int i = 0; i < count; i++) {
        offset += snprintf(buf + offset, 65536 - offset,
            "--- [%.2f] ---\n%s\n\n",
            results[i].score,
            results[i].text);
    }

    vec_db_free_results(results, count);
    return buf;
}

// Find a natural break point (paragraph or sentence boundary) near chunk end.
// Single-pass: scan backwards once, tracking best candidate by priority.
static size_t find_break_point(const char* text, size_t max_len, size_t remaining) {
    size_t best_space = max_len;
    size_t best_sentence = max_len;
    size_t best_para = max_len;
    size_t min_i = max_len / 2;

    for (size_t i = max_len; i > min_i; i--) {
        // Guard: don't read past available text
        if (i + 1 >= remaining) continue;
        if (best_para == max_len && text[i] == '\n' && text[i+1] == '\n') {
            best_para = i + 2;
            break;
        }
        if (best_sentence == max_len && text[i] == '.' &&
            (text[i+1] == ' ' || text[i+1] == '\n' || text[i+1] == '\0')) {
            best_sentence = i + 2;
        }
        if (best_space == max_len && text[i] == ' ') {
            best_space = i + 1;
        }
    }

    // Clamp to remaining so caller never overruns
    if (best_para != max_len && best_para <= remaining) return best_para;
    if (best_sentence != max_len && best_sentence <= remaining) return best_sentence;
    if (best_space != max_len && best_space <= remaining) return best_space;
    return max_len < remaining ? max_len : remaining;
}

// Write a single chunk to the index file
static void write_chunk(FILE* out, const char* text, const char* source) {
    uint32_t text_len = (uint32_t)strlen(text);
    uint32_t source_len = (uint32_t)strlen(source);

    fwrite(&text_len, sizeof(uint32_t), 1, out);
    fwrite(text, 1, text_len, out);
    fwrite(&source_len, sizeof(uint32_t), 1, out);
    fwrite(source, 1, source_len, out);
}

// ============ Incremental Index Support ============

typedef struct {
    char* path;
    uint64_t size;
    uint64_t mtime;
} FileMeta;

static FileMeta* meta_entries = NULL;
static int meta_count = 0;

static void load_meta(const char* meta_path) {
    FILE* fp = fopen(meta_path, "rb");
    if (!fp) return;

    char magic[4];
    uint32_t version, count;
    if (fread(magic, 1, 4, fp) != 4 || memcmp(magic, META_MAGIC, 4) != 0 ||
        fread(&version, sizeof(uint32_t), 1, fp) != 1 || version != META_VERSION ||
        fread(&count, sizeof(uint32_t), 1, fp) != 1) {
        fclose(fp);
        return;
    }

    meta_entries = (FileMeta*)malloc_safe(count * sizeof(FileMeta));
    meta_count = 0;

    for (uint32_t i = 0; i < count; i++) {
        uint32_t path_len;
        if (fread(&path_len, sizeof(uint32_t), 1, fp) != 1) break;

        FileMeta* m = &meta_entries[meta_count];
        m->path = (char*)malloc_safe(path_len + 1);
        if (fread(m->path, 1, path_len, fp) != path_len) { free(m->path); break; }
        m->path[path_len] = '\0';

        if (fread(&m->size, sizeof(uint64_t), 1, fp) != 1 ||
            fread(&m->mtime, sizeof(uint64_t), 1, fp) != 1) {
            free(m->path); break;
        }
        meta_count++;
    }

    fclose(fp);
}

static void free_meta(void) {
    for (int i = 0; i < meta_count; i++) {
        free(meta_entries[i].path);
    }
    free(meta_entries);
    meta_entries = NULL;
    meta_count = 0;
}

static int is_file_unchanged(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;

    for (int i = 0; i < meta_count; i++) {
        if (strcmp(meta_entries[i].path, path) == 0 &&
            meta_entries[i].size == (uint64_t)st.st_size &&
            meta_entries[i].mtime == (uint64_t)st.st_mtime) {
            return 1;
        }
    }
    return 0;
}

// Load old vecdb chunks grouped by source for incremental rebuild
typedef struct {
    char* text;
    char* source;
    float* vec;
} OldChunk;

typedef struct {
    char* source;
    OldChunk* chunks;
    int chunk_count;
    int chunk_capacity;
} SourceChunks;

static SourceChunks* old_sources = NULL;
static int old_source_count = 0;

static void load_old_vecdb(const char* index_path, int dim) {
    FILE* fp = fopen(index_path, "rb");
    if (!fp) return;

    uint32_t version, count, file_dim;
    if (read_vecdb_header(fp, &version, &file_dim, &count) != 0) {
        fclose(fp); return;
    }

    if ((int)file_dim != dim) { fclose(fp); return; }

    int capacity = 64;
    old_sources = (SourceChunks*)malloc_safe(capacity * sizeof(SourceChunks));
    old_source_count = 0;

    for (uint32_t i = 0; i < count; i++) {
        uint32_t text_len;
        if (fread(&text_len, sizeof(uint32_t), 1, fp) != 1) break;

        char* text = (char*)malloc_safe(text_len + 1);
        if (fread(text, 1, text_len, fp) != text_len) { free(text); break; }
        text[text_len] = '\0';

        char* source = NULL;
        if (version >= 2) {
            uint32_t source_len;
            if (fread(&source_len, sizeof(uint32_t), 1, fp) != 1) {
                free(text); break;
            }
            source = (char*)malloc_safe(source_len + 1);
            if (fread(source, 1, source_len, fp) != source_len) {
                free(text); free(source); break;
            }
            source[source_len] = '\0';
        } else {
            source = strdup_safe("unknown");
        }

        float* vec = (float*)malloc_safe(dim * sizeof(float));
        if (fread(vec, sizeof(float), dim, fp) != (size_t)dim) {
            free(text); free(source); free(vec); break;
        }

        // Find or create source entry
        SourceChunks* sc = NULL;
        for (int j = 0; j < old_source_count; j++) {
            if (strcmp(old_sources[j].source, source) == 0) {
                sc = &old_sources[j];
                break;
            }
        }
        if (!sc) {
            if (old_source_count >= capacity) {
                capacity *= 2;
                old_sources = (SourceChunks*)realloc_safe(old_sources, capacity * sizeof(SourceChunks));
            }
            sc = &old_sources[old_source_count++];
            sc->source = source;
            sc->chunks = NULL;
            sc->chunk_count = 0;
            sc->chunk_capacity = 0;
        } else {
            free(source);
        }

        if (sc->chunk_count >= sc->chunk_capacity) {
            sc->chunk_capacity = sc->chunk_capacity ? sc->chunk_capacity * 2 : 8;
            sc->chunks = (OldChunk*)realloc_safe(sc->chunks, sc->chunk_capacity * sizeof(OldChunk));
        }
        sc->chunks[sc->chunk_count].text = text;
        sc->chunks[sc->chunk_count].source = strdup_safe(sc->source);
        sc->chunks[sc->chunk_count].vec = vec;
        sc->chunk_count++;
    }

    fclose(fp);
}

static void free_old_sources(void) {
    for (int i = 0; i < old_source_count; i++) {
        for (int j = 0; j < old_sources[i].chunk_count; j++) {
            free(old_sources[i].chunks[j].text);
            free(old_sources[i].chunks[j].source);
            free(old_sources[i].chunks[j].vec);
        }
        free(old_sources[i].chunks);
        free(old_sources[i].source);
    }
    free(old_sources);
    old_sources = NULL;
    old_source_count = 0;
}

static int copy_source_chunks(FILE* out, const char* source, int dim) {
    for (int i = 0; i < old_source_count; i++) {
        if (strcmp(old_sources[i].source, source) == 0) {
            for (int j = 0; j < old_sources[i].chunk_count; j++) {
                write_chunk(out, old_sources[i].chunks[j].text,
                           old_sources[i].chunks[j].source);
                fwrite(old_sources[i].chunks[j].vec, sizeof(float), dim, out);
            }
            return old_sources[i].chunk_count;
        }
    }
    return 0;
}

static int write_meta(const char* meta_path, FileMeta* entries, int count) {
    FILE* fp = fopen(meta_path, "wb");
    if (!fp) return -1;

    fwrite(META_MAGIC, 1, 4, fp);
    uint32_t version = META_VERSION;
    fwrite(&version, sizeof(uint32_t), 1, fp);
    uint32_t count32 = (uint32_t)count;
    fwrite(&count32, sizeof(uint32_t), 1, fp);

    for (int i = 0; i < count; i++) {
        uint32_t path_len = (uint32_t)strlen(entries[i].path);
        fwrite(&path_len, sizeof(uint32_t), 1, fp);
        fwrite(entries[i].path, 1, path_len, fp);
        fwrite(&entries[i].size, sizeof(uint64_t), 1, fp);
        fwrite(&entries[i].mtime, sizeof(uint64_t), 1, fp);
    }

    fclose(fp);
    return 0;
}

// ============ Index Building ============

// Detect chunk type from filename for metadata prefix
static const char* detect_chunk_type(const char* filename) {
    if (strstr(filename, "FAQ.md") || strstr(filename, "FAQ"))
        return "faq";
    if (strstr(filename, "rules") || strstr(filename, "Rules"))
        return "rules";
    return "docs";
}

// Write a chunk with embedded vector data in one call (v2 format)
static void write_chunk_bytes(FILE* out, const char* text, const char* source,
                               int dim, const float* vec_data) {
    uint32_t text_len = (uint32_t)strlen(text);
    uint32_t source_len = (uint32_t)strlen(source);
    fwrite(&text_len, sizeof(uint32_t), 1, out);
    fwrite(text, 1, text_len, out);
    fwrite(&source_len, sizeof(uint32_t), 1, out);
    fwrite(source, 1, source_len, out);
    fwrite(vec_data, sizeof(float), dim, out);
}

static int index_file(const char* filepath, const char* filename, FILE* out, int dim, int* count,
                      int* consecutive_failures) {
    char* content = read_full_file(filepath);
    if (!content) return 0;

    const char* chunk_type = detect_chunk_type(filename);
    size_t total_len = strlen(content);
    int file_chunks = 0;

    if (strcmp(chunk_type, "faq") == 0) {
        // FAQ: split on "\n## Q" section boundaries
        char* pos = content;
        while (*pos && file_chunks < MAX_VEC_DOCS) {
            char* next_q = strstr(pos + 1, "\n## Q");
            size_t chunk_len;
            if (next_q) {
                chunk_len = next_q - pos;
            } else {
                chunk_len = total_len - (pos - content);
            }

            if (chunk_len > 10) {
                char* chunk = (char*)malloc_safe(chunk_len + 1);
                memcpy(chunk, pos, chunk_len);
                chunk[chunk_len] = '\0';
                while (chunk_len > 0 && (chunk[chunk_len-1] == '\n' || chunk[chunk_len-1] == ' '))
                    chunk[--chunk_len] = '\0';

                if (chunk_len > 10) {
                    char qid[16] = "";
                    const char* h = strstr(pos, "## Q");
                    if (h) sscanf(h, "## Q%15[0-9]", qid);

                    char source[PATH_MAX + 64];
                    snprintf(source, sizeof(source), "%s:%s#Q%s", chunk_type, filename, qid[0] ? qid : "?");

                    Vector* vec = embedding_create(chunk);
                    if (vec && vec->dim == dim) {
                        write_chunk_bytes(out, chunk, source, dim, vec->data);
                        (*count)++;
                        file_chunks++;
                        *consecutive_failures = 0;
                    } else {
                        (*consecutive_failures)++;
                        if (*consecutive_failures >= 5 || !keep_running) { free(chunk); free(content); return file_chunks; }
                    }
                    vec_free(vec);
                }
                free(chunk);
            }

            if (next_q) pos = next_q;
            else break;
        }
    } else {
        // Original paragraph/sentence-break chunking for docs and rules
        char* chunk_start = content;

        while (*chunk_start && file_chunks < MAX_VEC_DOCS) {
            size_t remaining = total_len - (chunk_start - content);
            if (remaining == 0) break;

            size_t chunk_len = remaining < (size_t)MAX_CHUNK_SIZE ? remaining : (size_t)MAX_CHUNK_SIZE;

            // Find natural break point
            if (chunk_len == (size_t)MAX_CHUNK_SIZE && remaining > (size_t)MAX_CHUNK_SIZE) {
                chunk_len = find_break_point(chunk_start, MAX_CHUNK_SIZE, remaining);
            }

            char* chunk = (char*)malloc_safe(chunk_len + 1);
            memcpy(chunk, chunk_start, chunk_len);
            chunk[chunk_len] = '\0';

            // Trim trailing whitespace
            while (chunk_len > 0 && (chunk[chunk_len-1] == '\n' || chunk[chunk_len-1] == ' ' || chunk[chunk_len-1] == '\t')) {
                chunk[--chunk_len] = '\0';
            }

            if (chunk_len > 10) { // Only index meaningful chunks
                char source[PATH_MAX + 64];
                snprintf(source, sizeof(source), "%s:%s#%d", chunk_type, filename, file_chunks);

                Vector* vec = embedding_create(chunk);
                if (vec && vec->dim == dim) {
                    write_chunk_bytes(out, chunk, source, dim, vec->data);
                    (*count)++;
                    file_chunks++;
                    *consecutive_failures = 0;
                } else {
                    (*consecutive_failures)++;
                    if (*consecutive_failures >= 5 || !keep_running) {
                        free(chunk); free(content); return file_chunks;
                    }
                }
                if (vec) vec_free(vec);
            }

            free(chunk);

            // Advance with overlap
            if (remaining <= (size_t)MAX_CHUNK_SIZE) break;

            size_t advance = chunk_len;
            if (advance > (size_t)CHUNK_OVERLAP) {
                advance -= CHUNK_OVERLAP;
            }
            chunk_start += advance;

            // Skip leading whitespace/newlines
            while (*chunk_start == '\n' || *chunk_start == ' ' || *chunk_start == '\t') {
                chunk_start++;
            }
        }
    }

    free(content);
    return file_chunks;
}

static void index_dir_incremental(const char* dirpath, FILE* out, int dim, int* count,
                                   FileMeta** new_meta, int* new_meta_count, int* new_meta_cap,
                                   int* consecutive_failures) {
    if (!keep_running) return;
    DIR* dir = opendir(dirpath);
    if (!dir) return;

    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (!keep_running) { closedir(dir); return; }
        if (*consecutive_failures >= 5) { closedir(dir); return; }
        if (entry->d_name[0] == '.') continue;

        char fullpath[MAX_PATH_LEN];
        snprintf(fullpath, sizeof(fullpath), "%s/%s", dirpath, entry->d_name);

        if (entry->d_type == DT_DIR) {
            index_dir_incremental(fullpath, out, dim, count, new_meta, new_meta_count,
                                  new_meta_cap, consecutive_failures);
        } else if (entry->d_type == DT_REG && is_indexable_file(entry->d_name)) {
            struct stat st;
            if (stat(fullpath, &st) != 0) continue;

            // Add to new meta
            if (*new_meta_count >= *new_meta_cap) {
                *new_meta_cap = *new_meta_cap ? *new_meta_cap * 2 : 64;
                *new_meta = (FileMeta*)realloc_safe(*new_meta, *new_meta_cap * sizeof(FileMeta));
            }
            (*new_meta)[*new_meta_count].path = strdup_safe(fullpath);
            (*new_meta)[*new_meta_count].size = (uint64_t)st.st_size;
            (*new_meta)[*new_meta_count].mtime = (uint64_t)st.st_mtime;
            (*new_meta_count)++;

            if (is_file_unchanged(fullpath)) {
                // Copy old chunks
                fprintf(stderr, "[Index] Reusing chunks for %s\n", entry->d_name);
                int copied = copy_source_chunks(out, entry->d_name, dim);
                if (copied == 0) {
                    // Old index didn't have chunks for this file, re-index
                    fprintf(stderr, "[Index] No old chunks for %s, re-indexing...\n", entry->d_name);
                    int fc = index_file(fullpath, entry->d_name, out, dim, count,
                                        consecutive_failures);
                    fprintf(stderr, "[Index]   -> %d chunks\n", fc);
                }
            } else {
                // Re-index
                fprintf(stderr, "[Index] Processing %s...\n", entry->d_name);
                int fc = index_file(fullpath, entry->d_name, out, dim, count,
                                    consecutive_failures);
                fprintf(stderr, "[Index]   -> %d chunks\n", fc);
            }
        }
    }
    closedir(dir);
}

int vec_db_build_index(const char* kb_path) {
    if (!kb_path) {
        fprintf(stderr, "Vector DB: No KB path provided\n");
        return -1;
    }

    Vector* test = embedding_create("test");
    if (!test) {
        fprintf(stderr, "Vector DB: Cannot create embeddings (check API key)\n");
        return -1;
    }
    int dim = test->dim;
    vec_free(test);

    char index_path[MAX_PATH_LEN];
    snprintf(index_path, sizeof(index_path), "%s/.vecdb", kb_path);

    char meta_path[MAX_PATH_LEN];
    snprintf(meta_path, sizeof(meta_path), "%s/.vecdb.meta", kb_path);

    char tmp_path[MAX_PATH_LEN];
    snprintf(tmp_path, sizeof(tmp_path), "%s/.vecdb.tmp", kb_path);

    // Load old meta and old vecdb for incremental building
    load_meta(meta_path);
    load_old_vecdb(index_path, dim);

    FILE* out = fopen(tmp_path, "wb");
    if (!out) {
        fprintf(stderr, "Vector DB: Cannot create %s\n", tmp_path);
        free_meta();
        free_old_sources();
        return -1;
    }

    fwrite(VECDB_MAGIC, 1, 4, out);
    uint32_t version = VECDB_VERSION;
    uint32_t dim32 = (uint32_t)dim;
    uint32_t count32 = 0;
    fwrite(&version, sizeof(uint32_t), 1, out);
    fwrite(&dim32, sizeof(uint32_t), 1, out);
    fwrite(&count32, sizeof(uint32_t), 1, out);

    int count = 0;
    FileMeta* new_meta = NULL;
    int new_meta_count = 0;
    int new_meta_cap = 0;
    int consecutive_failures = 0;

    index_dir_incremental(kb_path, out, dim, &count, &new_meta, &new_meta_count, &new_meta_cap,
                          &consecutive_failures);

    if (!keep_running) {
        fprintf(stderr, "Vector DB: Build interrupted.\n");
        fclose(out);
        unlink(tmp_path);
        for (int i = 0; i < new_meta_count; i++) free(new_meta[i].path);
        free(new_meta);
        free_meta();
        free_old_sources();
        return -1;
    }

    fseek(out, 12, SEEK_SET); // Skip magic + version, seek to count
    count32 = (uint32_t)count;
    fwrite(&count32, sizeof(uint32_t), 1, out);
    fclose(out);

    rename(tmp_path, index_path);

    // Write new meta
    size_t meta_tmp_len = strlen(meta_path) + 5;
    char* meta_tmp = malloc_safe(meta_tmp_len);
    snprintf(meta_tmp, meta_tmp_len, "%s.tmp", meta_path);
    write_meta(meta_tmp, new_meta, new_meta_count);
    rename(meta_tmp, meta_path);
    free(meta_tmp);

    // Cleanup
    for (int i = 0; i < new_meta_count; i++) {
        free(new_meta[i].path);
    }
    free(new_meta);
    free_meta();
    free_old_sources();

    fprintf(stderr, "Vector DB: Built index with %d chunks at %s\n", count, index_path);
    return 0;
}

void vec_db_free(void) {
    for (int i = 0; i < vec_doc_count; i++) {
        free(vec_docs[i].text);
        free(vec_docs[i].source);
        free(vec_docs[i].vec);
    }
    free(vec_docs);
    vec_docs = NULL;
    vec_doc_count = 0;
    vec_dim = 0;
}
