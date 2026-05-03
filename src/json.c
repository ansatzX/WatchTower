/**
 * @file json.c
 * @brief Watchtower JSON Handling with Enhanced Repair
 *
 * Fully inspired by json_repair library design:
 * - Context stack with enter/reset pattern (not single state)
 * - Recursive descent parser (parse_object, parse_array, parse_string, parse_number)
 * - Number parsing with heuristics (commas, underscores, detection)
 * - Missing object detection (string followed by colon)
 * - Proper bracket/quote handling with context awareness
 */

#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <cJSON.h>

#define MAX_JSON_SIZE 262144
#define MAX_STACK_DEPTH 128
#define MAX_REPAIR_LOG 256

// ============================================================================
// Context Values Enum
// ============================================================================
typedef enum {
    CTX_NONE,
    CTX_OBJECT_KEY,
    CTX_OBJECT_VALUE,
    CTX_ARRAY
} ContextValue;

// ============================================================================
// JsonContext - Stack-based Context Management
// ============================================================================
typedef struct {
    ContextValue stack[MAX_STACK_DEPTH];
    int depth;
    ContextValue current;
} JsonContext;

static void json_context_init(JsonContext* ctx) {
    memset(ctx, 0, sizeof(JsonContext));
    ctx->current = CTX_NONE;
}

static void json_context_enter(JsonContext* ctx, ContextValue value) {
    if (ctx->depth < MAX_STACK_DEPTH) {
        ctx->stack[ctx->depth++] = value;
        ctx->current = value;
    }
}

static void json_context_reset(JsonContext* ctx) {
    if (ctx->depth > 0) {
        ctx->depth--;
        ctx->current = (ctx->depth > 0) ? ctx->stack[ctx->depth - 1] : CTX_NONE;
    }
}

// ============================================================================
// Parser State Structure
// ============================================================================
typedef struct {
    const char* input;
    size_t len;
    size_t index;
    JsonContext context;
    int in_string;
    char string_delimiter;
    int escape_next;
    char* output;
    size_t out_pos;
} JSONParser;

// ============================================================================
// Forward Declarations
// ============================================================================
static void parser_init(JSONParser* p, const char* input, char* output);
static void skip_whitespace_and_comments(JSONParser* p);
static char get_char_at(JSONParser* p, int offset);
static char current_char(JSONParser* p);
static int has_more(JSONParser* p);
static void append_char(JSONParser* p, char c);
static void append_str(JSONParser* p, const char* s);
static int parse_string(JSONParser* p);
static int parse_number(JSONParser* p);
static int parse_object(JSONParser* p);
static int parse_array(JSONParser* p);
static int parse_json(JSONParser* p);
static int parse_boolean_or_null(JSONParser* p);

// ============================================================================
// Helper Functions
// ============================================================================
static void parser_init(JSONParser* p, const char* input, char* output) {
    memset(p, 0, sizeof(JSONParser));
    p->input = input;
    p->len = strlen(input);
    p->index = 0;
    json_context_init(&p->context);
    p->output = output;
    p->out_pos = 0;
    output[0] = '\0';
}

static char get_char_at(JSONParser* p, int offset) {
    if (offset < 0 && (size_t)(-offset) > p->index) return '\0';
    size_t pos = p->index + offset;
    if (pos < p->len) {
        return p->input[pos];
    }
    return '\0';
}

static char current_char(JSONParser* p) {
    return get_char_at(p, 0);
}

static int has_more(JSONParser* p) {
    return p->index < p->len;
}

static void append_char(JSONParser* p, char c) {
    if (p->out_pos < MAX_JSON_SIZE - 2) {
        p->output[p->out_pos++] = c;
        p->output[p->out_pos] = '\0';
    }
}

static void append_str(JSONParser* p, const char* s) {
    while (*s && p->out_pos < MAX_JSON_SIZE - 2) {
        p->output[p->out_pos++] = *s++;
    }
    p->output[p->out_pos] = '\0';
}

static int is_string_delimiter(char c) {
    return c == '"' || c == '\'';
}

static int is_opening_bracket(char c) {
    return c == '{' || c == '[';
}

