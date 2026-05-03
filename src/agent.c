/**
 * @file agent.c
 * @brief Watchtower Autonomous Agent Core
 *
 * Implements the multi-step autonomous reasoning loop with tool calling.
 * Features:
 * - Tool registry for built-in and MCP tools
 * - OpenAI function calling integration
 * - Multi-turn conversation with tool execution
 * - System prompt with knowledge base context
 */

#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_TOOLS 32
#define MAX_MSG_JSONS 128
#define KB_BUDGET_SHORT  5000
#define KB_BUDGET_MEDIUM 3000
#define KB_BUDGET_LONG   2000
#define INPUT_LEN_MEDIUM 2000
#define INPUT_LEN_LONG   4000

static AgentTool* tools = NULL;
static int tool_count = 0;
static int tool_capacity = 0;

static void register_built_in_tools(void);

int agent_init(void) {
    tools = NULL;
    tool_count = 0;
    tool_capacity = 0;
    register_built_in_tools();
    return 0;
}

void agent_register_tool(const char* name, const char* description,
                         const char* parameters_json, ToolHandler handler) {
    if (tool_count >= tool_capacity) {
        tool_capacity = tool_capacity ? tool_capacity * 2 : 16;
        if (tool_capacity > MAX_TOOLS) tool_capacity = MAX_TOOLS;
        tools = realloc_safe(tools, tool_capacity * sizeof(AgentTool));
    }
    if (tool_count >= MAX_TOOLS) return;

    AgentTool* t = &tools[tool_count++];
    t->name = strdup_safe(name);
    t->description = strdup_safe(description);
    t->parameters_json = parameters_json ? strdup_safe(parameters_json) : NULL;
    t->handler = handler;
    t->mcp_server_idx = -1;
    t->mcp_tool_name = NULL;
}

void agent_register_mcp_tool(const char* name, const char* description,
                             const char* parameters_json, int server_idx,
                             const char* mcp_tool_name) {
    agent_register_tool(name, description, parameters_json, NULL);
    if (tool_count > 0) {
        tools[tool_count - 1].mcp_server_idx = server_idx;
        tools[tool_count - 1].mcp_tool_name = strdup_safe(mcp_tool_name);
    }
}

static char* handle_kb_search(const char* args_json) {
    char* queries[8];
    int n_queries = 0;
    int top_k = 5;

    // Parse "queries" array from JSON
    const char* queries_tag = "\"queries\":[";
    const char* arr = strstr(args_json, queries_tag);
    if (arr) {
        arr += strlen(queries_tag);
        while (n_queries < 8 && *arr && *arr != ']') {
            while (*arr == ' ' || *arr == ',' || *arr == '\n') arr++;
            if (*arr == '"') {
                arr++;
                const char* end = arr;
                while (*end && *end != '"') end++;
                size_t len = end - arr;
                queries[n_queries] = (char*)malloc_safe(len + 1);
                memcpy(queries[n_queries], arr, len);
                queries[n_queries][len] = '\0';
                n_queries++;
                arr = end + 1;
            } else {
                break;
            }
        }
    }

    // Fallback: parse single "query" string for backward compatibility
    if (n_queries == 0) {
        char* q = extract_string_value(args_json, "query");
        if (q) {
            queries[n_queries++] = q;
        } else {
            queries[n_queries++] = strdup_safe("help");
        }
    }

    // Parse top_k (integer value, not a string)
    const char* tk = strstr(args_json, "\"top_k\":");
    if (tk) {
        tk += strlen("\"top_k\":");
        while (*tk == ' ' || *tk == '\t') tk++;
        top_k = atoi(tk);
        if (top_k <= 0) top_k = 5;
        if (top_k > 10) top_k = 10;
    }

    // Parse filter
    char* filter = extract_string_value(args_json, "filter");
    const char* filter_val = filter ? filter : "all";

    char* result = kb_multisearch(queries, n_queries, top_k, filter_val);

    for (int i = 0; i < n_queries; i++) free(queries[i]);
    free(filter);
    return result ? result : strdup_safe("No results found.");
}

static char* handle_disk_usage(const char* args_json) {
    char* path = extract_string_value(args_json, "path");
    char* result = system_get_disk_usage(path ? path : "/");
    free(path);
    return result ? result : strdup_safe("Disk info not available.");
}

static char* handle_quota(const char* args_json) {
    (void)args_json;
    char* result = system_get_quota();
    return result ? result : strdup_safe("Quota info not available.");
}

