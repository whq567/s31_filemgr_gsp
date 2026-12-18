#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

typedef struct {
    uint8_t *data;
    size_t size;
    unsigned rate;
} pet_wav_t;

static inline uint32_t pet_le32(const uint8_t *p)
{
    return p[0] | (unsigned)p[1]<<8 | (unsigned)p[2]<<16 | (unsigned)p[3]<<24;
}

// Retain compact mono samples. Do not pass a header or error page to A2DP.
static inline bool pet_wav_unpack(pet_wav_t *w)
{
    uint8_t *p=w->data;
    size_t n=w->size;
    if (n<44 || memcmp(p,"RIFF",4) || memcmp(p+8,"WAVE",4)) return false;
    unsigned rate=0;
    for (size_t pos=12; n-pos>=8;) {
        uint8_t *chunk=p+pos;
        size_t len=pet_le32(chunk+4);
        pos+=8;
        if (!memcmp(chunk,"data",4)) {
            if (!len || len==UINT32_MAX) len=n-pos;
            if (!rate || len>n-pos || len<2 || len%2 || len>rate*2*16) return false;
            memmove(p,p+pos,len);
            w->size=len;
            w->rate=rate;
            return true;
        }
        if (len>n-pos) return false;
        if (!memcmp(chunk,"fmt ",4)) {
            if (len<16 || pet_le32(p+pos)!=0x00010001 ||
                pet_le32(p+pos+12)!=0x00100002) return false;
            rate=pet_le32(p+pos+4);
            if (rate<8000 || rate>44100) return false;
        }
        pos+=len;
        if (pos==n) return false;
        pos+=len&1;
    }
    return false;
}

// CosyVoice PCM is signed 16-bit little endian mono at the requested 24 kHz.
static inline bool pet_pcm_unpack(pet_wav_t *w)
{
    if (w->size>=4 && !memcmp(w->data,"RIFF",4)) return pet_wav_unpack(w);
    if (w->size<480 || w->size%2 || w->size>24000*2*16 ||
        !memcmp(w->data,"OggS",4) || !memcmp(w->data,"ID3",3) ||
        !memcmp(w->data,"{\"",2) || !memcmp(w->data,"<html",5)) return false;
    w->rate=24000;
    return true;
}

// Linear interpolation into the caller's 44.1 kHz stereo buffer. No allocation.
static inline size_t pet_mono_read(const uint8_t **src,size_t *left,unsigned rate,
                                   unsigned *phase,uint8_t *dst,size_t cap)
{
    size_t written=0;
    while (*left>=2 && written+4<=cap) {
        int16_t a,b;
        memcpy(&a,*src,2);
        memcpy(&b,*src+(*left>=4?2:0),2);
        int16_t value=a+(int64_t)(b-a)*(*phase)/44100;
        memcpy(dst+written,&value,2);
        memcpy(dst+written+2,&value,2);
        written+=4;
        *phase+=rate;
        if (*phase>=44100) {
            *phase-=44100;
            *src+=2;
            *left-=2;
        }
    }
    return written;
}