static void skip_whitespace_and_comments(JSONParser* p) {
    while (has_more(p)) {
        char c = current_char(p);

        // Skip whitespace
        if (isspace(c)) {
            p->index++;
            continue;
        }

        // Skip // comments
        if (p->index + 1 < p->len && c == '/' && get_char_at(p, 1) == '/') {
            while (has_more(p) && current_char(p) != '\n') {
                p->index++;
            }
            continue;
        }

        // Skip /* comments */
        if (p->index + 1 < p->len && c == '/' && get_char_at(p, 1) == '*') {
            p->index += 2;
            while (p->index + 1 < p->len) {
                if (current_char(p) == '*' && get_char_at(p, 1) == '/') {
                    p->index += 2;
                    break;
                }
                p->index++;
            }
            continue;
        }

        // Skip # comments
        if (c == '#') {
            while (has_more(p) && current_char(p) != '\n') {
                p->index++;
            }
            continue;
        }

        break;
    }
}

// ============================================================================
// Parse String
// ============================================================================
static int parse_string(JSONParser* p) {
    char start_delim = current_char(p);
    if (!is_string_delimiter(start_delim)) {
        return 0;
    }

    // Normalize to double quotes
    append_char(p, '"');
    p->index++;

    while (has_more(p)) {
        char c = current_char(p);

        if (p->escape_next) {
            append_char(p, '\\');
            append_char(p, c);
            p->escape_next = 0;
            p->index++;
            continue;
        }

        if (c == '\\') {
            p->escape_next = 1;
            append_char(p, c);
            p->index++;
            continue;
        }

        // Check for closing quote (heuristic: same as start or colon/bracket/comma after)
        if (is_string_delimiter(c)) {
            // Look ahead to see if this makes sense as closing quote
            size_t lookahead = p->index + 1;
            while (lookahead < p->len && isspace(p->input[lookahead])) lookahead++;

            if (lookahead < p->len) {
                char after = p->input[lookahead];
                if (after == ':' || after == ',' || after == '}' || after == ']') {
                    // This is likely the closing quote
                    append_char(p, '"');
                    p->index++;
                    return 1;
                }
            }

            // If it's the same delimiter, close it
            if (c == start_delim) {
                append_char(p, '"');
                p->index++;
                return 1;
            }
        }

        append_char(p, c);
        p->index++;
    }

    append_char(p, '"');
    return 1;
}

// ============================================================================
// Parse Number
// ============================================================================
static int parse_number(JSONParser* p) {
    char c = current_char(p);
    if (!isdigit(c) && c != '-') {
        return 0;
    }

    size_t start = p->index;
    int has_comma = 0;

    while (has_more(p)) {
        c = current_char(p);
        if (isdigit(c) || c == '.' || c == 'e' || c == 'E' || c == '-' || c == '+') {
            append_char(p, c);
            p->index++;
        } else if (c == ',') {
            // Comma as thousand separator - skip it
            has_comma = 1;
            p->index++;
        } else if (c == '_') {
            // Underscore as separator - skip it
            p->index++;
        } else {
            break;
        }
    }

    // If ends with invalid char, backtrack
    if (p->out_pos > start) {
        char last = p->output[p->out_pos - 1];
        if (last == '-' || last == 'e' || last == 'E' || last == '+' || last == '.') {
            p->out_pos--;
            p->output[p->out_pos] = '\0';
            p->index--;
        }
    }

    // If we have commas but it looks like a number, keep as string
    // (handles currency like "1,234.56")
    if (has_comma) {
        // Check if this is actually a string instead
        if (p->index < p->len && isalpha(current_char(p))) {
            // Oops, this was a string - rollback and parse as string
            p->out_pos = start;
            p->output[p->out_pos] = '\0';
            p->index = start;
            return parse_string(p);
        }
    }

    return 1;
}

// ============================================================================
// Parse Boolean or Null
// ============================================================================
static int parse_boolean_or_null(JSONParser* p) {
    char c = current_char(p);

    if (c == 't') {
        if (p->index + 3 < p->len &&
            p->input[p->index + 1] == 'r' &&
            p->input[p->index + 2] == 'u' &&
            p->input[p->index + 3] == 'e') {
            append_str(p, "true");
            p->index += 4;
            return 1;
        }
    } else if (c == 'f') {
        if (p->index + 4 < p->len &&
            p->input[p->index + 1] == 'a' &&
            p->input[p->index + 2] == 'l' &&
            p->input[p->index + 3] == 's' &&
            p->input[p->index + 4] == 'e') {
            append_str(p, "false");
            p->index += 5;
            return 1;
        }
    } else if (c == 'n') {
        if (p->index + 3 < p->len &&
            p->input[p->index + 1] == 'u' &&
            p->input[p->index + 2] == 'l' &&
            p->input[p->index + 3] == 'l') {
            append_str(p, "null");
            p->index += 4;
            return 1;
        }
    }

    return 0;
}

