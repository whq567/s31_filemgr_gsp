#pragma once
#include <stddef.h>
#include <string.h>

// The Xiaole symbol parser can assert on full-width punctuation (U+FF1F).
// Keep the original display string; only pass supported Han characters to TTS.
static inline size_t pet_spoken(char *out, size_t cap, const char *text)
{
    const unsigned char *p=(const unsigned char *)text;
    const char digits[]="零一二三四五六七八九";
    size_t n=0;
    if (!cap) return 0;
    while (*p && n+3<cap) {
        if (*p>='0' && *p<='9') {
            memcpy(out+n,digits+3*(*p-'0'),3);
            n+=3;
            ++p;
        } else if (*p>=0xe4 && *p<=0xe9 && (p[1]&0xc0)==0x80 && (p[2]&0xc0)==0x80) {
            unsigned cp=((*p&15)<<12)|((p[1]&63)<<6)|(p[2]&63);
            if (cp>=0x4e00 && cp<=0x9fa5) {
                memcpy(out+n,p,3);
                n+=3;
            }
            p+=3;
        } else ++p;
    }
    out[n]=0;
    return n;
}
