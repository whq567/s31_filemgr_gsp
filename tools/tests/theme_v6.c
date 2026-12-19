/* Host integration test. Compile with -Itools/tests/host -Ibuild after editor_v6.mjs. */
#include <assert.h>
#include "../../main/theme.c"
bool diag_safe(void) { return false; }
const char _binary_theme_json_start[] = {
#include "theme_bytes.inc"
0};

static theme_menu_element_t *find_item(theme_menu_id_t page, const char *key)
{
    theme_menu_t *m = &s_menus[page];
    for (int i = 0; i < m->count; i++)
        if (!strcmp(key, m->items[i].id)) return &m->items[i];
    assert(0);
    return NULL;
}

#ifdef HOST_LVGL
#include "theme_ui.h"
#include "sensor_ui.h"
LV_FONT_DECLARE(cjk_font_24);
#include "sensors.h"
static sensor_sample_t sample;
static int manual = 80, auto_light;
sensor_sample_t sensors_read(void) { return sample; }
int app_get_brightness(void) { return manual; }
void app_set_brightness(int v) { manual = v; }
static int clock_delay;
void appcfg_set_int(const char *key, int v) {
    if (!strcmp(key,"clock_idle")) { clock_delay=v; return; }
    assert(!strcmp(key, "auto_light")); auto_light = v;
}
int appcfg_get_int(const char *key, int def) { return !strcmp(key,"auto_light") ? auto_light : def; }
#include "src/extra/libs/png/lodepng.h"
static lv_color_t pixels[460*460];
#include "clock_views.h"
static int clicked;
static void hit(lv_event_t *e) { clicked = (int)(intptr_t)lv_event_get_user_data(e); }
static void flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *colors)
{
    for (int y=area->y1; y<=area->y2; ++y)
        for (int x=area->x1; x<=area->x2; ++x)
            pixels[y*460+x] = *colors++;
    lv_disp_flush_ready(driver);
}
static void test_views(const char *mode)
{
    static lv_disp_drv_t driver;
    static lv_disp_draw_buf_t draw;
    static lv_color_t buf[460*92];
    lv_init();
    lv_disp_draw_buf_init(&draw,buf,NULL,460*92);
    lv_disp_drv_init(&driver);
    driver.draw_buf=&draw;
    driver.hor_res=driver.ver_res=460;
    driver.flush_cb=flush;
    lv_disp_t *disp=lv_disp_drv_register(&driver);
    sensor_ui_start();
    const char *ids[]={"loop0","fit0","close","wifi","gallery","tab0","prev","refresh","prev","actionValue"};
    for(int i=0;i<MENU_COUNT;++i) {
        lv_obj_t *menu=theme_menu_create(i,hit);
        lv_obj_t *button=theme_menu_bind(menu,ids[i],hit,1+i);
        assert(button && lv_obj_check_type(button,&lv_btn_class));
        if (i<2) theme_menu_select(button,true);
        if (i==MENU_QUICK) {
            const char *power[]={"wifiPower","btPower"};
            for (int k=0;k<2;++k) {
                lv_obj_t *b=theme_menu_bind(menu,power[k],hit,k);
                assert(b && lv_obj_check_type(b,&lv_btn_class));
                lv_event_send(b,LV_EVENT_CLICKED,NULL);
                assert(clicked==k);
                theme_menu_element_t *item=find_item(i,power[k]);
                if (!strcmp(mode,"6-edit")) {
                    assert(item->active_color==0x128c71);
                    if (k==0) assert(item->style.button.gradient && item->style.button.start==0x445566);
                    else assert(item->style.button.art.png && item->style.button.fill.png);
                }
                lv_label_set_text_fmt(lv_obj_get_child(b,0),"%s %s",item->title,k?"开":"关");
                theme_menu_select(b,k);
                assert(lv_obj_has_state(b,LV_STATE_CHECKED)==(k!=0));
            }
            lv_slider_set_value(theme_menu_item(menu,"sound"),65,LV_ANIM_OFF);
            lv_slider_set_value(theme_menu_item(menu,"light"),80,LV_ANIM_OFF);
            lv_label_set_text(theme_menu_item(menu,"soundValue"),"65%");
            lv_label_set_text(theme_menu_item(menu,"lightValue"),"80%");
        }
        for (int frame=0; frame<24; ++frame) {lv_tick_inc(20); lv_timer_handler();}
        lv_refr_now(disp);
        if (i == MENU_QUICK && !strcmp(mode, "6-edit")) {
            lv_obj_t *bt = theme_menu_item(menu, "btPower");
            assert(lv_obj_get_style_bg_img_src(bt, 0));
            assert(theme_button_label(bt) && !lv_obj_has_flag(theme_button_label(bt), LV_OBJ_FLAG_HIDDEN));
        }
        const theme_elem_t *e=&find_item(i,ids[i])->style;
        assert(lv_obj_get_x(button)==e->x && lv_obj_get_y(button)==e->y &&
               lv_obj_get_width(button)==e->w && lv_obj_get_height(button)==e->h);
        lv_event_send(button,LV_EVENT_CLICKED,NULL);
        assert(clicked==1+i);
        const theme_menu_element_t *item = find_item(i, ids[i]);
        uint32_t fill = e->button.gradient ? e->button.start : e->fill_color;
        if (i < 2) fill = item->active_color;
        lv_color_t expected = theme_tone(lv_color_hex(fill), e->brightness);
        assert(lv_obj_get_style_bg_color_filtered(button,0).full == expected.full);
        if (i == MENU_SETTINGS) {
            sample = (sensor_sample_t){.battery_ok=true,.percent=86,.millivolts=4050,
                .light_ok=true,.lux=120,.mag_ok=true,.shake_count=3};
            sensor_settings_attach(menu);
            lv_obj_t *card = lv_obj_get_child(menu, -1);
            lv_obj_t *toggle = lv_obj_get_child(card, -1);
            lv_obj_update_layout(menu);
            assert(lv_obj_get_y(theme_menu_item(menu,"openQuick")) +
                   lv_obj_get_height(theme_menu_item(menu,"openQuick")) <= lv_obj_get_y(card));
            lv_event_send(toggle, LV_EVENT_CLICKED, NULL);
            lv_tick_inc(510); lv_timer_handler();
            assert(auto_light && manual == 76);
            sample.light_ok = false;
            lv_tick_inc(510); lv_timer_handler();
            assert(manual == 76);
            lv_event_send(toggle, LV_EVENT_CLICKED, NULL);
            assert(!auto_light && manual == 80);
            sample.light_ok = true;
            lv_event_send(toggle, LV_EVENT_CLICKED, NULL);
            lv_tick_inc(510); lv_timer_handler();
            lv_refr_now(disp);
        }
        if (e->button.gradient && i >= 2)
            assert(lv_obj_get_style_bg_grad_dir(button, 0) != LV_GRAD_DIR_NONE);
        char name[100];
        snprintf(name,sizeof(name),"build/%s-%s.bmp",menu_keys[i],mode);
        FILE *fp=fopen(name,"wb");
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
        lv_obj_del(menu);
    }
    sensor_manual_light();
    assert(!auto_light);
    lv_obj_t *bar = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar,460,40);
    battery_icon_create(bar);
    assert(!strcmp(lv_label_get_text(lv_obj_get_child(bar,0)), "86%"));
    sample.percent=100;
    battery_icon_update();
    lv_obj_t *status=lv_label_create(bar);
    lv_obj_set_style_text_font(status,&cjk_font_24,0);
    lv_label_set_text(status,"WiFi开 BT开 59:59");
    lv_obj_align(status,LV_ALIGN_LEFT_MID,138,0);
    lv_obj_update_layout(bar);
    assert(lv_obj_get_x(status)+lv_obj_get_width(status) < lv_obj_get_x(lv_obj_get_child(bar,0)));
    sample.battery_ok = false;
    battery_icon_update();
    assert(!strcmp(lv_label_get_text(lv_obj_get_child(bar,0)), "--%"));
    test_clock_views(disp);
    const theme_home_tile_t *t=&s_theme.home.tiles[0];
    if(t->art_png) {
        uint8_t *rgba=NULL;
        unsigned w,h;
        assert(!lodepng_decode32(&rgba,&w,&h,t->art_png,t->art_len));
        assert(w==(unsigned)t->w && h==(unsigned)t->h);
        if (!strcmp(mode,"6-edit")) assert(!rgba[3] && rgba[(w*h/2+w/2)*4+3]==255);
        lv_mem_free(rgba);
    }
    puts("PASS LVGL rendering, colors, input bindings and dimensions");
}
#endif