static char* handle_read_file(const char* args_json) {
    char* path = extract_string_value(args_json, "path");
    char* offset_str = extract_string_value(args_json, "offset");
    char* limit_str = extract_string_value(args_json, "limit");
    int offset = offset_str ? atoi(offset_str) : 1;
    int limit = limit_str ? atoi(limit_str) : 0;
    char* result = read_file_json(path, offset, limit);
    free(path);
    free(offset_str);
    free(limit_str);
    return result;
}

static char* handle_search(const char* args_json) {
    char* subcmd = extract_string_value(args_json, "subcmd");
    char* query = extract_string_value(args_json, "query");
    char* path = extract_string_value(args_json, "path");
    char* glob = extract_string_value(args_json, "glob");
    char* limit_str = extract_string_value(args_json, "limit");
    int limit = limit_str ? atoi(limit_str) : 50;
    char* result = search_json(subcmd, query, path, glob, limit);
    free(subcmd); free(query); free(path); free(glob); free(limit_str);
    return result;
}

static char* handle_slurm(const char* args_json) {
    char* subcmd = extract_string_value(args_json, "subcmd");
    if (!subcmd) {
        return strdup_safe("{\"error\":\"missing subcmd parameter\"}");
    }

    char* result = NULL;
    if (strcmp(subcmd, "squeue") == 0) {
        char* user = extract_string_value(args_json, "user");
        char* partition = extract_string_value(args_json, "partition");
        char* state = extract_string_value(args_json, "state");
        char* limit_str = extract_string_value(args_json, "limit");
        int limit = limit_str ? atoi(limit_str) : 50;
        result = slurm_squeue_json(user, partition, state, limit);
        free(user); free(partition); free(state); free(limit_str);
    } else if (strcmp(subcmd, "sinfo") == 0) {
        char* partition = extract_string_value(args_json, "partition");
        char* nodes = extract_string_value(args_json, "nodes");
        result = slurm_sinfo_json(partition, nodes);
        free(partition); free(nodes);
    } else if (strcmp(subcmd, "sacct") == 0) {
        char* jobid = extract_string_value(args_json, "jobid");
        char* user = extract_string_value(args_json, "user");
        char* starttime = extract_string_value(args_json, "starttime");
        char* endtime = extract_string_value(args_json, "endtime");
        char* limit_str = extract_string_value(args_json, "limit");
        int limit = limit_str ? atoi(limit_str) : 20;
        result = slurm_sacct_json(jobid, user, starttime, endtime, limit);
        free(jobid); free(user); free(starttime); free(endtime); free(limit_str);
    } else if (strcmp(subcmd, "scontrol") == 0) {
        char* jobid = extract_string_value(args_json, "jobid");
        char* nodename = extract_string_value(args_json, "nodename");
        result = slurm_scontrol_show(jobid, nodename);
        free(jobid); free(nodename);
    } else {
        result = strdup_safe("{\"error\":\"unknown subcmd. use: squeue, sinfo, sacct, scontrol\"}");
    }

    free(subcmd);
    return result;
}

