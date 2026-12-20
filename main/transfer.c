#include "media_apps.h"
#include "media_panel.h"
#include "theme_ui.h"
#include "transfer_path.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <sys/stat.h>
#include <dirent.h>
#include <stdatomic.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

extern const char html[] asm("_binary_transfer_html_start");
#define CHUNK 16384
enum { OFF, STARTING, ONLINE, STOPPING, FAILED };
static atomic_int phase, percent, last_event;
static atomic_uint touched;
static char code[9],address[48];
static unsigned failures,blocked_at;
static lv_obj_t *panel,*body,*action,*status;
static lv_timer_t *timer;
static unsigned ms(void){return (unsigned)(esp_timer_get_time()/1000);}
static bool online(void){return atomic_load(&phase)==ONLINE;}
static bool wifi_ip(esp_ip4_addr_t *ip)
{
    esp_netif_t *sta=esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    if(!sta || !esp_netif_is_netif_up(sta) || esp_netif_get_ip_info(sta,&info)!=ESP_OK || !info.ip.addr) return false;
    *ip=info.ip;
    return true;
}
static esp_err_t reject(httpd_req_t *r,const char *why)
{
    httpd_resp_set_status(r,"400 Bad Request");
    httpd_resp_set_type(r,"text/plain; charset=utf-8");
    httpd_resp_sendstr(r,why);
    return ESP_FAIL;
}
static bool authorized(httpd_req_t *r,bool form)
{
    char input[16]={0};
    if(!online() || (failures>=5 && ms()-blocked_at<30000)) return false;
    if(form) {
        if(r->content_len!=12) return false;
        for(int n=0;n<12;) {
            int got=httpd_req_recv(r,input+n,12-n);
            if(got<=0) return false;
            n+=got;
        }
        if(memcmp(input,"pin=",4)) return false;
    } else if(httpd_req_get_hdr_value_str(r,"X-S31",input,sizeof(input))!=ESP_OK) return false;
    if(strcmp(input+(form?4:0),code)) {
        failures++;
        blocked_at=ms();
        return false;
    }
    failures=0;touched=ms();
    return true;
}
static esp_err_t page(httpd_req_t *r)
{
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    httpd_resp_set_hdr(r,"X-Frame-Options","DENY");
    httpd_resp_set_type(r,"text/html; charset=utf-8");
    return online()?httpd_resp_sendstr(r,html):ESP_FAIL;
}
static const char hx[]="0123456789abcdef";
static esp_err_t list_files(httpd_req_t *r,int dir)
{
    DIR *d=opendir(media_dirs[dir]);
    if(!d && errno!=ENOENT) return reject(r,"无法读取 TF 卡");
    httpd_resp_set_type(r,"text/plain; charset=utf-8");
    struct dirent *entry;
    esp_err_t rc=ESP_OK;
    while(d && online() && (entry=readdir(d))) {
        if(entry->d_type==DT_DIR || !media_name_ok(dir,entry->d_name)) continue;
        char path[320],line[460];
        snprintf(path,sizeof(path),"%s/%s",media_dirs[dir],entry->d_name);
        struct stat st;
        if(stat(path,&st) || !S_ISREG(st.st_mode)) continue;
        int n=snprintf(line,sizeof(line),"%llu ",(unsigned long long)(uint32_t)st.st_size);
        for(const unsigned char *p=(const unsigned char *)entry->d_name;*p;p++) {
            line[n++]=hx[*p>>4];line[n++]=hx[*p&15];
        }
        line[n++]='\n';
        rc=httpd_resp_send_chunk(r,line,n);
        if(rc!=ESP_OK) break;
    }
    if(d) closedir(d);
    return rc==ESP_OK && online()?httpd_resp_send_chunk(r,NULL,0):ESP_FAIL;
}
static esp_err_t transfer_file(httpd_req_t *r,int dir,const char *name,bool get)
{
    char path[280],tmp[96],disposition[720];
    snprintf(path,sizeof(path),"%s/%s",media_dirs[dir],name);
    struct stat st;
    FILE *file=NULL;
    if(get) {
        if(stat(path,&st) || !S_ISREG(st.st_mode) || !(file=fopen(path,"rb"))) return reject(r,"文件不可用");
        int n=snprintf(disposition,sizeof(disposition),"attachment; filename*=UTF-8''");
        for(const unsigned char *p=(const unsigned char*)name;*p;p++) {
            disposition[n++]='%';disposition[n++]=hx[*p>>4];disposition[n++]=hx[*p&15];
        }
        disposition[n]=0;
        httpd_resp_set_type(r,"application/octet-stream");
        httpd_resp_set_hdr(r,"Content-Disposition",disposition);
    } else {
        if(!r->content_len || r->content_len>=UINT32_MAX) return reject(r,"请选择小于 4 GB 的非空文件");
        if(dir!=4 && mkdir(media_dirs[dir],0777) && errno!=EEXIST)
            return reject(r,"无法创建目录，请检查 TF 卡");
        if(!stat(path,&st) || errno!=ENOENT) return reject(r,"同名文件已存在或目录不可用");
        snprintf(tmp,sizeof(tmp),"%s/.s31-%08x.part",media_dirs[dir],(unsigned)esp_random());
        int fd=open(tmp,O_WRONLY|O_CREAT|O_EXCL,0666);
        if(fd<0) return reject(r,"无法写入 TF 卡");
        file=fdopen(fd,"wb");
        if(!file) {close(fd);unlink(tmp);return reject(r,"打开临时文件失败");}
    }
    char *buf=heap_caps_malloc(CHUNK,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    size_t total=get?(uint32_t)st.st_size:r->content_len,done=0;
    percent=0;last_event=get?1:2;
    bool ok=buf!=NULL;
    while(ok && online() && done<total) {
        size_t len=total-done<CHUNK?total-done:CHUNK;
        if(get) {
            size_t got=fread(buf,1,len,file);
            if(!got || httpd_resp_send_chunk(r,buf,got)!=ESP_OK) {ok=false;break;}
            done+=got;
        } else {
            int got=httpd_req_recv(r,buf,len);
            if(got<=0 || fwrite(buf,1,got,file)!=(size_t)got) {ok=false;break;}
            done+=got;
        }
        touched=ms();percent=(int)((uint64_t)done*100/total);
    }
    free(buf);
    if(fclose(file)) ok=false;
    ok=ok && online() && done==total;
    if(!get) {
        if(ok) ok=stat(path,&st)!=0 && errno==ENOENT && rename(tmp,path)==0;
        if(!ok) unlink(tmp);
    }
    last_event=ok?3:4;
    if(get) return ok?httpd_resp_send_chunk(r,NULL,0):ESP_FAIL;
    return ok?httpd_resp_sendstr(r,"OK"):reject(r,"上传未完成，请检查剩余空间");
}
static esp_err_t api(httpd_req_t *r)
{
    bool get=!strncmp(r->uri,"/get?",5);
    if(!authorized(r,get)) return reject(r,"访问码错误，多次失败请等待 30 秒");
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    const char *q=strchr(r->uri,'?');
    if(!q || q[1]<'0' || q[1]>='0'+DIR_COUNT) return reject(r,"目录无效");
    int dir=q[1]-'0';
    if(!strncmp(r->uri,"/list?",6)) return list_files(r,dir);
    char name[NAME_LIMIT+1];
    if(!media_decode(dir,q+2,name)) return reject(r,"请选择对应分类，检查文件名及格式");
    return transfer_file(r,dir,name,get);
}
static void run_server(void *arg)
{
    (void)arg;
    httpd_config_t cfg=HTTPD_DEFAULT_CONFIG();
    cfg.server_port=8080;cfg.max_open_sockets=3;cfg.lru_purge_enable=true;
    cfg.stack_size=9216;cfg.recv_wait_timeout=5;cfg.send_wait_timeout=5;
    httpd_handle_t server=NULL;
    esp_ip4_addr_t ip,current;
    bool ok=wifi_ip(&ip) && httpd_start(&server,&cfg)==ESP_OK;
    const char *paths[]={"/","/list","/put","/get"};
    for(int i=0;ok && i<4;i++) {
        httpd_uri_t u={.uri=paths[i],.method=i?HTTP_POST:HTTP_GET,.handler=i?api:page};
        ok=httpd_register_uri_handler(server,&u)==ESP_OK;
    }
    if(ok) {
        snprintf(address,sizeof(address),"http://" IPSTR ":8080",IP2STR(&ip));
        snprintf(code,sizeof(code),"%08u",(unsigned)(esp_random()%100000000));
        failures=0;touched=ms();last_event=0;
        int expected=STARTING;
        atomic_compare_exchange_strong(&phase,&expected,ONLINE);
        while(online() && ms()-atomic_load(&touched)<600000 && wifi_ip(&current) && current.addr==ip.addr)
            vTaskDelay(pdMS_TO_TICKS(300));
    }
    phase=STOPPING;
    if(server) httpd_stop(server);
    phase=ok?OFF:FAILED;
    vTaskDelete(NULL);
}
static void stop_server(void)
{
    int old=atomic_load(&phase);
    while((old==STARTING || old==ONLINE) && !atomic_compare_exchange_weak(&phase,&old,STOPPING)) {}
}
static void refresh(lv_timer_t *t)
{
    (void)t;
    int state=phase;
    static int prev=-1,last=-1,pct=-1;
    if(prev!=state || !t) {
        prev=state;last=-1;
        const char *btn=state==ONLINE?"停止传输":state==STOPPING?"正在关闭":state==STARTING?"正在启动":"开启传输";
        lv_label_set_text(theme_button_label(action),btn);
        if(state==ONLINE) lv_label_set_text_fmt(body,"%s\n\n访问码   %s",address,code);
        else lv_label_set_text(body,state==FAILED?"启动失败，请检查 Wi-Fi":state==OFF?"连接 Wi-Fi 后开启传输":"请稍候…");
        lv_label_set_text(status,"");
    }
    if(state==ONLINE) {
        int ev=last_event,p=percent;
        if(ev==1 || ev==2) lv_disp_trig_activity(NULL);
        if(ev!=last || p!=pct) {
            if(ev==1 || ev==2) lv_label_set_text_fmt(status,"%s  %d%%",ev==1?"下载中":"上传中",p);
            else lv_label_set_text(status,ev==3?"传输完成":ev==4?"传输未完成":"等待浏览器连接");
            last=ev;pct=p;
        }
    }
}
static void press(lv_event_t *e)
{
    if(lv_event_get_user_data(e)) {app_open(APP_HOME);return;}
    if(online()) stop_server();
    else if(phase==OFF || phase==FAILED) {
        phase=STARTING;
        if(xTaskCreate(run_server,"share",4096,NULL,4,NULL)!=pdPASS) phase=FAILED;
    }
    refresh(NULL);
}
void transfer_show(void)
{
    if(!panel) {
        panel=media_panel(lv_scr_act(),0,0,460,460,0x101821);
        theme_menu_populate(panel,MENU_TRANSFER,NULL);
        theme_menu_bind(panel,"close",press,1);
        body=theme_menu_item(panel,"bodyValue");
        status=theme_menu_item(panel,"statusValue");
        action=theme_menu_bind(panel,"actionValue",press,0);
        const char *center[]={"heading","bodyValue","statusValue","hintValue"};
        for(int i=0;i<4;i++) lv_obj_set_style_text_align(theme_menu_item(panel,center[i]),LV_TEXT_ALIGN_CENTER,0);
        timer=lv_timer_create(refresh,300,NULL);
    }
    lv_obj_move_foreground(panel);
    lv_obj_clear_flag(panel,LV_OBJ_FLAG_HIDDEN);
    lv_timer_resume(timer);refresh(NULL);
}
void transfer_hide(void)
{
    stop_server();
    lv_timer_pause(timer);
    lv_obj_add_flag(panel,LV_OBJ_FLAG_HIDDEN);
}
