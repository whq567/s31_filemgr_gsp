#include "pet_gif.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    assert(argc >= 2);
    uint8_t *bytes = malloc(PET_ART_MAX_BYTES + 1);
    assert(bytes);
    for (int i = 1; i < argc; i++) {
        FILE *file = fopen(argv[i], "rb");
        assert(file);
        const size_t size = fread(bytes, 1, PET_ART_MAX_BYTES + 1, file);
        assert(feof(file));
        fclose(file);
        if (!pet_gif_check(bytes, size)) {
            fprintf(stderr, "Rejected valid GIF: %s\n", argv[i]);
            return 1;
        }
        assert(!pet_gif_check(bytes, size - 1));
        const uint8_t saved = bytes[7];
        bytes[7] = 1;
        assert(!pet_gif_check(bytes, size));
        bytes[7] = saved;
        bytes[10] &= 0x7f;
        assert(!pet_gif_check(bytes, size));
    }
    assert(!pet_gif_check(NULL, 0));
    free(bytes);
    puts("PASS GIF canvas, frames, LZW dictionary and bounds");
}
