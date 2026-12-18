#pragma once
#include <string.h>
#include <strings.h>
#include "video_player.h"

// Only the converter's trailing _partNNN.avi convention participates.
static bool avi_part_path(const char *first, unsigned number, char path[VIDEO_PATH_MAX])
{
    size_t len = strlen(first);
    if (len <= 12 || len >= VIDEO_PATH_MAX || number < 1 || number > 999 ||
        strcasecmp(first + len - 12, "_part001.avi")) return false;
    memcpy(path, first, len + 1);
    path[len-7] = '0' + number/100;
    path[len-6] = '0' + number/10%10;
    path[len-5] = '0' + number%10;
    return true;
}

static int group_video_parts(video_file_t *files, int count)
{
    char path[VIDEO_PATH_MAX];
    for (int i = 0; i < count; ++i) files[i].parts = 1;
    for (int i = 0; i < count; ++i) {
        for (int n = 2; n <= count && avi_part_path(files[i].path, n, path); ++n) {
            int j = 0;
            while (j < count && strcasecmp(files[j].path, path)) ++j;
            if (j == count) break;
            files[j].parts = 0;
            files[i].parts++;
            files[i].stamp = (files[i].stamp ^ files[j].size ^ files[j].stamp) * 16777619u;
        }
    }
    int kept = 0;
    for (int i = 0; i < count; ++i) {
        if (!files[i].parts) continue;
        if (kept != i) files[kept] = files[i];
        kept++;
    }
    return kept;
}

static unsigned avi_part_at(uint32_t ms, const uint32_t *starts, unsigned count)
{
    unsigned i = 0;
    while (i + 1 < count && ms >= starts[i+1]) ++i;
    return i;
}
