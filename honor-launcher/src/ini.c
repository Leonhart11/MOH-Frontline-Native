/* Minimal ini read/write that keeps the file's other lines and comments as they are. */
#include "app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

static int strcasecmp_compat(const char *a, const char *b) { while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) a++, b++; return tolower((unsigned char)*a) - tolower((unsigned char)*b); }

static char *slurp(const char *file, long *n) {
    FILE *f = fopen(file, "rb"); if (!f) { *n = 0; return NULL; }
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    char *d = malloc(*n + 1); *n = (long)fread(d, 1, *n, f); d[*n] = 0; fclose(f); return d;
}
static void trim(char *s) { char *e = s + strlen(s); while (e > s && isspace((unsigned char)e[-1])) *--e = 0; char *b = s; while (isspace((unsigned char)*b)) b++; memmove(s, b, strlen(b) + 1); }

/* find "key" in [sec]: returns offsets of the value (vs, ve) and the section end (se); -1 when missing */
static void find(const char *d, const char *sec, const char *key, long *vs, long *ve, long *se, long *lineend) {
    *vs = *ve = *se = *lineend = -1; int in = 0; const char *p = d;
    while (*p) {
        const char *e = strchr(p, '\n'); if (!e) e = p + strlen(p);
        char line[1100]; long L = e - p; if (L > 1099) L = 1099; memcpy(line, p, L); line[L] = 0; trim(line);
        if (line[0] == '[') {
            if (in) { *se = p - d; return; }
            char name[256]; char *rb = strchr(line, ']'); if (rb) *rb = 0; snprintf(name, sizeof name, "%s", line + 1); trim(name);
            in = !strcasecmp_compat(name, sec);
            if (in) *lineend = (*e ? e + 1 : e) - d;
        } else if (in && line[0] && line[0] != ';' && line[0] != '#') {
            char *eq = strchr(line, '=');
            if (eq) { *eq = 0; char k[256]; snprintf(k, sizeof k, "%s", line); trim(k);
                if (!strcasecmp_compat(k, key)) {
                    const char *q = memchr(p, '=', e - p); q++;
                    while (q < e && (*q == ' ' || *q == '\t')) q++;
                    const char *qe = e; while (qe > q && isspace((unsigned char)qe[-1])) qe--;
                    *vs = q - d; *ve = qe - d; return; } }
            *lineend = (*e ? e + 1 : e) - d;
        }
        p = *e ? e + 1 : e;
    }
    if (in) *se = p - d;
}

void ini_gets(const char *file, const char *sec, const char *key, const char *def, char *out, int cap) {
    long n; char *d = slurp(file, &n); long vs, ve, se, le;
    if (d) find(d, sec, key, &vs, &ve, &se, &le);
    if (!d || vs < 0) snprintf(out, cap, "%s", def);
    else { long L = ve - vs; if (L >= cap) L = cap - 1; memcpy(out, d + vs, L); out[L] = 0; }
    free(d);
}
int ini_geti(const char *file, const char *sec, const char *key, int def) {
    char v[64]; ini_gets(file, sec, key, "", v, sizeof v); if (!v[0]) return def;
    if (!strcasecmp_compat(v, "true")) return 1; if (!strcasecmp_compat(v, "false")) return 0;
    return atoi(v);
}
int ini_set(const char *file, const char *sec, const char *key, const char *val) {
    long n; char *d = slurp(file, &n); if (!d) { d = calloc(1, 1); n = 0; }
    long vs, ve, se, le; find(d, sec, key, &vs, &ve, &se, &le);
    FILE *f = fopen(file, "wb"); if (!f) { free(d); return 0; }
    if (vs >= 0) { fwrite(d, 1, vs, f); fputs(val, f); fputs(d + ve, f); }
    else if (le >= 0) { fwrite(d, 1, le, f); if (le > 0 && d[le - 1] != '\n') fputs("\r\n", f); fprintf(f, "%s=%s\r\n", key, val); fputs(d + le, f); }
    else { fputs(d, f); if (n && d[n - 1] != '\n') fputs("\r\n", f); fprintf(f, "[%s]\r\n%s=%s\r\n", sec, key, val); }
    fclose(f); free(d); return 1;
}
int ini_seti(const char *file, const char *sec, const char *key, int v) { char b[32]; snprintf(b, sizeof b, "%d", v); return ini_set(file, sec, key, b); }
