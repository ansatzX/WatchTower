#ifndef WATCHTOWER_H
#define WATCHTOWER_H

#include <stddef.h>
#include <stdbool.h>
#include <signal.h>
#include <limits.h>

// PATH_MAX is POSIX, not ISO C11. On Linux it is always 4096.
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

// Signal flag for graceful interrupt (set by SIGINT handler in main.c)
extern volatile sig_atomic_t keep_running;

/**
 * @file watchtower.h
 * @brief Watchtower - Universal HPC Cluster Assistant
 *
 * Watchtower is a modular, AI-powered assistant for HPC clusters.
 * Supports multiple cluster management systems: Slurm, Kubernetes, PBS, etc.
 * Features:
 * - Multi-step autonomous agent with tool calling
 * - Vector database for knowledge base search
 * - MCP (Model Context Protocol) integration
 * - Built-in tools for cluster monitoring
 */

// Forward declarations
typedef struct ToolCall ToolCall;
typedef struct AgentTool AgentTool;

// ============ Structured Search Results ============
typedef struct {
    char* text;
    float score;
    char* source;
} KBResult;

// ============ Query Expansion ============
typedef struct {
    char** tokens;
    int count;
} QueryTokens;

QueryTokens* query_extract_keywords(const char* query);
void query_tokens_free(QueryTokens* qt);

// ============ Configuration ============
int config_load(const char* filepath);
int config_load_defaults(void);
void config_set_exe_dir(const char* path);
char* config_resolve_path(const char* config_key);
const char* config_get(const char* key);
void config_free(void);

// ============ JSON ============
void json_escape_string(const char* input, char* output, size_t max_len);
char* json_create_chat_request(const char* model, const char* messages[], int msg_count);
char* json_parse_chat_response(const char* json_str);
char* json_repair(const char* broken_json);
char* json_parse_chat_response_safe(const char* json_str);
void json_free(char* json);

char* json_build_message(const char* role, const char* content,
                         const char* tool_call_id);
char* json_build_assistant_tool_call_message(const ToolCall* calls, int count,
                                              const char* reasoning_content);
char* json_build_tools_array(const AgentTool* tools, int count);
char* extract_string_value(const char* json, const char* key);
char* json_build_agent_request(const char* model, const char** message_jsons,
                               int msg_count, const char* tools_json);
int json_parse_agent_response(const char* response, char** content_out,
                              ToolCall** tool_calls_out, int* call_count_out,
                              char** raw_assistant_msg_out);
void json_free_tool_calls(ToolCall* calls, int count);

// ============ Tools ============
char* tool_exec(const char* tool_name);
void tool_free(char* output);

// ============ Slurm ============
// Unified JSON-returning Slurm tool
char* slurm_squeue_json(const char* user, const char* partition, const char* state, int limit);
char* slurm_sinfo_json(const char* partition, const char* nodes);
char* slurm_sacct_json(const char* jobid, const char* user,
                       const char* starttime, const char* endtime, int limit);
char* slurm_scontrol_show(const char* jobid, const char* nodename);

// File read tool (JSON-returning, offset/limit in lines, 1-based)
char* read_file_json(const char* path, int offset, int limit);

// Search tool (JSON-returning, inspired by Codex fuzzyFileSearch + grep)
char* search_json(const char* subcmd, const char* query, const char* path,
                  const char* glob, int limit);
char* sbatch_lint_handler(const char* args_json);

// ============ System ============
char* system_get_disk_usage(const char* path);
char* system_get_quota(void);
void system_free(char* info);

// ============ Prompt ============
char* prompt_load_file(const char* name);
char* prompt_build(const char* system_prompt, const char* context, const char* user_question);
void prompt_free(char* prompt);

// ============ Markdown Renderer ============
char* md_render(const char* markdown);
void md_render_free(char* rendered);

typedef struct MdStreamRenderer MdStreamRenderer;
MdStreamRenderer* md_stream_renderer_new(void);
char* md_stream_renderer_feed(MdStreamRenderer* r, const char* chunk);
char* md_stream_renderer_flush(MdStreamRenderer* r);
void md_stream_renderer_free(MdStreamRenderer* r);

