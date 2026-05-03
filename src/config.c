#include "watchtower.h"
#include "toml.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <sys/stat.h>

#define MAX_CONFIG_KEYS 128

typedef struct {
    char* key;
    char* value;
} ConfigEntry;

static ConfigEntry* config_entries = NULL;
static int config_count = 0;
static int config_capacity = 0;

static void config_set(const char* key, const char* value) {
    for (int i = 0; i < config_count; i++) {
        if (strcmp(config_entries[i].key, key) == 0) {
            free(config_entries[i].value);
            config_entries[i].value = strdup_safe(value);
            return;
        }
    }
    if (config_count >= config_capacity) {
        config_capacity = config_capacity ? config_capacity * 2 : 32;
        config_entries = realloc_safe(config_entries, config_capacity * sizeof(ConfigEntry));
    }
    config_entries[config_count].key = strdup_safe(key);
    config_entries[config_count].value = strdup_safe(value);
    config_count++;
}

static void process_array(toml_array_t* arr, const char* prefix);

static void process_table(toml_table_t* table, const char* prefix) {
    for (int i = 0; ; i++) {
        const char* key = toml_key_in(table, i);
        if (!key) break;

        char full_key[256];
        if (prefix && prefix[0]) {
            snprintf(full_key, sizeof(full_key), "%s.%s", prefix, key);
        } else {
            snprintf(full_key, sizeof(full_key), "%s", key);
        }

        toml_datum_t datum;

        datum = toml_string_in(table, key);
        if (datum.ok) {
            config_set(full_key, datum.u.s);
            free(datum.u.s);
            continue;
        }

        datum = toml_int_in(table, key);
        if (datum.ok) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%lld", (long long)datum.u.i);
            config_set(full_key, buf);
            continue;
        }

        datum = toml_bool_in(table, key);
        if (datum.ok) {
            config_set(full_key, datum.u.b ? "true" : "false");
            continue;
        }

        toml_array_t* arr = toml_array_in(table, key);
        if (arr) {
            process_array(arr, full_key);
            continue;
        }

        toml_table_t* sub = toml_table_in(table, key);
        if (sub) {
            process_table(sub, full_key);
        }
    }
}

static void process_array(toml_array_t* arr, const char* prefix) {
    int nelem = toml_array_nelem(arr);
    char kind = toml_array_kind(arr);

    for (int i = 0; i < nelem; i++) {
        char full_key[256];
        snprintf(full_key, sizeof(full_key), "%s.%d", prefix, i);

        if (kind == 't') {
            toml_table_t* sub = toml_table_at(arr, i);
            if (sub) {
                process_table(sub, full_key);
            }
        } else if (kind == 'v') {
            char type = toml_array_type(arr);
            toml_datum_t datum;

            switch (type) {
                case 's':
                    datum = toml_string_at(arr, i);
                    if (datum.ok) {
                        config_set(full_key, datum.u.s);
                        free(datum.u.s);
                    }
                    break;
                case 'i':
                    datum = toml_int_at(arr, i);
                    if (datum.ok) {
                        char buf[32];
                        snprintf(buf, sizeof(buf), "%lld", (long long)datum.u.i);
                        config_set(full_key, buf);
                    }
                    break;
                case 'b':
                    datum = toml_bool_at(arr, i);
                    if (datum.ok) {
                        config_set(full_key, datum.u.b ? "true" : "false");
                    }
                    break;
            }
        }
    }
}

int config_load(const char* filepath) {
    FILE* fp = fopen(filepath, "r");
    if (!fp) {
        fprintf(stderr, "Could not open config: %s\n", filepath);
        return -1;
    }

    char errbuf[200];
    toml_table_t* conf = toml_parse_file(fp, errbuf, sizeof(errbuf));
    fclose(fp);

    if (!conf) {
        fprintf(stderr, "Config parse error: %s\n", errbuf);
        return -1;
    }

    process_table(conf, "");
    toml_free(conf);
    return 0;
}

const char* config_get(const char* key) {
    for (int i = 0; i < config_count; i++) {
        if (strcmp(config_entries[i].key, key) == 0) {
            if (strcmp(key, "api.key") == 0 &&
                (!config_entries[i].value || !config_entries[i].value[0] ||
                 strcmp(config_entries[i].value, "sk-your-api-key-here") == 0 ||
                 strcmp(config_entries[i].value, "your-api-key-here") == 0)) {
                const char* env_key = getenv("WATCHTOWER_API_KEY");
                if (env_key && env_key[0]) return env_key;
                if (config_entries[i].value &&
                    (strcmp(config_entries[i].value, "sk-your-api-key-here") == 0 ||
                     strcmp(config_entries[i].value, "your-api-key-here") == 0)) {
                    return NULL;
                }
            }
            return config_entries[i].value;
        }
    }
    if (strcmp(key, "api.key") == 0) {
        const char* env_key = getenv("WATCHTOWER_API_KEY");
        if (env_key && env_key[0]) return env_key;
    }
    return NULL;
}

void config_free(void) {
    for (int i = 0; i < config_count; i++) {
        free(config_entries[i].key);
        free(config_entries[i].value);
    }
    free(config_entries);
    config_entries = NULL;
    config_count = 0;
    config_capacity = 0;
}

// Resolve relative paths against the config file's directory or executable's directory
static char* exe_dir = NULL;

// Set the executable directory for path resolution
void config_set_exe_dir(const char* path) {
    free(exe_dir);
    exe_dir = path ? strdup_safe(path) : NULL;
}

// Load configs in layered order: system → user → project.
// Each layer overrides keys from previous layers, so project-local wins.
// Returns 0 if at least one config was loaded, -1 if none found.
int config_load_defaults(void) {
    int loaded = 0;

    // 1. System config (lowest priority)
    if (config_load("/etc/watchtower/config.toml") == 0) loaded++;

    // 2. User config (~/.config/watchtower/config.toml)
    const char* home = getenv("HOME");
    if (home) {
        char user_path[PATH_MAX];
        snprintf(user_path, sizeof(user_path),
                 "%s/.config/watchtower/config.toml", home);
        if (config_load(user_path) == 0) loaded++;
    }

    // 3. Executable-relative config
    if (exe_dir) {
        char exe_path[PATH_MAX];
        snprintf(exe_path, sizeof(exe_path), "%s/config/config.toml", exe_dir);
        if (config_load(exe_path) == 0) loaded++;
    }

    // 4. Project-local config (highest priority, last wins)
    if (config_load("config/config.toml") == 0) loaded++;

    if (loaded == 0) {
        fprintf(stderr, "Config: No config file found in default locations\n");
        return -1;
    }

    fprintf(stderr, "Config: Loaded %d config file(s)\n", loaded);
    return 0;
}

// Resolve a configured path. If relative, make it relative to config dir.
// Returns a newly allocated string (caller must free) or NULL.
char* config_resolve_path(const char* config_key) {
    const char* raw = config_get(config_key);
    if (!raw || !raw[0]) return NULL;

    // Already absolute?
    if (raw[0] == '/') return strdup_safe(raw);

    char resolved[PATH_MAX];

    // Try relative to current directory (realpath checks existence atomically)
    if (realpath(raw, resolved)) return strdup_safe(resolved);

    // Try relative to executable directory
    if (exe_dir) {
        char combined[PATH_MAX];
        snprintf(combined, sizeof(combined), "%s/%s", exe_dir, raw);
        if (realpath(combined, resolved)) return strdup_safe(resolved);
    }

    // Fallback: just return the raw path (may not exist yet)
    return strdup_safe(raw);
}
