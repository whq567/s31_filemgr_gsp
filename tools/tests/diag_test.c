#include <assert.h>
#include "boot_guard.h"
#include "diag_store.h"

int main(void)
{
    boot_guard_t g = {0};
    assert(boot_enter(&g, true) == 0);
    for (unsigned n = 1; n <= 3; n++) assert(boot_enter(&g, true) == n);
    assert(boot_enter(&g, true) == 3);
    assert(boot_enter(&g, false) == 0);
    assert(boot_enter(&g, true) == 1);
    boot_stable(&g);
    assert(boot_enter(&g, true) == 0);
    g.check ^= 1;
    assert(boot_enter(&g, true) == 0);

    const char *path = "build/test_diag.tmp", *old = "build/test_diag.bak";
    remove(path);
    remove(old);
    static char line[DIAG_LIMIT+2];
    memset(line, 'a', DIAG_LIMIT+1);
    assert(!diag_append(path, old, line));
    line[DIAG_LIMIT] = 0;
    assert(diag_append(path, old, line));
    assert(!diag_append(path, "build/missing_dir/old", "b"));
    struct stat st;
    assert(stat(path, &st) == 0 && st.st_size == DIAG_LIMIT);
    assert(diag_append(path, old, "b"));
    assert(stat(old, &st) == 0 && st.st_size == DIAG_LIMIT);
    assert(stat(path, &st) == 0 && st.st_size == 1);
    assert(diag_append(path, old, line));
    assert(stat(old, &st) == 0 && st.st_size == 1);
    assert(!diag_append("build/missing_dir/log", old, "x"));
    remove(path);
    remove(old);
    puts("boot guard and log rotation OK");
}
