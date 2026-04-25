#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>

#define MAX_SERVERS 8
#define BUFFER_SIZE 8192
#define MAX_MSG_ID 10000

static McpServer* servers = NULL;
static int server_count = 0;
static int next_msg_id = 1;

typedef struct {
    int fd;
    char buf[BUFFER_SIZE];
    size_t pos;
    size_t len;
} ReadBuffer;

static void rb_init(ReadBuffer* rb, int fd) {
    rb->fd = fd;
    rb->pos = 0;
    rb->len = 0;
}

static int rb_read_char(ReadBuffer* rb, char* c) {
    if (rb->pos >= rb->len) {
        // Refill buffer
        ssize_t n = read(rb->fd, rb->buf, BUFFER_SIZE);
        if (n <= 0) {
            return 0; // EOF or error
        }
        rb->pos = 0;
        rb->len = n;
    }
    *c = rb->buf[rb->pos++];
    return 1;
}

// Read a line from a file descriptor, growing buffer as needed
static char* read_line(int fd) {
    ReadBuffer rb;
    rb_init(&rb, fd);

    char* line = NULL;
    size_t capacity = 0;
    size_t size = 0;
    char c;

    while (rb_read_char(&rb, &c)) {
        if (size + 1 > capacity) {
            capacity = capacity ? capacity * 2 : 128;
            line = realloc_safe(line, capacity);
        }
        line[size++] = c;
        if (c == '\n') {
            break;
        }
    }

    if (line) {
        line[size] = '\0';
    }
    return line;
}

// Read JSON-RPC response (handling newlines in JSON)
static char* read_json_response(int fd) {
    ReadBuffer rb;
    rb_init(&rb, fd);

    char* response = NULL;
    size_t capacity = 0;
    size_t size = 0;
    int brace_count = 0;
    int in_string = 0;
    int escaped = 0;
    char c;

    // Skip any leading whitespace/newlines
    while (rb_read_char(&rb, &c)) {
        if (c == '{' || c == '[') {
            break;
        }
    }

    if (c != '{' && c != '[') {
        return NULL;
    }

    // Process the first character
    brace_count = (c == '{') ? 1 : 0;
    if (size + 1 > capacity) {
        capacity = 1024;
        response = malloc_safe(capacity);
    }
    response[size++] = c;

    // Read until balanced braces/brackets
    while (rb_read_char(&rb, &c)) {
        if (size + 1 > capacity) {
            capacity *= 2;
            response = realloc_safe(response, capacity);
        }
        response[size++] = c;

        if (escaped) {
            escaped = 0;
            continue;
        }

        if (c == '\\') {
            escaped = 1;
            continue;
        }

        if (c == '"') {
            in_string = !in_string;
            continue;
        }

        if (!in_string) {
            if (c == '{') brace_count++;
            if (c == '}') brace_count--;
            if (brace_count == 0) {
                break;
            }
        }
    }

    if (response) {
        response[size] = '\0';
    }
    return response;
}

// Send JSON-RPC request and get response
static char* send_jsonrpc_request(McpServer* server, const char* method, const char* params) {
    char request[BUFFER_SIZE];
    int msg_id = next_msg_id++;
    if (next_msg_id > MAX_MSG_ID) next_msg_id = 1;

    // Build JSON-RPC request
    if (params && params[0]) {
        snprintf(request, sizeof(request),
                 "{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":\"%s\",\"params\":%s}\n",
                 msg_id, method, params);
    } else {
        snprintf(request, sizeof(request),
                 "{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":\"%s\"}\n",
                 msg_id, method);
    }

    // Send to server
    size_t len = strlen(request);
    if (write(server->stdin_fd, request, len) != (ssize_t)len) {
        perror("write to mcp server");
        return NULL;
    }

    // Read response
    char* response = read_json_response(server->stdout_fd);

    // Also drain stderr to prevent blocking
    char* stderr_line;
    while ((stderr_line = read_line(server->stderr_fd)) != NULL) {
        fprintf(stderr, "[MCP stderr] %s", stderr_line);
        free(stderr_line);
    }

    return response;
}

