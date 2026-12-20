// Compile with empty ESP headers on the host (see pet_cloud_test.py).
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define MALLOC_CAP_SPIRAM 1
#define heap_caps_calloc(n,s,cap) calloc(n,s)
#define heap_caps_realloc(p,s,cap) realloc(p,s)
#define ESP_OK 0
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
#define MBEDTLS_ERR_SSL_ALLOC_FAILED (-141)
static int tls_error;
static int esp_http_client_get_and_clear_last_tls_error(int c,int *code,int *flags) {
    *code=tls_error;
    return -1;
}
#define HTTP_METHOD_POST 1
#define esp_crt_bundle_attach 1
typedef struct { const char *url; int method,crt_bundle_attach,disable_auto_redirect,timeout_ms; } esp_http_client_config_t;
typedef int esp_http_client_handle_t;
static int phase, status=200, cut, pos, expected;
static int silicon, wav_pos;
static unsigned char mock_wav[52];
static char bytes[8192];
static const char *response;
static int64_t esp_timer_get_time(void) { return 0; }
static int esp_http_client_init(esp_http_client_config_t *c) {
    assert(c->crt_bundle_attach && c->disable_auto_redirect);
    phase = strstr(c->url,"transcriptions") ? 1 : strstr(c->url,"audio/speech") ? 3 : 2;
    response=phase==1 ? "{\"text\":\"你好\"}" :
      "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"hidden\"}}]}\n\n"
      "data: {\"choices\":[{\"delta\":{\"content\":\"早\"}}]}\r\n\r\n"
      "data: {\"choices\":[{\"delta\":{\"content\":\"安\"}}]}\n\ndata: [DONE]\n\n";
    return 1;
}
static int esp_http_client_set_header(int c,const char *key,const char *value) {
    if (!strcmp(key,"Authorization")) assert(!strcmp(value,phase==2?"Bearer two":"Bearer one"));
    return 0;
}
static int esp_http_client_open(int c,int size) { pos=0; expected=size; return tls_error; }
static int esp_http_client_write(int c,const char *p,int n) {
    assert(n<=1024);
    if(n>7)n=7;
    assert(pos+n<sizeof bytes);
    memcpy(bytes+pos,p,n); pos+=n; bytes[pos]=0;
    return n;
}
static int esp_http_client_fetch_headers(int c) {
    assert(pos==expected);
    if(phase==1) {
        char *w=strstr(bytes,"RIFF");
        assert(w && !memcmp(w+8,"WAVE",4) && w[40]==4 && w[44]==7 && w[46]==9);
    } else if(phase==3) {
        assert(strstr(bytes,"CosyVoice2-0.5B:diana") && strstr(bytes,"早安"));
        wav_pos=0;
    } else assert(strstr(bytes,"你好") && strstr(bytes,"小栀") && strstr(bytes,"disabled"));
    return 0;
}
static int esp_http_client_get_status_code(int c) { return status; }
static int esp_http_client_read(int c,char *p,int n) {
    if(phase==3) { assert(wav_pos<52); *p=mock_wav[wav_pos++]; return 1; }
    if (!*response || (phase==2 && cut && strstr(response,"[DONE]")==response)) return 0;
    *p=*response++; return 1;
}
static int esp_http_client_is_complete_data_received(int c) { return phase==3?wav_pos==52:!*response; }
static void esp_http_client_cleanup(int c) {}
FILE *resource_open(const char *path) {
    FILE *f=fopen("test.cfg","w+b"); assert(f);
    fputs(silicon?"asr_url=https://api.siliconflow.cn/v1/audio/transcriptions\n":"asr_url=https://test/transcriptions\n",f);
    fputs("asr_model=test\nasr_key=one\n"
          "chat_url=https://api.deepseek.com/chat/completions\nchat_key=two\nchat_model=deepseek-flash\n",f);
    rewind(f);
    return f;
}
#include "pet_cloud.c"
#include "pet_spoken.h"
int main(void) {
    char speech[96];
    pet_spoken(speech,sizeof speech,"小栀，你好？🌸 12℃！OK");
    assert(!strcmp(speech,"小栀你好一二"));
    assert(!pet_spoken(speech,sizeof speech,"？！...🙂"));
    assert(!pet_spoken(speech,sizeof speech,"\xe4\x80"));
    assert(pet_spoken(speech,5,"你好")==3 && !strcmp(speech,"你"));
    int16_t sample[1026]={7,9};
    pet_turn_t t={.frames=1026,.pcm=sample};
    char out[PET_REPLY_TEXT]={0};
    assert(!pet_cloud_reply(&t,"小栀",out) && !strcmp(out,"早安"));
    pet_wav_t wav;
    uint8_t pcm[480]={0};
    pet_wav_t raw={.data=pcm,.size=480};
    assert(pet_pcm_unpack(&raw) && raw.rate==24000);
    raw.size=479;
    assert(!pet_pcm_unpack(&raw));
    assert(!pet_cloud_speech(out,&wav) && phase==2);
    silicon=1;
    pet_wav_header(mock_wav,8);
    mock_wav[44]=7;
    assert(pet_cloud_speech(out,&wav) && wav.size==8 && wav.rate==16000);
    const uint8_t *src=wav.data;
    unsigned fraction=0;
    uint8_t stereo[64];
    assert(pet_mono_read(&src,&wav.size,wav.rate,&fraction,stereo,4)==4);
    assert(stereo[0]==7 && stereo[2]==7);
    assert(pet_mono_read(&src,&wav.size,wav.rate,&fraction,stereo,sizeof stereo)==44 && !wav.size);
    free(wav.data);
    mock_wav[40]=16;
    assert(!pet_cloud_speech(out,&wav) && !wav.data);
    cut=1;
    assert(pet_cloud_reply(&t,"小栀",out));
    status=401;
    assert(strstr(pet_cloud_reply(&t,"小栀",out),"密钥") && phase==1);
    puts("pet cloud mock passed");
    tls_error=141;
    assert(strstr(pet_cloud_reply(&t,"小栀",out),"内存不足"));
    tls_error=-141;
    assert(strstr(pet_cloud_reply(&t,"小栀",out),"内存不足"));
}
