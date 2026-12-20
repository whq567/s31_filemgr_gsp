#include "desk_clock.h"
#include "dial_face.h"
#include "appcfg.h"
#include <stdio.h>
#include <string.h>

LV_FONT_DECLARE(cjk_font_24);
extern void app_clock_dim(bool dim);

static lv_obj_t *desktop, *view, *tile, *mini, *face, *date_line, *delay_text;
static lv_obj_t *shade, *night, *night_text, *dot, *editor, *fields[5];
static dial_face_t day, dark = {.dim = true};
static dial_time_t edit;
static bool sleeping, consume;
static const unsigned delays[] = {0,30,60,120,300};
static unsigned choice;
static int offset_index;

static lv_obj_t *plain(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    return o;
}

static lv_obj_t *text(lv_obj_t *parent, const char *s, int x, int y, uint32_t color)
{
    lv_obj_t *o = lv_label_create(parent);
    lv_label_set_text(o, s);
    lv_obj_set_style_text_font(o, &cjk_font_24, 0);
    lv_obj_set_style_text_color(o, lv_color_hex(color), 0);
    lv_obj_align(o, LV_ALIGN_CENTER, x, y);
    return o;
}

static lv_obj_t *button(lv_obj_t *parent, const char *s, int x, int y, int width,
                        lv_event_cb_t cb, intptr_t id, bool accent)
{
    lv_obj_t *o = lv_btn_create(parent);
    lv_obj_set_size(o, width, 54);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_set_style_radius(o, 16, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(accent ? 0x175b56 : 0x203346), 0);
    lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, (void *)id);
    return text(o, s, 0, 0, accent ? 0x99ffdd : 0xe1edf6);
}

static void read_time(void)
{
    day.valid = desk_clock_read(&day.time);
    if (!day.valid) day.time = (dial_time_t){.second = (int)(lv_tick_get()/1000 % 60)};
}

void desk_clock_text(char out[6])
{
    dial_time_t t;
    if (!desk_clock_read(&t)) { memcpy(out, "--:--", 6); return; }
    out[0]='0'+t.hour/10; out[1]='0'+t.hour%10; out[2]=':';
    out[3]='0'+t.minute/10; out[4]='0'+t.minute%10; out[5]=0;
}

static void show_time(bool entering)
{
    dial_time_t t = day.time;
    if (sleeping) {
        if (entering || dark.valid != day.valid || dark.time.minute != t.minute ||
            dark.time.hour != t.hour || dark.time.day != t.day) {
            dark = day;
            dark.dim = true;
            dark.time.second = 0;
            static const int8_t shift[][2] = {{-9,-7},{6,8},{-5,9},{9,-6},{0,0}};
            offset_index = (offset_index + 1) % 5;
            lv_obj_align(night, LV_ALIGN_CENTER, shift[offset_index][0], shift[offset_index][1]-20);
            lv_obj_align(night_text, LV_ALIGN_CENTER, shift[offset_index][0], shift[offset_index][1]+163);
            if (day.valid) lv_label_set_text_fmt(night_text, "%02d:%02d     %02d / %02d",
                                                t.hour,t.minute,t.month,t.day);
            else lv_label_set_text(night_text, "轻触唤醒后校时");
            lv_obj_invalidate(night);
        }
        // A moving child invalidates only the old and new dot, not the whole dial.
        int a = t.second * 6;
        lv_obj_set_pos(dot, 154 + 151*lv_trigo_sin(a)/32768, 154 - 151*lv_trigo_cos(a)/32768);
        return;
    }
    lv_obj_invalidate(mini);
    if (lv_tileview_get_tile_act(view) != tile) return;
    lv_obj_invalidate(face);
    if (day.valid)
        lv_label_set_text_fmt(date_line, "%02d:%02d:%02d     %04d / %02d / %02d",
                              t.hour,t.minute,t.second,t.year,t.month,t.day);
    else lv_label_set_text(date_line, "连接 Wi-Fi 或点下方校时");
}

static void standby(lv_event_t *event)
{
    (void)event;
    if (sleeping || editor) return;
    read_time();
    sleeping = true;
    app_clock_dim(true);
    lv_obj_move_foreground(shade);
    lv_obj_clear_flag(shade, LV_OBJ_FLAG_HIDDEN);
    show_time(true);
}

bool desk_clock_asleep(void) { return sleeping; }

bool desk_clock_filter_touch(bool down)
{
    if (consume) {
        if (!down) consume = false;
        return true;
    }
    if (!sleeping || !down) return false;
    consume = true;
    sleeping = false;
    lv_obj_add_flag(shade, LV_OBJ_FLAG_HIDDEN);
    lv_disp_trig_activity(NULL);
    app_clock_dim(false);
    read_time();
    show_time(true);
    return true;
}

static void tick(lv_timer_t *timer)
{
    (void)timer;
    if (!sleeping) {
        if (editor || lv_obj_has_flag(desktop, LV_OBJ_FLAG_HIDDEN) ||
            lv_obj_get_child(lv_scr_act(), -1) != desktop) return;
        if (choice && lv_disp_get_inactive_time(NULL) >= delays[choice]*1000u) {
            standby(NULL);
            return;
        }
    }
    read_time();
    show_time(false);
}

