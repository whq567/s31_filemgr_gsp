#include "app_resource.h"
#include <stdlib.h>
#include <assert.h>
#include <string.h>

const char _binary_theme_json_start[] = "flash";
int main(void)
{
    assert(resource_builtin("theme.json") == _binary_theme_json_start);
    assert(!resource_builtin(NULL) && !resource_builtin("bad"));
    const char *bad[] = {NULL, "", "tf:/", "tf:/../main/theme.json", "tf:/./main/theme.json",
        "tf:/main//theme.json", "tf:/main/../main/theme.json", "tf:/main\\theme.json",
        "tf:/C:/data", "nand:/theme.json", "/main/theme.json", "main/theme.json"};
    for (unsigned i=0; i<sizeof(bad)/sizeof(*bad); ++i) assert(!resource_open(bad[i]));
    size_t n = 88;
    assert(!resource_read("tf:/main/theme.json", 8, true, &n) && !n);
    uint8_t *bytes = resource_read("./main/theme.json", 2097152, true, &n);
    assert(bytes && n && strlen((char *)bytes) == n);
    uint8_t *other = resource_read("tf:/main/theme.json", n, true, NULL);
    assert(other && !memcmp(bytes, other, n+1));
    free(bytes);
    free(other);
    assert(!resource_read("tf:/main/pet_prompts/feed.pcm", 600000, true, &n) && !n);
    bytes = resource_read("tf:/main/pet_prompts/feed.pcm", 600000, false, &n);
    assert(bytes && n == 531608 && !bytes[n]);
    free(bytes);
    assert(!resource_prompt(999, &n) && !n);
    puts("bounded resources OK");
}
