// Called only by books_worker. Keep a single decoded source in memory.
#include "music_cover.h"
#include "src/extra/libs/png/lodepng.h"
#include "driver/jpeg_decode.h"
#define ART_W 126
#define ART_H 174
static char *books_thumbnail(const char *path)
{
    uint8_t *src=NULL,*rgba=NULL,*jpeg=NULL;
    size_t len=0;
    book_err_t err=book_extract_cover(path,&src,&len);
    if(err!=BOOK_OK || !src) return NULL;
    unsigned w=0,h=0;
    lv_color_t *dst=NULL;
    if(len>24 && !memcmp(src,"\x89PNG\r\n\x1a\n",8)) {
        LodePNGState st;
        lodepng_state_init(&st);
        unsigned rc=lodepng_inspect(&w,&h,&st,src,len);
        lodepng_state_cleanup(&st);
        if(rc || !w || !h || (uint64_t)w*h>1500000 ||
           lodepng_decode32(&rgba,&w,&h,src,len)) goto out;
    } else {
        jpeg_decode_picture_info_t info={0};
        if(len<4 || src[0]!=255 || src[1]!=216 ||
           jpeg_decoder_get_info(src,len,&info)!=ESP_OK ||
           (uint64_t)info.width*info.height>3000000) goto out;
        uint32_t jw=0,jh=0;
        jpeg=music_cover_decode_jpeg(src,len,&jw,&jh);
        w=jw;h=jh;
        if(!jpeg || !w || !h) goto out;
    }
    dst=books_alloc(ART_W*ART_H*sizeof(*dst));
    if(!dst) goto out;
    unsigned dw=ART_W,dh=ART_H;
    if(w*dh>h*dw) dh=h*dw/w; else dw=w*dh/h;
    for(unsigned i=0;i<ART_W*ART_H;i++) dst[i]=lv_color_hex(0x223046);
    for(unsigned y=0;y<dh;y++) for(unsigned x=0;x<dw;x++) {
        size_t i=(size_t)(y*h/dh)*w+x*w/dw;
        dst[(y+(ART_H-dh)/2)*ART_W+x+(ART_W-dw)/2]=jpeg?((lv_color_t*)jpeg)[i]:
            lv_color_make(rgba[4*i],rgba[4*i+1],rgba[4*i+2]);
    }
out:
    if(jpeg) music_cover_free(jpeg);
    if(rgba) lv_mem_free(rgba);
    book_text_free((char*)src);
    return (char*)dst;
}
static bool find_cancel(unsigned gen) {return atomic_load(&s_active_gen)!=gen;}
