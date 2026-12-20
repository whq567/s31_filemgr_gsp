#include "pet.h"
#include "pet_reply.h"
#include "pet_spoken.h"
#include "music_bt.h"
#include "settings.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_partition.h"
#include "esp_tts.h"
#include "esp_tts_voice_xiaole.h"
#include "esp_log.h"

#define TAG "pet_reply"
#define OUT_RATE 44100
#define MAX_FRAMES (OUT_RATE * 12)
#define GATEWAY_CONFIG "/sdcard/config/pet_gateway.txt"

#include "app_resource.h"
#include "sys_diag.h"
static const char *const prompts[] = {
    "谢谢投喂，我吃饱啦。",
    "我要休息一会儿。",
    "被摸摸头，好开心呀。",
};


static portMUX_TYPE audio_lock = portMUX_INITIALIZER_UNLOCKED;
static unsigned audio_context;
static uint8_t *owned_audio;
static const uint8_t *read_pos;
static size_t available;
static unsigned mono_rate, mono_phase;
static esp_tts_voice_t *voice;
static esp_tts_handle_t tts;
static esp_partition_mmap_handle_t voice_map;
static bool tts_attempted;

void pet_reply_context(unsigned generation)
{
    portENTER_CRITICAL(&audio_lock);
    uint8_t *old = owned_audio;
    owned_audio = NULL;
    read_pos = NULL;
    available = 0;
    audio_context = generation;
    portEXIT_CRITICAL(&audio_lock);
    free(old);
}

void pet_reply_discard(unsigned generation)
{
    portENTER_CRITICAL(&audio_lock);
    uint8_t *old = NULL;
    if (audio_context == generation) {
        old = owned_audio;
        owned_audio = NULL;
        read_pos = NULL;
        available = 0;
    }
    portEXIT_CRITICAL(&audio_lock);
    free(old);
}

void pet_reply_reap(void)
{
    // Never run the allocator in the A2DP callback.
    portENTER_CRITICAL(&audio_lock);
    uint8_t *done = available ? NULL : owned_audio;
    if (done) { owned_audio = NULL; read_pos = NULL; }
    portEXIT_CRITICAL(&audio_lock);
    free(done);
}

bool pet_reply_playing(void)
{
    portENTER_CRITICAL(&audio_lock);
    bool playing = available > 0;
    portEXIT_CRITICAL(&audio_lock);
    return playing;
}

int32_t pet_audio_read(uint8_t *buffer, int32_t length)
{
    if (length <= 0) return 0;
    portENTER_CRITICAL(&audio_lock);
    size_t count = available < (size_t)length ? available : (size_t)length;
    if (count && mono_rate) {
        count=pet_mono_read(&read_pos,&available,mono_rate,&mono_phase,buffer,length);
    } else if (count) {
        memcpy(buffer, read_pos, count);
        read_pos += count;
        available -= count;
    }
    portEXIT_CRITICAL(&audio_lock);
    if (!count) return 0;
    memset(buffer + count, 0, (size_t)length - count);
    return length;
}

static bool publish(const uint8_t *data, size_t size, uint8_t *owned, unsigned generation, unsigned rate)
{
    portENTER_CRITICAL(&audio_lock);
    bool use = audio_context == generation;
    uint8_t *old = use ? owned_audio : NULL;
    if (use) {
        owned_audio = owned;
        read_pos = data;
        available = size;
        mono_rate = rate;
        mono_phase = 0;
    }
    portEXIT_CRITICAL(&audio_lock);
    free(old);
    if (!use) free(owned);
    return use;
}

static bool tts_open(void)
{
    if (tts_attempted) return tts != NULL;
    tts_attempted = true;
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                          ESP_PARTITION_SUBTYPE_ANY, "pet_tts");
    const void *image = NULL;
    if (!part || esp_partition_mmap(part, 0, part->size, ESP_PARTITION_MMAP_DATA,
                                  &image, &voice_map) != ESP_OK) return false;
    const uint8_t *bytes = image;
    bool programmed = false;
    for (size_t i = 0; i < 64; ++i) programmed |= bytes[i] != 0xff;
    if (programmed) voice = esp_tts_voice_set_init(&esp_tts_voice_xiaole, (void *)image);
    if (voice) tts = esp_tts_create(voice);
    if (!tts) {
        if (voice) esp_tts_voice_set_free(voice);
        esp_partition_munmap(voice_map);
    }
    return tts != NULL;
}

bool pet_reply_cloud(pet_wav_t wav, unsigned generation)
{
    if (!music_bt_connected()) {
        free(wav.data);
        return false;
    }
    return publish(wav.data,wav.size,wav.data,generation,wav.rate);
}

static int16_t *synthesize(const char *text, size_t *frames_out)
{
    char spoken[PET_REPLY_TEXT];
    if (!pet_spoken(spoken,sizeof spoken,text) || !tts_open() ||
        !esp_tts_parse_chinese(tts, spoken)) return NULL;

    int16_t *pcm = NULL;
    size_t capacity = 0, frames = 0;
    unsigned phase = 0;
    int32_t previous = 0;
    bool first = true;
    bool truncated = false;
    int count;
    const int16_t *input;
    while ((input = esp_tts_stream_play(tts, &count, 2)) && count > 0) {
        size_t required = frames + ((uint64_t)count * OUT_RATE / voice->sample_rate) + 2;
        if (required > MAX_FRAMES) {
            truncated = true;
            break;
        }
        if (required > capacity) {
            size_t grown = required + 8192;
            if (grown > MAX_FRAMES) grown = MAX_FRAMES;
            int16_t *bigger = heap_caps_realloc(pcm, grown * 2 * sizeof(*pcm), MALLOC_CAP_SPIRAM);
            if (!bigger) {
                truncated = true;
                break;
            }
            pcm = bigger;
            capacity = grown;
        }
        for (int i = 0; i < count; i++) {
            const int32_t current = input[i];
            if (first) {
                previous = current;
                first = false;
            }
            phase += OUT_RATE;
            while (phase >= voice->sample_rate) {
                phase -= voice->sample_rate;
                // Interpolate across TTS block boundaries as well as within each block.
                const int32_t sample = current + (int64_t)(previous - current) * phase / OUT_RATE;
                pcm[2 * frames] = pcm[2 * frames + 1] = sample;
                ++frames;
            }
            previous = current;
        }
    }
    esp_tts_stream_reset(tts);
    if (truncated || !frames) {
        free(pcm);
        pcm = NULL;
        frames = 0;
    }
    *frames_out = frames;
    return pcm;
}

