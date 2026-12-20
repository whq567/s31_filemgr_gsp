/*
 * 首版图书解析核心：ZIP/EPUB2/EPUB3、XHTML 正文提取、UTF-8 TXT、书架扫描与进度存储。
 * 只依赖标准 C 文件接口；不涉及 LVGL、蓝牙或屏幕。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOOK_PATH_MAX            320
#define BOOK_SHELF_MAX           64
#define BOOK_MAX_CHAPTERS        16384
#define BOOK_MAX_CHAPTER_BYTES   (1024u * 1024u)
#define BOOK_MAX_TXT_BYTES       (1024u * 1024u)
#define BOOK_MAX_META_BYTES      (8u * 1024u * 1024u)
#define BOOK_MAX_ARCHIVE_BYTES   (512u * 1024u * 1024u)
#define BOOK_PROGRESS_MAX        32
#define BOOK_PROGRESS_NO_ANCHOR  UINT32_MAX

typedef enum {
    BOOK_OK = 0,
    BOOK_ERR_ARG = -1,
    BOOK_ERR_IO = -2,
    BOOK_ERR_NOT_FOUND = -3,
    BOOK_ERR_FORMAT = -4,
    BOOK_ERR_UNSUPPORTED = -5,
    BOOK_ERR_ENCRYPTED = -6,
    BOOK_ERR_TOO_LARGE = -7,
    BOOK_ERR_TOO_MANY = -8,
    BOOK_ERR_NO_MEM = -9,
    BOOK_ERR_UTF8 = -10,
    BOOK_ERR_NO_CHAPTERS = -11,
} book_err_t;

typedef struct {
    int count;
    bool incomplete;
    char paths[BOOK_SHELF_MAX][BOOK_PATH_MAX];
} book_shelf_t;

typedef struct {
    char path[BOOK_PATH_MAX];
    uint16_t chapter;
    uint16_t page;
    uint32_t anchor;    /* chapter text byte offset; BOOK_PROGRESS_NO_ANCHOR = unknown */
} book_progress_entry_t;

typedef struct {
    int count;
    book_progress_entry_t entries[BOOK_PROGRESS_MAX];
} book_progress_set_t;

typedef struct book book_t;
// A standalone private-use codepoint in the rendered chapter identifies a
// local ZIP entry. Never use a book-provided path to open an external file.
static inline int book_image_index(const char *p)
{
    const unsigned char *b=(const unsigned char *)p;
    if(!b || b[0]!=0xf3 || b[1]<0xb0 || b[1]>0xb7 ||
       (b[2]&192)!=128 || (b[3]&192)!=128 || (b[4] && b[4]!='\n')) return -1;
    return ((b[1]&7)<<12) | ((b[2]&63)<<6) | (b[3]&63);
}
book_err_t book_read_image(book_t *book,int index,uint8_t **data,size_t *length);
book_err_t book_extract_cover(const char *path, uint8_t **data, size_t *length);
book_err_t book_cover(book_t *book, uint8_t **data, size_t *length);

const char *book_strerror(book_err_t err);

/* 扫描 root 根目录以及 root/Books（最多四层子目录）中的 .epub 与 UTF-8 .txt。 */
book_err_t book_scan_shelf(const char *root, book_shelf_t *out);

/* 打开 .epub 或 .txt。成功时 *out 由 book_close() 释放。 */
book_err_t book_open(const char *path, book_t **out);
void book_close(book_t *book);
int book_chapter_count(const book_t *book);

/* 读取第 index 章并转换为纯文本。成功时调用方用 book_text_free() 释放。 */
book_err_t book_read_chapter(book_t *book, int index, char **text, size_t *len);
void book_text_free(char *text);

/*
 * 按需返回第 index 章的可读标题。优先导航/NCX 标题，没有导航标题时按需
 * 提取当前章节的标题（不回退批量解压所有正文），最后回退到文件名。
 * 成功返回 true 并把 UTF-8、NUL 结尾的标题写入 out。out_size 必须大于 0。
 */
bool book_chapter_label(const book_t *book, int index, char *out, size_t out_size);

void book_progress_clear(book_progress_set_t *set);
book_err_t book_progress_load(const char *file, book_progress_set_t *set);
book_err_t book_progress_save(const char *file, const book_progress_set_t *set);
const book_progress_entry_t *book_progress_find(const book_progress_set_t *set, const char *path);
void book_progress_update(book_progress_set_t *set, const char *path, unsigned chapter, unsigned page);
void book_progress_update_anchor(book_progress_set_t *set, const char *path, unsigned chapter,
                                 unsigned page, uint32_t anchor);

#ifdef __cplusplus
}
#endif
