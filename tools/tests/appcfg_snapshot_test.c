// Reproduce a UI update between capture and completion without a live card.
#define APPCFG_DIR "build/appcfg_snapshot"
#include "../../main/appcfg.c"
#include <assert.h>
int64_t esp_timer_get_time(void) { return 1000000; }

int main(void)
{
    appcfg_init();
    appcfg_set_str("video_history", "before");
    assert(take_snapshot());
    appcfg_set_str("video_history", "after");
    assert(save_all());
    complete_save(true);
    assert(s_dirty && !strcmp(appcfg_get_str("video_history", ""), "after"));
    FILE *f = fopen(CFG_FILE, "rb");
    assert(f);
    char text[2048] = {0};
    size_t n = fread(text, 1, sizeof(text)-1, f);
    fclose(f);
    assert(n && strstr(text, "video_history=before\n"));
    appcfg_flush();
    assert(!s_dirty);
    appcfg_init();
    assert(!strcmp(appcfg_get_str("video_history", ""), "after"));
    appcfg_set_str("video_history", "retry");
    assert(take_snapshot());
    complete_save(false);
    assert(s_dirty && s_retry_at_ms > cfg_now_ms());
    appcfg_flush();
    assert(!s_dirty);
    puts("config snapshot and retry OK");
}