// ============================================================================
// Parse Object
// ============================================================================
static int parse_object(JSONParser* p) {
    if (current_char(p) != '{') {
        return 0;
    }

    append_char(p, '{');
    p->index++;
    json_context_enter(&p->context, CTX_OBJECT_KEY);

    int first = 1;

    while (has_more(p)) {
        skip_whitespace_and_comments(p);
        if (!has_more(p)) break;

        char c = current_char(p);

        // End of object
        if (c == '}') {
            append_char(p, '}');
            p->index++;
            json_context_reset(&p->context);
            return 1;
        }

        // Handle comma
        if (c == ',') {
            append_char(p, c);
            p->index++;
            first = 0;
            continue;
        }

        if (!first) {
            append_char(p, ',');
        }
        first = 0;

        // Parse key
        skip_whitespace_and_comments(p);
        if (!has_more(p)) break;

        c = current_char(p);

        // Check for missing object start: string followed by colon
        // If we see a quote and then colon, this is likely a key
        if (is_string_delimiter(c)) {
            // Look ahead for colon
            size_t lookahead = p->index + 1;
            int in_lookahead_string = 0;
            char lookahead_delim = 0;

            while (lookahead < p->len) {
                char lc = p->input[lookahead];
                if (in_lookahead_string) {
                    if (lc == lookahead_delim) {
                        in_lookahead_string = 0;
                    } else if (lc == '\\') {
                        lookahead++;
                    }
                } else {
                    if (is_string_delimiter(lc)) {
                        in_lookahead_string = 1;
                        lookahead_delim = lc;
                    } else if (lc == ':') {
                        // Found colon - this is an object key
                        break;
                    }
                }
                lookahead++;
            }

            if (lookahead < p->len && p->input[lookahead] == ':') {
                // This is definitely an object key
                json_context_enter(&p->context, CTX_OBJECT_KEY);
                parse_string(p);

                skip_whitespace_and_comments(p);
                if (has_more(p) && current_char(p) == ':') {
                    append_char(p, ':');
                    p->index++;
                    json_context_reset(&p->context);
                    json_context_enter(&p->context, CTX_OBJECT_VALUE);
                    parse_json(p);
                    json_context_reset(&p->context);
                    continue;
                }
            }
        }

        // Unquoted key or quoted key
        if (is_string_delimiter(c)) {
            parse_string(p);
        } else if (isalpha(c) || c == '_') {
            // Unquoted key - add quotes
            append_char(p, '"');
            while (has_more(p)) {
                c = current_char(p);
                if (isalnum(c) || c == '_') {
                    append_char(p, c);
                    p->index++;
                } else {
                    break;
                }
            }
            append_char(p, '"');
        } else {
            // Unexpected - skip
            p->index++;
            continue;
        }

        // Expect colon
        skip_whitespace_and_comments(p);
        if (has_more(p) && current_char(p) == ':') {
            append_char(p, ':');
            p->index++;
        }

        // Parse value
        json_context_enter(&p->context, CTX_OBJECT_VALUE);
        parse_json(p);
        json_context_reset(&p->context);
    }

    // Close unclosed object
    append_char(p, '}');
    json_context_reset(&p->context);
    return 1;
}