static void register_built_in_tools(void) {
    agent_register_tool("kb_search",
        "Search the knowledge base documents for information. "
        "Use multiple queries to cover different aspects of the question. "
        "Filter with 'faq' for FAQ-only search, 'docs' for documentation, 'rules' for cluster rules.",
        "{\"type\":\"object\",\"properties\":{"
        "\"queries\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},"
        "\"description\":\"Search keywords (1-5, each covering a different aspect)\"},"
        "\"top_k\":{\"type\":\"integer\",\"description\":\"Results to return (default 5, max 10)\"},"
        "\"filter\":{\"type\":\"string\",\"enum\":[\"all\",\"faq\",\"docs\",\"rules\"],"
        "\"description\":\"Scope: all (default), faq only, docs only, rules only\"}"
        "},\"required\":[\"queries\"]}",
        handle_kb_search);

    agent_register_tool("system_disk_usage",
        "Check disk usage for a filesystem path",
        "{\"type\":\"object\",\"properties\":{"
        "\"path\":{\"type\":\"string\",\"description\":\"Filesystem path to check\"}"
        "},\"required\":[\"path\"]}",
        handle_disk_usage);

    agent_register_tool("system_quota",
        "Check the current user's disk quota",
        NULL, handle_quota);

    agent_register_tool("slurm",
        "Unified Slurm cluster query tool. Returns JSON for all sub-commands.",
        "{\"type\":\"object\",\"properties\":{"
        "\"subcmd\":{\"type\":\"string\",\"enum\":[\"squeue\",\"sinfo\",\"sacct\",\"scontrol\"],"
        "\"description\":\"Slurm sub-command to run\"},"
        "\"user\":{\"type\":\"string\",\"description\":\"Filter by username (squeue, sacct)\"},"
        "\"partition\":{\"type\":\"string\",\"description\":\"Filter by partition name (squeue, sinfo)\"},"
        "\"state\":{\"type\":\"string\",\"description\":\"Filter by job state e.g. R, PD (squeue)\"},"
        "\"jobid\":{\"type\":\"string\",\"description\":\"Job ID (sacct, scontrol)\"},"
        "\"nodename\":{\"type\":\"string\",\"description\":\"Node name (sinfo, scontrol)\"},"
        "\"starttime\":{\"type\":\"string\",\"description\":\"Start time e.g. 2024-01-01 (sacct)\"},"
        "\"endtime\":{\"type\":\"string\",\"description\":\"End time e.g. now (sacct)\"},"
        "\"limit\":{\"type\":\"integer\",\"description\":\"Max results (squeue default 50, sacct default 20)\"}"
        "},\"required\":[\"subcmd\"]}",
        handle_slurm);

    agent_register_tool("read_file",
        "Read a local file and return its contents as JSON with line numbers. "
        "Supports offset/limit for partial reads. Lists directories. Max 512KB.",
        "{\"type\":\"object\",\"properties\":{"
        "\"path\":{\"type\":\"string\",\"description\":\"File path to read\"},"
        "\"offset\":{\"type\":\"integer\",\"description\":\"Start line (1-based, default 1)\"},"
        "\"limit\":{\"type\":\"integer\",\"description\":\"Max lines to read (default all)\"}"
        "},\"required\":[\"path\"]}",
        handle_read_file);

    agent_register_tool("search",
        "Search files by name or content. Uses ripgrep/grep internally. Returns JSON.",
        "{\"type\":\"object\",\"properties\":{"
        "\"subcmd\":{\"type\":\"string\",\"enum\":[\"files\"],"
        "\"description\":\"files=search by filename, content=search file contents\"},"
        "\"query\":{\"type\":\"string\",\"description\":\"Search pattern\"},"
        "\"path\":{\"type\":\"string\",\"description\":\"Directory to search (default .)\"},"
        "\"glob\":{\"type\":\"string\",\"description\":\"File pattern filter e.g. *.c\"},"
        "\"limit\":{\"type\":\"integer\",\"description\":\"Max results (default 50)\"}"
        "},\"required\":[\"subcmd\",\"query\"]}",
        handle_search);

    agent_register_tool("sbatch_lint",
        "Check an sbatch script for compliance with cluster rules. "
        "Reads the script and rules, then reports violations with suggested fixes.",
        "{\"type\":\"object\",\"properties\":{"
        "\"path\":{\"type\":\"string\",\"description\":\"Path to the sbatch script file to check\"}"
        "},\"required\":[\"path\"]}",
        sbatch_lint_handler);
}

static const char* DEFAULT_SYSTEM_PROMPT =
    "You are an HPC support assistant for a Slurm-based computing cluster.\n"
    "Be concise, accurate, and cite documentation. If unsure, say so.";

static char* load_system_prompt(void) {
    // Try prompts directory first, then root-relative, then fallback
    char* content = read_file_content("config/prompts/system.txt");
    if (!content) content = prompt_load_file("system");
    if (!content) content = strdup_safe(DEFAULT_SYSTEM_PROMPT);
    return content;
}

static AgentTool* find_tool(const char* name) {
    for (int i = 0; i < tool_count; i++) {
        if (strcmp(tools[i].name, name) == 0) {
            return &tools[i];
        }
    }
    return NULL;
}

// JSONL logging for debugging agent interactions
static FILE* agent_log = NULL;

static void agent_log_open(const char* path) {
    agent_log = fopen(path, "a");
    if (!agent_log) fprintf(stderr, "[Agent] Cannot open log: %s\n", path);
}

static void agent_log_close(void) {
    if (agent_log) { fclose(agent_log); agent_log = NULL; }
}

static void agent_log_write(const char* type, int iter, const char* extra_json) {
    if (!agent_log) return;
    time_t now = time(NULL);
    char ts[32];
    strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", localtime(&now));
    fprintf(agent_log, "{\"ts\":\"%s\",\"iter\":%d,\"type\":\"%s\"", ts, iter, type);
    if (extra_json && extra_json[0]) fprintf(agent_log, ",%s", extra_json);
    fprintf(agent_log, "}\n");
    fflush(agent_log);
}

