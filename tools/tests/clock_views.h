#include "desk_clock.h"

static dial_time_t simulated = {2026,12,18,10,8,34};
static bool dimmed;
static bool valid_time = true;
bool desk_clock_read(dial_time_t *t) { *t=simulated; return valid_time; }
bool desk_clock_set(const dial_time_t *t) { simulated=*t; return true; }
void app_clock_dim(bool dim) { dimmed=dim; }

static void capture_clock(lv_disp_t *disp, const char *path)
{
    lv_refr_now(disp);
    FILE *fp=fopen(path,"wb");
    assert(fp);
    uint32_t header[]={54+460*460*3,0,54,40,460,460,24*65536+1,0,460*460*3,0,0,0,0};
    fwrite("BM",1,2,fp);
    fwrite(header,1,52,fp);
    for(int y=459;y>=0;--y)
        for(int x=0;x<460;++x) {
            uint32_t c=lv_color_to32(pixels[y*460+x]);
            fwrite(&c,1,3,fp);
        }
    fclose(fp);
}

static void test_clock_views(lv_disp_t *disp)
{
    char s[6];
    valid_time=false; desk_clock_text(s); assert(!strcmp(s,"--:--"));
    valid_time=true; desk_clock_text(s); assert(!strcmp(s,"10:08"));
    lv_obj_t *home=lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(home);
    lv_obj_set_size(home,460,460);
    lv_obj_t *view=lv_tileview_create(home);
    lv_obj_set_size(view,460,460);
    lv_obj_set_scrollbar_mode(view,LV_SCROLLBAR_MODE_OFF);
    lv_tileview_add_tile(view,0,0,LV_DIR_HOR);
    lv_obj_t *page=lv_tileview_add_tile(view,1,0,LV_DIR_LEFT);
    lv_obj_t *bar=lv_obj_create(home);
    lv_obj_remove_style_all(bar);
    lv_obj_set_style_bg_color(bar,lv_color_hex(0x141a22),0);
    lv_obj_set_style_bg_opa(bar,LV_OPA_COVER,0);
    lv_obj_set_size(bar,460,40);
    desk_clock_init(home,bar,view,page);
    lv_obj_update_layout(home);
    lv_obj_t *mini=lv_obj_get_child(bar,0);
    lv_event_send(mini,LV_EVENT_CLICKED,NULL);
    for(int i=0;i<60;++i){lv_tick_inc(20);lv_timer_handler();}
    assert(lv_tileview_get_tile_act(view)==page);
    capture_clock(disp,"build/clock-view.bmp");
    lv_event_send(lv_obj_get_child(page,-3),LV_EVENT_CLICKED,NULL);
    lv_obj_t *editor=lv_obj_get_child(lv_scr_act(),-1);
    assert(editor!=home);
    capture_clock(disp,"build/clock-set.bmp");
    lv_event_send(lv_obj_get_child(editor,-6),LV_EVENT_CLICKED,NULL);
    lv_event_send(lv_obj_get_child(editor,-1),LV_EVENT_CLICKED,NULL);
    assert(simulated.minute==9 && simulated.second==0);
    simulated=(dial_time_t){2026,12,18,10,8,34};
    lv_event_send(lv_obj_get_child(page,-1),LV_EVENT_CLICKED,NULL);
    assert(dimmed && desk_clock_asleep());
    capture_clock(disp,"build/clock-night.bmp");
    assert(desk_clock_filter_touch(true) && !dimmed && !desk_clock_asleep());
    assert(desk_clock_filter_touch(true) && desk_clock_filter_touch(false));
    assert(!desk_clock_filter_touch(true));
    lv_obj_add_flag(home,LV_OBJ_FLAG_HIDDEN);
    lv_tick_inc(61000);lv_timer_handler();
    assert(!dimmed);
    lv_obj_clear_flag(home,LV_OBJ_FLAG_HIDDEN);
    lv_tick_inc(1100);lv_timer_handler();
    assert(dimmed);
    desk_clock_filter_touch(true);
    desk_clock_filter_touch(false);
    for(int i=0;i<3;++i) lv_event_send(lv_obj_get_child(page,-2),LV_EVENT_CLICKED,NULL);
    assert(clock_delay==0);
    lv_tick_inc(310000);lv_timer_handler();
    assert(!dimmed);
    puts("PASS clock views, edit, idle policy and touch suppression");
}