// ============================================================================
// Parse Array
// ============================================================================
static int parse_array(JSONParser* p) {
    if (current_char(p) != '[') {
        return 0;
    }

    append_char(p, '[');
    p->index++;
    json_context_enter(&p->context, CTX_ARRAY);

    int first = 1;

    while (has_more(p)) {
        skip_whitespace_and_comments(p);
        if (!has_more(p)) break;

        char c = current_char(p);

        // End of array
        if (c == ']') {
            append_char(p, ']');
            p->index++;
            json_context_reset(&p->context);
            return 1;
        }

        // Handle comma
        if (c == ',') {
            append_char(p, c);
            p->index++;
            first = 0;
            continue;
        }

        if (!first) {
            append_char(p, ',');
        }
        first = 0;

        // Check for string that might be object start
        if (is_string_delimiter(c)) {
            size_t lookahead = p->index + 1;
            int in_lookahead_string = 0;
            char lookahead_delim = 0;

            while (lookahead < p->len) {
                char lc = p->input[lookahead];
                if (in_lookahead_string) {
                    if (lc == lookahead_delim) {
                        in_lookahead_string = 0;
                    } else if (lc == '\\') {
                        lookahead++;
                    }
                } else {
                    if (is_string_delimiter(lc)) {
                        in_lookahead_string = 1;
                        lookahead_delim = lc;
                    } else if (lc == ':') {
                        // Found colon - this is likely an object
                        parse_object(p);
                        goto next_item;
                    }
                }
                lookahead++;
            }
        }

        // Parse value
        parse_json(p);

    next_item:;
    }

    // Close unclosed array
    append_char(p, ']');
    json_context_reset(&p->context);
    return 1;
}

// ============================================================================
// Parse JSON (main dispatcher)
// ============================================================================
static int parse_json(JSONParser* p) {
    skip_whitespace_and_comments(p);
    if (!has_more(p)) return 0;

    char c = current_char(p);

    if (c == '{') {
        return parse_object(p);
    } else if (c == '[') {
        return parse_array(p);
    } else if (is_string_delimiter(c)) {
        return parse_string(p);
    } else if (isdigit(c) || c == '-') {
        return parse_number(p);
    } else if (c == 't' || c == 'f' || c == 'n') {
        return parse_boolean_or_null(p);
    }

    // Unknown character - skip
    p->index++;
    return 0;
}

// ============================================================================
// Top-Level Repair Function
// ============================================================================
char* json_repair(const char* broken_json) {
    if (!broken_json || !broken_json[0]) {
        return strdup_safe("{}");
    }

    char* repaired = malloc_safe(MAX_JSON_SIZE);
    JSONParser parser;
    parser_init(&parser, broken_json, repaired);

    skip_whitespace_and_comments(&parser);

    // If no JSON-like start found, wrap in object
    if (has_more(&parser)) {
        char c = current_char(&parser);
        if (!is_opening_bracket(c) && !is_string_delimiter(c) &&
            !isdigit(c) && c != '-' && c != 't' && c != 'f' && c != 'n') {
            // Wrap in object
            append_str(&parser, "{\"value\":");
            parse_json(&parser);
            append_str(&parser, "}");
        } else {
            // Parse normally
            parse_json(&parser);

            // If we have more content, check for multiple top-level values
            skip_whitespace_and_comments(&parser);
            if (has_more(&parser)) {
                // If we parsed something and there's more, wrap in array
                if (parser.out_pos > 0) {
                    // Move existing content to make room for [ at start
                    memmove(repaired + 1, repaired, parser.out_pos);
                    repaired[0] = '[';
                    parser.out_pos++;

                    // Parse remaining values
                    int first = 0;
                    while (has_more(&parser)) {
                        skip_whitespace_and_comments(&parser);
                        if (!has_more(&parser)) break;

                        if (!first) {
                            append_char(&parser, ',');
                        }
                        first = 0;

                        parse_json(&parser);
                    }

                    append_char(&parser, ']');
                }
            }
        }
    }

    // If empty, return empty object
    if (parser.out_pos == 0) {
        free(repaired);
        return strdup_safe("{}");
    }

    // Close any open brackets (fallback)
    int open_braces = 0;
    int open_brackets = 0;
    for (size_t i = 0; i < parser.out_pos; i++) {
        if (repaired[i] == '{') open_braces++;
        else if (repaired[i] == '}') open_braces--;
        else if (repaired[i] == '[') open_brackets++;
        else if (repaired[i] == ']') open_brackets--;
    }

    while (open_braces > 0 && parser.out_pos < MAX_JSON_SIZE - 4) {
        repaired[parser.out_pos++] = '}';
        open_braces--;
    }
    while (open_brackets > 0 && parser.out_pos < MAX_JSON_SIZE - 4) {
        repaired[parser.out_pos++] = ']';
        open_brackets--;
    }
    repaired[parser.out_pos] = '\0';

    return repaired;
}

// ============================================================================
// Original Functions (kept for compatibility)
// ============================================================================

