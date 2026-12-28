/**
 * Ndb-C JSON Helpers
 * Just enough JSON for the wire protocol: read a string field out of an
 * object, and write a string
 */

#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef struct {
    const char* pos;
    const char* end;
} JsonReader;

static void skip_space(JsonReader* r) {
    while (r->pos < r->end && strchr(" \t\r\n", *r->pos) && *r->pos) r->pos++;
}

static bool take(JsonReader* r, char c) {
    skip_space(r);
    if (r->pos == r->end || *r->pos != c) return false;
    r->pos++;
    return true;
}

static bool read_hex4(JsonReader* r, uint32_t* out) {
    if (r->end - r->pos < 4) return false;
    uint32_t value = 0;
    for (int i = 0; i < 4; i++) {
        char c = *r->pos++;
        value <<= 4;
        if (c >= '0' && c <= '9') value |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') value |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') value |= (uint32_t)(c - 'A' + 10);
        else return false;
    }
    *out = value;
    return true;
}

// Reads what follows \u and appends it as UTF-8
static bool read_unicode_escape(JsonReader* r, Buffer* out) {
    uint32_t c;
    if (!read_hex4(r, &c)) return false;
    
    if (c >= 0xD800 && c <= 0xDFFF) {
        // Characters past U+FFFF are written as two escapes
        uint32_t low;
        if (c > 0xDBFF || r->end - r->pos < 6 || r->pos[0] != '\\' || r->pos[1] != 'u') return false;
        r->pos += 2;
        if (!read_hex4(r, &low) || low < 0xDC00 || low > 0xDFFF) return false;
        c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
    }
    if (!out) return true;
    
    char utf8[4];
    size_t len;
    if (c < 0x80) {
        utf8[0] = (char)c;
        len = 1;
    } else if (c < 0x800) {
        utf8[0] = (char)(0xC0 | (c >> 6));
        utf8[1] = (char)(0x80 | (c & 0x3F));
        len = 2;
    } else if (c < 0x10000) {
        utf8[0] = (char)(0xE0 | (c >> 12));
        utf8[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        utf8[2] = (char)(0x80 | (c & 0x3F));
        len = 3;
    } else {
        utf8[0] = (char)(0xF0 | (c >> 18));
        utf8[1] = (char)(0x80 | ((c >> 12) & 0x3F));
        utf8[2] = (char)(0x80 | ((c >> 6) & 0x3F));
        utf8[3] = (char)(0x80 | (c & 0x3F));
        len = 4;
    }
    return buffer_append(out, utf8, len) == 0;
}

// Reads a string into out, or skips it when out is NULL
static bool read_string(JsonReader* r, Buffer* out) {
    if (!take(r, '"')) return false;
    
    while (r->pos < r->end) {
        const char* start = r->pos;
        while (r->pos < r->end && *r->pos != '"' && *r->pos != '\\') r->pos++;
        if (out && buffer_append(out, start, (size_t)(r->pos - start)) != 0) return false;
        if (r->pos == r->end) return false;
        if (*r->pos++ == '"') return true;
        
        if (r->pos == r->end) return false;
        char c = *r->pos++;
        switch (c) {
            case '"': case '\\': case '/': break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'u':
                if (!read_unicode_escape(r, out)) return false;
                continue;
            default: return false;
        }
        if (out && buffer_append(out, &c, 1) != 0) return false;
    }
    return false;
}

// Skips any value, nested ones included
static bool skip_value(JsonReader* r) {
    int depth = 0;
    do {
        skip_space(r);
        if (r->pos == r->end) return false;
        char c = *r->pos;
        if (c == '"') {
            if (!read_string(r, NULL)) return false;
        } else if (c == '{' || c == '[') {
            depth++;
            r->pos++;
        } else if (c == '}' || c == ']') {
            if (depth-- == 0) return false;
            r->pos++;
        } else if (depth > 0 && (c == ',' || c == ':')) {
            r->pos++;
        } else {
            // A number, true, false or null
            const char* start = r->pos;
            while (r->pos < r->end && *r->pos && !strchr(" \t\r\n,:]}[{\"", *r->pos)) r->pos++;
            if (r->pos == start) return false;
        }
    } while (depth > 0);
    return true;
}

char* json_get_string(const char* json, size_t len, const char* field, size_t* len_out) {
    if (!json || !field) return NULL;
    
    JsonReader r = { json, json + len };
    size_t field_len = strlen(field);
    char* result = NULL;
    Buffer* text = buffer_create(256);
    if (!text) return NULL;
    
    if (take(&r, '{')) {
        do {
            buffer_clear(text);
            if (!read_string(&r, text) || !take(&r, ':')) break;
            
            if (text->len != field_len || memcmp(text->data, field, field_len) != 0) {
                if (!skip_value(&r)) break;
                continue;
            }
            
            buffer_clear(text);
            if (read_string(&r, text)) {
                result = str_ndup(text->data, text->len);
                if (len_out) *len_out = text->len;
            }
            break;
        } while (take(&r, ','));
    }
    
    buffer_destroy(text);
    return result;
}

int buffer_append_json(Buffer* buf, const char* text, size_t len) {
    if (buffer_append(buf, "\"", 1) != 0) return -1;
    
    size_t start = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c >= 0x20 && c != '"' && c != '\\') continue;
        
        char escape[8];
        switch (c) {
            case '"':  strcpy(escape, "\\\""); break;
            case '\\': strcpy(escape, "\\\\"); break;
            case '\n': strcpy(escape, "\\n"); break;
            case '\r': strcpy(escape, "\\r"); break;
            case '\t': strcpy(escape, "\\t"); break;
            default:   snprintf(escape, sizeof(escape), "\\u%04x", c);
        }
        if (buffer_append(buf, text + start, i - start) != 0 ||
            buffer_append(buf, escape, strlen(escape)) != 0) return -1;
        start = i + 1;
    }
    
    if (buffer_append(buf, text + start, len - start) != 0) return -1;
    return buffer_append(buf, "\"", 1);
}