// Simple extraction of result from JSON-RPC response
static void parse_tools_list(McpServer* server, const char* result_json);

static char* extract_jsonrpc_result(const char* json) {
    if (!json) return NULL;

    // Look for "result": ...
    const char* result_tag = "\"result\":";
    const char* start = strstr(json, result_tag);
    if (!start) return NULL;
    start += strlen(result_tag);

    // Skip whitespace
    while (*start == ' ' || *start == '\t' || *start == '\n' || *start == '\r') start++;

    // Find matching end
    int brace_count = 0;
    int bracket_count = 0;
    int in_string = 0;
    int escaped = 0;
    const char* end = start;

    if (*start == '{') {
        brace_count = 1;
        end++;
    } else if (*start == '[') {
        bracket_count = 1;
        end++;
    } else if (*start == '"') {
        in_string = 1;
        end++;
    } else {
        // Simple value - find end at , or }
        while (*end && *end != ',' && *end != '}' && *end != ']') end++;
    }

    while (*end && (brace_count > 0 || bracket_count > 0 || in_string)) {
        if (escaped) {
            escaped = 0;
            end++;
            continue;
        }
        if (*end == '\\') {
            escaped = 1;
            end++;
            continue;
        }
        if (*end == '"') {
            in_string = !in_string;
            end++;
            continue;
        }
        if (!in_string) {
            if (*end == '{') brace_count++;
            if (*end == '}') brace_count--;
            if (*end == '[') bracket_count++;
            if (*end == ']') bracket_count--;
        }
        end++;
    }

    size_t len = end - start;
    char* result = malloc_safe(len + 1);
    memcpy(result, start, len);
    result[len] = '\0';
    return result;
}

// Initialize an MCP server
static int init_server(McpServer* server) {
    int stdin_pipe[2];
    int stdout_pipe[2];
    int stderr_pipe[2];

    if (pipe(stdin_pipe) == -1 || pipe(stdout_pipe) == -1 || pipe(stderr_pipe) == -1) {
        perror("pipe");
        return -1;
    }

    pid_t pid = fork();
    if (pid == -1) {
        perror("fork");
        close(stdin_pipe[0]); close(stdin_pipe[1]);
        close(stdout_pipe[0]); close(stdout_pipe[1]);
        close(stderr_pipe[0]); close(stderr_pipe[1]);
        return -1;
    }

    if (pid == 0) {
        // Child process
        close(stdin_pipe[1]);
        close(stdout_pipe[0]);
        close(stderr_pipe[0]);

        dup2(stdin_pipe[0], STDIN_FILENO);
        dup2(stdout_pipe[1], STDOUT_FILENO);
        dup2(stderr_pipe[1], STDERR_FILENO);

        close(stdin_pipe[0]);
        close(stdout_pipe[1]);
        close(stderr_pipe[1]);

        // Build argv
        char** argv = (char**)malloc_safe((server->arg_count + 2) * sizeof(char*));
        argv[0] = server->cmd;
        for (int i = 0; i < server->arg_count; i++) {
            argv[i + 1] = server->args[i];
        }
        argv[server->arg_count + 1] = NULL;

        execvp(server->cmd, argv);
        perror("execvp");
        _exit(1);
    }

    // Parent process
    close(stdin_pipe[0]);
    close(stdout_pipe[1]);
    close(stderr_pipe[1]);

    server->pid = pid;
    server->stdin_fd = stdin_pipe[1];
    server->stdout_fd = stdout_pipe[0];
    server->stderr_fd = stderr_pipe[0];
    server->tools = NULL;
    server->tool_count = 0;

    // Set non-blocking on stderr
    int flags = fcntl(server->stderr_fd, F_GETFL, 0);
    if (flags != -1) {
        fcntl(server->stderr_fd, F_SETFL, flags | O_NONBLOCK);
    }

    // Send initialize request
    char* response = send_jsonrpc_request(server, "initialize", "{}");
    if (!response) {
        fprintf(stderr, "MCP: No response to initialize\n");
        // Continue anyway - some servers might be picky
    } else {
        free(response);
    }

    // Send tools/list request
    response = send_jsonrpc_request(server, "tools/list", NULL);
    if (response) {
        char* result = extract_jsonrpc_result(response);
        if (result) {
            parse_tools_list(server, result);
            free(result);
        }
        free(response);
    }

    return 0;
}