// Escape a string for JSONL inline use (minimal: just quotes and backslashes)
static char* jsonl_escape(const char* s, size_t max_len) {
    if (!s) return strdup_safe("null");
    size_t cap = strlen(s) * 2 + 3;
    if (cap > max_len) cap = max_len;
    char* out = malloc_safe(cap);
    size_t j = 0;
    out[j++] = '"';
    for (size_t i = 0; s[i] && j < cap - 3; i++) {
        if (s[i] == '"' || s[i] == '\\') out[j++] = '\\';
        if (s[i] == '\n') { out[j++] = '\\'; out[j++] = 'n'; }
        else if (s[i] == '\r') { out[j++] = '\\'; out[j++] = 'r'; }
        else if (s[i] == '\t') { out[j++] = '\\'; out[j++] = 't'; }
        else out[j++] = s[i];
    }
    out[j++] = '"';
    out[j] = '\0';
    return out;
}

static char* dispatch_tool(AgentTool* tool, const char* args_json) {
    if (tool->mcp_server_idx >= 0) {
        return mcp_call_tool(NULL, tool->mcp_tool_name, args_json);
    }
    if (tool->handler) {
        return tool->handler(args_json);
    }
    return strdup_safe("Tool not implemented.");
}

char* agent_run(const char* user_input) {
    return agent_run_stream(user_input, NULL, NULL);
}

