#include "pet.h"
#include "pet_reply.h"
#include "pet_care.h"
#include "pet_gif.h"
#include "theme_ui.h"
#include "nvs.h"
#include "app_router.h"
#include "app_resource.h"
#include "appcfg.h"
#include "music_bt.h"
#include "music_ui.h"
#include "video_ui.h"
#include "settings.h"
#include "lvgl.h"
#include "src/extra/libs/gif/gifdec.h"
#include <stdlib.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_afe_sr_models.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "model_path.h"

#define TAG "pet_voice"
#define ASR_SAMPLE_RATE 16000
#define PIN_MIC_SCK GPIO_NUM_47
#define PIN_MIC_WS GPIO_NUM_48
#define PIN_MIC_SD GPIO_NUM_46
#define PIN_MIC_EN GPIO_NUM_49
#define COMMAND_TIME_MS 5000
#define COMMAND_ID_BASE 1
enum { REC_IDLE, REC_HOLD, REC_RELEASE, REC_CANCEL };
static atomic_uint rec_state, rec_frames, rec_limit;
static lv_obj_t *rec_button, *limit_button;
static bool long_pressed;
static int press_y;
enum { REQUEST_NONE, REQUEST_LISTEN, REQUEST_GATEWAY };
enum { PET_SCREEN_W = 460, PET_SCREEN_H = 460, HUD_W = 444, STATUS_LINE_H = 30 };

LV_FONT_DECLARE(cjk_font_24);
enum { OPEN_VIDEO = PET_ACTION_COUNT, OPEN_MUSIC, OPEN_FILES, COMMAND_COUNT };
static const char *const pinyin[COMMAND_COUNT] = {
    [PET_FEED] = "wei shi", [PET_REST] = "xiu xi", [PET_PAT] = "mo mo tou",
    [OPEN_VIDEO] = "da kai shi pin", [OPEN_MUSIC] = "da kai yin yue",
    [OPEN_FILES] = "da kai wen jian guan li qi",
};
static const char *const wake_hint = "嗨乐鑫  ·  喂食 / 休息 / 摸摸头\n打开视频 / 打开音乐 / 打开文件管理器";
static i2s_chan_handle_t s_rx;
static atomic_uint scope, request;
static atomic_bool worker_failed;
enum { SPEECH_IDLE, SPEECH_WAIT, SPEECH_TEXT, SPEECH_AUDIO };
static atomic_int online_speech;
static unsigned next_scope;
static pet_profile_t profile;
static pet_care_t care;
static bool profile_loaded;
static QueueHandle_t speech;
static lv_obj_t *avatar, *sprite;
static lv_img_dsc_t portrait;
static gd_GIF *portrait_gif;
static uint8_t *portrait_gif_bytes;
static lv_timer_t *portrait_timer;
static pet_pose_t current_pose = PET_POSE_COUNT;
static uint64_t show_pose_until;
static const char *profile_path = "/sdcard/config/pet.json";
static QueueHandle_t messages;
static TaskHandle_t voice_task_handle;
static lv_obj_t *page, *status_label, *stats, *radios, *left_eye, *right_eye, *mouth;
static lv_obj_t *pose_label, *header, *dock, *dock_actions, *dock_tools;
static int status_height = STATUS_LINE_H;

typedef struct {
    unsigned generation;
    int action;
    char text[PET_REPLY_TEXT];
} pet_message_t;

static void send_message(unsigned generation, const char *text, int action)
{
    pet_message_t msg = {.generation=generation,.action=action};
    strlcpy(msg.text, text, sizeof(msg.text));
    xQueueSend(messages, &msg, 0);
}

static esp_err_t mic_init(void)
{
    gpio_config_t en = {
        .pin_bit_mask = (1ULL << PIN_MIC_EN),
        .mode = GPIO_MODE_OUTPUT,
    };
    static bool en_configured;
    if (!en_configured) {
        esp_err_t init = gpio_config(&en);
        if (init != ESP_OK) return init;
        en_configured = true;
    }
    gpio_set_level(PIN_MIC_EN, 1);
    vTaskDelay(pdMS_TO_TICKS(50));

    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    // Four 25 ms buffers retain 100 ms of capture and release 6400 DMA bytes.
    chan.dma_desc_num = 4;
    chan.dma_frame_num = 400;
    esp_err_t e = i2s_new_channel(&chan, NULL, &s_rx);
    if (e != ESP_OK) {
        return e;
    }

    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(ASR_SAMPLE_RATE),
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = PIN_MIC_SCK,
            .ws = PIN_MIC_WS,
            .dout = I2S_GPIO_UNUSED,
            .din = PIN_MIC_SD,
            .invert_flags = { .bclk_inv = true },   /* 实测有效：BCLK 反相 */
        },
    };
    std.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    std.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
    /* Use the S31 microphone probe timing: BCLK inverted, no additional bit shift, left slot. */
    std.slot_cfg.bit_shift = false;

    e = i2s_channel_init_std_mode(s_rx, &std);
    if (e != ESP_OK) {
        return e;
    }
    return ESP_OK;
}



typedef struct {
    const esp_afe_sr_iface_t *afe;
    esp_afe_sr_data_t *afe_data;
    const esp_mn_iface_t *command;
    model_iface_data_t *command_data;
    int command_samples;
    int16_t *frame;
    int used;
    bool listening;
} recognizer_t;


