#include "app_router.h"

#include <stdio.h>
#include <string.h>

#define MAX_EVENTS 16
#define ARRAY_LEN(array) ((int)(sizeof(array) / sizeof((array)[0])))
#define CHECK(expression) check((expression) ? 1 : 0, #expression, __FILE__, __LINE__)

static const char HOME_NAME[] = "Home";
static const char FILES_NAME[] = "Files";
static const char MUSIC_NAME[] = "Music";
static const char PET_NAME[] = "Pet";
static const char VIDEO_NAME[] = "Video";
static const char QUICK_NAME[] = "Quick";

typedef struct {
    const char *name;
    app_id_t current;
} recorded_event_t;

static recorded_event_t g_events[MAX_EVENTS];
static int g_event_count;
static int g_checks;
static int g_failures;

static bool g_prepare_fails;
static bool g_reenter_prepare;
static bool g_reenter_hide;
static bool g_reenter_show;
static app_id_t g_reenter_prepare_target;
static app_id_t g_reenter_hide_target;
static app_id_t g_reenter_show_target;
static int g_reentry_attempts;
static bool g_reentry_all_rejected;

static void check(int ok, const char *expression, const char *file, int line)
{
    g_checks++;
    if (!ok) {
        g_failures++;
        fprintf(stderr, "%s:%d: check failed: %s\n", file, line, expression);
    }
}

static void clear_events(void)
{
    g_event_count = 0;
}

static void record_event(const char *name)
{
    if (g_event_count < MAX_EVENTS) {
        g_events[g_event_count].name = name;
        g_events[g_event_count].current = app_current();
    }
    g_event_count++;
}

static void expect_name(app_id_t id, const char *expected)
{
    const char *actual = app_name(id);

    if (expected == NULL) {
        CHECK(actual == NULL);
    } else {
        CHECK(actual != NULL);
        if (actual != NULL) {
            CHECK(strcmp(actual, expected) == 0);
        }
    }
}

static void expect_events(const recorded_event_t *expected, int expected_count)
{
    int i;
    int shared_count = g_event_count < expected_count ? g_event_count : expected_count;

    if (g_event_count != expected_count) {
        fprintf(stderr, "  events: expected %d, got %d\n",
                expected_count, g_event_count);
    }
    CHECK(g_event_count == expected_count);

    for (i = 0; i < shared_count; i++) {
        int name_matches = strcmp(g_events[i].name, expected[i].name) == 0;
        int current_matches = g_events[i].current == expected[i].current;

        if (!name_matches) {
            fprintf(stderr, "  event %d: expected '%s', got '%s'\n",
                    i, expected[i].name, g_events[i].name);
        }
        if (!current_matches) {
            fprintf(stderr, "  event %d '%s': expected current %d, got %d\n",
                    i, expected[i].name, (int)expected[i].current,
                    (int)g_events[i].current);
        }
        CHECK(name_matches);
        CHECK(current_matches);
    }
}

static void reset_controls(void)
{
    g_prepare_fails = false;
    g_reenter_prepare = false;
    g_reenter_hide = false;
    g_reenter_show = false;
    g_reenter_prepare_target = APP_COUNT;
    g_reenter_hide_target = APP_COUNT;
    g_reenter_show_target = APP_COUNT;
    g_reentry_attempts = 0;
    g_reentry_all_rejected = true;
}

static void maybe_reenter(bool enabled, app_id_t target)
{
    if (!enabled) {
        return;
    }
    g_reentry_attempts++;
    if (app_open(target)) {
        g_reentry_all_rejected = false;
    }
}

static bool begin_prepare(const char *event)
{
    record_event(event);
    maybe_reenter(g_reenter_prepare, g_reenter_prepare_target);
    return !g_prepare_fails;
}

static void begin_show(const char *event)
{
    record_event(event);
    maybe_reenter(g_reenter_show, g_reenter_show_target);
}

static void begin_hide(const char *event)
{
    record_event(event);
    maybe_reenter(g_reenter_hide, g_reenter_hide_target);
}

static bool home_prepare(void)
{
    return begin_prepare("prepare:home");
}

static void home_show(void)
{
    begin_show("show:home");
}

static void home_hide(void)
{
    begin_hide("hide:home");
}

static bool files_prepare(void)
{
    return begin_prepare("prepare:files");
}

static void files_show(void)
{
    begin_show("show:files");
}

static void files_hide(void)
{
    begin_hide("hide:files");
}

static bool music_prepare(void)
{
    return begin_prepare("prepare:music");
}

static void music_show(void)
{
    begin_show("show:music");
}

static void music_hide(void)
{
    begin_hide("hide:music");
}

