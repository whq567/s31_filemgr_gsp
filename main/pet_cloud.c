#include "pet_stream.h"
#include "app_resource.h"
#include "cJSON.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "mbedtls/ssl.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CONFIG_PATH "/sdcard/config/pet_cloud.txt"
#define BOUNDARY "s31AudioForm7ac801"
typedef struct { char url[256], model[96], key[256]; } endpoint_t;
typedef struct { endpoint_t asr, chat; char voice[32]; } config_t;

const char *pet_cloud_prepare(bool *enabled)
{
    *enabled=false;
    FILE *f=resource_open(CONFIG_PATH);
    if (!f) return errno==ENOENT ? NULL : "无法读取云端配置";
    fclose(f);
    *enabled=true;
    return time(NULL)<1704067200 ? "请先联网校时或手动校时" : NULL;
}

static bool load(config_t *cfg)
{
    FILE *f=resource_open(CONFIG_PATH);
    if (!f) return false;
    char line[300];
    bool ok=true;
    while (fgets(line,sizeof line,f)) {
        line[strcspn(line,"\r\n")]=0;
        if (!*line || *line=='#') continue;
        char *value=strchr(line,'=');
        if (!value || !value[1]) { ok=false; break; }
        *value++=0;
        if (strpbrk(value," \t")) { ok=false; break; }
        if (!strcmp(line,"tts_voice") && strlen(value)<sizeof cfg->voice) {
            strcpy(cfg->voice,value);
            continue;
        }
        endpoint_t *e=!strncmp(line,"asr_",4)? &cfg->asr :
                      !strncmp(line,"chat_",5)? &cfg->chat : NULL;
        if (!e) { ok=false; break; }
        char *name=strchr(line,'_')+1;
        if (!strcmp(name,"url") && !strncmp(value,"https://",8) && strlen(value)<sizeof e->url)
            strcpy(e->url,value);
        else if (!strcmp(name,"model") && strlen(value)<sizeof e->model)
            strcpy(e->model,value);
        else if (!strcmp(name,"key") && strlen(value)<sizeof e->key)
            strcpy(e->key,value);
        else { ok=false; break; }
    }
    ok=ok && !ferror(f);
    fclose(f);
    return ok && *cfg->asr.url && *cfg->asr.key && *cfg->asr.model &&
           *cfg->chat.url && *cfg->chat.key && *cfg->chat.model;
}

static bool write_all(esp_http_client_handle_t c,const void *buf,size_t n)
{
    const char *p=buf;
    while (n) {
        // The AES driver may need DMA bounce buffers for both input and output.
        int sent=esp_http_client_write(c,p,n>1024?1024:n);
        if (sent<=0) return false;
        n-=sent;
        p+=sent;
    }
    return true;
}

