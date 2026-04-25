/**
 * @file query_expand.c
 * @brief Query keyword extraction for enhanced retrieval
 *
 * Extracts meaningful keywords from user queries using lightweight
 * tokenization. Supports both English (space-delimited) and
 * Chinese (character-based) text.
 */

#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

// Simple stopwords list (English + common Chinese particles)
static const char* stopwords[] = {
    "the", "a", "an", "is", "are", "was", "were", "be", "been",
    "being", "have", "has", "had", "do", "does", "did", "will",
    "would", "could", "should", "may", "might", "must", "shall",
    "can", "need", "dare", "ought", "used", "to", "of", "in",
    "for", "on", "with", "at", "by", "from", "as", "into",
    "through", "during", "before", "after", "above", "below",
    "between", "under", "again", "further", "then", "once",
    "here", "there", "when", "where", "why", "how", "all",
    "any", "both", "each", "few", "more", "most", "other",
    "some", "such", "no", "nor", "not", "only", "own", "same",
    "so", "than", "too", "very", "just", "and", "but", "if",
    "or", "because", "until", "while", "about", "against",
    "这", "那", "的", "了", "在", "是", "我", "有", "和",
    "就", "不", "人", "都", "一", "一个", "上", "也", "很",
    "到", "说", "要", "去", "你", "会", "着", "没有", "看",
    "好", "自己", "这", "怎么", "什么", "吗", "吧", "呢",
    "啊", "哦", "嗯", "还", "可以", "需要", "使用", "如何",
    NULL
};

static int is_stopword(const char* token) {
    for (int i = 0; stopwords[i]; i++) {
        if (strcmp(token, stopwords[i]) == 0) return 1;
    }
    return 0;
}

// Check if a byte is the start of a UTF-8 multi-byte sequence
static int is_utf8_start(unsigned char c) {
    return (c & 0xC0) != 0x80;
}

// Get the length of a UTF-8 character in bytes
static int utf8_char_len(unsigned char c) {
    if ((c & 0x80) == 0) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

// Check if a UTF-8 character is a Chinese character (CJK Unified Ideographs)
static int is_chinese_char(const char* p) {
    unsigned char c = (unsigned char)p[0];
    // CJK Unified Ideographs: U+4E00 - U+9FFF
    if (c >= 0xE4) {
        if (c == 0xE4 && (unsigned char)p[1] >= 0xB8) return 1;
        if (c > 0xE4 && c < 0xE9) return 1;
        if (c == 0xE9 && (unsigned char)p[1] <= 0xBF) return 1;
    }
    return 0;
}

// Check if a character is a delimiter
static int is_delimiter(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
           c == ',' || c == '.' || c == ';' || c == ':' ||
           c == '!' || c == '?' || c == '(' || c == ')' ||
           c == '[' || c == ']' || c == '{' || c == '}' ||
           c == '"' || c == '\'' || c == '`' || c == '|' ||
           c == '&' || c == '*' || c == '+' || c == '-' ||
           c == '/' || c == '\\' || c == '<' || c == '>' ||
           c == '=' || c == '@' || c == '#' || c == '$' ||
           c == '%' || c == '^' || c == '~';
}

QueryTokens* query_extract_keywords(const char* query) {
    if (!query || !query[0]) return NULL;

    QueryTokens* qt = (QueryTokens*)malloc_safe(sizeof(QueryTokens));
    qt->tokens = NULL;
    qt->count = 0;

    int capacity = 16;
    qt->tokens = (char**)malloc_safe(capacity * sizeof(char*));

    const char* p = query;
    while (*p) {
        // Skip delimiters
        while (*p && is_delimiter(*p)) p++;
        if (!*p) break;

        // Check if this is a Chinese character
        if (is_chinese_char(p)) {
            // Extract a sequence of Chinese characters as one token
            int len = 0;
            const char* start = p;
            while (*p && is_chinese_char(p)) {
                int clen = utf8_char_len((unsigned char)*p);
                p += clen;
                len += clen;
            }
            if (len >= 3) { // At least one Chinese character (3 bytes in UTF-8)
                char* token = (char*)malloc_safe(len + 1);
                memcpy(token, start, len);
                token[len] = '\0';
                if (!is_stopword(token)) {
                    if (qt->count >= capacity) {
                        capacity *= 2;
                        qt->tokens = (char**)realloc_safe(qt->tokens, capacity * sizeof(char*));
                    }
                    qt->tokens[qt->count++] = token;
                } else {
                    free(token);
                }
            }
        } else {
            // English or other ASCII token
            const char* start = p;
            while (*p && !is_delimiter(*p) && !is_chinese_char(p)) p++;
            int len = p - start;
            if (len >= 2) {
                char* token = (char*)malloc_safe(len + 1);
                memcpy(token, start, len);
                token[len] = '\0';

                // Convert to lowercase for comparison
                for (int i = 0; token[i]; i++) {
                    token[i] = tolower((unsigned char)token[i]);
                }

                if (!is_stopword(token)) {
                    if (qt->count >= capacity) {
                        capacity *= 2;
                        qt->tokens = (char**)realloc_safe(qt->tokens, capacity * sizeof(char*));
                    }
                    qt->tokens[qt->count++] = token;
                } else {
                    free(token);
                }
            }
        }
    }

    if (qt->count == 0) {
        free(qt->tokens);
        free(qt);
        return NULL;
    }

    return qt;
}

void query_tokens_free(QueryTokens* qt) {
    if (!qt) return;
    for (int i = 0; i < qt->count; i++) {
        free(qt->tokens[i]);
    }
    free(qt->tokens);
    free(qt);
}