static void pet_show(void)
{
    begin_show("show:pet");
}

static void pet_hide(void)
{
    begin_hide("hide:pet");
}

static void video_show(void)
{
    begin_show("show:video");
}

static bool quick_prepare(void)
{
    return begin_prepare("prepare:quick");
}

static void quick_show(void)
{
    begin_show("show:quick");
}

static void quick_hide(void)
{
    begin_hide("hide:quick");
}

static void test_initial_state_and_registration_validation(void)
{
    app_entry_t entry = {
        .name = "Invalid",
        .overlay = false,
        .prepare = NULL,
        .show = home_show,
        .hide = home_hide,
    };

    reset_controls();
    clear_events();

    CHECK(app_current() == APP_COUNT);
    expect_name(APP_HOME, NULL);
    expect_name(APP_COUNT, NULL);
    expect_name((app_id_t)-1, NULL);
    expect_name((app_id_t)(APP_COUNT + 1), NULL);

    CHECK(!app_open(APP_HOME));
    CHECK(!app_open(APP_QUICK));
    CHECK(!app_open((app_id_t)-1));
    CHECK(!app_open(APP_COUNT));
    CHECK(!app_open((app_id_t)(APP_COUNT + 1)));
    CHECK(app_current() == APP_COUNT);
    CHECK(g_event_count == 0);

    CHECK(!app_register(APP_HOME, NULL));
    CHECK(!app_register((app_id_t)-1, &entry));
    CHECK(!app_register(APP_COUNT, &entry));
    CHECK(!app_register((app_id_t)(APP_COUNT + 1), &entry));

    entry.name = NULL;
    CHECK(!app_register(APP_HOME, &entry));
    entry.name = "";
    CHECK(!app_register(APP_HOME, &entry));
    entry.name = "Invalid";
    entry.show = NULL;
    CHECK(!app_register(APP_HOME, &entry));
    entry.show = home_show;
    entry.hide = NULL;
    CHECK(!app_register(APP_HOME, &entry));

    entry.overlay = true;
    entry.show = NULL;
    CHECK(!app_register(APP_HOME, &entry));
    entry.show = home_show;
    entry.name = NULL;
    CHECK(!app_register(APP_HOME, &entry));

    expect_name(APP_HOME, NULL);
    CHECK(!app_open(APP_HOME));
    CHECK(app_current() == APP_COUNT);
    CHECK(g_event_count == 0);
}

static void test_registration_copy_and_names(void)
{
    app_entry_t entry = {
        .name = HOME_NAME,
        .overlay = false,
        .prepare = home_prepare,
        .show = home_show,
        .hide = home_hide,
    };
    app_entry_t duplicate = {
        .name = "Replacement",
        .overlay = false,
        .prepare = NULL,
        .show = quick_show,
        .hide = quick_hide,
    };

    reset_controls();
    CHECK(app_register(APP_HOME, &entry));
    expect_name(APP_HOME, HOME_NAME);

    entry.name = "Changed";
    entry.overlay = true;
    entry.prepare = quick_prepare;
    entry.show = quick_show;
    entry.hide = quick_hide;
    expect_name(APP_HOME, HOME_NAME);

    CHECK(!app_register(APP_HOME, &duplicate));
    expect_name(APP_HOME, HOME_NAME);

    entry = (app_entry_t){
        .name = FILES_NAME,
        .overlay = false,
        .prepare = files_prepare,
        .show = files_show,
        .hide = files_hide,
    };
    CHECK(app_register(APP_FILES, &entry));
    expect_name(APP_FILES, FILES_NAME);

    entry = (app_entry_t){
        .name = MUSIC_NAME,
        .overlay = false,
        .prepare = music_prepare,
        .show = music_show,
        .hide = music_hide,
    };
    CHECK(app_register(APP_MUSIC, &entry));
    expect_name(APP_MUSIC, MUSIC_NAME);

    entry = (app_entry_t){
        .name = PET_NAME,
        .overlay = false,
        .prepare = NULL,
        .show = pet_show,
        .hide = pet_hide,
    };
    CHECK(app_register(APP_PET, &entry));
    expect_name(APP_PET, PET_NAME);

    entry = (app_entry_t){
        .name = VIDEO_NAME,
        .overlay = true,
        .prepare = NULL,
        .show = video_show,
        .hide = NULL,
    };
    CHECK(app_register(APP_VIDEO, &entry));
    expect_name(APP_VIDEO, VIDEO_NAME);
    entry.overlay = false;
    entry.prepare = quick_prepare;
    entry.hide = quick_hide;
    expect_name(APP_VIDEO, VIDEO_NAME);

    entry = (app_entry_t){
        .name = QUICK_NAME,
        .overlay = true,
        .prepare = quick_prepare,
        .show = quick_show,
        .hide = quick_hide,
    };
    CHECK(app_register(APP_QUICK, &entry));
    expect_name(APP_QUICK, QUICK_NAME);

    expect_name(APP_WIFI, NULL);
    expect_name((app_id_t)-1, NULL);
    expect_name(APP_COUNT, NULL);

    clear_events();
    CHECK(!app_open(APP_WIFI));
    CHECK(app_current() == APP_COUNT);
    CHECK(g_event_count == 0);
}