static bool create_recognizer(recognizer_t *r)
{
    // Keep only the flash mapping between visits, never the running AFE.
    static srmodel_list_t *models;
    if (!models) models = esp_srmodel_init("model");
    if (!models) return false;
    char *wake_name = esp_srmodel_filter(models, "wn", "hilexin");
    char *command_name = esp_srmodel_filter(models, ESP_MN_PREFIX, ESP_MN_CHINESE);
    if (!wake_name || !command_name) return false;
    afe_config_t *cfg = afe_config_init("M", models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    if (!cfg) return false;
    cfg->aec_init = false;
    cfg->se_init = false;
    cfg->ns_init = false;
    cfg->vad_init = true;
    cfg->agc_init = true;
    cfg->agc_mode = AFE_AGC_MODE_WEBRTC;
    cfg->wakenet_init = true;
    cfg->wakenet_model_name = wake_name;
    cfg->wakenet_mode = DET_MODE_95;
    cfg->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    r->afe = esp_afe_handle_from_config(cfg);
    if (r->afe) r->afe_data = r->afe->create_from_config(cfg);
    afe_config_free(cfg);
    r->command = esp_mn_handle_from_name(command_name);
    if (!r->afe_data || !r->command) return false;
    r->afe->set_wakenet_threshold(r->afe_data, 1, 0.48f);
    r->command_data = r->command->create(command_name, COMMAND_TIME_MS);
    if (!r->command_data) return false;
    if (esp_mn_commands_alloc(r->command, r->command_data) != ESP_OK) return false;
    for (int i=0; i<COMMAND_COUNT; i++) {
        esp_err_t result = esp_mn_commands_add(i + COMMAND_ID_BASE, pinyin[i]);
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "command %s: %s", pinyin[i], esp_err_to_name(result));
            return false;
        }
    }
    esp_mn_error_t *errors = esp_mn_commands_update();
    if (errors && errors->num) {
        ESP_LOGE(TAG, "%d commands rejected by MultiNet", errors->num);
        return false;
    }
    r->command_samples = r->command->get_samp_chunksize(r->command_data);
    if (r->command_samples <= 0 || r->command->get_samp_rate(r->command_data) != ASR_SAMPLE_RATE ||
        r->afe->get_samp_rate(r->afe_data) != ASR_SAMPLE_RATE) return false;
    r->frame = heap_caps_aligned_calloc(16, r->command_samples, sizeof(*r->frame), MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "models %s / %s, AFE feed=%d and command=%d, internal=%u, PSRAM=%u", wake_name,
             command_name, r->afe->get_feed_chunksize(r->afe_data), r->command_samples,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return r->frame != NULL;
}



static void consume(recognizer_t *r, const int16_t *pcm, size_t count, unsigned generation)
{
    while (count && r->listening) {
        size_t take = r->command_samples - r->used;
        if (take > count) take = count;
        memcpy(r->frame + r->used, pcm, take * sizeof(*pcm));
        r->used += take;
        pcm += take;
        count -= take;
        if (r->used < r->command_samples) continue;
        r->used = 0;
        esp_mn_state_t state = r->command->detect(r->command_data, r->frame);
        if (state == ESP_MN_STATE_DETECTING) continue;
        r->listening = false;
        r->afe->enable_wakenet(r->afe_data);
        if (state == ESP_MN_STATE_DETECTED) {
            const esp_mn_results_t *result = r->command->get_results(r->command_data);
            int id = result && result->num ? result->command_id[0] - COMMAND_ID_BASE : -1;
            if (id >= 0 && id < COMMAND_COUNT && atomic_load(&scope) == generation) {
                send_message(generation, "", id);
                ESP_LOGI(TAG, "Offline action=%s", pinyin[id]);
                return;
            }
        }
        send_message(generation, "没有听清，请重新唤醒", -1);
    }
}

// A submitted turn owns the recording even if the user leaves the pet page.
// Only the voice task may start a turn, and only the UI thread may update labels.
static atomic_bool turn_busy;
static pet_turn_t turn;
enum { ONLINE_REPLY = -2 };

static void finish_turn(void)
{
    free((void *)turn.pcm);
    turn.pcm = NULL;
    turn.frames = 0;
    atomic_store(&turn_busy, false);
}

static void run_turn(void)
{
    const unsigned generation = turn.generation;
    if (atomic_load(&scope) == generation) {
        char reply[PET_REPLY_TEXT];
        const char *error = turn.cloud ? pet_cloud_reply(&turn, profile.persona, reply)
                                       : pet_gateway_reply(&turn, reply);
        if (atomic_load(&scope) == generation) {
            send_message(generation, error ? error : reply, error ? -1 : ONLINE_REPLY);
            ESP_LOGI(TAG, "%s turn %s", turn.cloud ? "Cloud" : "Gateway", error ? "failed" : "complete");
            free((void *)turn.pcm);
            turn.pcm=NULL;
            if (!error && turn.cloud && music_bt_connected()) {
                atomic_store(&online_speech,SPEECH_WAIT);
                pet_wav_t wav;
                bool played=pet_cloud_speech(reply,&wav) && pet_reply_cloud(wav,generation);
                if (atomic_load(&scope)==generation)
                    atomic_store(&online_speech,played?SPEECH_AUDIO:SPEECH_TEXT);
                ESP_LOGI(TAG,"Cloud speech %s bytes=%u rate=%u",played?"queued":"unavailable",
                         (unsigned)wav.size,wav.rate);
            } else atomic_store(&online_speech,SPEECH_TEXT);
        }
    }
    finish_turn();
}

