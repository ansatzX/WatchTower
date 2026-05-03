#define _GNU_SOURCE
#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <limits.h>
#include <unistd.h>

// ============================================================================
// Helpers
// ============================================================================

static int validate_slurm_id(const char* s) {
    if (!s || !s[0]) return 1;
    for (const char* p = s; *p; p++) {
        // Only allow safe alphanumeric characters and a limited set of punctuation
        // No shell metacharacters allowed!
        if (!isalnum((unsigned char)*p) &&
            *p != '_' && *p != '-' && *p != '.' &&
            *p != '/' && *p != ':')
            return 0;
        // Also disallow any whitespace
        if (isspace((unsigned char)*p))
            return 0;
    }
    return 1;
}

static int verify_slurm_binary(const char* name) {
    // Search PATH for the binary
    char* path_env = getenv("PATH");
    char* path_to_resolve = NULL;

    if (path_env) {
        char* path_copy = strdup_safe(path_env);
        char* dir = strtok(path_copy, ":");
        while (dir) {
            char candidate[PATH_MAX];
            snprintf(candidate, sizeof(candidate), "%s/%s", dir, name);
            if (access(candidate, X_OK) == 0) {
                path_to_resolve = strdup_safe(candidate);
                break;
            }
            dir = strtok(NULL, ":");
        }
        free(path_copy);
    }

    if (!path_to_resolve) {
        const char* std_dirs[] = {"/usr/bin", "/usr/sbin", "/opt/slurm", NULL};
        for (int i = 0; std_dirs[i]; i++) {
            char candidate[PATH_MAX];
            snprintf(candidate, sizeof(candidate), "%s/%s", std_dirs[i], name);
            if (access(candidate, X_OK) == 0) {
                path_to_resolve = strdup_safe(candidate);
                break;
            }
        }
    }

    if (!path_to_resolve)
        return -1;

    char resolved[PATH_MAX];
    if (!realpath(path_to_resolve, resolved)) {
        free(path_to_resolve);
        return -1;
    }
    free(path_to_resolve);

    // Allowed directory prefixes
    const char* allowed[] = {"/usr/bin/", "/usr/sbin/", "/opt/slurm/", NULL};
    for (int i = 0; allowed[i]; i++) {
        size_t plen = strlen(allowed[i]);
        if (strncmp(resolved, allowed[i], plen) == 0)
            return 0;
    }

    fprintf(stderr, "Security: slurm binary '%s' resolves to '%s' — NOT in allowed dirs\n",
            name, resolved);
    return -1;
}

// ============================================================================
// JSON-returning Slurm tools
// ============================================================================

char* slurm_squeue_json(const char* user, const char* partition,
                        const char* state, int limit) {
    (void)limit;
    if (!validate_slurm_id(user) || !validate_slurm_id(partition) ||
        !validate_slurm_id(state))
        return strdup_safe("{\"error\":\"invalid parameter\"}");

    if (verify_slurm_binary("squeue") != 0)
        return strdup_safe("{\"error\":\"squeue binary not found or not in allowed path\"}");

    char cmd[1024];
    int off = snprintf(cmd, sizeof(cmd), "squeue --json");
    if (user && user[0])
        off += snprintf(cmd + off, sizeof(cmd) - off, " --user=%s", user);
    if (partition && partition[0])
        off += snprintf(cmd + off, sizeof(cmd) - off, " --partition=%s", partition);
    if (state && state[0])
        off += snprintf(cmd + off, sizeof(cmd) - off, " --states=%s", state);
    snprintf(cmd + off, sizeof(cmd) - off, " 2>/dev/null");

    char* out = exec_shell_cmd(cmd, 65536);
    if (!out || !out[0]) {
        free(out);
        return strdup_safe("{\"jobs\":[],\"error\":\"squeue returned no output\"}");
    }
    if (out[0] != '{' && out[0] != '[') {
        free(out);
        return strdup_safe("{\"error\":\"squeue did not return JSON. Slurm >= 20.11 required\"}");
    }
    return out;
}

