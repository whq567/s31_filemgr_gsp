/*
 * appcfg 主机测试（单线程、假时钟、真实文件系统）
 *
 * 覆盖：旧 settings/video.txt 迁移、music_volume 别名、去重与延迟合并写、
 *       连续更新最长延迟、失败保留脏状态与退避重试、临时文件/备份恢复、
 *       未来版本保护、video_history 768 字符不截断、恢复默认值。
 *
 * 运行：在工程根目录执行
 *   powershell -NoProfile -ExecutionPolicy Bypass -File tools/tests/appcfg_test.ps1
 * 脚本找不到主机 C 编译器时会打印 SKIP 并返回 0。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "appcfg.h"
#include "esp_timer.h"

#ifndef APPCFG_DIR
#define APPCFG_DIR "build/appcfg_host_test/cfg"
#endif

#define TEST_FILE  APPCFG_DIR "/settings.txt"
#define TEST_TMP   APPCFG_DIR "/settings.txt.tmp"
#define TEST_BAK   APPCFG_DIR "/settings.txt.bak"
#define TEST_VIDEO APPCFG_DIR "/video.txt"

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

#define CHECK_STR(actual, expected) do { \
    const char *a_ = (actual); \
    const char *e_ = (expected); \
    if (strcmp(a_, e_) != 0) { \
        fprintf(stderr, "FAIL %s:%d: strlen got %u expected %u\n", \
                __FILE__, __LINE__, (unsigned)strlen(a_), (unsigned)strlen(e_)); \
        exit(1); \
    } \
} while (0)

static int64_t s_now_us;

int64_t esp_timer_get_time(void)
{
    return s_now_us;
}

static void set_clock_ms(int64_t ms)
{
    s_now_us = ms * 1000;
}

static int test_mkdir(const char *path)
{
#ifdef _WIN32
    return _mkdir(path);
#else
    return mkdir(path, 0777);
#endif
}

static int test_rmdir(const char *path)
{
#ifdef _WIN32
    return _rmdir(path);
#else
    return rmdir(path);
#endif
}

static bool copy_test_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    if (!in) {
        return false;
    }
    FILE *out = fopen(dst, "wb");
    if (!out) {
        fclose(in);
        return false;
    }
    char buf[512];
    bool ok = true;
    for (;;) {
        size_t n = fread(buf, 1, sizeof(buf), in);
        if (n > 0 && fwrite(buf, 1, n, out) != n) {
            ok = false;
            break;
        }
        if (n < sizeof(buf)) {
            if (ferror(in)) {
                ok = false;
            }
            break;
        }
    }
    if (fclose(out) != 0) {
        ok = false;
    }
    fclose(in);
    return ok;
}

static void write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    size_t len = strlen(text);
    CHECK(fwrite(text, 1, len, f) == len);
    CHECK(fclose(f) == 0);
}

static bool read_file(const char *path, char *buf, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    size_t n = fread(buf, 1, cap - 1, f);
    buf[n] = '\0';
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}

static bool file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    fclose(f);
    return true;
}

static bool file_contains(const char *path, const char *needle)
{
    static char buf[4096];
    return read_file(path, buf, sizeof(buf)) && strstr(buf, needle) != NULL;
}

static bool file_equals_text(const char *path, const char *text)
{
    static char buf[4096];
    return read_file(path, buf, sizeof(buf)) && strcmp(buf, text) == 0;
}

static void reset_cfg_dir(void)
{
    remove(TEST_FILE);
    remove(TEST_TMP);
    test_rmdir(TEST_TMP);
    remove(TEST_BAK);
    remove(TEST_VIDEO);
    test_rmdir(APPCFG_DIR);
    test_mkdir("build");
    test_mkdir("build/appcfg_host_test");
    if (test_mkdir(APPCFG_DIR) != 0 && errno != EEXIST) {
        fprintf(stderr, "cannot create %s\n", APPCFG_DIR);
        exit(1);
    }
}

static void test_legacy_migration(void)
{
    reset_cfg_dir();
    write_text(TEST_VIDEO, "max_h=720\n");
    write_text(TEST_FILE,
               "brightness=42\n"
               "music_volume=37\n"
               "video_max_h=360\n"
               "video_fit=1\n"
               "last_music=/sdcard/a.mp3\n"
               "last_music_pos=1234\n");
    set_clock_ms(5000);
    appcfg_init();

    CHECK(appcfg_get_int("brightness", 0) == 42);
    CHECK(appcfg_get_int("volume", 0) == 37);
    CHECK(appcfg_get_int("video_max_h", 0) == 360);   /* 已有 settings 优先于 video.txt */
    CHECK(appcfg_get_int("video_fit", 0) == 1);
    CHECK(strcmp(appcfg_get_str("last_music", ""), "/sdcard/a.mp3") == 0);
    CHECK(appcfg_get_int("last_music_pos", 0) == 1234);
    CHECK(appcfg_get_int("music_loop", 9) == 0);
    CHECK(file_contains(TEST_FILE, "#APP_CFG v1\n"));
    CHECK(file_contains(TEST_FILE, "volume=37\n"));
    CHECK(!file_contains(TEST_FILE, "music_volume="));
    CHECK(!file_contains(TEST_FILE, "video_max_h=720"));
    CHECK(file_exists(TEST_BAK));   /* 旧主文件升级时保留为备份 */

    /* 没有 settings.txt 时从旧 video.txt 迁移合法分辨率上限 */
    reset_cfg_dir();
    write_text(TEST_VIDEO, "max_h=240\n");
    set_clock_ms(6000);
    appcfg_init();
    CHECK(appcfg_get_int("video_max_h", 0) == 240);
    CHECK(appcfg_get_int("brightness", 0) == 80);
    CHECK(file_contains(TEST_FILE, "#APP_CFG v1\n"));
    CHECK(file_contains(TEST_FILE, "video_max_h=240\n"));

    /* 非法 video.txt 值不迁移 */
    reset_cfg_dir();
    write_text(TEST_VIDEO, "max_h=123\n");
    set_clock_ms(7000);
    appcfg_init();
    CHECK(appcfg_get_int("video_max_h", 0) == 480);
    CHECK(file_contains(TEST_FILE, "video_max_h=480\n"));
}