static void test_overlay_from_no_foreground(void)
{
    const recorded_event_t quick_events[] = {
        {"prepare:quick", APP_COUNT},
        {"show:quick", APP_COUNT},
    };
    const recorded_event_t video_events[] = {
        {"show:video", APP_COUNT},
    };
    const recorded_event_t quick_failure[] = {
        {"prepare:quick", APP_COUNT},
    };

    reset_controls();
    CHECK(app_current() == APP_COUNT);

    clear_events();
    CHECK(app_open(APP_QUICK));
    CHECK(app_current() == APP_COUNT);
    expect_events(quick_events, ARRAY_LEN(quick_events));

    clear_events();
    CHECK(app_open(APP_QUICK));
    CHECK(app_current() == APP_COUNT);
    expect_events(quick_events, ARRAY_LEN(quick_events));

    clear_events();
    CHECK(app_open(APP_VIDEO));
    CHECK(app_current() == APP_COUNT);
    expect_events(video_events, ARRAY_LEN(video_events));

    g_prepare_fails = true;
    clear_events();
    CHECK(!app_open(APP_QUICK));
    CHECK(app_current() == APP_COUNT);
    expect_events(quick_failure, ARRAY_LEN(quick_failure));
    reset_controls();
}

static void test_lifecycle_order_and_repeated_open(void)
{
    const recorded_event_t open_home[] = {
        {"prepare:home", APP_COUNT},
        {"show:home", APP_HOME},
    };
    const recorded_event_t home_to_files[] = {
        {"prepare:files", APP_HOME},
        {"hide:home", APP_HOME},
        {"show:files", APP_FILES},
    };
    const recorded_event_t files_to_music[] = {
        {"prepare:music", APP_FILES},
        {"hide:files", APP_FILES},
        {"show:music", APP_MUSIC},
    };
    const recorded_event_t music_to_pet[] = {
        {"hide:music", APP_MUSIC},
        {"show:pet", APP_PET},
    };

    reset_controls();
    CHECK(app_current() == APP_COUNT);

    clear_events();
    CHECK(app_open(APP_HOME));
    CHECK(app_current() == APP_HOME);
    expect_events(open_home, ARRAY_LEN(open_home));

    clear_events();
    CHECK(app_open(APP_HOME));
    CHECK(app_current() == APP_HOME);
    CHECK(g_event_count == 0);

    clear_events();
    CHECK(app_open(APP_FILES));
    CHECK(app_current() == APP_FILES);
    expect_events(home_to_files, ARRAY_LEN(home_to_files));

    clear_events();
    CHECK(app_open(APP_MUSIC));
    CHECK(app_current() == APP_MUSIC);
    expect_events(files_to_music, ARRAY_LEN(files_to_music));

    clear_events();
    CHECK(app_open(APP_PET));
    CHECK(app_current() == APP_PET);
    expect_events(music_to_pet, ARRAY_LEN(music_to_pet));

    clear_events();
    CHECK(app_open(APP_PET));
    CHECK(app_current() == APP_PET);
    CHECK(g_event_count == 0);
}

static void test_prepare_failure_keeps_current(void)
{
    const recorded_event_t failed_files[] = {
        {"prepare:files", APP_PET},
    };
    const recorded_event_t recovered_files[] = {
        {"prepare:files", APP_PET},
        {"hide:pet", APP_PET},
        {"show:files", APP_FILES},
    };

    reset_controls();
    CHECK(app_open(APP_PET));
    clear_events();
    CHECK(app_current() == APP_PET);

    g_prepare_fails = true;
    CHECK(!app_open(APP_FILES));
    CHECK(app_current() == APP_PET);
    expect_events(failed_files, ARRAY_LEN(failed_files));

    g_prepare_fails = false;
    clear_events();
    CHECK(app_open(APP_FILES));
    CHECK(app_current() == APP_FILES);
    expect_events(recovered_files, ARRAY_LEN(recovered_files));

    g_prepare_fails = true;
    clear_events();
    CHECK(app_open(APP_FILES));
    CHECK(app_current() == APP_FILES);
    CHECK(g_event_count == 0);

    reset_controls();
}