void json_escape_string(const char* input, char* output, size_t max_len) {
    size_t i = 0, j = 0;
    const unsigned char* in = (const unsigned char*)input;

    while (in[i] && j < max_len - 10) {
        unsigned char c = in[i];

        // Control characters (0x00-0x1F) and DEL (0x7F)
        if (c <= 0x1F || c == 0x7F) {
            switch (c) {
                case '\n': output[j++] = '\\'; output[j++] = 'n'; break;
                case '\r': output[j++] = '\\'; output[j++] = 'r'; break;
                case '\t': output[j++] = '\\'; output[j++] = 't'; break;
                default:  output[j++] = '?'; break;
            }
            i++;
            continue;
        }

        // ASCII printable (0x20-0x7E)
        if (c <= 0x7E) {
            switch (c) {
                case '\"': output[j++] = '\\'; output[j++] = '\"'; break;
                case '\\': output[j++] = '\\'; output[j++] = '\\'; break;
                default:   output[j++] = (char)c; break;
            }
            i++;
            continue;
        }

        // Multi-byte UTF-8 sequence
        int seq_len;
        if      (c >= 0xC2 && c <= 0xDF) seq_len = 2;
        else if (c >= 0xE0 && c <= 0xEF) seq_len = 3;
        else if (c >= 0xF0 && c <= 0xF4) seq_len = 4;
        else { output[j++] = '?'; i++; continue; }

        // Validate continuation bytes
        int valid = 1;
        for (int k = 1; k < seq_len; k++) {
            if (in[i + k] == 0 || (in[i + k] & 0xC0) != 0x80) {
                valid = 0; break;
            }
        }

        // Reject overlong sequences and surrogates
        if (valid && seq_len == 3) {
            if (c == 0xE0 && in[i + 1] < 0xA0) valid = 0;
            if (c == 0xED && in[i + 1] > 0x9F) valid = 0; // surrogates U+D800–U+DFFF
        }
        if (valid && seq_len == 4) {
            if (c == 0xF0 && in[i + 1] < 0x90) valid = 0;
            if (c == 0xF4 && in[i + 1] > 0x8F) valid = 0; // beyond U+10FFFF
        }

        if (valid) {
            for (int k = 0; k < seq_len && j < max_len - 1; k++)
                output[j++] = (char)in[i + k];
            i += seq_len;
        } else {
            output[j++] = '?';
            i++;
        }
    }
    output[j] = '\0';
}

char* json_create_chat_request(const char* model, const char* messages[], int msg_count) {
    char* json = malloc_safe(MAX_JSON_SIZE);
    char escaped[8192];
    size_t offset = 0;

    offset += snprintf(json + offset, MAX_JSON_SIZE - offset,
        "{\"model\":\"%s\",\"messages\":[", model);

    for (int i = 0; i < msg_count; i++) {
        const char* role = (i % 2 == 0) ? "user" : "assistant";
        json_escape_string(messages[i], escaped, sizeof(escaped));

        offset += snprintf(json + offset, MAX_JSON_SIZE - offset,
            "{\"role\":\"%s\",\"content\":\"%s\"}", role, escaped);

        if (i < msg_count - 1) {
            offset += snprintf(json + offset, MAX_JSON_SIZE - offset, ",");
        }
    }

    offset += snprintf(json + offset, MAX_JSON_SIZE - offset, "]}");
    return json;
}

static const char* find_json_content(const char* json_str) {
    const char* ptr = strstr(json_str, "\"content\"");
    if (!ptr) return NULL;
    ptr = strchr(ptr, ':');
    if (!ptr) return NULL;
    ptr++;
    while (*ptr && isspace(*ptr)) ptr++;
    if (*ptr != '\"') return NULL;
    return ptr + 1;
}

char* json_parse_chat_response(const char* json_str) {
    const char* start = find_json_content(json_str);
    if (!start) return NULL;

    char* result = malloc_safe(MAX_JSON_SIZE);
    size_t i = 0;
    const char* ptr = start;

    while (*ptr && *ptr != '\"') {
        if (*ptr == '\\' && *(ptr + 1)) {
            ptr++;
            switch (*ptr) {
                case 'n': result[i++] = '\n'; break;
                case 'r': result[i++] = '\r'; break;
                case 't': result[i++] = '\t'; break;
                default: result[i++] = *ptr; break;
            }
        } else {
            result[i++] = *ptr;
        }
        ptr++;
    }
    result[i] = '\0';
    return result;
}