static void test_dedupe_and_deferred(void)
{
    reset_cfg_dir();
    set_clock_ms(10000);
    appcfg_init();
    CHECK(!file_exists(TEST_BAK));

    /* 相同的值不标脏、不落盘 */
    appcfg_set_int("brightness", 80);
    appcfg_set_int("volume", 100);
    appcfg_set_int("music_loop", 0);
    appcfg_set_str("video_history", "");
    appcfg_set_last_music("", 0);
    set_clock_ms(12000);
    appcfg_poll();
    CHECK(!file_exists(TEST_BAK));
    CHECK(!file_exists(TEST_TMP));

    /* 修改后约 1 秒写盘，提前 poll 不写 */
    set_clock_ms(20000);
    appcfg_set_int("brightness", 60);
    set_clock_ms(20999);
    appcfg_poll();
    CHECK(!file_exists(TEST_BAK));
    CHECK(file_contains(TEST_FILE, "brightness=80\n"));
    set_clock_ms(21000);
    appcfg_poll();
    CHECK(file_exists(TEST_BAK));
    CHECK(file_contains(TEST_FILE, "brightness=60\n"));

    /* 连续修改合并，防抖从最后一次修改起算 */
    remove(TEST_BAK);
    set_clock_ms(30000);
    appcfg_set_int("brightness", 61);
    set_clock_ms(30400);
    appcfg_set_int("brightness", 62);
    set_clock_ms(30700);
    appcfg_set_int("brightness", 63);
    set_clock_ms(31699);
    appcfg_poll();
    CHECK(!file_exists(TEST_BAK));
    set_clock_ms(31700);
    appcfg_poll();
    CHECK(file_exists(TEST_BAK));
    CHECK(file_contains(TEST_FILE, "brightness=63\n"));

    /* 持续每 500ms 更新：最长 5 秒也必须落盘 */
    remove(TEST_BAK);
    set_clock_ms(40000);
    appcfg_set_int("brightness", 70);
    for (int i = 1; i <= 9; i++) {
        set_clock_ms(40000 + 500 * i);
        appcfg_set_int("brightness", 70 + i);
        appcfg_poll();
    }
    set_clock_ms(44999);
    appcfg_poll();
    CHECK(!file_exists(TEST_BAK));
    set_clock_ms(45000);
    appcfg_poll();
    CHECK(file_exists(TEST_BAK));
    CHECK(file_contains(TEST_FILE, "brightness=79\n"));

    /* flush 立即落盘，不等防抖 */
    remove(TEST_BAK);
    set_clock_ms(50000);
    appcfg_set_int("brightness", 81);
    appcfg_flush();
    CHECK(file_exists(TEST_BAK));
    CHECK(file_contains(TEST_FILE, "brightness=81\n"));
}

