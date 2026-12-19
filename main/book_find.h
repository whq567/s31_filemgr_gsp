#pragma once
#include "book_core.h"
#include <string.h>
#include <stdio.h>
#include <strings.h>
#include <stdatomic.h>
typedef struct { int chapter; uint32_t offset; char line[128]; } book_hit_t;
typedef struct { int chapter, count, skipped; uint32_t offset; book_hit_t hits[5]; } book_batch_t;
static inline void book_excerpt(char *out,size_t cap,const char *p)
{
    size_t n=0;
    while (*p && n+1<cap) {
        if(book_image_index(p)>=0) {
            if(n+5>=cap) break;
            memcpy(out+n,"[图]",5);
            n+=5;p+=4;continue;
        }
        unsigned char c=*p;
        size_t k=c<128?1:c<224?2:c<240?3:4;
        if(n+k>=cap) break;
        for(size_t i=0;i<k;i++) if(!p[i]) {out[n]=0;return;}
        memcpy(out+n,p,k);
        if(c<32) out[n]=' ';
        n+=k;p+=k;
    }
    out[n]=0;
}
// Resume after the last match, including within a long TXT chapter.
static inline void book_find_batch(book_t *b,book_batch_t *r,const char *q,bool titles,
                                   bool (*cancel)(unsigned),unsigned gen,atomic_int *progress)
{
    size_t n=strlen(q);
    if(!n || !b) return;
    while(r->chapter<book_chapter_count(b) && !cancel(gen)) {
        if(progress) atomic_store(progress,r->chapter+1);
        char name[512], *body=NULL;
        size_t len=0;
        const char *s=NULL;
        if(titles) {
            if(book_chapter_label(b,r->chapter,name,sizeof(name))) {s=name;len=strlen(s);}
        } else if(book_read_chapter(b,r->chapter,&body,&len)==BOOK_OK) s=body;
        if(!s) ++r->skipped;
        for(size_t i=r->offset;s && i+n<=len;i++) {
            if((i&4095)==0 && cancel(gen)) break;
            if(((unsigned char)s[i]&192)==128 || strncasecmp(s+i,q,n)) continue;
            book_hit_t *h=&r->hits[r->count++];
            h->chapter=r->chapter;h->offset=titles?0:i;
            size_t first=titles?0:i>18?i-18:0;
            while(first<i && ((unsigned char)s[first]&192)==128) first++;
            book_excerpt(h->line,sizeof(h->line),s+first);
            if(r->count==5) {
                if(titles || i+n>=len) {r->chapter++;r->offset=0;}
                else r->offset=i+n;
                if(body) book_text_free(body);
                return;
            }
            if(titles) break;
            i+=n-1;
        }
        if(body) book_text_free(body);
        r->chapter++;r->offset=0;
    }
}