int mcp_init(void) {
    const char* enabled = config_get("mcp.enabled");
    if (!enabled || strcmp(enabled, "true") != 0) {
        return 0; // MCP disabled
    }

    // Count servers from config
    int count = 0;
    char key[256];
    while (1) {
        snprintf(key, sizeof(key), "mcp.servers.%d.cmd", count);
        if (!config_get(key)) break;
        count++;
    }

    if (count == 0) {
        fprintf(stderr, "MCP: No servers configured\n");
        return 0;
    }

    if (count > MAX_SERVERS) {
        count = MAX_SERVERS;
        fprintf(stderr, "MCP: Limiting to %d servers\n", MAX_SERVERS);
    }

    servers = (McpServer*)malloc_safe(count * sizeof(McpServer));
    memset(servers, 0, count * sizeof(McpServer));
    server_count = 0;

    // Initialize each server
    for (int i = 0; i < count; i++) {
        snprintf(key, sizeof(key), "mcp.servers.%d.cmd", i);
        const char* cmd = config_get(key);
        if (!cmd) continue;

        // Count args
        int arg_count = 0;
        while (1) {
            snprintf(key, sizeof(key), "mcp.servers.%d.args.%d", i, arg_count);
            if (!config_get(key)) break;
            arg_count++;
        }

        // Allocate and copy server info
        McpServer* s = &servers[server_count];
        s->cmd = strdup_safe(cmd);
        s->args = NULL;
        s->arg_count = arg_count;

        if (arg_count > 0) {
            s->args = (char**)malloc_safe(arg_count * sizeof(char*));
            for (int j = 0; j < arg_count; j++) {
                snprintf(key, sizeof(key), "mcp.servers.%d.args.%d", i, j);
                s->args[j] = strdup_safe(config_get(key));
            }
        }

        // Initialize the server
        if (init_server(s) == 0) {
            server_count++;
        } else {
            // Cleanup failed server
            free(s->cmd);
            for (int j = 0; j < s->arg_count; j++) {
                free(s->args[j]);
            }
            free(s->args);
        }
    }

    fprintf(stderr, "MCP: Initialized %d servers\n", server_count);
    return 0;
}

McpTool* mcp_list_tools(int* count) {
    *count = 0;
    return NULL; // Tools not fully implemented yet
}

char* mcp_call_tool(const char* server_name, const char* tool_name, const char* arguments_json) {
    (void)server_name; // For now, use first server

    if (server_count == 0) {
        fprintf(stderr, "MCP: No servers available\n");
        return NULL;
    }

    McpServer* server = &servers[0]; // Use first server

    char params[BUFFER_SIZE];
    if (arguments_json && arguments_json[0]) {
        snprintf(params, sizeof(params), "{\"name\":\"%s\",\"arguments\":%s}", tool_name, arguments_json);
    } else {
        snprintf(params, sizeof(params), "{\"name\":\"%s\"}", tool_name);
    }

    char* response = send_jsonrpc_request(server, "tools/call", params);
    if (!response) {
        return NULL;
    }

    char* result = extract_jsonrpc_result(response);
    free(response);
    return result;
}