char* json_parse_chat_response_safe(const char* json_str) {
    char* result = json_parse_chat_response(json_str);
    if (result) return result;

    char* repaired = json_repair(json_str);
    result = json_parse_chat_response(repaired);
    free(repaired);
    return result;
}

void json_free(char* json) {
    free(json);
}

static char* cjson_print_take(cJSON* item, const char* fallback) {
    if (!item) return strdup_safe(fallback ? fallback : "{}");
    char* printed = cJSON_PrintUnformatted(item);
    cJSON_Delete(item);
    if (!printed) return strdup_safe(fallback ? fallback : "{}");
    return printed;
}

static char* cjson_item_to_string(cJSON* item) {
    if (!item || cJSON_IsNull(item)) return NULL;
    if (cJSON_IsString(item)) {
        return item->valuestring ? strdup_safe(item->valuestring) : NULL;
    }
    if (cJSON_IsNumber(item) || cJSON_IsBool(item)) {
        char* printed = cJSON_PrintUnformatted(item);
        if (!printed) return NULL;
        char* result = strdup_safe(printed);
        cJSON_free(printed);
        return result;
    }
    return NULL;
}

static cJSON* cjson_parse_or_default_object(const char* json) {
    cJSON* parsed = json && json[0] ? cJSON_Parse(json) : NULL;
    if (parsed && cJSON_IsObject(parsed)) return parsed;
    if (parsed) cJSON_Delete(parsed);
    return cJSON_CreateObject();
}

char* json_build_message(const char* role, const char* content,
                         const char* tool_call_id) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "role", role ? role : "");
    if (tool_call_id) {
        cJSON_AddStringToObject(root, "tool_call_id", tool_call_id);
    }
    cJSON_AddStringToObject(root, "content", content ? content : "");
    return cjson_print_take(root, "{}");
}

char* json_build_assistant_tool_call_message(const ToolCall* calls, int count,
                                              const char* reasoning_content) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "role", "assistant");
    cJSON_AddNullToObject(root, "content");

    if (reasoning_content && reasoning_content[0]) {
        cJSON_AddStringToObject(root, "reasoning_content", reasoning_content);
    }

    cJSON* tool_calls = cJSON_AddArrayToObject(root, "tool_calls");
    for (int i = 0; calls && i < count; i++) {
        cJSON* call = cJSON_CreateObject();
        cJSON_AddStringToObject(call, "id", calls[i].id ? calls[i].id : "");
        cJSON_AddStringToObject(call, "type", "function");

        cJSON* fn = cJSON_AddObjectToObject(call, "function");
        cJSON_AddStringToObject(fn, "name", calls[i].name ? calls[i].name : "");
        cJSON_AddStringToObject(fn, "arguments",
                                calls[i].arguments ? calls[i].arguments : "{}");

        cJSON_AddItemToArray(tool_calls, call);
    }

    return cjson_print_take(root, "{}");
}

char* json_build_tools_array(const AgentTool* tools, int count) {
    cJSON* arr = cJSON_CreateArray();
    for (int i = 0; tools && i < count; i++) {
        cJSON* wrapper = cJSON_CreateObject();
        cJSON_AddStringToObject(wrapper, "type", "function");

        cJSON* fn = cJSON_AddObjectToObject(wrapper, "function");
        cJSON_AddStringToObject(fn, "name", tools[i].name ? tools[i].name : "");
        cJSON_AddStringToObject(fn, "description",
                                tools[i].description ? tools[i].description : "");

        cJSON* params = cjson_parse_or_default_object(tools[i].parameters_json);
        cJSON_AddItemToObject(fn, "parameters", params);
        cJSON_AddItemToArray(arr, wrapper);
    }
    return cjson_print_take(arr, "[]");
}

char* json_build_agent_request(const char* model, const char** message_jsons,
                               int msg_count, const char* tools_json) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "model", model ? model : "");

    cJSON* messages = cJSON_AddArrayToObject(root, "messages");
    for (int i = 0; message_jsons && i < msg_count; i++) {
        cJSON* msg = cJSON_Parse(message_jsons[i]);
        if (msg && cJSON_IsObject(msg)) {
            cJSON_AddItemToArray(messages, msg);
        } else if (msg) {
            cJSON_Delete(msg);
        }
    }

    if (tools_json && tools_json[0]) {
        cJSON* tools = cJSON_Parse(tools_json);
        if (tools && cJSON_IsArray(tools)) {
            cJSON_AddItemToObject(root, "tools", tools);
        } else if (tools) {
            cJSON_Delete(tools);
        }
    }

    return cjson_print_take(root, "{}");
}