// One TLS connection at a time. Stream PCM directly from the recording.
static const char *post(const endpoint_t *e, const pet_turn_t *audio, const char *json,
                        pet_stream_t *s, pet_wav_t *speech)
{
    const char *stage=audio?"asr":speech?"tts":"chat";
    (void)stage;
    char auth[270], head[400];
    const char tail[]="\r\n--" BOUNDARY "--\r\n";
    unsigned char wav[44];
    size_t bytes=0, size;
    if (audio) {
        bytes=audio->frames*2;
        pet_wav_header(wav,bytes);
        snprintf(head,sizeof head,"--" BOUNDARY "\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n%s"
                 "\r\n--" BOUNDARY "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"voice.wav\""
                 "\r\nContent-Type: audio/wav\r\n\r\n",e->model);
        size=strlen(head)+44+bytes+strlen(tail);
    } else size=strlen(json);
    esp_http_client_config_t config={
        .url=e->url,.method=HTTP_METHOD_POST,.crt_bundle_attach=esp_crt_bundle_attach,
        .disable_auto_redirect=true,.timeout_ms=18000,
    };
    esp_http_client_handle_t c=esp_http_client_init(&config);
    if (!c) return "请检查云端地址或内存";
    const char *error=audio?"转写连接失败，请检查网络与时间":"模型连接失败，请检查网络与时间";
    snprintf(auth,sizeof auth,"Bearer %s",e->key);
    if (esp_http_client_set_header(c,"Authorization",auth)!=ESP_OK ||
        esp_http_client_set_header(c,"Content-Type",audio?"multipart/form-data; boundary=" BOUNDARY:"application/json")!=ESP_OK ||
        esp_http_client_open(c,size)!=ESP_OK) {
        int code=0, flags=0;
        int err=esp_http_client_get_and_clear_last_tls_error(c,&code,&flags);
        ESP_LOGW("pet_cloud","%s connect err=%d tls=%d flags=%x internal_max=%u psram_max=%u",
                 stage,err,code,(unsigned)flags,
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
        if (code==MBEDTLS_ERR_SSL_ALLOC_FAILED || code==-MBEDTLS_ERR_SSL_ALLOC_FAILED)
            error="加密连接内存不足";
        else if (flags) error="证书校验失败，请检查日期和时间";
        goto out;
    }
    ESP_LOGI("pet_cloud","%s DMA free=%u largest=%u",stage,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA));
    bool uploaded=audio ? write_all(c,head,strlen(head)) && write_all(c,wav,44) &&
                          write_all(c,audio->pcm,bytes) && write_all(c,tail,strlen(tail))
                        : write_all(c,json,size);
    if (!uploaded) {
        error=audio?"录音上传中断，请重试":"提问上传中断，请重试";
        goto out;
    }
    error=audio?"等待转写响应失败":"等待对话响应失败";
    if (esp_http_client_fetch_headers(c)<0) goto out;
    int status=esp_http_client_get_status_code(c);
    ESP_LOGI("pet_cloud","%s HTTP %d",stage,status);
    if (status!=200) {
        if (status==401 || status==403) error=audio?"转写密钥或权限错误":"对话密钥或权限错误";
        else if (status==402 || status==429) error="请检查云端余额或限流";
        else error=audio?"转写失败，请检查地址和模型":"对话失败，请检查地址和模型";
        goto out;
    }
    error="回复不完整，请重试";
    int64_t deadline=esp_timer_get_time()+35000000;
    if (speech) {
        const size_t limit=44100*2*16+4096;
        size_t capacity=0;
        while (esp_timer_get_time()<deadline) {
            if (speech->size==capacity) {
                if (capacity==limit) break;
                capacity+=65536;
                if (capacity>limit) capacity=limit;
                uint8_t *data=heap_caps_realloc(speech->data,capacity,MALLOC_CAP_SPIRAM);
                if (!data) break;
                speech->data=data;
            }
            size_t room=capacity-speech->size;
            int n=esp_http_client_read(c,(char *)speech->data+speech->size,room>4096?4096:room);
            if (n<0) break;
            speech->size+=n;
            if (esp_http_client_is_complete_data_received(c)) {
                if (pet_pcm_unpack(speech)) error=NULL;
                break;
            }
            if (!n) break;
        }
        ESP_LOGI("pet_cloud","speech received=%u complete=%d",(unsigned)speech->size,
                 esp_http_client_is_complete_data_received(c));
        goto out;
    }
    char block[512];
    while (esp_timer_get_time()<deadline) {
        int n=esp_http_client_read(c,block,sizeof block);
        if (n<0) break;
        if (audio) {
            if (s->used+n>=sizeof s->line) break;
            memcpy(s->line+s->used,block,n);
            s->used+=n;
            if (esp_http_client_is_complete_data_received(c)) {
                s->line[s->used]=0;
                error=NULL;
                break;
            }
        } else {
            pet_stream_feed(s,block,n);
            if (s->failed) break;
            if (s->done) {
                if (s->length) error=NULL;
                break;
            }
        }
        if (!n) break;
    }
out:
    esp_http_client_cleanup(c);
    return error;
}

static bool add_message(cJSON *messages,const char *role,const char *text)
{
    cJSON *m=cJSON_CreateObject();
    if (!cJSON_AddItemToArray(messages,m)) { cJSON_Delete(m); return false; }
    return cJSON_AddStringToObject(m,"role",role) && cJSON_AddStringToObject(m,"content",text);
}

