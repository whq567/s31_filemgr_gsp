#pragma once
#include "pet_reply.h"
typedef struct {
    char line[4096];
    size_t used, length;
    bool done, failed;
    char text[PET_REPLY_TEXT];
} pet_stream_t;

void pet_stream_feed(pet_stream_t *s, const char *data, size_t n);
void pet_wav_header(unsigned char header[44], unsigned bytes);
