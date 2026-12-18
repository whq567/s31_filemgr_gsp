#include "pet_care.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    pet_profile_t profile;
    pet_profile_defaults(&profile);
    assert(!pet_profile_parse(&profile, "{\"version\":1,\"id\":\"../../x\"}"));
    assert(!pet_profile_parse(&profile, "{\"version\":2,\"id\":\"xiaozhi\"}"));
    assert(!pet_profile_parse(&profile, "{\"version\":1,\"id\":\"xiaozhi\"}false"));
    assert(pet_profile_parse(&profile, "{\"version\":1,\"id\":\"my_pet\",\"name\":\"团子\","
        "\"portrait\":{\"idle\":\"../oops.png\",\"happy\":\"happy.png\",\"sleep\":\"sleep.gif\",\"tired\":\"tired.mp4\"},"
        "\"pose_lines\":{\"idle\":\"坐一会儿吧。\",\"sleep\":\"bad\\nline\"},"
        "\"care\":{\"decay_minutes\":0},\"actions\":{\"feed\":{\"cooldown_seconds\":10.5}}}"));
    assert(!strcmp(profile.id, "my_pet") && !strcmp(profile.name, "团子"));
    assert(!profile.portrait[PET_IDLE][0] && !strcmp(profile.portrait[PET_HAPPY], "happy.png"));
    assert(!strcmp(profile.portrait[PET_SLEEP], "sleep.gif") && !profile.portrait[PET_TIRED][0]);
    assert(!strcmp(profile.pose_line[PET_IDLE], "坐一会儿吧。") && !profile.pose_line[PET_SLEEP][0]);
    assert(profile.decay_minutes == 15 && profile.cooldown[PET_FEED] == 60);
    assert(profile.ui.zoom == 100 && profile.ui.show_stats && !profile.ui.start_fullscreen);
    assert(!pet_profile_parse(&profile, "null") && !strcmp(profile.id, "my_pet"));
    assert(pet_profile_parse(&profile, "{\"version\":1,\"id\":\"my_pet\",\"ui\":{"
        "\"background\":\"#39506A\",\"background_end\":\"bad\",\"zoom\":130,"
        "\"offset_x\":46,\"offset_y\":-24,\"panel_opacity\":60,\"fit\":\"cover\",\"dock\":\"top\","
        "\"start_fullscreen\":true,\"show_stats\":false,\"show_radios\":false,\"show_pose_line\":false}}"));
    assert(profile.ui.background == 0x39506a && profile.ui.background_end == 0x40354b);
    assert(profile.ui.zoom == 130 && profile.ui.offset_x == 46 && profile.ui.offset_y == -24 && profile.ui.panel_opacity == 60);
    assert(profile.ui.dock_top && profile.ui.cover && profile.ui.start_fullscreen);
    assert(!profile.ui.show_stats && !profile.ui.show_radios && !profile.ui.show_pose_line);

    pet_care_t care;
    pet_progress_t invalid = {101, 0, 0, 0};
    assert(!pet_progress_valid(NULL) && !pet_progress_valid(&invalid));
    assert(!pet_progress_valid(&(pet_progress_t){0, 0, 0, 101}));
    assert(pet_progress_valid(&(pet_progress_t){100, 100, 100, 100}));
    pet_care_init(&care, &invalid, 100);
    assert(care.progress.satiety == 65);
    unsigned retry = 0;
    assert(pet_care_interact(&care, &profile, PET_FEED, 100, &retry));
    assert(care.progress.satiety == 83 && care.progress.bond == 2);
    assert(!pet_care_interact(&care, &profile, PET_FEED, 105, &retry) && retry == 55);
    assert(care.progress.satiety == 83 && care.progress.bond == 2);
    assert(pet_care_interact(&care, &profile, PET_REST, 105, &retry));
    assert(pet_care_interact(&care, &profile, PET_PAT, 105, &retry));
    assert(!pet_care_interact(&care, &profile, (pet_action_t)100, 105, &retry));
    assert(pet_care_interact(&care, &profile, PET_FEED, 160, &retry));
    assert(care.progress.satiety == 100 && care.progress.bond == 7);

    assert(!pet_care_tick(&care, &profile, 999));
    assert(pet_care_tick(&care, &profile, 1000));
    assert(care.progress.satiety == 97 && care.progress.energy == 90);
    assert(!pet_care_tick(&care, &profile, 1000));
    assert(pet_care_tick(&care, &profile, 100000));
    assert(care.progress.satiety == 61);

    pet_progress_t saved = {20, 24, 45, 54};
    pet_care_init(&care, &saved, 100);
    assert(pet_care_bond(&care) == PET_FAMILIAR && pet_care_idle_pose(&care) == PET_TIRED);
    assert(pet_care_interact(&care, &profile, PET_REST, 115, NULL));
    assert(pet_care_bond(&care) == PET_CLOSE && pet_care_idle_pose(&care) == PET_HUNGRY);
    assert(!strcmp(pet_care_reply(&care, &profile, PET_REST), profile.close_reply[PET_REST]));

    if (argc == 2) {
        FILE *sample = fopen(argv[1], "rb");
        assert(sample);
        char json[8193];
        size_t length = fread(json, 1, sizeof(json)-1, sample);
        assert(feof(sample));
        fclose(sample);
        json[length] = 0;
        assert(pet_profile_parse(&profile, json));
        assert(!strcmp(profile.id, "xiaozhi"));
    }
    puts("PASS profile, save validation, cooldown, caps, offline decay and bond stages");
}