void parse_tools_list(McpServer* server, const char* result_json) {
    if (!result_json) return;

    const char* tools_arr = strstr(result_json, "\"tools\"");
    if (!tools_arr) {
        tools_arr = result_json;
        if (*tools_arr != '[') return;
    } else {
        tools_arr = strchr(tools_arr, '[');
        if (!tools_arr) return;
    }

    int count = 0;
    const char* p = tools_arr;
    while ((p = strstr(p, "\"name\"")) != NULL) { count++; p++; }
    if (count == 0) return;

    server->tools = (McpTool*)malloc_safe(count * sizeof(McpTool));
    server->tool_count = 0;

    p = tools_arr;
    for (int i = 0; i < count; i++) {
        const char* name_tag = strstr(p, "\"name\"");
        if (!name_tag) break;
        const char* name_start = strchr(name_tag + 6, '"');
        if (!name_start) break;
        name_start++;
        const char* name_end = strchr(name_start, '"');
        if (!name_end) break;

        McpTool* tool = &server->tools[server->tool_count];
        size_t name_len = name_end - name_start;
        tool->name = malloc_safe(name_len + 1);
        memcpy(tool->name, name_start, name_len);
        tool->name[name_len] = '\0';

        const char* desc_tag = strstr(name_end, "\"description\"");
        tool->description = NULL;
        if (desc_tag) {
            const char* desc_start = strchr(desc_tag + 13, '"');
            if (desc_start) {
                desc_start++;
                const char* desc_end = strchr(desc_start, '"');
                if (desc_end) {
                    size_t desc_len = desc_end - desc_start;
                    tool->description = malloc_safe(desc_len + 1);
                    memcpy(tool->description, desc_start, desc_len);
                    tool->description[desc_len] = '\0';
                }
            }
        }
        if (!tool->description) {
            tool->description = strdup_safe("");
        }

        const char* schema_tag = strstr(name_end, "\"inputSchema\"");
        tool->input_schema = NULL;
        if (schema_tag) {
            const char* schema_start = strchr(schema_tag + 13, '{');
            if (schema_start) {
                int depth = 1;
                const char* se = schema_start + 1;
                while (*se && depth > 0) {
                    if (*se == '{') depth++;
                    if (*se == '}') depth--;
                    se++;
                }
                size_t schema_len = se - schema_start;
                tool->input_schema = malloc_safe(schema_len + 1);
                memcpy(tool->input_schema, schema_start, schema_len);
                tool->input_schema[schema_len] = '\0';
            }
        }

        server->tool_count++;
        p = name_end;
    }

    fprintf(stderr, "[MCP] Parsed %d tools\n", server->tool_count);
}

void mcp_register_tools(void) {
    for (int i = 0; i < server_count; i++) {
        McpServer* s = &servers[i];
        for (int j = 0; j < s->tool_count; j++) {
            McpTool* t = &s->tools[j];
            agent_register_mcp_tool(t->name, t->description,
                                    t->input_schema, i, t->name);
            fprintf(stderr, "[MCP] Registered tool: %s\n", t->name);
        }
    }
}

void mcp_free(void) {
    for (int i = 0; i < server_count; i++) {
        McpServer* s = &servers[i];

        // Send shutdown notification
        send_jsonrpc_request(s, "shutdown", NULL);

        // Close pipes
        close(s->stdin_fd);
        close(s->stdout_fd);
        close(s->stderr_fd);

        // Wait for process
        if (s->pid > 0) {
            kill(s->pid, SIGTERM);
            waitpid(s->pid, NULL, 0);
        }

        // Free tools
        for (int j = 0; j < s->tool_count; j++) {
            free(s->tools[j].name);
            free(s->tools[j].description);
            free(s->tools[j].input_schema);
        }
        free(s->tools);

        // Free command and args
        free(s->cmd);
        for (int j = 0; j < s->arg_count; j++) {
            free(s->args[j]);
        }
        free(s->args);
    }

    free(servers);
    servers = NULL;
    server_count = 0;
}