static void delay_label(void)
{
    if (choice) lv_label_set_text_fmt(delay_text, "待机 %u秒", delays[choice]);
    else lv_label_set_text(delay_text, "自动待机 关");
}

static void cycle(lv_event_t *event)
{
    (void)event;
    choice = (choice + 1) % (sizeof(delays)/sizeof(*delays));
    delay_label();
    appcfg_set_int("clock_idle", (int)delays[choice]);
}

static void update_editor(void)
{
    int values[] = {edit.year,edit.month,edit.day,edit.hour,edit.minute};
    for (int i=0;i<5;++i) lv_label_set_text_fmt(fields[i], "%02d", values[i]);
}

static void adjust(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    dial_adjust(&edit, id/2, (id & 1) ? -1 : 1);
    update_editor();
}

static void finish(lv_event_t *event)
{
    if (lv_event_get_user_data(event) && !desk_clock_set(&edit)) return;
    lv_obj_del(editor);
    editor = NULL;
    read_time();
    show_time(true);
}

static void edit_open(lv_event_t *event)
{
    (void)event;
    if (editor) return;
    if (!desk_clock_read(&edit)) {
        edit = (dial_time_t){2026,1,1,12,0,0};
        static const char *months = "JanFebMarAprMayJunJulAugSepOctNovDec";
        char month[4] = {0};
        if (sscanf(__DATE__, "%3s %d %d", month, &edit.day, &edit.year) == 3) {
            const char *m = strstr(months,month);
            if (m) edit.month = 1 + (m-months)/3;
        }
    }
    edit.second = 0;
    editor = plain(lv_scr_act(),0,0,460,460);
    lv_obj_add_flag(editor,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(editor,lv_color_hex(0x0b1520),0);
    lv_obj_set_style_bg_opa(editor,LV_OPA_COVER,0);
    text(editor,"设置时间   UTC+8",0,-190,0x7de1c6);
    const char *units[] = {"年","月","日","时","分"};
    for (int i=0;i<5;++i) {
        int x = 17 + 87*i;
        text(editor,units[i],x+39-230,-132,0x91acbf);
        button(editor,"+",x,126,78,adjust,2*i,false);
        fields[i] = text(editor,"",x+39-230,-15,0xffffff);
        button(editor,"-",x,250,78,adjust,2*i+1,false);
    }
    update_editor();
    text(editor,"联网后自动校准时间",0,113,0x91acbf);
    button(editor,"取消",20,383,200,finish,0,false);
    button(editor,"保存",240,383,200,finish,1,true);
}

static void flip(lv_event_t *event)
{
    (void)event;
    if (lv_tileview_get_tile_act(view) == tile) lv_obj_set_tile_id(view,0,0,LV_ANIM_ON);
    else lv_obj_set_tile(view,tile,LV_ANIM_ON);
    read_time();
    show_time(true);
}

void desk_clock_init(lv_obj_t *home, lv_obj_t *bar, lv_obj_t *tiles, lv_obj_t *page)
{
    desktop = home;
    view = tiles;
    tile = page;
    int seconds = appcfg_get_int("clock_idle",60);
    for (unsigned i=0;i<sizeof(delays)/sizeof(*delays);++i)
        if ((int)delays[i] == seconds) choice = i;
    mini = plain(bar,8,2,36,36);
    lv_obj_add_flag(mini, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(mini, 5);
    lv_obj_add_event_cb(mini, dial_face_draw,LV_EVENT_DRAW_MAIN,&day);
    lv_obj_add_event_cb(mini,flip,LV_EVENT_CLICKED,NULL);
    lv_obj_clear_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(page,0,0);
    lv_obj_set_style_border_width(page,0,0);
    lv_obj_set_style_bg_color(page,lv_color_hex(0x0a121e),0);
    lv_obj_set_style_bg_opa(page,LV_OPA_COVER,0);
    face = plain(page,96,48,268,268);
    lv_obj_add_event_cb(face,dial_face_draw,LV_EVENT_DRAW_MAIN,&day);
    date_line = text(page,"",0,108,0xbdd7e4);
    button(page,"校时",14,371,100,edit_open,0,false);
    delay_text = button(page,"",124,371,174,cycle,0,false);
    delay_label();
    button(page,"立即待机",308,371,138,standby,0,true);
    shade = plain(lv_layer_top(),0,0,460,460);
    lv_obj_set_style_bg_color(shade,lv_color_black(),0);
    lv_obj_set_style_bg_opa(shade,LV_OPA_COVER,0);
    lv_obj_add_flag(shade,LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);
    night = plain(shade,0,0,318,318);
    lv_obj_add_event_cb(night,dial_face_draw,LV_EVENT_DRAW_MAIN,&dark);
    night_text = text(shade,"",0,0,0x85a7b0);
    dot = plain(night,0,0,9,9);
    lv_obj_set_style_radius(dot,LV_RADIUS_CIRCLE,0);
    lv_obj_set_style_bg_opa(dot,LV_OPA_COVER,0);
    lv_obj_set_style_bg_color(dot,lv_color_hex(0xe3aa6b),0);
    read_time();
    lv_timer_create(tick,1000,NULL);
}
