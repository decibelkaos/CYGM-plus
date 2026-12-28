/*
 * The export file (spec D.1, SET-4's pure half): {"schema":2,"settings":{...}} over the rows
 * marked CYGM_SF_EXPORT. Pure; the import side and the file transports come in W3.
 */
#include <stdio.h>
#include <string.h>

#include "settings_schema.h"

typedef struct {
    char  *buf;
    size_t n;
    size_t len;   /* the full length, even past n */
} out_t;

static void put(out_t *o, const char *s, size_t k)
{
    for (size_t i = 0; i < k; i++, o->len++) {
        if (o->len + 1 < o->n) o->buf[o->len] = s[i];
    }
}

static void puts_(out_t *o, const char *s)
{
    put(o, s, strlen(s));
}

static void put_json_string(out_t *o, const char *s)
{
    put(o, "\"", 1);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\') {
            char esc[2] = {'\\', (char)*p};
            put(o, esc, 2);
        } else if (*p < 0x20) {
            char esc[8];
            snprintf(esc, sizeof(esc), "\\u%04x", *p);
            puts_(o, esc);
        } else {
            put(o, (const char *)p, 1);
        }
    }
    put(o, "\"", 1);
}

size_t ss_export(const ss_values_t *v, char *buf, size_t n)
{
    out_t o = {buf, n, 0};
    puts_(&o, "{\"schema\":2,\"settings\":{");
    bool first = true;
    for (int i = 0; i < SS_ROWS; i++) {
        const cygm_setting_desc_t *d = &ss_rows[i].d;
        if (!(d->flags & CYGM_SF_EXPORT)) continue;
        if (!first) puts_(&o, ",");
        first = false;
        put_json_string(&o, d->name);
        puts_(&o, ":");
        if (d->type == CYGM_ST_STR) {
            put_json_string(&o, ss_get_s(v, i));
        } else {
            char num[16];
            snprintf(num, sizeof(num), "%ld", (long)v->i[i]);
            puts_(&o, num);
        }
    }
    puts_(&o, "}}");
    if (n > 0) buf[o.len < n ? o.len : n - 1] = '\0';
    return o.len;
}
