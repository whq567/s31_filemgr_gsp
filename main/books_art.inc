#include "photo.h"
#define ART_W 126
#define ART_H 174
#define PLATE_W 440
#define PLATE_H 412
static char *books_picture(const char *path, book_t *book, int index)
{
    const unsigned width=path?ART_W:PLATE_W, height=path?ART_H:PLATE_H;
    uint8_t *src=NULL;
    size_t len=0;
    book_err_t err=path?book_extract_cover(path,&src,&len):book_read_image(book,index,&src,&len);
    if(err!=BOOK_OK || !src) return NULL;
    char *dst=photo_decode(src,len,width,height,false);
    book_text_free((char*)src);
    return (char*)dst;
}
static bool find_cancel(unsigned gen) {return atomic_load(&s_active_gen)!=gen;}