char* agent_run_stream(const char* user_input, AgentChunkCallback on_chunk,
                       void* user_data) {
    const char* api_url = config_get("api.url");
    const char* api_model = config_get("api.model");
    const char* api_key = config_get("api.key");

    if (!api_url || !api_model || !api_key || !api_key[0]) {
        return strdup_safe("Error: API configuration incomplete.");
    }

    char* tools_json = json_build_tools_array(tools, tool_count);

    char* msg_jsons[MAX_MSG_JSONS];
    int msg_count = 0;

    int max_kb_chars = KB_BUDGET_SHORT;
    size_t input_len = strlen(user_input);
    if (input_len > INPUT_LEN_LONG) max_kb_chars = KB_BUDGET_LONG;
    else if (input_len > INPUT_LEN_MEDIUM) max_kb_chars = KB_BUDGET_MEDIUM;

    char* system_prompt = load_system_prompt();
    char* kb_context = kb_search_budget(user_input, 5, max_kb_chars);
    char system_buf[70000];
    if (kb_context) {
        snprintf(system_buf, sizeof(system_buf),
            "%s\n\n"
            "--- RELEVANT DOCUMENTATION ---\n"
            "%s\n"
            "--- END DOCUMENTATION ---\n\n"
            "Answer the user's question based on the documentation above.",
            system_prompt, kb_context);
        free(kb_context);
    } else {
        snprintf(system_buf, sizeof(system_buf), "%s", system_prompt);
    }
    free(system_prompt);
    msg_jsons[msg_count++] = json_build_message("system", system_buf, NULL);

    msg_jsons[msg_count++] = json_build_message("user", user_input, NULL);

    char auth[1024];
    snprintf(auth, sizeof(auth), "Bearer %s", api_key);
    const char* headers[] = {
        "Content-Type", "application/json",
        "Authorization", auth,
        NULL
    };

    char* final_answer = NULL;

    agent_log_open("agent_trace.jsonl");

    int use_stream = (on_chunk != NULL);

    for (int iter = 0; iter < MAX_AGENT_ITERATIONS; iter++) {
        char* request = json_build_agent_request(
            api_model, (const char**)msg_jsons, msg_count, tools_json);

        // If streaming, create a copy with "stream":true injected.
        // Keep the original request for tool_calls fallback.
        char* stream_request = NULL;
        if (use_stream) {
            size_t rlen = strlen(request);
            stream_request = malloc_safe(rlen + 32);
            memcpy(stream_request, request, rlen - 1);
            strcpy(stream_request + rlen - 1, ",\"stream\":true}");
        }

        fprintf(stderr, "[Agent] Iteration %d, sending %d messages...\n",
                iter + 1, msg_count);

        // Log request
        {
            const char* log_req = use_stream ? stream_request : request;
            char* esc_req = jsonl_escape(log_req, 8192);
            char buf[8448];
            snprintf(buf, sizeof(buf), "\"request\":%s", esc_req);
            agent_log_write("request", iter, buf);
            free(esc_req);
        }

        char* response = NULL;
        int streamed = 0;

        if (use_stream) {
            response = http_post_sse(api_url, headers, stream_request, strlen(stream_request),
                                     on_chunk, user_data);
            if (response) {
                streamed = 1;
            }
        }

        if (!streamed) {
            response = http_post(api_url, headers, request, strlen(request));
        }
        free(stream_request);
        json_free(request);

        if (!response) {
            agent_log_write("error", iter, "\"error\":\"http_post returned NULL\"");
            if (!streamed) {
                final_answer = strdup_safe("Error: API request failed.");
            } else {
                // already streamed some text — keep what we got
                final_answer = strdup_safe("");
            }
            break;
        }

        if (streamed) {
            // Streaming mode: text was already streamed, this is the final answer
            agent_log_write("answer", -1, NULL);
            final_answer = response; // response is the accumulated text
            break;
        }

        // Non-streaming path: parse response as usual
        // Log response
        {
            char* esc_resp = jsonl_escape(response, 8192);
            char buf[8448];
            snprintf(buf, sizeof(buf), "\"response\":%s", esc_resp);
            agent_log_write("response", iter, buf);
            free(esc_resp);
        }

        char* content = NULL;
        ToolCall* calls = NULL;
        int call_count = 0;
        char* raw_msg = NULL;

        json_parse_agent_response(response, &content, &calls, &call_count, &raw_msg);

        if ((!content || !content[0]) && call_count == 0) {
            fprintf(stderr, "[Agent] WARNING: empty/invalid response. "
                    "Raw (first 400 chars): %.400s\n", response);
        }
        http_free(response);

        if (call_count > 0 && calls) {
            if (raw_msg && msg_count < MAX_MSG_JSONS) {
                msg_jsons[msg_count++] = raw_msg;
            } else {
                free(raw_msg);
            }

            for (int i = 0; i < call_count && msg_count < MAX_MSG_JSONS; i++) {
                fprintf(stderr, "[Agent] Calling tool: %s\n", calls[i].name);
                AgentTool* tool = find_tool(calls[i].name);
                char* result;
                if (tool) {
                    result = dispatch_tool(tool, calls[i].arguments);
                } else {
                    result = strdup_safe("Unknown tool.");
                }

                // Log tool call and result
                {
                    char* esc_arg = jsonl_escape(calls[i].arguments, 2048);
                    char* esc_res = jsonl_escape(result, 4096);
                    char buf[7000];
                    snprintf(buf, sizeof(buf),
                        "\"tool\":\"%s\",\"args\":%s,\"result\":%s",
                        calls[i].name, esc_arg, esc_res);
                    agent_log_write("tool", iter, buf);
                    free(esc_arg);
                    free(esc_res);
                }

                msg_jsons[msg_count++] = json_build_message(
                    "tool", result ? result : "No output.", calls[i].id);
                free(result);
            }

            json_free_tool_calls(calls, call_count);
            free(content);
        } else if (content) {
            if (!content[0]) {
                fprintf(stderr, "[Agent] WARNING: API returned empty content\n");
                free(content);
                final_answer = strdup_safe("Error: API returned an empty response. Please try again.");
            } else {
                final_answer = content;
            }
            free(raw_msg);
            json_free_tool_calls(calls, call_count);
            break;
        } else {
            final_answer = strdup_safe("Error: Could not parse API response.");
            free(raw_msg);
            json_free_tool_calls(calls, call_count);
            break;
        }
    }

    if (!final_answer) {
        final_answer = strdup_safe("Reached maximum reasoning steps without a final answer.");
    }

    // Log final answer
    {
        char* esc_ans = jsonl_escape(final_answer, 4096);
        char buf[4300];
        snprintf(buf, sizeof(buf), "\"answer\":%s", esc_ans);
        agent_log_write("answer", -1, buf);
        free(esc_ans);
    }
    agent_log_close();

    for (int i = 0; i < msg_count; i++) {
        json_free(msg_jsons[i]);
    }
    json_free(tools_json);

    return final_answer;
}

void agent_free(void) {
    for (int i = 0; i < tool_count; i++) {
        free(tools[i].name);
        free(tools[i].description);
        free(tools[i].parameters_json);
        free(tools[i].mcp_tool_name);
    }
    free(tools);
    tools = NULL;
    tool_count = 0;
    tool_capacity = 0;
}