static void test_failure_retry(void)
{
    reset_cfg_dir();
    set_clock_ms(60000);
    appcfg_init();
    CHECK(file_contains(TEST_FILE, "brightness=80\n"));
    CHECK(!file_exists(TEST_TMP));

    appcfg_set_int("brightness", 45);
    CHECK(test_mkdir(TEST_TMP) == 0);   /* 用同名目录阻塞临时文件写入 */
    set_clock_ms(61000);
    appcfg_poll();                      /* 第一次失败 */
    CHECK(file_contains(TEST_FILE, "brightness=80\n"));
    CHECK(!file_exists(TEST_BAK));

    set_clock_ms(62000);
    appcfg_poll();                      /* 未到首次重试时间 63000 */
    CHECK(file_contains(TEST_FILE, "brightness=80\n"));

    set_clock_ms(63000);
    appcfg_poll();                      /* 再次失败，退避翻倍到 4 秒 */
    CHECK(file_contains(TEST_FILE, "brightness=80\n"));

    CHECK(test_rmdir(TEST_TMP) == 0);
    set_clock_ms(66999);
    appcfg_poll();
    CHECK(file_contains(TEST_FILE, "brightness=80\n"));
    set_clock_ms(67000);
    appcfg_poll();                      /* 恢复后成功写入最新值 */
    CHECK(file_contains(TEST_FILE, "brightness=45\n"));
    CHECK(file_exists(TEST_BAK));
    CHECK(file_contains(TEST_BAK, "brightness=80\n"));
    CHECK(!file_exists(TEST_TMP));
}

static void test_recovery(void)
{
    /* 初始默认值 80，改成 33 后 backup=80、main=33 */
    reset_cfg_dir();
    set_clock_ms(70000);
    appcfg_init();
    CHECK(appcfg_get_int("pet_rec_sec", 0) == 15);
    appcfg_set_int("pet_rec_sec", 61);
    CHECK(appcfg_get_int("pet_rec_sec", 15) == 15);
    appcfg_set_int("pet_rec_sec", 60);
    appcfg_set_int("brightness", 33);
    appcfg_flush();
    CHECK(file_contains(TEST_FILE, "brightness=33\n"));
    CHECK(file_exists(TEST_BAK));
    CHECK(file_contains(TEST_BAK, "brightness=80\n"));

    /* 合法临时文件优先于备份恢复 */
    CHECK(copy_test_file(TEST_FILE, TEST_TMP));
    write_text(TEST_FILE, "corrupt main\n");
    set_clock_ms(71000);
    appcfg_init();
    CHECK(appcfg_get_int("brightness", 0) == 33);
    CHECK(appcfg_get_int("pet_rec_sec", 0) == 60);
    CHECK(file_contains(TEST_FILE, "#APP_CFG v1\n"));
    CHECK(file_contains(TEST_FILE, "brightness=33\n"));
    CHECK(!file_exists(TEST_TMP));
    CHECK(file_exists(TEST_BAK));
    CHECK(file_contains(TEST_BAK, "brightness=80\n"));

    /* 临时文件损坏则忽略，恢复备份 */
    write_text(TEST_TMP, "corrupt temp\n");
    write_text(TEST_FILE, "corrupt main\n");
    set_clock_ms(72000);
    appcfg_init();
    CHECK(appcfg_get_int("brightness", 0) == 80);
    CHECK(file_contains(TEST_FILE, "#APP_CFG v1\n"));
    CHECK(file_contains(TEST_FILE, "brightness=80\n"));
    CHECK(!file_exists(TEST_TMP));
    CHECK(file_exists(TEST_BAK));
    CHECK(file_contains(TEST_BAK, "brightness=80\n"));

    /* 主文件/临时/备份全坏：回退默认值并重建有效主文件 */
    write_text(TEST_FILE, "corrupt main\n");
    write_text(TEST_TMP, "corrupt temp\n");
    write_text(TEST_BAK, "corrupt backup\n");
    set_clock_ms(73000);
    appcfg_init();
    CHECK(appcfg_get_int("brightness", 0) == 80);
    CHECK(file_contains(TEST_FILE, "#APP_CFG v1\n"));
    CHECK(file_contains(TEST_FILE, "brightness=80\n"));
    remove(TEST_TMP);
    remove(TEST_BAK);

    /* 未来版本主文件：不加载、不覆盖、不生成备份 */
    reset_cfg_dir();
    static const char future_cfg[] =
        "#APP_CFG v2\n"
        "brightness=12\n"
        "future_only=1\n"
        "#CRC32=DEADBEEF\n";
    write_text(TEST_FILE, future_cfg);
    set_clock_ms(74000);
    appcfg_init();
    CHECK(appcfg_get_int("brightness", 0) == 80);
    appcfg_set_int("brightness", 22);
    appcfg_flush();
    appcfg_reset_defaults();
    appcfg_flush();
    CHECK(file_equals_text(TEST_FILE, future_cfg));
    CHECK(file_contains(TEST_FILE, "future_only=1\n"));
    CHECK(!file_exists(TEST_BAK));
    CHECK(!file_exists(TEST_TMP));
}