const char *pet_cloud_reply(const pet_turn_t *turn,const char *persona,char reply[PET_REPLY_TEXT])
{
    config_t *cfg=heap_caps_calloc(1,sizeof *cfg,MALLOC_CAP_SPIRAM);
    pet_stream_t *s=heap_caps_calloc(1,sizeof *s,MALLOC_CAP_SPIRAM);
    const char *error="内存不足，请稍后再试";
    cJSON *asr=NULL,*req=NULL;
    char *json=NULL;
    if (!cfg || !s) goto out;
    if (!load(cfg)) { error="请检查 pet_cloud.txt"; goto out; }
    error=post(&cfg->asr,turn,NULL,s,NULL);
    if (error) goto out;
    asr=cJSON_Parse(s->line);
    const char *text=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(asr,"text"));
    if (!text || !text[strspn(text," \r\n\t")]) { error="没有听清，请再说一次"; goto out; }
    error="内存不足，请稍后再试";
    char prompt[640];
    snprintf(prompt,sizeof prompt,"%s 请只用一句二十五字以内的口语中文回答，不用表情或特殊符号。",persona);
    req=cJSON_CreateObject();
    cJSON *messages=cJSON_AddArrayToObject(req,"messages");
    if (!messages || !cJSON_AddStringToObject(req,"model",cfg->chat.model) ||
        !cJSON_AddBoolToObject(req,"stream",true) ||
        !add_message(messages,"system",prompt) || !add_message(messages,"user",text)) goto out;
    if (!strncmp(cfg->chat.url,"https://api.deepseek.com/",25)) {
        cJSON *thinking=cJSON_AddObjectToObject(req,"thinking");
        if (!thinking || !cJSON_AddStringToObject(thinking,"type","disabled")) goto out;
    }
    json=cJSON_PrintUnformatted(req);
    if (!json) goto out;
    memset(s,0,sizeof *s);
    error=post(&cfg->chat,NULL,json,s,NULL);
    if (!error) strcpy(reply,s->text);
out:
    cJSON_free(json);
    cJSON_Delete(req);
    cJSON_Delete(asr);
    free(s);
    if (cfg) {
        volatile unsigned char *p=(volatile unsigned char *)cfg;
        for (size_t i=0;i<sizeof *cfg;i++) p[i]=0;
        free(cfg);
    }
    return error;
}

bool pet_cloud_speech(const char *text,pet_wav_t *wav)
{
    *wav=(pet_wav_t){0};
    config_t cfg={0};
    cJSON *req=NULL;
    char *json=NULL;
    bool ok=false;
    // Never forward a custom provider's credential to another host.
    if (!load(&cfg) || strcmp(cfg.asr.url,"https://api.siliconflow.cn/v1/audio/transcriptions") ||
        !strcmp(cfg.voice,"off")) goto out;
    strcpy(cfg.asr.url,"https://api.siliconflow.cn/v1/audio/speech");
    const char *model="FunAudioLLM/CosyVoice2-0.5B";
    char voice[96];
    snprintf(voice,sizeof voice,"%s:%s",model,*cfg.voice?cfg.voice:"diana");
    req=cJSON_CreateObject();
    if (!req || !cJSON_AddStringToObject(req,"model",model) ||
        !cJSON_AddStringToObject(req,"input",text) ||
        !cJSON_AddStringToObject(req,"voice",voice) ||
        !cJSON_AddStringToObject(req,"response_format","pcm") ||
        !cJSON_AddNumberToObject(req,"sample_rate",24000)) goto out;
    json=cJSON_PrintUnformatted(req);
    ok=json && !post(&cfg.asr,NULL,json,NULL,wav);
out:
    cJSON_free(json);
    cJSON_Delete(req);
    volatile unsigned char *p=(volatile unsigned char *)&cfg;
    for (size_t i=0;i<sizeof cfg;i++) p[i]=0;
    if (!ok) {
        free(wav->data);
        *wav=(pet_wav_t){0};
    }
    return ok;
}