char* slurm_sinfo_json(const char* partition, const char* nodes) {
    if (!validate_slurm_id(partition) || !validate_slurm_id(nodes))
        return strdup_safe("{\"error\":\"invalid parameter\"}");

    if (verify_slurm_binary("sinfo") != 0)
        return strdup_safe("{\"error\":\"sinfo binary not found or not in allowed path\"}");

    char cmd[1024];
    int off = snprintf(cmd, sizeof(cmd), "sinfo --json");
    if (partition && partition[0])
        off += snprintf(cmd + off, sizeof(cmd) - off, " --partition=%s", partition);
    if (nodes && nodes[0])
        off += snprintf(cmd + off, sizeof(cmd) - off, " --nodes=%s", nodes);
    snprintf(cmd + off, sizeof(cmd) - off, " 2>/dev/null");

    char* out = exec_shell_cmd(cmd, 65536);
    if (!out || !out[0]) {
        free(out);
        return strdup_safe("{\"nodes\":[],\"error\":\"sinfo returned no output\"}");
    }
    if (out[0] != '{' && out[0] != '[') {
        free(out);
        return strdup_safe("{\"error\":\"sinfo did not return JSON. Slurm >= 20.11 required\"}");
    }
    return out;
}

char* slurm_sacct_json(const char* jobid, const char* user,
                       const char* starttime, const char* endtime, int limit) {
    (void)limit;
    if (!validate_slurm_id(jobid) || !validate_slurm_id(user) ||
        !validate_slurm_id(starttime) || !validate_slurm_id(endtime))
        return strdup_safe("{\"error\":\"invalid parameter\"}");

    if (verify_slurm_binary("sacct") != 0)
        return strdup_safe("{\"error\":\"sacct binary not found or not in allowed path\"}");

    char cmd[2048];
    int off = snprintf(cmd, sizeof(cmd), "sacct --json");
    if (jobid && jobid[0])
        off += snprintf(cmd + off, sizeof(cmd) - off, " --jobs=%s", jobid);
    if (user && user[0])
        off += snprintf(cmd + off, sizeof(cmd) - off, " --user=%s", user);
    if (starttime && starttime[0])
        off += snprintf(cmd + off, sizeof(cmd) - off, " --starttime=%s", starttime);
    if (endtime && endtime[0])
        off += snprintf(cmd + off, sizeof(cmd) - off, " --endtime=%s", endtime);
    snprintf(cmd + off, sizeof(cmd) - off, " 2>/dev/null");

    char* out = exec_shell_cmd(cmd, 65536);
    if (!out || !out[0]) {
        free(out);
        return strdup_safe("{\"jobs\":[],\"error\":\"sacct returned no output or no records\"}");
    }
    if (out[0] != '{' && out[0] != '[') {
        free(out);
        return strdup_safe("{\"error\":\"sacct did not return JSON. Slurm >= 22.05 required\"}");
    }
    return out;
}

char* slurm_scontrol_show(const char* jobid, const char* nodename) {
    if (!validate_slurm_id(jobid) || !validate_slurm_id(nodename))
        return strdup_safe("{\"error\":\"invalid parameter\"}");

    // WARNING: This function passes validated user input to scontrol.
    // The validation is very strict: only alphanumeric, _, -, ., /, : allowed,
    // and NO whitespace or shell metacharacters. This makes it safe.

    char cmd[1024];
    if (jobid && jobid[0]) {
        snprintf(cmd, sizeof(cmd), "scontrol show job %s --json 2>/dev/null", jobid);
        char* out = exec_shell_cmd(cmd, 65536);
        if (out && (out[0] == '{' || out[0] == '[')) return out;
        free(out);
        snprintf(cmd, sizeof(cmd), "scontrol show job %s 2>/dev/null", jobid);
    } else if (nodename && nodename[0]) {
        snprintf(cmd, sizeof(cmd), "scontrol show node %s --json 2>/dev/null", nodename);
        char* out = exec_shell_cmd(cmd, 65536);
        if (out && (out[0] == '{' || out[0] == '[')) return out;
        free(out);
        snprintf(cmd, sizeof(cmd), "scontrol show node %s 2>/dev/null", nodename);
    } else {
        return strdup_safe("{\"error\":\"jobid or nodename required\"}");
    }

    char* out = exec_shell_cmd(cmd, 65536);
    if (!out || !out[0]) {
        free(out);
        return strdup_safe("{\"error\":\"scontrol not available or item not found\"}");
    }

    // Wrap raw scontrol output in JSON
    size_t esc_len = strlen(out) * 2 + 16;
    char* esc = malloc_safe(esc_len);
    json_escape_string(out, esc, esc_len);

    size_t cap = esc_len + 64;
    char* json = malloc_safe(cap);
    snprintf(json, cap, "{\"raw\":\"%s\"}", esc);

    free(esc);
    free(out);
    return json;
}