static void test_long_values_and_reset(void)
{
    reset_cfg_dir();
    set_clock_ms(80000);
    appcfg_init();

    static char hist[769];
    for (size_t i = 0; i < 768; i++) {
        hist[i] = (char)('!' + (int)(i % 94));
    }
    hist[768] = '\0';

    appcfg_set_str("video_history", hist);
    CHECK(strlen(appcfg_get_str("video_history", "")) == 768);
    CHECK_STR(appcfg_get_str("video_history", ""), hist);
    appcfg_flush();
    CHECK(file_contains(TEST_FILE, "video_history="));
    CHECK(file_contains(TEST_FILE, hist));

    /* 相同的长值去重，不产生写盘（备份不出现） */
    remove(TEST_BAK);
    set_clock_ms(81000);
    appcfg_set_str("video_history", hist);
    set_clock_ms(83000);
    appcfg_poll();
    CHECK(!file_exists(TEST_BAK));

    /* 模拟重启，768 字符完整读回 */
    set_clock_ms(84000);
    appcfg_init();
    CHECK(strlen(appcfg_get_str("video_history", "")) == 768);
    CHECK_STR(appcfg_get_str("video_history", ""), hist);

    /* 769 字符超长值和新行被拒绝，旧值不被截断 */
    static char overlong[770];
    memcpy(overlong, hist, 768);
    overlong[768] = 'X';
    overlong[769] = '\0';
    appcfg_set_str("video_history", overlong);
    CHECK_STR(appcfg_get_str("video_history", ""), hist);
    appcfg_set_str("video_history", "abc\ndef");
    CHECK_STR(appcfg_get_str("video_history", ""), hist);
    appcfg_flush();
    CHECK(!file_exists(TEST_BAK));

    /* 恢复默认值并持久化 */
    appcfg_set_int("auto_light", 1);
    appcfg_flush();
    appcfg_init();
    CHECK(appcfg_get_int("auto_light", 0) == 1);
    appcfg_set_int("brightness", 15);
    appcfg_set_int("volume", 33);
    appcfg_set_str("last_music", "/sdcard/x.mp3");
    appcfg_set_int("last_music_pos", 999);
    appcfg_set_int("music_loop", 2);
    appcfg_set_int("video_fit", 1);
    appcfg_set_int("video_loop", 1);
    appcfg_set_int("video_max_h", 720);
    appcfg_reset_defaults();
    CHECK(appcfg_get_int("auto_light", 1) == 0);
    CHECK(appcfg_get_int("brightness", 0) == 80);
    CHECK(appcfg_get_int("volume", 0) == 100);
    CHECK(appcfg_get_int("music_loop", 9) == 0);
    CHECK(appcfg_get_int("video_max_h", 0) == 480);
    CHECK(appcfg_get_int("video_fit", 9) == 0);
    CHECK(appcfg_get_int("video_loop", 9) == 0);
    CHECK(strcmp(appcfg_get_str("last_music", ""), "") == 0);
    CHECK(appcfg_get_int("last_music_pos", 9) == 0);
    CHECK(strcmp(appcfg_get_str("video_history", ""), "") == 0);
    appcfg_flush();

    set_clock_ms(90000);
    appcfg_init();
    CHECK(appcfg_get_int("brightness", 0) == 80);
    CHECK(appcfg_get_int("volume", 0) == 100);
    CHECK(appcfg_get_int("last_music_pos", 9) == 0);
    CHECK(strcmp(appcfg_get_str("video_history", ""), "") == 0);
    CHECK(file_contains(TEST_FILE, "video_history=\n"));
}

int main(void)
{
    printf("appcfg host tests (config dir: %s)\n", APPCFG_DIR);
    test_legacy_migration();
    printf("  migration: ok\n");
    test_dedupe_and_deferred();
    printf("  dedupe/deferred/flush: ok\n");
    test_failure_retry();
    printf("  failure/retry: ok\n");
    test_recovery();
    printf("  recovery/future protection: ok\n");
    test_long_values_and_reset();
    printf("  long value/reset defaults: ok\n");
    printf("all appcfg host tests passed\n");
    return 0;
}
