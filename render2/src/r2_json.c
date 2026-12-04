/* render2/src/r2_json.c — a small JSON reader (glTF, the scene manifest, fog.json): the whole document as a tree */
#include "r2_json.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const char *at, *end; int failed; } Reader;

static void skip_space(Reader *r) { while (r->at < r->end && isspace((unsigned char)*r->at)) r->at++; }

static R2Json *parse_value(Reader *r, int depth);

static char *parse_string(Reader *r)
{
    if (r->at >= r->end || *r->at != '"') { r->failed = 1; return NULL; }
    r->at++;
    size_t cap = 16, n = 0;
    char *s = malloc(cap);
    while (s && r->at < r->end && *r->at != '"') {
        char c = *r->at++;
        if (c == '\\' && r->at < r->end) {
            char e = *r->at++;
            switch (e) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'u': {   /* \uXXXX: kept as '?' unless ASCII (names in glTF files are ASCII in practice) */
                unsigned code = 0;
                for (int k = 0; k < 4 && r->at < r->end; k++, r->at++) {
                    char h = *r->at;
                    code = code * 16 + (unsigned)(isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10));
                }
                c = code < 128 ? (char)code : '?';
                break;
            }
            default: c = e; break;
            }
        }
        if (n + 1 >= cap) { cap *= 2; char *g = realloc(s, cap); if (!g) { free(s); s = NULL; break; } s = g; }
        s[n++] = c;
    }
    if (!s || r->at >= r->end) { free(s); r->failed = 1; return NULL; }
    r->at++;
    s[n] = 0;
    return s;
}

static R2Json *make(int type) { R2Json *j = calloc(1, sizeof *j); if (j) j->type = type; return j; }

static int append(R2Json *parent, R2Json *child, char *key)
{
    if (parent->n % 8 == 0) {
        R2Json *g = realloc(parent->kids, sizeof(R2Json) * (size_t)(parent->n + 8));
        char **k = parent->type == R2_JSON_OBJECT ? realloc(parent->keys, sizeof(char *) * (size_t)(parent->n + 8)) : parent->keys;
        if (!g || (parent->type == R2_JSON_OBJECT && !k)) { if (g) parent->kids = g; if (k) parent->keys = k; return 0; }
        parent->kids = g; parent->keys = k;
    }
    parent->kids[parent->n] = *child;
    if (parent->type == R2_JSON_OBJECT) parent->keys[parent->n] = key;
    parent->n++;
    free(child);   /* moved into the parent's array */
    return 1;
}

static R2Json *parse_value(Reader *r, int depth)
{
    skip_space(r);
    if (r->at >= r->end || depth > 128) { r->failed = 1; return NULL; }
    char c = *r->at;
    if (c == '{' || c == '[') {
        int object = c == '{';
        R2Json *j = make(object ? R2_JSON_OBJECT : R2_JSON_ARRAY);
        if (!j) { r->failed = 1; return NULL; }
        r->at++;
        skip_space(r);
        if (r->at < r->end && *r->at == (object ? '}' : ']')) { r->at++; return j; }
        while (!r->failed) {
            char *key = NULL;
            if (object) {
                skip_space(r);
                key = parse_string(r);
                skip_space(r);
                if (!key || r->at >= r->end || *r->at != ':') { free(key); r->failed = 1; break; }
                r->at++;
            }
            R2Json *v = parse_value(r, depth + 1);
            if (!v || !append(j, v, key)) { free(key); if (v) { r2_json_free(v); } r->failed = 1; break; }
            skip_space(r);
            if (r->at < r->end && *r->at == ',') { r->at++; continue; }
            if (r->at < r->end && *r->at == (object ? '}' : ']')) { r->at++; break; }
            r->failed = 1;
        }
        if (r->failed) { r2_json_free(j); return NULL; }
        return j;
    }
    if (c == '"') {
        R2Json *j = make(R2_JSON_STRING);
        if (!j) { r->failed = 1; return NULL; }
        j->str = parse_string(r);
        if (!j->str) { free(j); return NULL; }
        return j;
    }
    if (!strncmp(r->at, "true", 4)) { r->at += 4; R2Json *j = make(R2_JSON_BOOL); if (j) j->num = 1; return j; }
    if (!strncmp(r->at, "false", 5)) { r->at += 5; return make(R2_JSON_BOOL); }
    if (!strncmp(r->at, "null", 4)) { r->at += 4; return make(R2_JSON_NULL); }
    char *after = NULL;
    double v = strtod(r->at, &after);
    if (after == r->at) { r->failed = 1; return NULL; }
    r->at = after;
    R2Json *j = make(R2_JSON_NUMBER);
    if (j) j->num = v;
    return j;
}

R2Json *r2_json_parse(const char *text, size_t length)
{
    Reader r = { text, text + length, 0 };
    R2Json *j = parse_value(&r, 0);
    if (r.failed) { if (j) r2_json_free(j); return NULL; }
    return j;
}

static void free_contents(R2Json *j)
{
    for (int i = 0; i < j->n; i++) {
        free_contents(&j->kids[i]);
        if (j->keys) free(j->keys[i]);
    }
    free(j->kids);
    free(j->keys);
    free(j->str);
}

void r2_json_free(R2Json *j)
{
    if (!j) return;
    free_contents(j);
    free(j);
}

const R2Json *r2_json_get(const R2Json *j, const char *key)
{
    if (!j || j->type != R2_JSON_OBJECT) return NULL;
    for (int i = 0; i < j->n; i++)
        if (!strcmp(j->keys[i], key)) return &j->kids[i];
    return NULL;
}

const R2Json *r2_json_at(const R2Json *j, int index)
{
    if (!j || j->type != R2_JSON_ARRAY || index < 0 || index >= j->n) return NULL;
    return &j->kids[index];
}

double r2_json_number(const R2Json *j, double fallback)
{
    return j && (j->type == R2_JSON_NUMBER || j->type == R2_JSON_BOOL) ? j->num : fallback;
}

int r2_json_int(const R2Json *j, int fallback) { return (int)r2_json_number(j, fallback); }

const char *r2_json_string(const R2Json *j) { return j && j->type == R2_JSON_STRING ? j->str : NULL; }

int r2_json_floats(const R2Json *j, float *out, int count)
{
    if (!j || j->type != R2_JSON_ARRAY) return 0;
    int n = j->n < count ? j->n : count;
    for (int i = 0; i < n; i++) out[i] = (float)r2_json_number(&j->kids[i], 0);
    return n;
}