static void test_reentrancy(void)
{
    const recorded_event_t open_home_reentrant[] = {
        {"prepare:home", APP_FILES},
        {"hide:files", APP_FILES},
        {"show:home", APP_HOME},
    };
    const recorded_event_t home_to_files[] = {
        {"prepare:files", APP_HOME},
        {"hide:home", APP_HOME},
        {"show:files", APP_FILES},
    };
    const recorded_event_t quick_reentrant[] = {
        {"prepare:quick", APP_FILES},
        {"show:quick", APP_FILES},
    };
    const recorded_event_t files_to_music[] = {
        {"prepare:music", APP_FILES},
        {"hide:files", APP_FILES},
        {"show:music", APP_MUSIC},
    };

    reset_controls();
    CHECK(app_open(APP_FILES));
    clear_events();
    CHECK(app_current() == APP_FILES);

    reset_controls();
    g_reenter_prepare = true;
    g_reenter_prepare_target = APP_MUSIC;
    g_reenter_hide = true;
    g_reenter_hide_target = APP_FILES;
    g_reenter_show = true;
    g_reenter_show_target = APP_HOME;

    clear_events();
    CHECK(app_open(APP_HOME));
    CHECK(app_current() == APP_HOME);
    expect_events(open_home_reentrant, ARRAY_LEN(open_home_reentrant));
    CHECK(g_reentry_attempts == 3);
    CHECK(g_reentry_all_rejected);

    reset_controls();
    clear_events();
    CHECK(app_open(APP_FILES));
    CHECK(app_current() == APP_FILES);
    expect_events(home_to_files, ARRAY_LEN(home_to_files));
    CHECK(g_reentry_attempts == 0);

    reset_controls();
    g_reenter_prepare = true;
    g_reenter_prepare_target = APP_VIDEO;
    g_reenter_show = true;
    g_reenter_show_target = APP_QUICK;

    clear_events();
    CHECK(app_open(APP_QUICK));
    CHECK(app_current() == APP_FILES);
    expect_events(quick_reentrant, ARRAY_LEN(quick_reentrant));
    CHECK(g_reentry_attempts == 2);
    CHECK(g_reentry_all_rejected);

    reset_controls();
    clear_events();
    CHECK(app_open(APP_MUSIC));
    CHECK(app_current() == APP_MUSIC);
    expect_events(files_to_music, ARRAY_LEN(files_to_music));
    CHECK(g_reentry_attempts == 0);
}

static void test_overlay_keeps_foreground(void)
{
    const recorded_event_t quick_events[] = {
        {"prepare:quick", APP_FILES},
        {"show:quick", APP_FILES},
    };
    const recorded_event_t quick_failure[] = {
        {"prepare:quick", APP_FILES},
    };
    const recorded_event_t video_events[] = {
        {"show:video", APP_FILES},
    };
    const recorded_event_t files_to_home[] = {
        {"prepare:home", APP_FILES},
        {"hide:files", APP_FILES},
        {"show:home", APP_HOME},
    };

    reset_controls();
    CHECK(app_open(APP_FILES));
    clear_events();
    CHECK(app_current() == APP_FILES);

    clear_events();
    CHECK(app_open(APP_QUICK));
    CHECK(app_current() == APP_FILES);
    expect_events(quick_events, ARRAY_LEN(quick_events));

    g_prepare_fails = true;
    clear_events();
    CHECK(!app_open(APP_QUICK));
    CHECK(app_current() == APP_FILES);
    expect_events(quick_failure, ARRAY_LEN(quick_failure));
    reset_controls();

    clear_events();
    CHECK(app_open(APP_VIDEO));
    CHECK(app_current() == APP_FILES);
    expect_events(video_events, ARRAY_LEN(video_events));

    clear_events();
    CHECK(app_open(APP_HOME));
    CHECK(app_current() == APP_HOME);
    expect_events(files_to_home, ARRAY_LEN(files_to_home));
}

int main(void)
{
    test_initial_state_and_registration_validation();
    test_registration_copy_and_names();
    test_overlay_from_no_foreground();
    test_lifecycle_order_and_repeated_open();
    test_prepare_failure_keeps_current();
    test_reentrancy();
    test_overlay_keeps_foreground();

    if (g_failures == 0) {
        printf("app_router_test OK (%d checks)\n", g_checks);
        return 0;
    }
    fprintf(stderr, "app_router_test FAILED: %d failure(s) in %d check(s)\n",
            g_failures, g_checks);
    return 1;
}
