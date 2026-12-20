#include "photo.h"
#include <string.h>
#include "lvgl.h"
#include "esp_heap_caps.h"
#include "music_cover.h"
#include "src/extra/libs/png/lodepng.h"
#include "driver/jpeg_decode.h"
char *photo_decode(uint8_t *src,size_t len,unsigned width,unsigned height,bool fill)
{
    uint8_t *rgba=NULL,*jpeg=NULL;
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
    dst=heap_caps_malloc(width*height*sizeof(*dst),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!dst) goto out;
    unsigned dw=width,dh=height;
    if((w*dh>h*dw)!=fill) dh=h*dw/w; else dw=w*dh/h;
    if(!dw) dw=1;
    if(!dh) dh=1;
    unsigned rw=dw<width?dw:width,rh=dh<height?dh:height;
    for(unsigned i=0;i<width*height;i++) dst[i]=lv_color_hex(0x223046);
    for(unsigned y=0;y<rh;y++) for(unsigned x=0;x<rw;x++) {
        size_t i=(size_t)(((uint64_t)(y+(dh-rh)/2)*h)/dh)*w+(uint64_t)(x+(dw-rw)/2)*w/dw;
        dst[(y+(height-rh)/2)*width+x+(width-rw)/2]=jpeg?((lv_color_t*)jpeg)[i]:
            lv_color_make(rgba[4*i],rgba[4*i+1],rgba[4*i+2]);
    }
out:
    if(jpeg) music_cover_free(jpeg);
    if(rgba) lv_mem_free(rgba);
    return (char*)dst;
}
