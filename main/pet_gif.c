#include "pet_gif.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t *ptr;
    const uint8_t *end;
} reader_t;

static const uint8_t *take(reader_t *r, size_t count)
{
    if (count > (size_t)(r->end - r->ptr)) return NULL;
    const uint8_t *out = r->ptr;
    r->ptr += count;
    return out;
}

static unsigned le16(const uint8_t *p)
{
    return p[0] | (unsigned)p[1] << 8;
}

static unsigned colors(uint8_t flags)
{
    return 2u << (flags & 7);
}

static bool skip_blocks(reader_t *r)
{
    const uint8_t *size;
    while ((size = take(r, 1))) {
        if (!*size) return true;
        if (!take(r, *size)) return false;
    }
    return false;
}

static bool check_extension(reader_t *r)
{
    const uint8_t *label = take(r, 1);
    if (!label) return false;
    switch (*label) {
    case 0xf9: {
        const uint8_t *control = take(r, 6);
        return control && control[0] == 4 && control[5] == 0;
    }
    case 0xff: {
        const uint8_t *app = take(r, 12);
        if (!app || app[0] != 11) return false;
        if (memcmp(app + 1, "NETSCAPE", 8)) return skip_blocks(r);
        const uint8_t *loop = take(r, 5);
        return loop && loop[0] == 3 && loop[1] == 1 && loop[4] == 0;
    }
    case 0xfe:
        return skip_blocks(r);
    case 0x01: {
        const uint8_t *text = take(r, 13);
        return text && text[0] == 12 && skip_blocks(r);
    }
    default:
        return false;
    }
}

// Check dictionary references and expanded pixel count before handing bytes to LVGL.
static bool check_pixels(reader_t *r, unsigned pixels, uint16_t *lengths)
{
    const uint8_t *minimum = take(r, 1);
    if (!minimum || *minimum < 2 || *minimum > 8) return false;
    const unsigned clear = 1u << *minimum;
    const unsigned stop = clear + 1;
    unsigned next = stop + 1, width = *minimum + 1;
    unsigned prev_length = 0, available = 0, bits = 0;
    bool started = false;
    const uint8_t *size;
    while ((size = take(r, 1)) && *size) {
        const uint8_t *block = take(r, *size);
        if (!block) return false;
        for (unsigned i = 0; i < *size; ++i) {
            bits |= (unsigned)block[i] << available;
            available += 8;
            while (available >= width) {
                unsigned code = bits & ((1u << width) - 1);
                bits >>= width;
                available -= width;
                if (code == clear) {
                    width = *minimum + 1;
                    next = stop + 1;
                    prev_length = 0;
                    started = true;
                    continue;
                }
                if (!started) return false;
                if (code == stop) return !pixels && skip_blocks(r);
                unsigned length;
                if (code < clear) length = 1;
                else if (prev_length && code < next) length = lengths[code];
                else if (prev_length && code == next && next < 4096) length = prev_length + 1;
                else return false;
                if (!length || length > pixels) return false;
                pixels -= length;
                if (prev_length && next < 4096) {
                    lengths[next++] = prev_length + 1;
                    if (next == (1u << width) && width < 12) ++width;
                }
                prev_length = length;
            }
        }
    }
    return false;
}

static bool check_frames(reader_t *r, unsigned width, unsigned height, uint16_t *lengths)
{
    unsigned frames = 0;
    const uint8_t *tag;
    while ((tag = take(r, 1))) {
        if (*tag == 0x3b) return frames != 0;
        if (*tag == 0x21) {
            if (!check_extension(r)) return false;
            continue;
        }
        if (*tag != 0x2c) return false;
        const uint8_t *frame = take(r, 9);
        if (!frame) return false;
        const unsigned w = le16(frame + 4), h = le16(frame + 6);
        if (!w || !h || le16(frame) + w > width || le16(frame + 2) + h > height) return false;
        // LVGL 8's second interlace pass assumes a fifth row in multi-row frames.
        if ((frame[8] & 0x40) && h > 1 && h < 5) return false;
        if ((frame[8] & 0x80) && !take(r, 3 * colors(frame[8]))) return false;
        if (!check_pixels(r, w * h, lengths)) return false;
        ++frames;
    }
    return false;
}

bool pet_gif_check(const uint8_t *data, size_t size)
{
    if (!data || size < 13 || size > PET_ART_MAX_BYTES || memcmp(data, "GIF89a", 6)) return false;
    const unsigned w = le16(data + 6), h = le16(data + 8);
    const unsigned palette = colors(data[10]);
    if (!w || w > PET_ART_WIDTH || !h || h > PET_ART_HEIGHT || !(data[10] & 0x80) || data[11] >= palette)
        return false;
    reader_t reader = {data + 13, data + size};
    if (!take(&reader, 3 * palette)) return false;
    uint16_t *lengths = malloc(4096 * sizeof(*lengths));
    if (!lengths) return false;
    const bool valid = check_frames(&reader, w, h, lengths);
    free(lengths);
    return valid;
}