static void gateway_task(void *unused)
{
    (void)unused;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        run_turn();
    }
}

// Single producer (voice task), one submitted recording protected by turn_busy.
// Keep the stack out of the DMA heap and reuse it across turns.
static bool submit_turn(void)
{
    static TaskHandle_t worker;
    if (!worker && xTaskCreateWithCaps(gateway_task, "pet_gateway", 16384, NULL,
                                       3, &worker, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
        return false;
    xTaskNotifyGive(worker);
    return true;
}

static void voice_session(unsigned session)
{
    int16_t *recording = NULL;
    recognizer_t r = {0};
    int32_t *raw = NULL;
    int16_t *mono = NULL;
    if (mic_init() != ESP_OK || !create_recognizer(&r)) goto failed;
    int size = r.afe->get_feed_chunksize(r.afe_data);
    if (size <= 0) goto failed;
    raw = heap_caps_malloc(size * 2 * sizeof(*raw), MALLOC_CAP_SPIRAM);
    mono = heap_caps_aligned_calloc(16, size, sizeof(*mono), MALLOC_CAP_SPIRAM);
    if (!raw || !mono) goto failed;

    unsigned last = 0;
    size_t used = 0, recorded = 0, capacity = 0;
    bool gateway = false;
    int64_t last_sound = -1000000;
    for (;;) {
        unsigned generation = atomic_load(&scope);
        if (generation != session) {
            if (gateway) {
                free(recording);
                atomic_store(&turn_busy, false);
            }
            if (last) i2s_channel_disable(s_rx);
            break;
        }
        if (!last) {
            if (i2s_channel_enable(s_rx) != ESP_OK) goto failed;
            last = generation;
            send_message(generation, wake_hint, -1);
        }
        if (pet_reply_playing() && !music_bt_connected()) pet_reply_discard(generation);
        pet_message_t vocal;
        if (xQueueReceive(speech, &vocal, 0) == pdPASS && vocal.generation == generation &&
            music_bt_connected() && !gateway) {
            i2s_channel_disable(s_rx);
            pet_reply_say(vocal.text, vocal.action, generation);
            r.afe->reset_buffer(r.afe_data);
            i2s_channel_enable(s_rx);
            used = 0;
        }

        unsigned requested = atomic_exchange(&request, REQUEST_NONE);
        if (requested == REQUEST_GATEWAY && !gateway) {
            if (atomic_exchange(&turn_busy, true)) {
                rec_state=REC_IDLE;
                continue;
            }
            const char *error = pet_gateway_prepare(&turn, generation);
            if (error || atomic_load(&scope) != generation) {
                if (error) send_message(generation, error, -1);
                rec_state=REC_IDLE;
                atomic_store(&turn_busy, false);
                continue;
            }
            capacity = ASR_SAMPLE_RATE * atomic_load(&rec_limit);
            recording = heap_caps_malloc(capacity * sizeof(*recording), MALLOC_CAP_SPIRAM);
            if (!recording) {
                rec_state=REC_IDLE;
                atomic_store(&turn_busy, false);
                send_message(generation, "录音内存不足，请稍后再试", -1);
                continue;
            }
            gateway = true;
            used = 0;
            recorded = 0;
            r.listening = false;
            r.afe->disable_wakenet(r.afe_data);
            ESP_LOGI(TAG,"Hold recording limit=%u s",(unsigned)(capacity/ASR_SAMPLE_RATE));
        } else if (requested == REQUEST_LISTEN && !gateway) {
            r.listening = true;
            r.used = 0;
            r.command->clean(r.command_data);
            r.afe->disable_wakenet(r.afe_data);
            send_message(generation, "我在听", -1);
        }

        size_t bytes = 0;
        if (i2s_channel_read(s_rx, raw, (size - used) * 2 * sizeof(*raw), &bytes, 200) != ESP_OK) {
            if (!gateway) continue;
            rec_state=REC_CANCEL;
            used=size;
            bytes=0;
        }
        size_t frames = bytes / (2 * sizeof(*raw));
        for (size_t i = 0; i < frames; ++i) mono[used++] = raw[2*i] >> 16;
        if (used != size) continue;
        used = 0;

        if (gateway) {
            unsigned state=atomic_load(&rec_state);
            size_t copy = capacity - recorded;
            if (copy > size) copy = size;
            if (state!=REC_HOLD) copy=0;
            memcpy(recording + recorded, mono, copy * sizeof(*recording));
            recorded += copy;
            rec_frames=recorded;
            if (state==REC_HOLD && recorded<capacity) continue;
            state=atomic_exchange(&rec_state,REC_IDLE);
            gateway = false;
            turn.pcm = recording;
            recording = NULL;
            turn.frames = recorded;
            if (state==REC_CANCEL || state==REC_IDLE || recorded<ASR_SAMPLE_RATE/3) {
                finish_turn();
                send_message(generation,state==REC_RELEASE?"录音太短，请长按说话":"已取消录音",-1);
                ESP_LOGI(TAG,"Hold recording discarded");
            } else if (atomic_load(&scope) == generation) {
                ESP_LOGI(TAG,"Hold recording send=%u ms mode=%s",
                         (unsigned)(recorded*1000/ASR_SAMPLE_RATE),recorded==capacity?"limit":"release");
                send_message(generation, turn.cloud ? "正在等待云端回复" : "正在等待电脑回复", -1);
                if (!submit_turn()) {
                    finish_turn();
                    send_message(generation, "内存不足，请稍后再试", -1);
                }
            } else finish_turn();
            r.afe->reset_buffer(r.afe_data);
            r.afe->enable_wakenet(r.afe_data);
            continue;
        }

        r.afe->feed(r.afe_data, mono);
        afe_fetch_result_t *chunk = r.afe->fetch_with_delay(r.afe_data, pdMS_TO_TICKS(4));
        if (!chunk || chunk->ret_value != ESP_OK || !chunk->data || chunk->data_size <= 0) continue;
        int64_t now = esp_timer_get_time();
        if (pet_reply_playing()) last_sound = now;
        if (now - last_sound < 400000) continue;
        if (r.listening) {
            consume(&r, chunk->data, chunk->data_size / sizeof(int16_t), generation);
        } else if (chunk->wakeup_state == WAKENET_DETECTED) {
            r.listening = true;
            r.used = 0;
            r.command->clean(r.command_data);
            r.afe->disable_wakenet(r.afe_data);
            send_message(generation, "我在听", -1);
            ESP_LOGI(TAG, "Wake detected");
        }
    }
    goto cleanup;
failed:
    atomic_store(&worker_failed, true);
cleanup:
    // Only the voice task touches the I2S handle and recognizer objects.
    if (s_rx) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(i2s_del_channel(s_rx));
        s_rx = NULL;
    }
    gpio_set_level(PIN_MIC_EN, 0);
    if (r.command_data) {
        // MultiNet7 destroy releases its command list internally.
        r.command->destroy(r.command_data);
    }
    if (r.afe_data) r.afe->destroy(r.afe_data);
    free(r.frame);
    free(mono);
    free(raw);
    ESP_LOGI(TAG, "Voice released: internal=%uKB largest=%uKB",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024,
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024);
}

static void voice_task(void *unused)
{
    (void)unused;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        unsigned session = atomic_load(&scope);
        if (!session) continue;
        atomic_store(&worker_failed, false);
        voice_session(session);
    }
}

