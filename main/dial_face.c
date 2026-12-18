#include "dial_face.h"
LV_FONT_DECLARE(cjk_font_24);

static lv_point_t polar(lv_point_t origin, int tenths, int distance)
{
    int a = ((tenths + 5) / 10) % 360;
    return (lv_point_t){
        origin.x + lv_trigo_sin(a) * distance / 32768,
        origin.y - lv_trigo_cos(a) * distance / 32768
    };
}

static void stroke(lv_draw_ctx_t *ctx, lv_point_t c, int a, int from, int to, int width, uint32_t color)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.round_start = d.round_end = 1;
    d.width = width;
    d.color = lv_color_hex(color);
    lv_point_t p = polar(c, a, from), q = polar(c, a, to);
    lv_draw_line(ctx, &d, &p, &q);
}

static void disc(lv_draw_ctx_t *ctx, lv_point_t c, int radius, uint32_t color)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = LV_RADIUS_CIRCLE;
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    lv_area_t area = {c.x-radius,c.y-radius,c.x+radius,c.y+radius};
    lv_draw_rect(ctx, &d, &area);
}

static void number(lv_draw_ctx_t *ctx, lv_point_t c, const char *text, uint32_t color)
{
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.align = LV_TEXT_ALIGN_CENTER;
    d.font = &cjk_font_24;
    d.color = lv_color_hex(color);
    int y = c.y - d.font->line_height / 2;
    lv_area_t a = {c.x-28, y, c.x+28, y+d.font->line_height};
    lv_draw_label(ctx, &d, &a, text, NULL);
}

// Draw directly into the current LVGL clip, with no canvas or bitmap allocation.
void dial_face_draw(lv_event_t *event)
{
    lv_obj_t *obj = lv_event_get_target(event);
    dial_face_t *f = lv_event_get_user_data(event);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    int r = lv_area_get_width(&area)/2 - 1;
    lv_point_t c = {area.x1 + r, area.y1 + r};
    bool tiny = r < 30;
    uint32_t accent = f->dim ? 0x79b6ac : 0x62e5c3;
    uint32_t white = f->dim ? 0xb6c7cd : 0xf4f8fc;
    uint32_t gold = f->dim ? 0xe3aa6b : 0xffb869;
    if (!f->dim) {
        disc(ctx,c,r,tiny ? 0x55899d : 0x385467);
        disc(ctx,c,r-1,0x0b1520);
        if (!tiny) {
            disc(ctx,c,r-6,0x233747);
            disc(ctx,c,r-7,0x10202e);
        }
    }
    int edge = r - (tiny ? 3 : 13);
    for (int i=0; i<60; ++i) {
        bool major = i%5 == 0;
        if (tiny && i%15) continue;
        if (f->dim && !major) continue;
        stroke(ctx,c,i*60,edge-(tiny ? 2 : major ? 11 : 4),edge,
               tiny ? 1 : major ? 4 : 2, major ? (i%15 ? white : accent) : 0x577084);
    }
    if (!tiny) {
        const char *labels[] = {"12","3","6","9"};
        for (int i=0; i<4; ++i) number(ctx,polar(c,i*900,edge-31),labels[i],white);
    }
    int h=0,m=0,s=f->time.second*60;
    if (f->valid) {
        dial_angles(&f->time,&h,&m,&s);
        stroke(ctx,c,h,-2,edge*54/100,tiny ? 3 : 10,white);
        stroke(ctx,c,m,-3,edge*82/100,tiny ? 2 : 6,accent);
    } else if (!tiny) {
        number(ctx,polar(c,0,32),"--",white);
    }
    if (!tiny && !f->dim) {
        stroke(ctx,c,s,-22,edge-9,2,gold);
        disc(ctx,polar(c,s,-22),4,gold);
    }
    if (!f->dim && (!tiny || !f->valid)) disc(ctx,polar(c,s,edge+ (tiny ? 0 : 6)),tiny ? 2 : 4,gold);
    disc(ctx,c,tiny ? 2 : 7,gold);
    if (!tiny) disc(ctx,c,3,0x101923);
}
