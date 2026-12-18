#include "pet_stream.h"
#include "cJSON.h"
#include <string.h>

void pet_wav_header(unsigned char h[44], unsigned bytes)
{
    // PCM16 mono, 16 kHz, little endian.
    memcpy(h, "RIFF....WAVEfmt \x10\0\0\0\1\0\1\0\x80\x3e\0\0\0\x7d\0\0\2\0\x10\0data....", 44);
    for (int i=0; i<4; ++i) {
        h[4+i] = (bytes+36) >> (8*i);
        h[40+i] = bytes >> (8*i);
    }
}

static void event_line(pet_stream_t *s)
{
    s->line[s->used]=0;
    s->used=0;
    if (strncmp(s->line,"data:",5)) return;
    char *p = s->line+5;
    while (*p==' ') ++p;
    if (!strcmp(p,"[DONE]")) {
        s->done=true;
        return;
    }
    cJSON *root=cJSON_ParseWithOpts(p,NULL,true);
    cJSON *choices=cJSON_GetObjectItemCaseSensitive(root,"choices");
    cJSON *choice=cJSON_GetArrayItem(choices,0);
    cJSON *delta=cJSON_GetObjectItemCaseSensitive(choice,"delta");
    const char *part=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(delta,"content"));
    const char *reason=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(choice,"finish_reason"));
    if (!cJSON_IsArray(choices) || (reason && *reason && strcmp(reason,"stop"))) s->failed=true;
    if (part) {
        size_t n=strlen(part);
        if (n >= sizeof(s->text)-s->length) s->failed=true;
        else {
            memcpy(s->text+s->length,part,n+1);
            s->length+=n;
        }
    }
    cJSON_Delete(root);
}

void pet_stream_feed(pet_stream_t *s, const char *data, size_t n)
{
    while (n-- && !s->done && !s->failed) {
        char c=*data++;
        if (c=='\n') event_line(s);
        else if (c!='\r') {
            if (!c || s->used>=sizeof(s->line)-1) s->failed=true;
            else s->line[s->used++]=c;
        }
    }
}