static uint64_t uptime_seconds(void)
{
    return esp_timer_get_time() / 1000000;
}

static bool read_progress(const char *space, pet_progress_t *out)
{
    nvs_handle_t handle;
    if (nvs_open(space, NVS_READONLY, &handle) != ESP_OK) return false;
    size_t size = sizeof(*out);
    esp_err_t err = nvs_get_blob(handle, profile.id, out, &size);
    nvs_close(handle);
    return err == ESP_OK && size == sizeof(*out) && pet_progress_valid(out);
}

static esp_err_t write_progress(const char *space, const pet_progress_t *progress)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(space, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_blob(handle, profile.id, progress, sizeof(*progress));
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    return err;
}

static void load_profile(void)
{
    if (profile_loaded) return;
    profile_loaded = true;
    pet_profile_defaults(&profile);
    char *json = (char *)resource_read(profile_path, 8192, true, NULL);
    if (json && !pet_profile_parse(&profile, json)) ESP_LOGW(TAG, "Invalid pet profile");
    free(json);

    pet_progress_t saved;
    bool valid = read_progress("pet_care_v1", &saved);
    if (!valid && read_progress("pet_care_bak", &saved)) {
        ESP_LOGW(TAG, "Restored previous pet progress");
        valid = true;
    }
    pet_care_init(&care, valid ? &saved : NULL, uptime_seconds());
}

static void save_care(void)
{
    pet_progress_t previous;
    if (!pet_progress_valid(&care.progress)) return;
    if (read_progress("pet_care_v1", &previous)) {
        if (!memcmp(&previous, &care.progress, sizeof(previous))) return;
        if (write_progress("pet_care_bak", &previous) != ESP_OK)
            ESP_LOGW(TAG, "Pet backup unavailable");
    }
    esp_err_t err = write_progress("pet_care_v1", &care.progress);
    if (err != ESP_OK) ESP_LOGW(TAG, "Care save: %s", esp_err_to_name(err));
}

static void clear_portrait(void)
{
    lv_obj_add_flag(sprite, LV_OBJ_FLAG_HIDDEN);
    lv_timer_pause(portrait_timer);
    if (portrait.data) {
        lv_img_cache_invalidate_src(&portrait);
        lv_img_set_src(sprite, NULL);
        if (portrait_gif) free((void *)portrait.data);
        else lv_mem_free((void *)portrait.data);
        memset(&portrait, 0, sizeof(portrait));
    }
    if (portrait_gif) {
        gd_close_gif(portrait_gif);
        portrait_gif = NULL;
    }
    free(portrait_gif_bytes);
    portrait_gif_bytes = NULL;
}

