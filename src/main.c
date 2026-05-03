/**
 * @file main.c
 * @brief Watchtower CLI Main Entry Point
 *
 * Interactive command-line interface for the Watchtower HPC assistant.
 * Features:
 * - Interactive chat with AI agent
 * - Markdown rendering with ANSI colors
 * - Scrollable output with pager (scrollbar support)
 * - Conversation history
 * - Slash commands for system status and configuration
 * - Signal handling for graceful shutdown
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <libgen.h>
#include <limits.h>
#include "watchtower.h"

// Read all of stdin into a dynamically allocated string
static char* read_stdin(void) {
    size_t cap = 4096;
    size_t len = 0;
    char* buf = malloc(cap);
    if (!buf) return NULL;

    int ch;
    while ((ch = fgetc(stdin)) != EOF) {
        if (len + 1 >= cap) {
            cap *= 2;
            char* tmp = realloc(buf, cap);
            if (!tmp) { free(buf); return NULL; }
            buf = tmp;
        }
        buf[len++] = (char)ch;
    }
    buf[len] = '\0';
    return buf;
}

#ifdef USE_READLINE
#include <readline/readline.h>
#include <readline/history.h>
#endif

#define MAX_HISTORY 100
#define INPUT_BUFFER_SIZE 8192

#define COLOR_RESET   "\033[0m"
#define COLOR_RED     "\033[31m"
#define COLOR_GREEN   "\033[32m"
#define COLOR_YELLOW  "\033[33m"
#define COLOR_BLUE    "\033[34m"
#define COLOR_MAGENTA "\033[35m"
#define COLOR_CYAN    "\033[36m"
#define COLOR_BOLD    "\033[1m"
#define COLOR_DIM     "\033[2m"

volatile sig_atomic_t keep_running = 1;

// State bundle for streaming agent output through pager + md_renderer
typedef struct {
    PagerStream*       ps;
    MdStreamRenderer*  mr;
    int                header_printed;
} StreamCtx;

static void stream_on_chunk(const char* chunk, void* user_data) {
    StreamCtx* ctx = (StreamCtx*)user_data;
    char* rendered = md_stream_renderer_feed(ctx->mr, chunk);
    if (rendered) {
        if (!ctx->header_printed) {
            pager_stream_write(ctx->ps, COLOR_BOLD COLOR_GREEN "assistant" COLOR_RESET "\n");
            ctx->header_printed = 1;
        }
        pager_stream_write(ctx->ps, rendered);
        free(rendered);
    }
}

static void handle_sigint(int sig) {
    (void)sig;
    keep_running = 0;
    printf("\n");
}

static void print_help(void) {
    printf(COLOR_BOLD COLOR_CYAN "Watchtower" COLOR_RESET " - Interactive AI Assistant\n\n");
    printf("Commands:\n");
    printf("  " COLOR_GREEN "/help"     COLOR_RESET "     - Show this help message\n");
    printf("  " COLOR_GREEN "/status"   COLOR_RESET "   - Show system status\n");
    printf("  " COLOR_GREEN "/config"   COLOR_RESET "   - Show configuration\n");
    printf("  " COLOR_GREEN "/history"  COLOR_RESET "  - Show conversation history\n");
    printf("  " COLOR_GREEN "/clear"    COLOR_RESET "   - Clear conversation history\n");
    printf("  " COLOR_GREEN "/build-index" COLOR_RESET " - Build/rebuild vector database index\n");
    printf("  " COLOR_GREEN "/exit"     COLOR_RESET "     - Exit the program\n");
    printf("\n");
    printf("Or just type your question to chat with the AI.\n");
    printf("Markdown in AI replies is automatically rendered.\n");
    printf("Long replies automatically open a scrollable pager.\n\n");
}

static void print_cmd(const char* cmd) {
    FILE* fp = popen(cmd, "r");
    if (!fp) { printf("(command failed)\n\n"); return; }
    char buf[4096];
    while (fgets(buf, sizeof(buf), fp)) printf("%s", buf);
    pclose(fp);
    printf("\n");
}

static void print_status(void) {
    printf(COLOR_BOLD COLOR_YELLOW "=== System Status ===" COLOR_RESET "\n\n");

    printf(COLOR_BLUE "--- Slurm Nodes ---" COLOR_RESET "\n");
    print_cmd("sinfo -h -N -o '%N %T %C %m %D' 2>/dev/null || echo 'sinfo not available'");

    printf(COLOR_BLUE "--- Slurm Queue ---" COLOR_RESET "\n");
    print_cmd("squeue -h -o '%i %P %u %T %L %M' 2>/dev/null || echo 'squeue not available'");

    printf(COLOR_BLUE "--- Disk Usage ---" COLOR_RESET "\n");
    char* disk = system_get_disk_usage("/");
    if (disk) {
        printf("%s\n", disk);
        system_free(disk);
    } else {
        printf("No disk info available\n\n");
    }
}

static void print_config(void) {
    printf(COLOR_BOLD COLOR_YELLOW "=== Configuration ===" COLOR_RESET "\n\n");
    const char* keys[] = {"api.url", "api.model", "api.key", "mcp.enabled", NULL};
    for (int i = 0; keys[i]; i++) {
        const char* val = config_get(keys[i]);
        if (strcmp(keys[i], "api.key") == 0 && val && val[0]) {
            printf("%s = " COLOR_GREEN "***" COLOR_RESET "\n", keys[i]);
        } else {
            printf("%s = " COLOR_CYAN "%s" COLOR_RESET "\n", keys[i], val ? val : "(not set)");
        }
    }

    const char* mcp_enabled = config_get("mcp.enabled");
    if (mcp_enabled && strcmp(mcp_enabled, "true") == 0) {
        printf("\n" COLOR_MAGENTA "MCP Servers:" COLOR_RESET "\n");
        char key[256];
        int count = 0;
        while (1) {
            snprintf(key, sizeof(key), "mcp.servers.%d.cmd", count);
            const char* cmd = config_get(key);
            if (!cmd) break;
            printf("  [" COLOR_YELLOW "%d" COLOR_RESET "] %s\n", count, cmd);
            count++;
        }
        if (count == 0) {
            printf("  (none configured)\n");
        }
    }
    printf("\n");
}

static void show_history(void) {
    char* formatted = chat_history_format();
    if (formatted) {
        pager_display(formatted);
        chat_history_free(formatted);
    } else {
        printf(COLOR_DIM "No conversation history yet.\n" COLOR_RESET "\n");
    }
}

// Get the directory containing the executable
static char* get_exe_dir(const char* argv0) {
    char exe_path[PATH_MAX];
    ssize_t len = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
    if (len > 0) {
        exe_path[len] = '\0';
        char* dir = dirname(exe_path);
        return strdup_safe(dir);
    }
    // Fallback: try to resolve argv[0]
    if (argv0[0] == '/') {
        char* copy = strdup_safe(argv0);
        char* dir = dirname(copy);
        char* result = strdup_safe(dir);
        free(copy);
        return result;
    }
    return NULL;
}

int main(int argc, char* argv[]) {
    // Detect executable directory for path resolution
    char* exe_dir = get_exe_dir(argv[0]);
    if (exe_dir) {
        config_set_exe_dir(exe_dir);
        free(exe_dir);
    }

    // --quick / -q: one-shot agent question, prints answer and exits
    if (argc > 2 && (strcmp(argv[1], "--quick") == 0 || strcmp(argv[1], "-q") == 0)) {
        if (config_load_defaults() != 0) {
            fprintf(stderr, "Error: Could not load config\n");
            return 1;
        }
        char* kb_path = config_resolve_path("paths.kb_dir");
        kb_init(kb_path ? kb_path : "./kb");
        free(kb_path);
        agent_init();
        mcp_init();
        mcp_register_tools();

        printf("Asking: %s\n\n", argv[2]);
        char* response = agent_run(argv[2]);
        if (response && response[0]) {
            char* rendered = md_render(response);
            printf("%s\n", rendered);
            md_render_free(rendered);
            free(response);
        } else {
            fprintf(stderr, "Error: No response from agent\n");
            free(response);
        }
        kb_free();
        agent_free();
        mcp_free();
        config_free();
        return response ? 0 : 1;
    }

    if (argc > 1 && strcmp(argv[1], "--index") == 0) {
        printf("Building vector index...\n");
        if (config_load_defaults() != 0) {
            fprintf(stderr, "Error: Could not load config\n");
            return 1;
        }
        char* kb_path = config_resolve_path("paths.kb_dir");
        if (!kb_path) {
            fprintf(stderr, "Error: paths.kb_dir not configured\n");
            config_free();
            return 1;
        }
        int ret = vec_db_build_index(kb_path);
        free(kb_path);
        config_free();
        return ret;
    }

    // --message mode: one-shot analysis, reads stdin as file content
    if (argc > 2 && strcmp(argv[1], "--message") == 0) {
        if (config_load_defaults() != 0) {
            fprintf(stderr, "Error: Could not load config\n");
            return 1;
        }

        char* kb_path = config_resolve_path("paths.kb_dir");
        kb_init(kb_path ? kb_path : "./kb");
        free(kb_path);

        agent_init();
        mcp_init();
        mcp_register_tools();

        char* content = read_stdin();
        if (!content) {
            fprintf(stderr, "Error: Could not read stdin\n");
            kb_free();
            agent_free();
            mcp_free();
            config_free();
            return 1;
        }

        // Build prompt: file content + user question
        const char* prompt = argv[2];
        char* full_prompt = malloc_safe(strlen(content) + strlen(prompt) + 256);
        snprintf(full_prompt, strlen(content) + strlen(prompt) + 256,
                 "请分析以下文件内容，然后回答我的问题。\n\n"
                 "```\n%s\n```\n\n问题：%s",
                 content, prompt);

        char* response = agent_run(full_prompt);
        if (response) {
            printf("%s\n", response);
            free(response);
        } else {
            fprintf(stderr, "Error: No response from agent\n");
        }

        free(full_prompt);
        free(content);
        kb_free();
        agent_free();
        mcp_free();
        config_free();
        return response ? 0 : 1;
    }

    printf(COLOR_BOLD COLOR_CYAN "Watchtower" COLOR_RESET " " COLOR_DIM "v2.0" COLOR_RESET "\n\n");

    if (config_load_defaults() != 0) {
        fprintf(stderr, COLOR_YELLOW "Warning: Could not load config file" COLOR_RESET "\n");
    }

    char* kb_path = config_resolve_path("paths.kb_dir");
    kb_init(kb_path ? kb_path : "./kb");
    free(kb_path);
    mcp_init();
    agent_init();
    mcp_register_tools();

    signal(SIGINT, handle_sigint);

#ifdef USE_READLINE
    using_history();
    stifle_history(MAX_HISTORY);
#endif

    printf(COLOR_GREEN "Welcome to Watchtower!" COLOR_RESET "\n");
    printf(COLOR_DIM "Type /help for commands. Long replies open a scrollable pager.\n" COLOR_RESET "\n");

    while (keep_running) {
        char* line = NULL;

#ifdef USE_READLINE
        line = readline(COLOR_BOLD COLOR_MAGENTA "you" COLOR_RESET COLOR_DIM " › " COLOR_RESET);
        if (!line) break;
#else
        char buffer[INPUT_BUFFER_SIZE];
        printf(COLOR_BOLD COLOR_MAGENTA "you" COLOR_RESET COLOR_DIM " › " COLOR_RESET);
        fflush(stdout);
        if (!fgets(buffer, sizeof(buffer), stdin)) break;

        size_t len = strlen(buffer);
        if (len > 0 && buffer[len - 1] == '\n') {
            buffer[len - 1] = '\0';
        }
        line = strdup_safe(buffer);
#endif

        if (*line) {
#ifdef USE_READLINE
            add_history(line);
#endif

            if (strcmp(line, "/help") == 0) {
                print_help();
            } else if (strcmp(line, "/status") == 0) {
                print_status();
            } else if (strcmp(line, "/config") == 0) {
                print_config();
            } else if (strcmp(line, "/history") == 0) {
                show_history();
            } else if (strcmp(line, "/clear") == 0) {
                chat_history_clear();
                printf(COLOR_DIM "History cleared.\n" COLOR_RESET "\n");
            } else if (strcmp(line, "/build-index") == 0) {
                printf(COLOR_YELLOW "Building vector index...\n" COLOR_RESET);
                int ret = vec_db_build_index("kb");
                if (ret == 0) {
                    printf(COLOR_GREEN "Vector index built successfully.\n" COLOR_RESET "\n");
                } else {
                    printf(COLOR_RED "Failed to build vector index.\n" COLOR_RESET "\n");
                }
            } else if (strcmp(line, "/exit") == 0) {
                free(line);
                break;
            } else if (line[0] == '/') {
                printf(COLOR_RED "Unknown command:" COLOR_RESET " %s\n", line);
                printf("Type " COLOR_CYAN "/help" COLOR_RESET " for available commands.\n");
            } else {
                // Chat mode with streaming
                chat_history_add("user", line);

                StreamCtx ctx;
                ctx.ps = pager_stream_open();
                ctx.mr = md_stream_renderer_new();
                ctx.header_printed = 0;

                // Header is deferred — stream_on_chunk prints it on first output
                char* response = agent_run_stream(line, stream_on_chunk, &ctx);

                int has_response = response && response[0];
                if (has_response) {
                    char* remaining = md_stream_renderer_flush(ctx.mr);
                    if (remaining) {
                        if (!ctx.header_printed) {
                            pager_stream_write(ctx.ps, COLOR_BOLD COLOR_GREEN "assistant" COLOR_RESET "\n");
                            ctx.header_printed = 1;
                        }
                        pager_stream_write(ctx.ps, remaining);
                        free(remaining);
                    }
                    chat_history_add("assistant", response);
                    free(response);
                } else if (response) {
                    free(response);
                }
                if (!ctx.header_printed && !has_response) {
                    printf(COLOR_RED "Sorry, I couldn't get a response.\n\n" COLOR_RESET);
                }

                md_stream_renderer_free(ctx.mr);
                pager_stream_close(ctx.ps);
            }
        }

        free(line);
    }

    printf(COLOR_CYAN "Goodbye!" COLOR_RESET "\n");

    chat_history_clear();
    agent_free();
    mcp_free();
    kb_free();
    config_free();

    return 0;
}