int main(int argc, char **argv)
{
    assert(argc == 3);
    menu_defaults();
    assert(theme_menu_get(MENU_MUSIC)->count == 7);
    assert(theme_menu_get(MENU_VIDEO)->count == 15);
    assert(theme_menu_get(MENU_QUICK)->count == 11);
    assert(theme_menu_get(MENU_SETTINGS)->count == 8);
    char path[512];
    snprintf(path, sizeof(path), "tf:/%s", argv[1]);
    char *data = read_text_file(path);
    assert(data);
    set_defaults(&s_theme);
    assert(load_from_text(data, argv[1], &s_theme, 0));
    free(data);
    if (!strcmp(argv[2], "7-preset")) {
        assert(s_theme.elem[THEME_ELEM_TOPBAR].fill_type == THEME_FILL_SOLID);
        assert(s_theme.elem[THEME_ELEM_COVER].button.gradient);
        assert(s_theme.elem[THEME_ELEM_LYRICS].button.gradient);
        assert(s_theme.elem[THEME_ELEM_SLIDER].fill_type == THEME_FILL_SOLID);
        assert(s_theme.elem[THEME_ELEM_CONTROLS].button.gradient);
        assert(s_theme.home.tiles[0].button.gradient);
        assert(find_item(MENU_SETTINGS, "wifi")->style.button.gradient);
    }
    const theme_home_t *home = theme_home_get();
    assert(home->page_count == 1 && (home->tile_count == 4 || (home->tile_count == 5 && home->tiles[4].action == THEME_HOME_ACTION_BOOKS)));
    assert(home->tiles[3].action == THEME_HOME_ACTION_SETTINGS);
    assert(theme_music_get()->background_jpeg_len > 0);
    assert(theme_video_get()->loaded == (atoi(argv[2]) >= 5));
#ifdef HOST_LVGL
    test_views(argv[2]);
#endif
    if (!strcmp(argv[2], "6-edit")) {
        const theme_home_tile_t *t = &home->tiles[0];
        assert(t->hide_title && t->brightness == 142 && t->art_len > 33);
        assert(t->art_png[0] == 137 && t->art_png[19] == t->w && t->art_png[23] == t->h);
        assert(theme_video_get()->elem[THEME_VIDEO_ELEM_VIDEO].brightness == 142);
        assert(s_theme.elem[THEME_ELEM_LYRICS].brightness == 142);
        assert(s_theme.custom_count == 1 && s_theme.custom[0].brightness == 120);
        assert(s_theme.video.custom_count == 1 && s_theme.video.custom[0].brightness == 120);
        for (int i = 0; i <= MENU_SETTINGS; ++i) {
            const theme_menu_element_t *item = find_item(i, "close");
            assert(!strcmp(item->title, "收起菜单"));
            assert(item->style.x == 325 && item->style.radius == 8 && item->style.opacity == 78);
            assert(item->style.fill_color == 0x7196ab && item->style.text_color == 0xeeeeee);
            assert(item->style.brightness == 142);
        }
        assert(find_item(MENU_VIDEO, "res2")->active_color == 0xd05070);
        theme_release_home_art(t);
        assert(!t->art_png);
    } else {
        assert(find_item(MENU_QUICK, "sound")->kind == MENU_SLIDER);
        assert(find_item(MENU_SETTINGS, "wifi")->style.brightness == 100);
        assert(s_theme.elem[THEME_ELEM_TITLE].brightness == 100);
    }
    puts("PASS theme parser");
    return 0;
}
