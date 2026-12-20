#pragma once
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

// The browser supplies a category number and a single UTF-8 basename.
static const char *const media_dirs[]={"/sdcard/Pictures","/sdcard/Music","/sdcard/Video","/sdcard/Books","/sdcard","/sdcard/DCIM","/sdcard/Photos"};
#define DIR_COUNT ((int)(sizeof(media_dirs)/sizeof(*media_dirs)))
#define NAME_LIMIT 210
static inline bool media_name_ok(int dir,const char *name)
{
    if(!name || dir<0 || dir>=DIR_COUNT || name[0]=='.' || name[0]==' ') return false;
    size_t n=strlen(name);
    if(!n || n>NAME_LIMIT || strpbrk(name,"/\\:*?\"<>|~") || name[n-1]==' ') return false;
    for(const unsigned char *p=(const unsigned char*)name;*p;p++) {
        if(*p<32 || *p==127) return false;
        if(*p<128) continue;
        if(*p<194 || *p>244) return false;
        unsigned extra=*p<224?1:*p<240?2:3;
        if((*p==224 && p[1]<160)||(*p==237 && p[1]>=160)||
           (*p==240 && p[1]<144)||(*p==244 && p[1]>=144)) return false;
        while(extra--) if((*++p&192)!=128) return false;
    }
    const char *e=strrchr(name,'.');
    if(!e) return false;
    const char *exts[]={".jpg",".jpeg",".png",".mp3",".flac",".wav",".avi",".mp4",".epub",".txt"};
    for(int i=0;i<10;i++) if(!strcasecmp(e,exts[i])) {
        int group=i<3?0:i<6?1:i<8?2:3;
        return dir==4 || group==(dir>=5?0:dir);
    }
    return false;
}
static inline int media_digit(char c)
{
    return c>='0' && c<='9'?c-'0':c>='a' && c<='f'?c-'a'+10:-1;
}
static inline bool media_decode(int dir,const char *hex,char *name)
{
    size_t n=strlen(hex);
    if(!n || n%2 || n>2*NAME_LIMIT) return false;
    for(size_t i=0;i<n;i+=2) {
        int a=media_digit(hex[i]),b=media_digit(hex[i+1]);
        if(a<0 || b<0 || !(a|b)) return false;
        name[i/2]=(char)(a*16+b);
    }
    name[n/2]=0;
    return media_name_ok(dir,name);
}
