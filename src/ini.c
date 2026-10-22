#define _POSIX_C_SOURCE 200809L
#include "ini.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

void nh_ini_init(nh_ini_t *ini) { memset(ini, 0, sizeof(*ini)); }

void nh_ini_free(nh_ini_t *ini)
{
    free(ini->items);
    memset(ini, 0, sizeof(*ini));
}

static void ini_reserve(nh_ini_t *ini, int extra)
{
    if (ini->count + extra <= ini->cap) return;
    int cap = ini->cap ? ini->cap * 2 : 32;
    while (cap < ini->count + extra) cap *= 2;
    ini->items = realloc(ini->items, (size_t)cap * sizeof(*ini->items));
    ini->cap = cap;
}

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

int nh_ini_load(nh_ini_t *ini, const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';' || *s == '[' || *s == '}') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = trim(s);
        char *val = trim(eq + 1);
        nh_ini_set(ini, key, val);
    }
    fclose(f);
    return 0;
}

int nh_ini_save(const nh_ini_t *ini, const char *path, const char *header)
{
    /* make sure the parent directory exists */
    char dir[512];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = 0;
        if (dir[0]) mkdir(dir, 0755);
    }

    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    if (header) fprintf(f, "# %s\n", header);
    for (int i = 0; i < ini->count; i++)
        fprintf(f, "%s = %s\n", ini->items[i].key, ini->items[i].val);
    fclose(f);
    return rename(tmp, path);
}

static int find(const nh_ini_t *ini, const char *key)
{
    for (int i = 0; i < ini->count; i++)
        if (!strcmp(ini->items[i].key, key)) return i;
    return -1;
}

const char *nh_ini_get(const nh_ini_t *ini, const char *key, const char *fallback)
{
    int i = find(ini, key);
    return i < 0 ? fallback : ini->items[i].val;
}

int nh_ini_get_int(const nh_ini_t *ini, const char *key, int fallback)
{
    const char *v = nh_ini_get(ini, key, NULL);
    return v ? atoi(v) : fallback;
}

float nh_ini_get_float(const nh_ini_t *ini, const char *key, float fallback)
{
    const char *v = nh_ini_get(ini, key, NULL);
    return v ? strtof(v, NULL) : fallback;
}

void nh_ini_set(nh_ini_t *ini, const char *key, const char *val)
{
    int i = find(ini, key);
    if (i < 0) {
        ini_reserve(ini, 1);
        i = ini->count++;
        snprintf(ini->items[i].key, sizeof ini->items[i].key, "%s", key);
    }
    snprintf(ini->items[i].val, sizeof ini->items[i].val, "%s", val);
}

void nh_ini_set_int(nh_ini_t *ini, const char *key, int val)
{
    char buf[32];
    snprintf(buf, sizeof buf, "%d", val);
    nh_ini_set(ini, key, buf);
}

void nh_ini_set_float(nh_ini_t *ini, const char *key, float val)
{
    char buf[32];
    snprintf(buf, sizeof buf, "%.4f", val);
    nh_ini_set(ini, key, buf);
}

const char *nh_config_path(void)
{
    static char path[512];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && *xdg)
        snprintf(path, sizeof path, "%s/nahimic-linux/config.ini", xdg);
    else
        snprintf(path, sizeof path, "%s/.config/nahimic-linux/config.ini", home ? home : ".");
    return path;
}

const char *nh_state_dir(void)
{
    static char path[512];
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    if (xdg && *xdg)
        snprintf(path, sizeof path, "%s/nahimic-linux", xdg);
    else
        snprintf(path, sizeof path, "%s/.cache/nahimic-linux", home ? home : ".");
    return path;
}
