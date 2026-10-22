/* Minimal flat INI reader/writer: "key = value" lines, '#' or ';' comments. */
#ifndef NH_INI_H
#define NH_INI_H

#include <stddef.h>

typedef struct {
    char key[64];
    char val[128];
} nh_ini_entry_t;

typedef struct {
    nh_ini_entry_t *items;
    int count;
    int cap;
} nh_ini_t;

void nh_ini_init(nh_ini_t *ini);
void nh_ini_free(nh_ini_t *ini);
int nh_ini_load(nh_ini_t *ini, const char *path);
int nh_ini_save(const nh_ini_t *ini, const char *path, const char *header);
const char *nh_ini_get(const nh_ini_t *ini, const char *key, const char *fallback);
int nh_ini_get_int(const nh_ini_t *ini, const char *key, int fallback);
float nh_ini_get_float(const nh_ini_t *ini, const char *key, float fallback);
void nh_ini_set(nh_ini_t *ini, const char *key, const char *val);
void nh_ini_set_int(nh_ini_t *ini, const char *key, int val);
void nh_ini_set_float(nh_ini_t *ini, const char *key, float val);

/* default paths */
const char *nh_config_path(void);   /* $XDG_CONFIG_HOME/nahimic-linux/config.ini */
const char *nh_state_dir(void);     /* $XDG_CACHE_HOME/nahimic-linux */

#endif
