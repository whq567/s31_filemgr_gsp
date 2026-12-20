#include "media_apps.h"
#include "media_panel.h"
#include "theme_ui.h"
#include "photo.h"
#include "home.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#include <unistd.h>

#define LIMIT 256
#define PER 6
#define WALL "/sdcard/config/gallery.rgb"
enum { SCAN, THUMB, PHOTO, WALL_SET, WALL_RESET };
enum { HOME, REFRESH, LEFT, RIGHT, GRID, PREV, NEXT, ZOOM, SLIDE, SAVE, RESET, PICK=20 };
typedef struct { int count; bool truncated; char names[LIMIT][320]; } album_t;
typedef struct {
    int type,slot,w,h;
    unsigned generation;
    char path[320];
    void *pixels;
    album_t *album;
    bool ok;
} job_t;
static job_t job;
static atomic_int state; // 0 idle, 1 worker owns job, 2 display owns completed job
static unsigned generation;
static bool active,viewer,playing,loaded,rescan;
static album_t *album;
static int index_now,first,thumb,zoom;
static uint32_t since;
static lv_obj_t *root,*grid,*view,*cards[PER],*pics[PER+1],*area,*title,*page,*msg,*slide,*zoom_btn;
static lv_img_dsc_t image[PER+1];
static lv_timer_t *timer;