static void render_gif_frame(void)
{
    uint8_t *output = (uint8_t *)portrait.data;
    memcpy(output, portrait_gif->canvas, portrait.data_size);
    gd_render_frame(portrait_gif, output);
    lv_img_cache_invalidate_src(&portrait);
    lv_obj_invalidate(sprite);
    const uint32_t delay_ms = portrait_gif->gce.delay * 10u;
    const bool active = current_pose == PET_HAPPY || current_pose == PET_SLEEP;
    const uint32_t minimum_ms = active ? 125 : 333;
    lv_timer_set_period(portrait_timer, delay_ms < minimum_ms ? minimum_ms : delay_ms);
}

static void advance_portrait(lv_timer_t *timer)
{
    const size_t previous = portrait_gif->f_rw_p;
    if (gd_get_frame(portrait_gif) != 1) {
        lv_timer_pause(timer);
        return;
    }
    if (portrait_gif->f_rw_p <= previous && portrait_gif->gce.transparency)
        memset(portrait_gif->canvas, 0, portrait.data_size);
    render_gif_frame();
}

static bool start_gif(uint8_t *bytes, size_t length)
{
    if (!pet_gif_check(bytes, length)) return false;
    gd_GIF *gif = gd_open_gif_data(bytes);
    if (!gif) return false;
    const size_t pixel_bytes = (size_t)gif->width * gif->height * LV_IMG_PX_SIZE_ALPHA_BYTE;
    uint8_t *pixels = heap_caps_malloc(pixel_bytes, MALLOC_CAP_SPIRAM);
    if (!pixels || gd_get_frame(gif) != 1) {
        free(pixels);
        gd_close_gif(gif);
        return false;
    }
    if (gif->gce.transparency) memset(gif->canvas, 0, pixel_bytes);
    portrait_gif = gif;
    portrait_gif_bytes = bytes;
    portrait = (lv_img_dsc_t){
        .header = {.cf = LV_IMG_CF_TRUE_COLOR_ALPHA, .w = gif->width, .h = gif->height},
        .data_size = pixel_bytes, .data = pixels,
    };
    render_gif_frame();
    lv_timer_reset(portrait_timer);
    lv_timer_resume(portrait_timer);
    return true;
}

static bool load_portrait(const char *name)
{
    if (!name || strlen(name) < 5 || strchr(name, '/')) return false;
    char path[80];
    int n = snprintf(path, sizeof(path), "tf:/pet/%s", name);
    if (n < 0 || (size_t)n >= sizeof(path)) return false;
    size_t length = 0;
    uint8_t *bytes = resource_read(path, PET_ART_MAX_BYTES, false, &length);
    bool success = false;
    if (length > 24) {
        if (!strcmp(name + strlen(name) - 4, ".gif")) {
            success = start_gif(bytes, length);
            if (success) bytes = NULL; // GIF decoder retains its input until clear_portrait.
        } else if (!bytes[16] && !bytes[17] && !bytes[18] && bytes[19] <= PET_ART_WIDTH &&
                   !bytes[20] && !bytes[21] && !bytes[22] && bytes[23] <= PET_ART_HEIGHT) {
            const theme_png_t png = {.png = bytes, .len = length};
            success = theme_decode_button_png(&png, &portrait);
        }
    }
    free(bytes);
    return success;
}

