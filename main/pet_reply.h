#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pet_wav.h"

#define PET_REPLY_TEXT 448
void pet_reply_context(unsigned generation);
bool pet_reply_playing(void);
void pet_reply_reap(void);
void pet_reply_discard(unsigned generation);
bool pet_cloud_speech(const char *text, pet_wav_t *wav);
bool pet_reply_cloud(pet_wav_t wav, unsigned generation);
bool pet_reply_say(const char *text, int fallback, unsigned generation);
typedef struct {
    bool cloud;
    char url[128], token[80], session[24];
    const int16_t *pcm;
    size_t frames;
    unsigned generation;
} pet_turn_t;
const char *pet_cloud_prepare(bool *enabled);
const char *pet_cloud_reply(const pet_turn_t *turn, const char *persona, char reply[PET_REPLY_TEXT]);
const char *pet_gateway_prepare(pet_turn_t *turn, unsigned generation);
const char *pet_gateway_reply(const pet_turn_t *turn, char reply[PET_REPLY_TEXT]);
