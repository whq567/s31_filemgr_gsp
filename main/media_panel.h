#pragma once
#include "lvgl.h"
#include "app_router.h"
LV_FONT_DECLARE(cjk_font_24);
static inline lv_obj_t *media_panel(lv_obj_t *parent,int x,int y,int w,int h,uint32_t color)
{
    lv_obj_t *o=lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o,x,y);
    lv_obj_set_size(o,w,h);
    lv_obj_set_style_bg_color(o,lv_color_hex(color),0);
    lv_obj_set_style_bg_opa(o,LV_OPA_COVER,0);
    lv_obj_set_style_text_font(o,&cjk_font_24,0);
    lv_obj_set_style_text_color(o,lv_color_white(),0);
    lv_obj_clear_flag(o,LV_OBJ_FLAG_SCROLLABLE);
    return o;
}
static inline lv_obj_t *media_label(lv_obj_t *o,const char *text,int y,int width)
{
    lv_obj_t *l=lv_label_create(o);
    lv_obj_set_width(l,width);
    lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);
    lv_label_set_text(l,text);
    lv_obj_align(l,LV_ALIGN_TOP_MID,0,y);
    return l;
}
static inline lv_obj_t *media_button(lv_obj_t *p,const char *text,int x,int y,int w,int h,
                                    uint32_t color,lv_event_cb_t cb,int id)
{
    lv_obj_t *b=media_panel(p,x,y,w,h,color);
    lv_obj_set_style_radius(b,14,0);
    lv_obj_set_style_bg_color(b,lv_color_hex(0x367ca4),LV_STATE_PRESSED);
    lv_obj_add_event_cb(b,cb,LV_EVENT_CLICKED,(void*)(intptr_t)id);
    lv_obj_t *l=lv_label_create(b);
    lv_label_set_text(l,text);
    lv_obj_center(l);
    return b;
}
