#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { PET_FEED, PET_REST, PET_PAT, PET_ACTION_COUNT } pet_action_t;
typedef enum { PET_IDLE, PET_HAPPY, PET_SLEEP, PET_HUNGRY, PET_TIRED, PET_POSE_COUNT } pet_pose_t;
typedef enum { PET_NEW, PET_FAMILIAR, PET_CLOSE } pet_bond_t;

typedef struct {
    uint32_t background, background_end, panel, button, text;
    uint16_t zoom;
    int16_t offset_x, offset_y;
    uint8_t panel_opacity;
    bool dock_top, cover, start_fullscreen, show_stats, show_radios, show_pose_line;
} pet_ui_t;

typedef struct {
    char id[15];
    char name[40];
    char persona[384];
    char portrait[PET_POSE_COUNT][48];
    char pose_line[PET_POSE_COUNT][120];
    char reply[PET_ACTION_COUNT][120];
    char close_reply[PET_ACTION_COUNT][120];
    uint16_t cooldown[PET_ACTION_COUNT];
    uint16_t decay_minutes;
    pet_ui_t ui;
} pet_profile_t;

typedef struct {
    uint8_t satiety, energy, mood, bond;
} pet_progress_t;

typedef struct {
    pet_progress_t progress;
    uint64_t decay_at;
    uint64_t available_at[PET_ACTION_COUNT];
} pet_care_t;

void pet_profile_defaults(pet_profile_t *profile);
bool pet_profile_parse(pet_profile_t *profile, const char *json);
bool pet_progress_valid(const pet_progress_t *saved);
void pet_care_init(pet_care_t *care, const pet_progress_t *saved, uint64_t now);
bool pet_care_tick(pet_care_t *care, const pet_profile_t *profile, uint64_t now);
bool pet_care_interact(pet_care_t *care, const pet_profile_t *profile, pet_action_t action,
                      uint64_t now, unsigned *retry);
pet_bond_t pet_care_bond(const pet_care_t *care);
pet_pose_t pet_care_idle_pose(const pet_care_t *care);
const char *pet_care_reply(const pet_care_t *care, const pet_profile_t *profile, pet_action_t action);
