/* json.h: a small JSON reader (RFC 8259) for the answers of web services (src/covers.c). It reads the whole text into
 * a tree of nodes. Strings come out as UTF-8 with the escapes decoded. It does not write JSON. */
#ifndef CONQUEROR_JSON_H
#define CONQUEROR_JSON_H

#include <stdbool.h>
#include <stddef.h>

typedef enum JsonType { JSON_NULL, JSON_FALSE, JSON_TRUE, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT } JsonType;

typedef struct JsonNode JsonNode;
struct JsonNode {
    JsonType type;
    double number;             /* JSON_NUMBER */
    char *string;              /* JSON_STRING, and the key of a member of an object */
    char *key;                 /* a member of an object: its name; else NULL */
    JsonNode *child, *next;    /* JSON_ARRAY and JSON_OBJECT: the first item; each item: the next one */
    int count;                 /* JSON_ARRAY and JSON_OBJECT: the number of items */
    size_t length;             /* JSON_STRING: the bytes of the decoded text. A \u0000 in the text makes it larger
                                  than strlen(string). */
};

/* The tree of text[0..len), or NULL when the text is not one valid JSON value (also too deep: 64 levels). */
JsonNode *json_parse(const char *text, size_t len);
void json_free(JsonNode *root);

/* NULL-safe lookups: a wrong type or a missing item gives NULL (or def). */
const JsonNode *json_get(const JsonNode *object, const char *key);
const JsonNode *json_at(const JsonNode *array, int index);
const char *json_str(const JsonNode *node);                       /* NULL unless a string */
const char *json_get_str(const JsonNode *object, const char *key);
double json_num(const JsonNode *node, double def);                /* def unless a number */
double json_get_num(const JsonNode *object, const char *key, double def);

#endif
