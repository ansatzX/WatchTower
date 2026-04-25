/**
 * @file sbatch_lint.c
 * @brief sbatch_lint Tool for Script Compliance Checking
 *
 * Reads an sbatch script and the cluster rules file, then returns both as JSON
 * for the Agent LLM to analyze. The LLM performs the actual compliance checking,
 * making the rules flexible and editable without code changes.
 */

#include "watchtower.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char* sbatch_lint_handler(const char* args_json) {
    char* path = extract_string_value(args_json, "path");
    if (!path || !path[0]) {
        free(path);
        return strdup_safe("{\"error\":\"path parameter required\"}");
    }

    // Read the sbatch script
    char* script = read_file_content(path);
    if (!script) {
        free(path);
        return strdup_safe("{\"error\":\"cannot read script file\"}");
    }

    // Read the rules file - try both paths
    char* rules = read_file_content("kb/sbatch_rules.md");
    if (!rules)
        rules = read_file_content("sbatch_rules.md");
    if (!rules) {
        free(script);
        free(path);
        return strdup_safe("{\"error\":\"cannot read rules file (expected at kb/sbatch_rules.md)\"}");
    }

    // Build JSON response with escaped content for LLM analysis
    size_t script_esc_len = strlen(script) * 2 + 16;
    char* script_esc = malloc_safe(script_esc_len);
    json_escape_string(script, script_esc, script_esc_len);

    size_t rules_esc_len = strlen(rules) * 2 + 16;
    char* rules_esc = malloc_safe(rules_esc_len);
    json_escape_string(rules, rules_esc, rules_esc_len);

    size_t path_esc_len = strlen(path) * 2 + 16;
    char* path_esc = malloc_safe(path_esc_len);
    json_escape_string(path, path_esc, path_esc_len);

    size_t cap = script_esc_len + rules_esc_len + path_esc_len + 512;
    char* json = malloc_safe(cap);
    snprintf(json, cap,
        "{\"success\":true,\"path\":\"%s\","
        "\"instruction\":\"Check the following sbatch script against the provided "
        "cluster rules. For each violation, report: rule name, severity, "
        "the offending line(s), and the recommended fix.\","
        "\"script_content\":\"%s\","
        "\"rules_content\":\"%s\"}",
        path_esc, script_esc, rules_esc);

    free(script_esc);
    free(rules_esc);
    free(path_esc);
    free(script);
    free(rules);
    free(path);

    return json;
}
