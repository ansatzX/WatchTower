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

static ContextValue json_context_current(JsonContext* ctx) {
    return ctx->current;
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
static void parser_init(JSONParser* p, const char* input, char* output, size_t out_len);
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
static void parser_init(JSONParser* p, const char* input, char* output, size_t out_len) {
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
    size_t pos = p->index + offset;
    if (pos >= 0 && pos < p->len) {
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

static int is_closing_bracket(char c) {
    return c == '}' || c == ']';
}

static char matching_bracket(char c) {
    switch (c) {
        case '{': return '}';
        case '[': return ']';
        default: return '\0';
    }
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
    parser_init(&parser, broken_json, repaired, MAX_JSON_SIZE);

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
    while (input[i] && j < max_len - 10) {
        switch (input[i]) {
            case '\"': output[j++] = '\\'; output[j++] = '\"'; break;
            case '\\': output[j++] = '\\'; output[j++] = '\\'; break;
            case '\n': output[j++] = '\\'; output[j++] = 'n'; break;
            case '\r': output[j++] = '\\'; output[j++] = 'r'; break;
            case '\t': output[j++] = '\\'; output[j++] = 't'; break;
            default: output[j++] = input[i]; break;
        }
        i++;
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

char* json_build_message(const char* role, const char* content,
                         const char* tool_call_id) {
    char* json = malloc_safe(MAX_JSON_SIZE);
    char escaped[16384];
    json_escape_string(content ? content : "", escaped, sizeof(escaped));

    if (tool_call_id) {
        snprintf(json, MAX_JSON_SIZE,
            "{\"role\":\"%s\",\"tool_call_id\":\"%s\",\"content\":\"%s\"}",
            role, tool_call_id, escaped);
    } else {
        snprintf(json, MAX_JSON_SIZE,
            "{\"role\":\"%s\",\"content\":\"%s\"}",
            role, escaped);
    }
    return json;
}

char* json_build_assistant_tool_call_message(const ToolCall* calls, int count,
                                              const char* reasoning_content) {
    char* json = malloc_safe(MAX_JSON_SIZE);
    size_t offset = 0;

    offset += snprintf(json + offset, MAX_JSON_SIZE - offset,
        "{\"role\":\"assistant\",\"content\":null");

    // DeepSeek reasoning models require reasoning_content in tool-call turns
    if (reasoning_content && reasoning_content[0]) {
        char esc_reason[16384];
        json_escape_string(reasoning_content, esc_reason, sizeof(esc_reason));
        offset += snprintf(json + offset, MAX_JSON_SIZE - offset,
            ",\"reasoning_content\":\"%s\"", esc_reason);
    }

    offset += snprintf(json + offset, MAX_JSON_SIZE - offset, ",\"tool_calls\":[");

    for (int i = 0; i < count; i++) {
        if (i > 0) {
            offset += snprintf(json + offset, MAX_JSON_SIZE - offset, ",");
        }
        char escaped_args[8192];
        json_escape_string(calls[i].arguments ? calls[i].arguments : "",
                           escaped_args, sizeof(escaped_args));
        offset += snprintf(json + offset, MAX_JSON_SIZE - offset,
            "{\"id\":\"%s\",\"type\":\"function\","
            "\"function\":{\"name\":\"%s\",\"arguments\":\"%s\"}}",
            calls[i].id, calls[i].name, escaped_args);
    }

    offset += snprintf(json + offset, MAX_JSON_SIZE - offset, "]}");
    return json;
}

char* json_build_tools_array(const AgentTool* tools, int count) {
    char* json = malloc_safe(MAX_JSON_SIZE);
    size_t offset = 0;

    offset += snprintf(json + offset, MAX_JSON_SIZE - offset, "[");

    for (int i = 0; i < count; i++) {
        if (i > 0) {
            offset += snprintf(json + offset, MAX_JSON_SIZE - offset, ",");
        }
        char escaped_desc[4096];
        json_escape_string(tools[i].description, escaped_desc, sizeof(escaped_desc));

        offset += snprintf(json + offset, MAX_JSON_SIZE - offset,
            "{\"type\":\"function\",\"function\":{"
            "\"name\":\"%s\","
            "\"description\":\"%s\","
            "\"parameters\":%s"
            "}}",
            tools[i].name, escaped_desc,
            tools[i].parameters_json ? tools[i].parameters_json
                : "{\"type\":\"object\",\"properties\":{},\"required\":[]}");
    }

    offset += snprintf(json + offset, MAX_JSON_SIZE - offset, "]");
    return json;
}

char* json_build_agent_request(const char* model, const char** message_jsons,
                               int msg_count, const char* tools_json) {
    char* json = malloc_safe(MAX_JSON_SIZE);
    size_t offset = 0;

    offset += snprintf(json + offset, MAX_JSON_SIZE - offset,
        "{\"model\":\"%s\",\"messages\":[", model);

    for (int i = 0; i < msg_count; i++) {
        if (i > 0) {
            offset += snprintf(json + offset, MAX_JSON_SIZE - offset, ",");
        }
        size_t msg_len = strlen(message_jsons[i]);
        if (offset + msg_len < (size_t)MAX_JSON_SIZE - 100) {
            memcpy(json + offset, message_jsons[i], msg_len);
            offset += msg_len;
        }
    }

    offset += snprintf(json + offset, MAX_JSON_SIZE - offset, "]");

    if (tools_json) {
        offset += snprintf(json + offset, MAX_JSON_SIZE - offset,
            ",\"tools\":%s", tools_json);
    }

    offset += snprintf(json + offset, MAX_JSON_SIZE - offset, "}");
    return json;
}

char* extract_string_value(const char* json, const char* key) {
    char search[256];
    snprintf(search, sizeof(search), "\"%s\":", key);
    const char* pos = strstr(json, search);
    if (!pos) return NULL;
    pos += strlen(search);

    // Skip whitespace
    while (*pos && isspace(*pos)) pos++;

    // Check for null
    if (*pos == 'n' && strncmp(pos, "null", 4) == 0) return NULL;

    // Must be a string
    if (*pos != '"') return NULL;
    pos++;

    // Find end of string, handling escapes
    size_t len = 0;
    const char* end = pos;
    while (*end) {
        if (*end == '"') break;
        if (*end == '\\' && *(end+1)) {
            end++;
        }
        end++;
        len++;
    }

    if (*end != '"') return NULL;

    // Allocate and copy
    char* result = malloc_safe(len + 1);
    size_t i = 0;
    const char* p = pos;
    while (i < len && *p) {
        if (*p == '\\' && *(p+1)) {
            p++;
            switch (*p) {
                case 'n': result[i++] = '\n'; break;
                case 'r': result[i++] = '\r'; break;
                case 't': result[i++] = '\t'; break;
                default: result[i++] = *p; break;
            }
        } else {
            result[i++] = *p;
        }
        p++;
    }
    result[i] = '\0';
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

    // Parse the response: extract content, reasoning_content, and tool_calls
    const char* choices = strstr(response, "\"choices\"");
    if (!choices) return -1;
    const char* message = strstr(choices, "\"message\"");
    if (!message) return -1;

    // Extract content (may be empty for reasoning models)
    *content_out = extract_string_value(message, "content");
    if (!*content_out || !(*content_out)[0]) {
        // Fallback: DeepSeek reasoning models put thinking in reasoning_content
        free(*content_out);
        *content_out = extract_string_value(message, "reasoning_content");
    }

    // Check for tool_calls
    const char* tool_calls_tag = strstr(message, "\"tool_calls\"");
    if (tool_calls_tag) {
        const char* arr_start = strchr(tool_calls_tag, '[');
        if (!arr_start) return -1;

        // Count tool calls by counting "id" occurrences
        int count = 0;
        const char* p = arr_start;
        while ((p = strstr(p, "\"id\"")) != NULL) { count++; p++; }

        if (count == 0) return -1;
        ToolCall* calls = (ToolCall*)malloc_safe(count * sizeof(ToolCall));

        p = arr_start;
        for (int i = 0; i < count; i++) {
            const char* id_pos = strstr(p, "\"id\"");
            if (!id_pos) break;
            calls[i].id = extract_string_value(id_pos, "id");
            const char* func = strstr(id_pos, "\"function\"");
            if (func) {
                calls[i].name = extract_string_value(func, "name");
                calls[i].arguments = extract_string_value(func, "arguments");
            } else {
                calls[i].name = NULL;
                calls[i].arguments = NULL;
            }
            // Advance to next tool call: find "," between "}" and next "{"id"
            p = strstr(id_pos + 1, "},{\"id\"");
            if (p) p += 2;  // skip "}," to point at "{"
            else break;
        }

        *tool_calls_out = calls;
        *call_count_out = count;
        // Pass reasoning_content to builder (required by DeepSeek thinking mode)
        char* reasoning = extract_string_value(message, "reasoning_content");
        *raw_assistant_msg_out = json_build_assistant_tool_call_message(
            calls, count, reasoning);
        free(reasoning);
        return 0;
    }

    // No tool_calls — content already extracted above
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