static void scan(album_t *a,const char *folder,int depth)
{
    DIR *d=opendir(folder);
    if(!d) return;
    struct dirent *ent;
    while((ent=readdir(d))) {
        if(ent->d_name[0]=='.') continue;
        if(a->count==LIMIT) {a->truncated=true;break;}
        char path[320];
        if(snprintf(path,sizeof(path),"%s/%s",folder,ent->d_name)>=(int)sizeof(path)) continue;
        if(ent->d_type==DT_DIR) {
            if(depth>0) scan(a,path,depth-1);
            continue;
        }
        const char *ext=strrchr(ent->d_name,'.');
        if(ext && (!strcasecmp(ext,".jpg") || !strcasecmp(ext,".jpeg") || !strcasecmp(ext,".png")))
            strcpy(a->names[a->count++],path);
    }
    closedir(d);
}
static int compare(const void *a,const void *b){return strcasecmp(a,b);}
static void *decode(job_t *j)
{
    struct stat s;
    if(stat(j->path,&s) || s.st_size<=0 || s.st_size>4*1024*1024) return NULL;
    FILE *fp=fopen(j->path,"rb");
    if(!fp) return NULL;
    size_t len=s.st_size;
    uint8_t *bytes=heap_caps_malloc(len,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    bool ok=bytes && fread(bytes,1,len,fp)==len;
    fclose(fp);
    void *pixels=ok?photo_decode(bytes,len,j->w,j->h,j->type==WALL_SET):NULL;
    free(bytes);
    return pixels;
}
static bool save_wall(void *pixels)
{
    mkdir("/sdcard/config",0777);
    FILE *fp=fopen(WALL ".tmp","wb");
    if(!fp) return false;
    const size_t n=460*460*2;
    bool ok=fwrite(pixels,1,n,fp)==n;
    if(fclose(fp) || !ok) {unlink(WALL ".tmp");return false;}
    unlink(WALL ".old");
    if(rename(WALL,WALL ".old") && errno!=ENOENT) {unlink(WALL ".tmp");return false;}
    if(rename(WALL ".tmp",WALL)) {rename(WALL ".old",WALL);return false;}
    unlink(WALL ".old");
    return true;
}
static void work(void *arg)
{
    (void)arg;
    if(job.type==SCAN) {
        album_t *a=heap_caps_calloc(1,sizeof(album_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(a) {
            scan(a,"/sdcard/Pictures",2);
            scan(a,"/sdcard/DCIM",2);
            scan(a,"/sdcard/Photos",2);
            scan(a,"/sdcard",0);
            qsort(a->names,a->count,sizeof(a->names[0]),compare);
        }
        job.album=a;
    } else if(job.type==WALL_RESET) job.ok=unlink(WALL)==0 || errno==ENOENT;
    else {
        job.pixels=decode(&job);
        if(job.type==WALL_SET) job.ok=job.pixels && save_wall(job.pixels);
    }
    atomic_store(&state,2);
    vTaskDelete(NULL);
}
static bool start(int type,int slot,int idx,int w,int h)
{
    if(atomic_load(&state)) return false;
    job=(job_t){.type=type,.slot=slot,.w=w,.h=h,.generation=generation};
    if(type!=SCAN && type!=WALL_RESET) strcpy(job.path,album->names[idx]);
    atomic_store(&state,1);
    if(xTaskCreate(work,"gallery",10240,NULL,2,NULL)!=pdPASS) atomic_store(&state,2);
    return true;
}
static void clear_pics(void)
{
    generation++;
    for(int i=0;i<=PER;i++) {
        lv_obj_add_flag(pics[i],LV_OBJ_FLAG_HIDDEN);
        if(image[i].data) {
            lv_img_cache_invalidate_src(&image[i]);
            free((void*)image[i].data);
            image[i].data=NULL;
        }
    }
}
static void show_grid(void)
{
    clear_pics();
    playing=viewer=false;
    thumb=0;
    lv_obj_add_flag(view,LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(grid,LV_OBJ_FLAG_HIDDEN);
    int n=album?album->count:0;
    for(int i=0;i<PER;i++) {
        int idx=first+i;
        if(idx>=n) {lv_obj_add_flag(cards[i],LV_OBJ_FLAG_HIDDEN);continue;}
        lv_obj_clear_flag(cards[i],LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(theme_button_label(cards[i]),strrchr(album->names[idx],'/')+1);
    }
    if(n) lv_label_set_text_fmt(page,"%d/%d · %d%s",first/PER+1,(n+PER-1)/PER,n,album->truncated?"+":"");
    else lv_label_set_text(page,"");
    lv_label_set_text(msg,n?"":rescan?"正在扫描…":album?"相册为空\n请将 JPG 或 PNG 放入\nTF 卡 Pictures 文件夹":"扫描失败");
}
static void show_photo(int idx)
{
    clear_pics();
    viewer=true;loaded=false;
    index_now=(idx+album->count)%album->count;
    first=index_now/PER*PER;
    lv_obj_add_flag(grid,LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(view,LV_OBJ_FLAG_HIDDEN);
    if(zoom) lv_obj_add_flag(area,LV_OBJ_FLAG_SCROLLABLE);
    else lv_obj_clear_flag(area,LV_OBJ_FLAG_SCROLLABLE);
    lv_label_set_text_fmt(title,"%d/%d  %s",index_now+1,album->count,strrchr(album->names[index_now],'/')+1);
    lv_label_set_text(theme_button_label(slide),playing?"暂停":"播放");
    lv_label_set_text(theme_button_label(zoom_btn),zoom==0?"1x":zoom==1?"1.5x":"2x");
    lv_label_set_text(lv_obj_get_child(area,0),"加载中…");
}
static void tick(lv_timer_t *t)
{
    if(atomic_load(&state)==2) {
        if(job.type==WALL_SET || job.type==WALL_RESET) {
            if(job.ok) {home_wallpaper(job.pixels);job.pixels=NULL;}
            if(active) lv_label_set_text(viewer?title:page,job.ok?"壁纸已更新":"保存失败");
        } else if(active && generation==job.generation) {
            if(job.type==SCAN) {
                free(album);album=job.album;job.album=NULL;first=0;show_grid();
            } else {
                int i=job.slot;
                if(job.pixels) {
                    image[i]=(lv_img_dsc_t){.header.cf=LV_IMG_CF_TRUE_COLOR,.header.w=job.w,
                        .header.h=job.h,.data_size=job.w*job.h*2,.data=job.pixels};
                    job.pixels=NULL;
                    lv_img_set_src(pics[i],&image[i]);
                    lv_obj_clear_flag(pics[i],LV_OBJ_FLAG_HIDDEN);
                }
                if(job.type==PHOTO) {
                    lv_label_set_text(lv_obj_get_child(area,0),image[i].data?"":"图片过大或格式不支持");
                    lv_obj_update_layout(area);
                    lv_obj_scroll_to(area,(job.w-lv_obj_get_width(area))/2,(job.h-lv_obj_get_height(area))/2,LV_ANIM_OFF);
                    loaded=true;since=lv_tick_get();
                }
            }
        }
        free(job.album);free(job.pixels);atomic_store(&state,0);
    }
    if(!active) {if(!atomic_load(&state))lv_timer_pause(t);return;}
    if(atomic_load(&state)) return;
    if(rescan) {rescan=false;start(SCAN,0,0,0,0);}
    else if(viewer) {
        if(!loaded) start(PHOTO,PER,index_now,lv_obj_get_style_width(area,0)*(2+zoom)/2,lv_obj_get_style_height(area,0)*(2+zoom)/2);
        else if(playing) {
            lv_disp_trig_activity(NULL);
            if(lv_tick_elaps(since)>=5000) show_photo(index_now+1);
        }
    } else if(album && thumb<PER && first+thumb<album->count) {
        int w=lv_obj_get_style_width(cards[thumb],0)-6;
        int h=lv_obj_get_style_height(cards[thumb],0)-32;
        start(THUMB,thumb,first+thumb,w>0?w:1,h>0?h:1);
        thumb++;
    }
}
static void press(lv_event_t *e)
{
    int id=(intptr_t)lv_event_get_user_data(e);
    if(id==HOME) {app_open(APP_HOME);return;}
    if(atomic_load(&state) && (job.type==WALL_SET || job.type==WALL_RESET)) return;
    if(id==RESET) {
        lv_label_set_text(page,start(WALL_RESET,0,0,0,0)?"恢复中":"请稍候");
        return;
    }
    if(id==REFRESH) {free(album);album=NULL;rescan=true;show_grid();return;}
    if(!album || !album->count) return;
    switch(id) {
    case GRID:show_grid();break;
    case LEFT:if(first>=PER){first-=PER;show_grid();}break;
    case RIGHT:if(first+PER<album->count){first+=PER;show_grid();}break;
    case PREV:case NEXT:zoom=0;show_photo(index_now+(id==NEXT?1:-1));break;
    case ZOOM:playing=false;zoom=(zoom+1)%3;show_photo(index_now);break;
    case SLIDE:
        playing=!playing;since=lv_tick_get();
        if(playing && zoom){zoom=0;show_photo(index_now);}
        lv_label_set_text(theme_button_label(slide),playing?"暂停":"播放");
        break;
    case SAVE:
        playing=false;
        lv_label_set_text(theme_button_label(slide),"播放");
        lv_label_set_text(title,start(WALL_SET,0,index_now,460,460)?"正在保存壁纸":"请等加载完成");
        break;
    default:if(id>=PICK && first+id-PICK<album->count){zoom=0;show_photo(first+id-PICK);}
    }
}
static void swipe(lv_event_t *e)
{
    (void)e;
    lv_indev_t *in=lv_indev_get_act();
    if(!in || !viewer || zoom || !loaded || !album || atomic_load(&state)) return;
    lv_dir_t dir=lv_indev_get_gesture_dir(in);
    if(dir!=LV_DIR_LEFT && dir!=LV_DIR_RIGHT) return;
    lv_indev_wait_release(in);
    show_photo(index_now+(dir==LV_DIR_LEFT?1:-1));
}
static void build(void)
{
    root=media_panel(lv_scr_act(),0,0,460,460,0x101821);
    grid=media_panel(root,0,0,460,460,0x101821);
    theme_menu_populate(grid,MENU_GALLERY,NULL);
    theme_menu_bind(grid,"close",press,HOME);
    theme_menu_bind(grid,"refresh",press,REFRESH);
    theme_menu_bind(grid,"reset",press,RESET);
    theme_menu_bind(grid,"prev",press,LEFT);
    theme_menu_bind(grid,"next",press,RIGHT);
    page=theme_menu_item(grid,"pageValue");
    lv_obj_set_style_text_align(page,LV_TEXT_ALIGN_CENTER,0);
    for(int i=0;i<PER;i++){
        char key[20];
        snprintf(key,sizeof(key),"pic%dValue",i);
        cards[i]=theme_menu_bind(grid,key,press,PICK+i);
        lv_obj_t *l=theme_button_label(cards[i]);
        lv_obj_set_width(l,LV_PCT(94));
        lv_label_set_long_mode(l,LV_LABEL_LONG_DOT);
        lv_obj_align(l,LV_ALIGN_BOTTOM_MID,0,-3);
        pics[i]=lv_img_create(cards[i]);
        lv_obj_clear_flag(pics[i],LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(pics[i],LV_ALIGN_TOP_MID,0,2);
    }
    msg=media_label(grid,"",156,436);
    view=media_panel(root,0,0,460,460,0x101821);
    theme_menu_populate(view,MENU_VIEWER,NULL);
    theme_menu_bind(view,"close",press,GRID);
    title=theme_menu_item(view,"titleValue");
    lv_label_set_long_mode(title,LV_LABEL_LONG_DOT);
    area=theme_menu_item(view,"area");
    lv_obj_add_flag(area,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(area,LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(area,swipe,LV_EVENT_GESTURE,NULL);
    lv_obj_add_flag(area,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(area,LV_SCROLLBAR_MODE_OFF);
    lv_obj_center(media_label(area,"",0,LV_PCT(96)));
    pics[PER]=lv_img_create(area);
    lv_obj_clear_flag(pics[PER],LV_OBJ_FLAG_CLICKABLE);
    theme_menu_bind(view,"prev",press,PREV);
    theme_menu_bind(view,"next",press,NEXT);
    zoom_btn=theme_menu_bind(view,"zoomValue",press,ZOOM);
    slide=theme_menu_bind(view,"slideValue",press,SLIDE);
    theme_menu_bind(view,"wall",press,SAVE);
    timer=lv_timer_create(tick,60,NULL);
}
void gallery_show(void)
{
    if(!root) build();
    active=true;rescan=true;first=0;show_grid();
    lv_obj_move_foreground(root);lv_obj_clear_flag(root,LV_OBJ_FLAG_HIDDEN);
    lv_timer_resume(timer);
}
void gallery_hide(void)
{
    active=false;playing=false;
    lv_obj_add_flag(root,LV_OBJ_FLAG_HIDDEN);
    clear_pics();free(album);album=NULL;
}
