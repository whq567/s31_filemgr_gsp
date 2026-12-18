#include "pet_care.h"

#include <string.h>
#include "cJSON.h"

static const char *const actions[] = {"feed", "rest", "pat"};
static const char *const poses[] = {"idle", "happy", "sleep", "hungry", "tired"};

void pet_profile_defaults(pet_profile_t *profile)
{
    *profile = (pet_profile_t){
        .id = "xiaozhi",
        .name = "小栀",
        .persona = "你是温和、活泼的桌宠小栀。用自然的中文短句回应。",
        .reply = {"谢谢投喂，我吃饱啦。", "我要休息一会儿。", "被摸摸头，好开心呀。"},
        .close_reply = {"你记得我喜欢吃什么呢。", "待会见，我先眯一会儿。", "有你陪着，今天真好。"},
        .cooldown = {60, 90, 20},
        .decay_minutes = 15,
        .ui = {
            .background = 0x211b2e, .background_end = 0x40354b,
            .panel = 0x231e2c, .button = 0x51445e, .text = 0xfff3ed,
            .zoom = 100, .panel_opacity = 82,
            .show_stats = true, .show_radios = true, .show_pose_line = true,
        },
    };
}

static bool identifier(const char *value, const char *extra, size_t max)
{
    if (!value || !value[0] || strlen(value) >= max) return false;
    for (; *value; value++) {
        if ((*value >= 'a' && *value <= 'z') || (*value >= '0' && *value <= '9') ||
            strchr(extra, *value)) continue;
        return false;
    }
    return true;
}

static void copy_text(char *out, size_t capacity, const cJSON *entry)
{
    const char *value = cJSON_GetStringValue(entry);
    if (!value || !*value || strlen(value) >= capacity) return;
    for (const unsigned char *p = (const unsigned char *)value; *p; ++p)
        if (*p < 32 || *p == 127) return;
    strcpy(out, value);
}

static int integer_or(const cJSON *entry, int min, int max, int fallback)
{
    if (!cJSON_IsNumber(entry) || entry->valuedouble < min || entry->valuedouble > max ||
        entry->valuedouble != entry->valueint) return fallback;
    return entry->valueint;
}

static uint32_t color_or(const cJSON *entry, uint32_t fallback)
{
    const char *value = cJSON_GetStringValue(entry);
    if (!value || strlen(value) != 7 || *value++ != '#') return fallback;
    uint32_t color = 0;
    for (; *value; ++value) {
        unsigned char ch = (unsigned char)*value;
        if (ch >= 'A' && ch <= 'F') ch += 'a' - 'A';
        if (ch >= '0' && ch <= '9') color = color * 16 + ch - '0';
        else if (ch >= 'a' && ch <= 'f') color = color * 16 + ch - 'a' + 10;
        else return fallback;
    }
    return color;
}

static bool boolean_or(const cJSON *object, const char *key, bool fallback)
{
    const cJSON *entry = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsBool(entry) ? cJSON_IsTrue(entry) : fallback;
}

static void parse_ui(pet_ui_t *ui, const cJSON *object)
{
    ui->background = color_or(cJSON_GetObjectItemCaseSensitive(object, "background"), ui->background);
    ui->background_end = color_or(cJSON_GetObjectItemCaseSensitive(object, "background_end"), ui->background_end);
    ui->panel = color_or(cJSON_GetObjectItemCaseSensitive(object, "panel"), ui->panel);
    ui->button = color_or(cJSON_GetObjectItemCaseSensitive(object, "button"), ui->button);
    ui->text = color_or(cJSON_GetObjectItemCaseSensitive(object, "text"), ui->text);
    ui->zoom = integer_or(cJSON_GetObjectItemCaseSensitive(object, "zoom"), 60, 150, ui->zoom);
    ui->offset_x = integer_or(cJSON_GetObjectItemCaseSensitive(object, "offset_x"), -100, 100, ui->offset_x);
    ui->offset_y = integer_or(cJSON_GetObjectItemCaseSensitive(object, "offset_y"), -100, 100, ui->offset_y);
    ui->panel_opacity = integer_or(cJSON_GetObjectItemCaseSensitive(object, "panel_opacity"), 30, 100, ui->panel_opacity);
    const char *dock = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, "dock"));
    ui->dock_top = dock && !strcmp(dock, "top");
    const char *fit = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, "fit"));
    ui->cover = fit && !strcmp(fit, "cover");
    ui->start_fullscreen = boolean_or(object, "start_fullscreen", ui->start_fullscreen);
    ui->show_stats = boolean_or(object, "show_stats", ui->show_stats);
    ui->show_radios = boolean_or(object, "show_radios", ui->show_radios);
    ui->show_pose_line = boolean_or(object, "show_pose_line", ui->show_pose_line);
}

static bool bounded_nesting(const char *json)
{
    if (!json) return false;
    bool quoted = false, escaped = false;
    unsigned depth = 0;
    for (const char *p = json; *p; ++p) {
        if (quoted) {
            if (*p == '"' && !escaped) quoted = false;
            escaped = *p == '\\' && !escaped;
        } else if (*p == '"') quoted = true;
        else if (*p == '{' || *p == '[') {
            if (++depth > 12) return false;
        } else if (*p == '}' || *p == ']') {
            if (!depth) return false;
            --depth;
        }
    }
    return !quoted && !depth;
}