bool pet_reply_say(const char *text, int fallback, unsigned generation)
{
    if (!music_bt_connected()) return false;
    if (fallback >= 0 && fallback < sizeof(prompts) / sizeof(prompts[0]) &&
        !strcmp(text, prompts[fallback])) {
        size_t bytes = 0;
        uint8_t *data = resource_prompt(fallback, &bytes);
        if (data) return publish(data, bytes, data, generation, 0);
        diag_event(DIAG_PROMPT_FALLBACK, fallback);
    }
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (settings_wifi_ready() && sta && esp_netif_is_netif_up(sta)) return false;
    size_t frames = 0;
    int16_t *pcm = synthesize(text, &frames);
    if (tts) {
        esp_tts_destroy(tts);
        esp_tts_voice_set_free(voice);
        esp_partition_munmap(voice_map);
        tts=NULL;
        voice=NULL;
        tts_attempted=false;
    }
    if (pcm) {
        ESP_LOGI(TAG, "Synthesized prompt frames=%u", (unsigned)frames);
        return publish((const uint8_t *)pcm, frames * 4, (uint8_t *)pcm, generation, 0);
    }
    return false;
}

static bool gateway_config(char *url, char *token)
{
    FILE *file = resource_open(GATEWAY_CONFIG);
    if (!file) return false;
    bool valid = true;
    char line[192];
    while (fgets(line, sizeof(line), file)) {
        size_t n = strcspn(line, "\r\n");
        if (!feof(file) && !line[n]) {
            valid = false;
            break;
        }
        line[n] = 0;
        if (!strncmp(line, "url=", 4) && n > 4 && n - 4 < 128)
            strcpy(url, line + 4);
        if (!strncmp(line, "token=", 6) && n > 6 && n - 6 < 80)
            strcpy(token, line + 6);
    }
    fclose(file);
    return valid && !strncmp(url, "http://", 7) && strlen(token) >= 16 &&
           strpbrk(url, " \t@") == NULL && strpbrk(token, " \t") == NULL;
}

const char *pet_gateway_prepare(pet_turn_t *turn, unsigned generation)
{
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip;
    if (!settings_wifi_ready() || !sta || esp_netif_get_ip_info(sta, &ip) != ESP_OK || !ip.ip.addr)
        return "请先连接无线网络";
    turn->url[0] = turn->token[0] = 0;
    const char *error = pet_cloud_prepare(&turn->cloud);
    if (error || turn->cloud) {
        turn->generation = generation;
        turn->session[0] = 0;
        return error;
    }
    if (!gateway_config(turn->url, turn->token)) return "请检查配置 pet_gateway.txt";
    if (turn->generation != generation || !turn->session[0]) {
        turn->generation = generation;
        snprintf(turn->session, sizeof(turn->session), "%08x%08x", (unsigned)esp_random(), (unsigned)esp_random());
    }
    return NULL;
}

const char *pet_gateway_reply(const pet_turn_t *turn, char reply[PET_REPLY_TEXT])
{
    char auth[88];
    snprintf(auth, sizeof(auth), "Bearer %s", turn->token);
    esp_http_client_config_t cfg = {.url=turn->url, .method=HTTP_METHOD_POST,
                                   .timeout_ms=5000, .disable_auto_redirect=true};
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return "内存不足，请稍后再试";
    const char *error = "无法连接电脑，请检查网关";
    int length = -1;
    size_t bytes = turn->frames * sizeof(int16_t), sent = 0;
    if (esp_http_client_set_header(client, "Content-Type", "application/octet-stream") == ESP_OK &&
        esp_http_client_set_header(client, "Authorization", auth) == ESP_OK &&
        esp_http_client_set_header(client, "X-Pet-Session", turn->session) == ESP_OK &&
        esp_http_client_open(client, bytes) == ESP_OK) {
        while (sent < bytes) {
            int n = esp_http_client_write(client, (const char *)turn->pcm + sent, bytes - sent);
            if (n <= 0) break;
            sent += n;
        }
        error = "等待回复超时，请稍后再试";
        esp_http_client_set_timeout_ms(client, 23000);
        if (sent == bytes && esp_http_client_fetch_headers(client) >= 0) {
            int status = esp_http_client_get_status_code(client);
            if (status == 200) {
                length = esp_http_client_read_response(client, reply, PET_REPLY_TEXT - 1);
                if (!esp_http_client_is_complete_data_received(client)) length = -1;
                error = "回复不完整，请再试一次";
            } else if (status == 401) error = "网关令牌不匹配";
            else if (status == 503) error = "电脑正忙，请稍后再试";
            else if (status == 502) error = "云端请求失败，请检查电脑网关";
            else error = "请检查网关地址和版本";
        }
        esp_http_client_close(client);
    }
    esp_http_client_cleanup(client);
    if (length <= 0) return error;
    reply[length] = 0;
    return NULL;
}