static void layout_dock(void)
{
    const bool show_pose = profile.ui.show_pose_line && lv_label_get_text(pose_label)[0];
    int y = 8;
    lv_obj_set_pos(status_label, 12, y);
    y += status_height;
    if (show_pose) {
        lv_obj_set_pos(pose_label, 12, y);
        lv_obj_clear_flag(pose_label, LV_OBJ_FLAG_HIDDEN);
        y += 28;
    } else lv_obj_add_flag(pose_label, LV_OBJ_FLAG_HIDDEN);
    if (profile.ui.show_stats) {
        lv_obj_set_pos(stats, 12, y);
        y += 28;
    } else lv_obj_add_flag(stats, LV_OBJ_FLAG_HIDDEN);
    if (profile.ui.show_radios) {
        lv_obj_set_pos(radios, 12, y);
        y += 28;
    } else lv_obj_add_flag(radios, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(dock_actions, y);
    lv_obj_set_y(dock_tools, y + 46);
    const int height = y + 96;
    lv_obj_set_height(dock, height);
    lv_obj_set_y(dock, profile.ui.dock_top ? 62 : PET_SCREEN_H - height - 8);
}

static void set_status(const char *line)
{
    if (!strcmp(lv_label_get_text(status_label), line)) return;
    lv_point_t extent;
    lv_txt_get_size(&extent, line, &cjk_font_24, 0, 0, HUD_W - 24, LV_TEXT_FLAG_NONE);
    int lines = (extent.y + STATUS_LINE_H - 1) / STATUS_LINE_H;
    const int height = STATUS_LINE_H * (lines < 1 ? 1 : lines > 5 ? 5 : lines);
    if (height != status_height) {
        status_height = height;
        lv_obj_set_height(status_label, height);
        layout_dock();
    }
    lv_label_set_text(status_label, line);
}

static void place_portrait(void)
{
    const unsigned fit_x = PET_SCREEN_W * LV_IMG_ZOOM_NONE / portrait.header.w;
    const unsigned fit_y = PET_SCREEN_H * LV_IMG_ZOOM_NONE / portrait.header.h;
    const unsigned small = fit_x < fit_y ? fit_x : fit_y;
    const unsigned large = fit_x > fit_y ? fit_x : fit_y;
    const unsigned fit = profile.ui.cover ? large : small;
    const unsigned zoom = fit * profile.ui.zoom / 100;
    lv_img_set_zoom(sprite, zoom > UINT16_MAX ? UINT16_MAX : zoom);
    lv_obj_align(sprite, LV_ALIGN_CENTER, profile.ui.offset_x, profile.ui.offset_y);
}

static void paint_pose(pet_pose_t pose)
{
    if (pose == current_pose) return;
    current_pose = pose;
    lv_label_set_text(pose_label, profile.pose_line[pose]);
    layout_dock();
    clear_portrait();
    if (load_portrait(profile.portrait[pose]) ||
        (pose != PET_IDLE && load_portrait(profile.portrait[PET_IDLE]))) {
        lv_img_set_src(sprite, &portrait);
        lv_img_set_antialias(sprite, portrait_gif == NULL);
        place_portrait();
        lv_obj_clear_flag(sprite, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(avatar, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    lv_obj_clear_flag(avatar, LV_OBJ_FLAG_HIDDEN);
    int eye = pose == PET_SLEEP || pose == PET_TIRED ? 4 : 24;
    lv_obj_set_height(left_eye, eye);
    lv_obj_set_height(right_eye, eye);
    lv_obj_set_height(mouth, pose == PET_HAPPY ? 18 : 8);
}

static void paint_stats(void);

static void handle_care(pet_action_t action, unsigned generation)
{
    uint64_t now = uptime_seconds();
    unsigned retry;
    if (pet_care_tick(&care, &profile, now)) {
        save_care();
        paint_stats();
    }
    if (!pet_care_interact(&care, &profile, action, now, &retry)) {
        char line[72];
        snprintf(line, sizeof(line), "休息一下，%u 秒后再互动。", retry);
        set_status(line);
        return;
    }
    save_care();
    paint_stats();
    show_pose_until = now + (action == PET_REST ? 35 : 7);
    paint_pose(action == PET_REST ? PET_SLEEP : PET_HAPPY);
    const char *reply = pet_care_reply(&care, &profile, action);
    set_status(reply);
    pet_message_t msg = {.generation=generation,.action=action};
    strlcpy(msg.text, reply, sizeof(msg.text));
    xQueueOverwrite(speech, &msg);
}

static void care_click(lv_event_t *e)
{
    unsigned generation = atomic_load(&scope);
    if (generation) handle_care((pet_action_t)(intptr_t)lv_event_get_user_data(e), generation);
}

static lv_timer_t *pet_timer;

void pet_hide(void)
{
    if (pet_timer) lv_timer_pause(pet_timer);
    atomic_store(&scope, 0);
    rec_state=REC_CANCEL;
    atomic_store(&request, REQUEST_NONE);
    pet_reply_context(0);
    clear_portrait();
    current_pose = PET_POSE_COUNT;
    lv_obj_add_flag(page, LV_OBJ_FLAG_HIDDEN);
}

static void pet_close(lv_event_t *e)
{
    (void)e;
    app_open(APP_HOME);
}

static void listen_click(lv_event_t *e)
{
    (void)e;
    if (rec_state!=REC_IDLE) return;
    atomic_store(&request, REQUEST_LISTEN);
}

static void show_limit(void)
{
    lv_obj_t *label=lv_obj_get_child(limit_button,0);
    lv_label_set_text_fmt(label,"上限 %u秒",atomic_load(&rec_limit));
    lv_obj_center(label);
}

static void limit_click(lv_event_t *e)
{
    (void)e;
    if (rec_state!=REC_IDLE) return;
    const unsigned choices[]={5,10,15,30,60};
    unsigned current=rec_limit, next=5;
    for (unsigned i=0;i<sizeof choices/sizeof *choices;i++)
        if (choices[i]>current) { next=choices[i]; break; }
    rec_limit=next;
    appcfg_set_int("pet_rec_sec",next);
    show_limit();
}

static void record_event(lv_event_t *e)
{
    lv_event_code_t code=lv_event_get_code(e);
    if (code==LV_EVENT_PRESSED) {
        long_pressed=false;
        lv_point_t p;
        lv_indev_get_point(lv_indev_get_act(),&p);
        press_y=p.y;
        return;
    }
    if (code==LV_EVENT_PRESSING || code==LV_EVENT_PRESS_LOST || code==LV_EVENT_RELEASED) {
        if (code==LV_EVENT_PRESSING) {
            lv_point_t p;
            lv_indev_get_point(lv_indev_get_act(),&p);
            if (press_y-p.y<44) return;
            long_pressed=true;
        }
        unsigned expected=REC_HOLD;
        atomic_compare_exchange_strong(&rec_state,&expected,
                                       code==LV_EVENT_RELEASED?REC_RELEASE:REC_CANCEL);
        return;
    }
    if (code==LV_EVENT_SHORT_CLICKED && !long_pressed && !turn_busy) {
        set_status("长按说话，松开发送，上滑取消");
        return;
    }
    if (code!=LV_EVENT_LONG_PRESSED || long_pressed) return;
    long_pressed=true;
    if (!settings_wifi_ready()) {
        set_status("请先在下拉菜单开启无线网络");
        return;
    }
    if (pet_reply_playing()) {
        set_status("请等播报结束再说话");
        return;
    }
    if (rec_state!=REC_IDLE || worker_failed) return;
    if (atomic_load(&turn_busy)) {
        if (atomic_load(&online_speech)!=SPEECH_WAIT) set_status("正在对话，请稍等");
        return;
    }
    atomic_store(&online_speech,SPEECH_IDLE);
    rec_frames=0;
    rec_state=REC_HOLD;
    lv_label_set_text(status_label,"松开发送，上滑取消");
    atomic_store(&request, REQUEST_GATEWAY);
}

static void bluetooth_click(lv_event_t *e)
{
    (void)e;
    app_open(APP_BT_AUDIO);
}

static void set_fullscreen(bool fullscreen)
{
    if (fullscreen) {
        lv_obj_add_flag(header, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(dock, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(header, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(dock, LV_OBJ_FLAG_HIDDEN);
    }
}

static void fullscreen_click(lv_event_t *e)
{
    (void)e;
    set_fullscreen(true);
}

static void reveal_controls(lv_event_t *e)
{
    (void)e;
    set_fullscreen(false);
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, int radius, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return obj;
}

static lv_obj_t *text(lv_obj_t *parent, int x, int y, const char *value)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_style_text_font(label, &cjk_font_24, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(profile.ui.text), 0);
    lv_label_set_text(label, value);
    return label;
}

static lv_obj_t *hud_panel(int x, int y, int w, int h)
{
    lv_obj_t *panel = box(page, x, y, w, h, 16, profile.ui.panel);
    lv_obj_set_style_bg_opa(panel, profile.ui.panel_opacity * 255 / 100, 0);
    return panel;
}

static lv_obj_t *button(lv_obj_t *parent, int x, int y, int width, int height, const char *name,
                   lv_event_cb_t callback, void *user_data)
{
    lv_obj_t *obj = box(parent, x, y, width, height, 10, profile.ui.button);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    if (callback) lv_obj_add_event_cb(obj, callback, LV_EVENT_CLICKED, user_data);
    lv_obj_center(text(obj, 0, 0, name));
    return obj;
}

static void paint_stats(void)
{
    static const char *const stages[] = {"初识", "熟悉", "亲密"};
    const pet_progress_t *s = &care.progress;
    lv_label_set_text_fmt(stats, "饱食 %u  体力 %u  心情 %u  %s",
                          s->satiety, s->energy, s->mood, stages[pet_care_bond(&care)]);
}

static void ui_update(lv_timer_t *timer)
{
    (void)timer;
    unsigned generation = atomic_load(&scope);
    if (!generation) return;
    static int previous=-2;
    int elapsed=rec_state==REC_HOLD?(int)(rec_frames/(ASR_SAMPLE_RATE/10)):-1;
    if (elapsed!=previous) {
        lv_obj_t *label=lv_obj_get_child(rec_button,0);
        if (elapsed<0) lv_label_set_text(label,"长按说话");
        else lv_label_set_text_fmt(label,"%d.%d / %u秒",elapsed/10,elapsed%10,atomic_load(&rec_limit));
        lv_obj_center(label);
        if ((elapsed<0)!=(previous<0) || previous==-2)
            lv_obj_set_style_bg_color(rec_button,lv_color_hex(elapsed<0?profile.ui.button:0xb53742),0);
        previous=elapsed;
    }
    if (worker_failed) set_status("语音启动失败，请查看串口");
    uint64_t now = uptime_seconds();
    if (pet_care_tick(&care, &profile, now)) {
        save_care();
        paint_stats();
    }
    if (now >= show_pose_until) paint_pose(pet_care_idle_pose(&care));
    pet_message_t message;
    while (xQueueReceive(messages, &message, 0) == pdPASS) {
        if (message.generation != generation) continue;
        if (message.action == ONLINE_REPLY) {
            set_status(message.text);
        } else if (message.action < 0) set_status(message.text);
        else if (message.action < PET_ACTION_COUNT) handle_care((pet_action_t)message.action, generation);
        else if (message.action < COMMAND_COUNT) {
            switch (message.action) {
            case OPEN_VIDEO: app_open(APP_VIDEO); break;
            case OPEN_MUSIC: app_open(APP_MUSIC); break;
            case OPEN_FILES: app_open(APP_FILES); break;
            }
            return;
        }
    }
    char line[88];
    int state=atomic_load(&online_speech);
    snprintf(line, sizeof(line), "Wi-Fi %s  蓝牙 %s  %s", settings_wifi_ready() ? "开" : "关",
             music_bt_connected() ? "已连接" : "未连接",
             state==SPEECH_WAIT?"云端合成中":state==SPEECH_TEXT?"仅文字":
             state==SPEECH_AUDIO?"云端语音":"");
    if (strcmp(line, lv_label_get_text(radios))) lv_label_set_text(radios, line);
}

static void pet_init(void)
{
    if (messages) return;
    messages = xQueueCreate(5, sizeof(pet_message_t));
    if (!messages) return;
    speech = xQueueCreate(1, sizeof(pet_message_t));
    if (!speech) { vQueueDelete(messages); messages = NULL; return; }
    if (xTaskCreate(voice_task, "desktop_pet", 14336, NULL, 4, &voice_task_handle) != pdPASS)
        atomic_store(&worker_failed, true);
}

static void create_pet_ui(void)
{
    page = box(lv_scr_act(), 0, 0, PET_SCREEN_W, PET_SCREEN_H, 0, profile.ui.background);
    lv_obj_set_style_bg_grad_color(page, lv_color_hex(profile.ui.background_end), 0);
    lv_obj_set_style_bg_grad_dir(page, LV_GRAD_DIR_VER, 0);
    lv_obj_add_flag(page, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(page, reveal_controls, LV_EVENT_CLICKED, NULL);

    // Keep the built-in face in the same portrait layer as TF card artwork.
    avatar = box(page, 0, 0, 284, 228, 0, profile.ui.background);
    lv_obj_set_style_bg_opa(avatar, LV_OPA_TRANSP, 0);
    lv_obj_align(avatar, LV_ALIGN_CENTER, profile.ui.offset_x, profile.ui.offset_y);
    if (profile.ui.zoom != 100) {
        lv_obj_set_style_transform_pivot_x(avatar, 142, 0);
        lv_obj_set_style_transform_pivot_y(avatar, 114, 0);
        lv_obj_set_style_transform_zoom(avatar, profile.ui.zoom * LV_IMG_ZOOM_NONE / 100, 0);
    }
    box(avatar, 4, 8, 276, 214, 96, 0x504074);
    box(avatar, 35, 47, 214, 176, 82, 0xf8c9be);
    box(avatar, 34, 31, 218, 51, 24, 0x504074);
    left_eye = box(avatar, 83, 105, 24, 24, 12, 0x493558);
    right_eye = box(avatar, 179, 105, 24, 24, 12, 0x493558);
    mouth = box(avatar, 130, 158, 25, 9, 6, 0xad5d77);
    sprite = lv_img_create(page);
    lv_obj_add_flag(sprite, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(sprite, LV_OBJ_FLAG_CLICKABLE);
    portrait_timer = lv_timer_create(advance_portrait, 100, NULL);
    lv_timer_pause(portrait_timer);

    header = hud_panel(8, 8, HUD_W, 46);
    lv_obj_t *name = text(header, 12, 0, profile.name);
    lv_obj_set_width(name, 122);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    lv_obj_align(name, LV_ALIGN_LEFT_MID, 12, 0);
    rec_limit=appcfg_get_int("pet_rec_sec",15);
    limit_button=button(header, 138, 3, 126, 40, "", limit_click, NULL);
    show_limit();
    button(header, 270, 3, 78, 40, "全屏", fullscreen_click, NULL);
    button(header, 354, 3, 78, 40, "返回", pet_close, NULL);

    dock = hud_panel(8, 0, HUD_W, 200);
    status_label = text(dock, 12, 8, "加载离线语音");
    pose_label = text(dock, 12, 38, "");
    stats = text(dock, 12, 66, "");
    radios = text(dock, 12, 94, "");
    lv_obj_t *labels[] = {status_label, pose_label, stats, radios};
    for (unsigned i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i) {
        lv_obj_set_size(labels[i], HUD_W - 24, 28);
        lv_label_set_long_mode(labels[i], LV_LABEL_LONG_DOT);
    }
    lv_obj_set_height(status_label, status_height);
    lv_label_set_long_mode(pose_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    dock_actions = box(dock, 0, 0, HUD_W, 42, 0, 0);
    dock_tools = box(dock, 0, 0, HUD_W, 42, 0, 0);
    lv_obj_set_style_bg_opa(dock_actions, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(dock_tools, LV_OPA_TRANSP, 0);
    const char *const action_labels[] = {"喂食", "休息", "摸摸头"};
    for (intptr_t i = 0; i < PET_ACTION_COUNT; ++i)
        button(dock_actions, 8 + i * 144, 0, 140, 42, action_labels[i], care_click, (void *)i);
    button(dock_tools, 8, 0, 140, 42, "点按聆听", listen_click, NULL);
    rec_button=button(dock_tools, 152, 0, 140, 42, "长按说话", NULL, NULL);
    lv_obj_add_flag(rec_button,LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(rec_button,record_event,LV_EVENT_ALL,NULL);
    button(dock_tools, 296, 0, 140, 42, "蓝牙输出", bluetooth_click, NULL);
    paint_stats();
    pet_timer = lv_timer_create(ui_update, 100, NULL);
}

bool pet_prepare(void)
{
    pet_init();
    return messages && speech;
}

void pet_open(void)
{
    load_profile();
    music_ui_stop_playback();
    video_ui_stop_playback();
    if (!page) create_pet_ui();
    if (pet_timer) lv_timer_resume(pet_timer);
    lv_obj_clear_flag(page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(page);
    atomic_store(&request, REQUEST_NONE);
    xQueueReset(speech);
    rec_state=REC_IDLE;
    atomic_store(&online_speech,SPEECH_IDLE);
    pet_reply_context(++next_scope);
    show_pose_until = 0;
    paint_pose(pet_care_idle_pose(&care));
    set_fullscreen(profile.ui.start_fullscreen);
    set_status("正在加载语音");
    atomic_store(&scope, next_scope);
    if (voice_task_handle) xTaskNotifyGive(voice_task_handle);
    ESP_LOGI(TAG, "Desktop pet opened");
}