bool pet_profile_parse(pet_profile_t *profile, const char *json)
{
    if (!bounded_nesting(json)) return false;
    cJSON *root = cJSON_ParseWithOpts(json, NULL, 1);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "id"));
    pet_profile_t next;
    pet_profile_defaults(&next);
    if (integer_or(version, 1, 1, 0) != 1 || !identifier(id, "_-", sizeof(next.id))) {
        cJSON_Delete(root);
        return false;
    }

    strcpy(next.id, id);
    copy_text(next.name, sizeof(next.name), cJSON_GetObjectItemCaseSensitive(root, "name"));
    copy_text(next.persona, sizeof(next.persona), cJSON_GetObjectItemCaseSensitive(root, "persona"));
    const cJSON *pictures = cJSON_GetObjectItemCaseSensitive(root, "portrait");
    const cJSON *pose_lines = cJSON_GetObjectItemCaseSensitive(root, "pose_lines");
    for (int i = 0; i < PET_POSE_COUNT; i++) {
        copy_text(next.pose_line[i], sizeof(next.pose_line[i]), cJSON_GetObjectItemCaseSensitive(pose_lines, poses[i]));
        const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pictures, poses[i]));
        if (!identifier(value, "_-.", sizeof(next.portrait[i]))) continue;
        size_t length = strlen(value);
        const char *ext = length > 4 ? value + length - 4 : "";
        if (!strstr(value, "..") && (!strcmp(ext, ".png") || !strcmp(ext, ".gif")))
            strcpy(next.portrait[i], value);
    }

    const cJSON *growth = cJSON_GetObjectItemCaseSensitive(root, "care");
    next.decay_minutes = integer_or(cJSON_GetObjectItemCaseSensitive(growth, "decay_minutes"), 5, 120, next.decay_minutes);
    const cJSON *entries = cJSON_GetObjectItemCaseSensitive(root, "actions");
    for (int i = 0; i < PET_ACTION_COUNT; i++) {
        const cJSON *entry = cJSON_GetObjectItemCaseSensitive(entries, actions[i]);
        copy_text(next.reply[i], sizeof(next.reply[i]), cJSON_GetObjectItemCaseSensitive(entry, "reply"));
        copy_text(next.close_reply[i], sizeof(next.close_reply[i]), cJSON_GetObjectItemCaseSensitive(entry, "close_reply"));
        next.cooldown[i] = integer_or(cJSON_GetObjectItemCaseSensitive(entry, "cooldown_seconds"), 5, 600, next.cooldown[i]);
    }
    parse_ui(&next.ui, cJSON_GetObjectItemCaseSensitive(root, "ui"));
    cJSON_Delete(root);
    *profile = next;
    return true;
}

static uint8_t rise(uint8_t value, unsigned step)
{
    return value + step > 100 ? 100 : value + step;
}

static uint8_t fall(uint8_t value, unsigned step)
{
    return value < step ? 0 : value - step;
}

bool pet_progress_valid(const pet_progress_t *saved)
{
    return saved && saved->satiety <= 100 && saved->energy <= 100 &&
           saved->mood <= 100 && saved->bond <= 100;
}

void pet_care_init(pet_care_t *care, const pet_progress_t *saved, uint64_t now)
{
    *care = (pet_care_t){.progress = {65,70,75,0}, .decay_at = now};
    if (pet_progress_valid(saved))
        care->progress = *saved;
}

bool pet_care_tick(pet_care_t *care, const pet_profile_t *profile, uint64_t now)
{
    if (now < care->decay_at) return false;
    unsigned interval = profile->decay_minutes * 60;
    if (!interval) return false;
    uint64_t elapsed = (now - care->decay_at) / interval;
    if (!elapsed) return false;
    care->decay_at += elapsed * interval;
    unsigned steps = elapsed > 12 ? 12 : elapsed;
    pet_progress_t *s = &care->progress;
    pet_progress_t before = *s;
    s->satiety = fall(s->satiety, 3 * steps);
    s->energy = fall(s->energy, 2 * steps);
    s->mood = fall(s->mood, steps);
    return memcmp(&before, s, sizeof(before)) != 0;
}

bool pet_care_interact(pet_care_t *care, const pet_profile_t *profile, pet_action_t action,
                      uint64_t now, unsigned *retry)
{
    if (retry) *retry = 0;
    if ((unsigned)action >= PET_ACTION_COUNT) return false;
    if (now < care->available_at[action]) {
        if (retry) *retry = care->available_at[action] - now;
        return false;
    }
    care->available_at[action] = now + profile->cooldown[action];
    pet_progress_t *s = &care->progress;
    if (action == PET_FEED) {
        s->satiety = rise(s->satiety, 18);
        s->mood = rise(s->mood, 3);
    } else if (action == PET_REST) {
        s->energy = rise(s->energy, 22);
        s->mood = rise(s->mood, 2);
    } else {
        s->mood = rise(s->mood, 12);
    }
    s->bond = rise(s->bond, action == PET_PAT ? 1 : 2);
    return true;
}

pet_bond_t pet_care_bond(const pet_care_t *care)
{
    if (care->progress.bond >= 55) return PET_CLOSE;
    return care->progress.bond >= 20 ? PET_FAMILIAR : PET_NEW;
}

pet_pose_t pet_care_idle_pose(const pet_care_t *care)
{
    if (care->progress.energy < 25) return PET_TIRED;
    if (care->progress.satiety < 25) return PET_HUNGRY;
    return PET_IDLE;
}

const char *pet_care_reply(const pet_care_t *care, const pet_profile_t *profile, pet_action_t action)
{
    if ((unsigned)action >= PET_ACTION_COUNT) return "";
    if (pet_care_bond(care) == PET_CLOSE && profile->close_reply[action][0])
        return profile->close_reply[action];
    return profile->reply[action];
}
