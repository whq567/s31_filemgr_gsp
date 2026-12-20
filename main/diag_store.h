#pragma once
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <stdbool.h>
#include <sys/stat.h>

#define DIAG_LIMIT (64 * 1024)
// Single writer. Keep the current file intact if rotation fails.
static inline bool diag_append(const char *path, const char *backup, const char *line)
{
    size_t len = strlen(line);
    if (!len || len > DIAG_LIMIT) return false;
    struct stat st;
    if (stat(path, &st) == 0) {
        if (!S_ISREG(st.st_mode)) return false;
        if (st.st_size > (long)(DIAG_LIMIT - len)) {
            if (remove(backup) && errno != ENOENT) return false;
            if (rename(path, backup)) return false;
        }
    } else if (errno != ENOENT) return false;
    FILE *f = fopen(path, "ab");
    if (!f) return false;
    bool ok = fwrite(line, 1, len, f) == len;
    return fclose(f) == 0 && ok;
}