// ============ Pager ============
void pager_display(const char* text);

typedef struct PagerStream PagerStream;
PagerStream* pager_stream_open(void);
void pager_stream_write(PagerStream* ps, const char* text);
void pager_stream_close(PagerStream* ps);

// ============ HTTP ============
typedef void (*HttpSseCallback)(const char* delta, void* user_data);
char* http_post_sse(const char* url, const char* headers[], const char* body,
                    size_t body_len, HttpSseCallback on_delta, void* user_data);

// ============ Chat History ============
void chat_history_add(const char* role, const char* content);
void chat_history_clear(void);
char* chat_history_format(void);
void chat_history_free(char* formatted);

// ============ HTTP ============
char* http_post(const char* url, const char* headers[], const char* body, size_t body_len);
void http_free(char* response);

// ============ Knowledge Base ============
int kb_init(const char* kb_path);
char* kb_search(const char* query, int top_k);
char* kb_search_budget(const char* query, int top_k, int max_chars);
char* kb_multisearch(char** queries, int n_queries, int top_k, const char* filter);
void kb_free(void);

// ============ MCP ============
typedef struct {
    char* name;
    char* description;
    char* input_schema;  // JSON schema string
} McpTool;

typedef struct {
    char* cmd;
    char** args;
    int arg_count;
    int pid;
    int stdin_fd;
    int stdout_fd;
    int stderr_fd;
    McpTool* tools;
    int tool_count;
} McpServer;

int mcp_init(void);
McpTool* mcp_list_tools(int* count);
char* mcp_call_tool(const char* server_name, const char* tool_name, const char* arguments_json);
void mcp_register_tools(void);
void mcp_free(void);

// ============ Ripgrep Search ============
int rg_init(const char* kb_path);
char* rg_search(const char* query, int top_k);
KBResult* rg_search_results(const char* query, int top_k, int* out_count);
void rg_free_results(KBResult* results, int count);
void rg_free(void);

// ============ Embedding & Vector Search ============
typedef struct {
    float* data;
    int dim;
} Vector;

Vector* embedding_create(const char* text);
void vec_free(Vector* vec);

typedef struct {
    char* text;
    Vector* vec;
} VectorDoc;

int vec_db_init(const char* kb_path);
char* vec_db_search(const char* query, int top_k);
KBResult* vec_db_search_results(const char* query, int top_k, int* out_count, const char* filter);
void vec_db_free_results(KBResult* results, int count);
void vec_db_free(void);
int vec_db_build_index(const char* kb_path);

// ============ Agent ============
#define MAX_AGENT_MESSAGES 64
#define MAX_AGENT_ITERATIONS 10
#define MAX_TOOL_CALLS 8

typedef struct ToolCall {
    char* id;
    char* name;
    char* arguments;
} ToolCall;

typedef struct {
    char* role;
    char* content;
    ToolCall* tool_calls;
    int tool_call_count;
    char* tool_call_id;
} AgentMessage;

typedef char* (*ToolHandler)(const char* args_json);

typedef struct AgentTool {
    char* name;
    char* description;
    char* parameters_json;
    ToolHandler handler;
    int mcp_server_idx;
    char* mcp_tool_name;
} AgentTool;

int agent_init(void);
void agent_register_tool(const char* name, const char* description,
                         const char* parameters_json, ToolHandler handler);
void agent_register_mcp_tool(const char* name, const char* description,
                             const char* parameters_json, int server_idx,
                             const char* mcp_tool_name);
typedef void (*AgentChunkCallback)(const char* chunk, void* user_data);
char* agent_run(const char* user_input);
char* agent_run_stream(const char* user_input, AgentChunkCallback on_chunk,
                       void* user_data);
void agent_free(void);

// ============ Utilities ============
char* strdup_safe(const char* s);
char* malloc_safe(size_t size);
void* realloc_safe(void* ptr, size_t size);
char* snippet_dup(const char* text, size_t max_len);
int is_text_file(const char* name);
char* read_file_content(const char* filepath);
char* exec_shell_cmd(const char* cmd, size_t initial_cap);

#endif // WATCHTOWER_H
