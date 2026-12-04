/* render2/src/r2_json.h — a small JSON reader */
#ifndef R2_JSON_H
#define R2_JSON_H

#include <stddef.h>

enum { R2_JSON_NULL, R2_JSON_BOOL, R2_JSON_NUMBER, R2_JSON_STRING, R2_JSON_ARRAY, R2_JSON_OBJECT };

typedef struct R2Json {
    int type;
    double num;
    char *str;
    int n;                 /* children (array items or object members) */
    struct R2Json *kids;
    char **keys;           /* an object's member names */
} R2Json;

R2Json *r2_json_parse(const char *text, size_t length);
void r2_json_free(R2Json *j);
const R2Json *r2_json_get(const R2Json *j, const char *key);
const R2Json *r2_json_at(const R2Json *j, int index);
double r2_json_number(const R2Json *j, double fallback);
int r2_json_int(const R2Json *j, int fallback);
const char *r2_json_string(const R2Json *j);
int r2_json_floats(const R2Json *j, float *out, int count);   /* an array of numbers into out; returns how many */

#endif
