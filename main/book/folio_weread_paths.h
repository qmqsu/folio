#pragma once
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#ifndef FOLIO_SD_ROOT
#define FOLIO_SD_ROOT "/sdcard"
#endif
static inline uint64_t folio_wr_path_hash(const char* path) {
    uint64_t hash = UINT64_C(14695981039346656037);
    for (const unsigned char* p = (const unsigned char*)path; *p; ++p) {
        hash ^= *p; hash *= UINT64_C(1099511628211);
    }
    return hash;
}
static inline bool folio_wr_index_path(const char* path, char* out, size_t cap) {
    int n = snprintf(out, cap, FOLIO_SD_ROOT "/.folio/weread/public/%016llx.id",
                     (unsigned long long)folio_wr_path_hash(path));
    return n > 0 && (size_t)n < cap;
}
static inline bool folio_wr_index_record(const char* path, char* out, size_t cap, uint64_t* size) {
    char index[256];
    if (!out || !cap || !folio_wr_index_path(path, index, sizeof(index))) return false;
    FILE* file = fopen(index, "rb");
    if (!file) return false;
    char value[80];
    size_t n = fread(value, 1, sizeof(value) - 1, file);
    bool complete = !ferror(file) && feof(file);
    if (fclose(file) || !complete) return false;
    value[n] = 0;
    char* split = strpbrk(value, "\r\n");
    if (!split) return false;
    *split = 0; ++split;
    if (*split == '\n') ++split;
    if (*split < '0' || *split > '9') return false;
    uint64_t expected = 0;
    while (*split >= '0' && *split <= '9') {
        unsigned digit = (unsigned)(*split++ - '0');
        if (expected > (UINT64_MAX - digit) / 10) return false;
        expected = expected * 10 + digit;
    }
    if (strcmp(split, "\n") && strcmp(split, "\r\n")) return false;
    n = strlen(value);
    if (!n || n >= cap) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = value[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-')) return false;
    }
    memcpy(out, value, n + 1);
    *size = expected;
    return true;
}
static inline bool folio_wr_index_read(const char* path, char* out, size_t cap) {
    char id[64];
    uint64_t expected;
    struct stat info;
    if (!out || !folio_wr_index_record(path, id, sizeof(id), &expected) || strlen(id) >= cap ||
        stat(path, &info) != 0 || (uint64_t)info.st_size != expected) return false;
    memcpy(out, id, strlen(id) + 1);
    return true;
}
static inline bool folio_wr_index_save(const char* path, const char* id) {
    char index[256], temp[272];
    if (!id || !*id || !folio_wr_index_path(path, index, sizeof(index))) return false;
    struct stat info;
    if (stat(path, &info) != 0) return false;
    char previous[64];
    uint64_t size;
    if (folio_wr_index_record(path, previous, sizeof(previous), &size) &&
        !strcmp(previous, id) && size == (uint64_t)info.st_size) return true;
    (void)mkdir(FOLIO_SD_ROOT "/.folio/weread/public", 0777);
    int n = snprintf(temp, sizeof(temp), "%s.tmp", index);
    if (n <= 0 || (size_t)n >= sizeof(temp)) return false;
    FILE* file = fopen(temp, "wb");
    if (!file) return false;
    char content[80];
    int written = snprintf(content, sizeof(content), "%s\n%llu\n", id, (unsigned long long)info.st_size);
    bool okay = written > 0 && (size_t)written < sizeof(content) &&
                fwrite(content, 1, (size_t)written, file) == (size_t)written;
    if (fclose(file)) okay = false;
    if (okay && !rename(temp, index)) return true;
    // FatFs refuses to rename over an existing sidecar after a chapter
    // changes the EPUB size. Keep the old record until the update succeeds.
    if (okay && errno == EEXIST) {
        char backup[272];
        snprintf(backup, sizeof(backup), "%s.bak", index);
        if (!rename(index, backup)) {
            if (!rename(temp, index)) { remove(backup); return true; }
            (void)rename(backup, index);
        }
    }
    remove(temp);
    return false;
}
/* Stable book identity across the legacy pointer and public EPUB filename. */
static inline bool folio_wr_path_id(const char *path, char *out, size_t cap) {
    const char prefix[] = FOLIO_SD_ROOT "/books/";
    if (!path || !out || !cap || strncmp(path, prefix, sizeof(prefix) - 1))
        return false;
    const char *base = path + sizeof(prefix) - 1;
    if (strchr(base, '/') || strchr(base, '\\'))
        return false;
    const char *start = NULL;
    size_t hexlen = 0, n = strlen(base);
    if (n > 7 && !strncmp(base, "wr-", 3) && !strcmp(base + n - 4, ".wrb")) {
        start = base + 3;
        hexlen = n - 7;
    } else if (n > 11 && !strcmp(base + n - 6, "].epub")) {
        for (const char *p = base; (p = strstr(p, " [wr-")) != NULL; ++p)
            start = p + 5;
        if (start)
            hexlen = (size_t)(base + n - 6 - start);
    }
    if (!start) {
        /* Public WeRead EPUBs are named by title only. Their identity lives in
         * a tiny sidecar keyed by the path, written when the EPUB is exported. */
        size_t n = strlen(base);
        if (n > 5 && !strcasecmp(base + n - 5, ".epub"))
            return folio_wr_index_read(path, out, cap);
        return false;
    }
    if (!hexlen || (hexlen & 1) || hexlen > 126 || hexlen / 2 >= cap)
        return false;
    for (size_t i = 0; i < hexlen / 2; ++i) {
        unsigned v = 0;
        for (unsigned j = 0; j < 2; ++j) {
            char c = start[2 * i + j];
            unsigned d = c >= '0' && c <= '9'   ? (unsigned)(c - '0')
                         : c >= 'a' && c <= 'f' ? (unsigned)(c - 'a' + 10)
                                                : 99;
            if (d > 15)
                return false;
            v = v * 16 + d;
        }
        if (!((v >= 'a' && v <= 'z') || (v >= 'A' && v <= 'Z') || (v >= '0' && v <= '9') ||
              v == '_' || v == '-'))
            return false;
        out[i] = (char)v;
    }
    out[hexlen / 2] = 0;
    return true;
}
static inline bool folio_wr_identity(const char *path, char *out, size_t cap) {
    char id[64], hex[127];
    const char *digits = "0123456789abcdef";
    if (!folio_wr_path_id(path, id, sizeof(id)))
        return false;
    size_t n = strlen(id);
    for (size_t i = 0; i < n; ++i) {
        hex[2 * i] = digits[(uint8_t)id[i] >> 4];
        hex[2 * i + 1] = digits[(uint8_t)id[i] & 15];
    }
    hex[2 * n] = 0;
    int k = snprintf(out, cap, FOLIO_SD_ROOT "/books/wr-%s.wrb", hex);
    return k > 0 && (size_t)k < cap;
}
static inline bool folio_wr_aux(const char *path, const char *name, char *out, size_t cap) {
    char identity[256];
    if (!folio_wr_identity(path, identity, sizeof(identity)))
        return false;
    const char *hex = identity + strlen(FOLIO_SD_ROOT "/books/wr-");
    int k =
        snprintf(out, cap, FOLIO_SD_ROOT "/.folio/weread/%.*s/%s", (int)strlen(hex) - 4, hex, name);
    return k > 0 && (size_t)k < cap;
}