char* extract_string_value(const char* json, const char* key) {
    if (!json || !key) return NULL;

    cJSON* root = cJSON_Parse(json);
    if (!root) return NULL;

    cJSON* item = cJSON_GetObjectItemCaseSensitive(root, key);
    char* result = cjson_item_to_string(item);
    cJSON_Delete(root);
    return result;
}

int json_parse_agent_response(const char* response, char** content_out,
                              ToolCall** tool_calls_out, int* call_count_out,
                              char** raw_assistant_msg_out) {
    *content_out = NULL;
    *tool_calls_out = NULL;
    *call_count_out = 0;
    *raw_assistant_msg_out = NULL;

    if (!response) return -1;

    cJSON* root = cJSON_Parse(response);
    if (!root) return -1;

    cJSON* choices = cJSON_GetObjectItemCaseSensitive(root, "choices");
    if (!cJSON_IsArray(choices) || cJSON_GetArraySize(choices) == 0) {
        cJSON_Delete(root);
        return -1;
    }

    cJSON* first = cJSON_GetArrayItem(choices, 0);
    cJSON* message = cJSON_GetObjectItemCaseSensitive(first, "message");
    if (!cJSON_IsObject(message)) {
        cJSON_Delete(root);
        return -1;
    }

    *content_out = cjson_item_to_string(
        cJSON_GetObjectItemCaseSensitive(message, "content"));
    if (!*content_out || !(*content_out)[0]) {
        free(*content_out);
        *content_out = cjson_item_to_string(
            cJSON_GetObjectItemCaseSensitive(message, "reasoning_content"));
    }

    cJSON* tool_calls_json = cJSON_GetObjectItemCaseSensitive(message, "tool_calls");
    if (cJSON_IsArray(tool_calls_json) && cJSON_GetArraySize(tool_calls_json) > 0) {
        int count = cJSON_GetArraySize(tool_calls_json);
        ToolCall* calls = (ToolCall*)malloc_safe((size_t)count * sizeof(ToolCall));
        memset(calls, 0, (size_t)count * sizeof(ToolCall));

        for (int i = 0; i < count; i++) {
            cJSON* call = cJSON_GetArrayItem(tool_calls_json, i);
            cJSON* fn = cJSON_GetObjectItemCaseSensitive(call, "function");

            calls[i].id = cjson_item_to_string(
                cJSON_GetObjectItemCaseSensitive(call, "id"));
            if (!calls[i].id) {
                char id[32];
                snprintf(id, sizeof(id), "call_%d", i);
                calls[i].id = strdup_safe(id);
            }

            calls[i].name = cjson_item_to_string(
                cJSON_GetObjectItemCaseSensitive(fn, "name"));
            if (!calls[i].name) calls[i].name = strdup_safe("");

            cJSON* args = cJSON_GetObjectItemCaseSensitive(fn, "arguments");
            if (cJSON_IsString(args)) {
                calls[i].arguments = strdup_safe(args->valuestring ? args->valuestring : "{}");
            } else if (args) {
                char* printed = cJSON_PrintUnformatted(args);
                calls[i].arguments = printed ? strdup_safe(printed) : strdup_safe("{}");
                if (printed) cJSON_free(printed);
            } else {
                calls[i].arguments = strdup_safe("{}");
            }
        }

        *tool_calls_out = calls;
        *call_count_out = count;
        char* reasoning = cjson_item_to_string(
            cJSON_GetObjectItemCaseSensitive(message, "reasoning_content"));
        *raw_assistant_msg_out = json_build_assistant_tool_call_message(
            calls, count, reasoning);
        free(reasoning);
    }

    cJSON_Delete(root);
    return 0;
}

void json_free_tool_calls(ToolCall* calls, int count) {
    if (!calls) return;
    for (int i = 0; i < count; i++) {
        free(calls[i].id);
        free(calls[i].name);
        free(calls[i].arguments);
    }
    free(calls);
}
