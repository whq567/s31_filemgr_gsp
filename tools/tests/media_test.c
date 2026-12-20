#include <assert.h>
#include "video_history.h"
#include "video_parts.h"
#include "media_index.h"
#include "media_rows.h"

static void bind_row(lv_obj_t *label, int i) { lv_label_set_text_fmt(label, "row %d", i); }
static int clicked = -1;
static void click(lv_event_t *e) { clicked = (intptr_t)lv_obj_get_user_data(lv_event_get_target(e)); }
static void flush(lv_disp_drv_t *d, const lv_area_t *a, lv_color_t *c)
{
    (void)a; (void)c; lv_disp_flush_ready(d);
}
static void test_rows(void)
{
    static lv_disp_drv_t d;
    static lv_disp_draw_buf_t draw;
    static lv_color_t pixels[460*16];
    lv_init();
    lv_disp_draw_buf_init(&draw,pixels,NULL,460*16);
    lv_disp_drv_init(&d);
    d.draw_buf = &draw;
    d.hor_res = d.ver_res = 460;
    d.flush_cb = flush;
    assert(lv_disp_drv_register(&d));
    lv_obj_t *list = lv_obj_create(lv_scr_act());
    lv_obj_set_size(list,452,400);
    lv_obj_set_style_pad_all(list,4,0);
    media_rows_t view = {0};
    media_rows_init(&view,list,bind_row,click,click,lv_color_black(),lv_color_black(),lv_color_white(),LV_FONT_DEFAULT);
    media_rows_refresh(&view,1500,true);
    lv_obj_update_layout(list);
    assert(lv_obj_get_child_cnt(list)==10);
    assert(lv_obj_get_scroll_bottom(list)>90000);
    int indices[] = {0, 300, 1100, 1499, 5};
    for (int k=0;k<5;++k) {
        int i=indices[k];
        lv_obj_scroll_to_y(list,i*MEDIA_PITCH,LV_ANIM_OFF);
        lv_obj_update_layout(list);
        lv_obj_t *row = view.rows[i%MEDIA_ROWS];
        assert(!lv_obj_has_flag(row,LV_OBJ_FLAG_HIDDEN));
        assert(row->coords.y2>=list->coords.y1 && row->coords.y1<=list->coords.y2);
        lv_event_send(row,LV_EVENT_SHORT_CLICKED,NULL);
        assert(clicked==i);
    }
    media_rows_refresh(&view,2,true);
    lv_obj_scroll_to_y(list,0,LV_ANIM_OFF);
    lv_obj_update_layout(list);
    assert(lv_obj_has_flag(view.rows[2],LV_OBJ_FLAG_HIDDEN));
    media_rows_refresh(&view,0,true);
    assert(lv_obj_has_flag(view.rows[0],LV_OBJ_FLAG_HIDDEN));
    lv_obj_del(list);
}

int main(void)
{
    size_t cap = 0;
    video_file_t *files = NULL;
    for (int i=0;i<1200;++i) {
        files = media_reserve(files,&cap,i,sizeof(*files));
        assert(files && cap>(unsigned)i);
        files[i]=(video_file_t){0};
        snprintf(files[i].path,VIDEO_PATH_MAX,"/sdcard/movie%d.avi",i);
    }
    free_bytes = 4000000;
    assert(!media_reserve(files,&cap,cap,sizeof(*files)));
    assert(!strcmp(files[1199].path,"/sdcard/movie1199.avi"));
    strcpy(files[0].path,"/m_part002.avi");
    strcpy(files[1].path,"/m_part001.avi");
    strcpy(files[2].path,"/m_part004.avi");
    strcpy(files[3].path,"/x/m_part003.avi");
    assert(group_video_parts(files,1200)==1199);
    assert(files[0].parts==2 && files[1].parts==1 && files[2].parts==1);
    for(int i=0;i<300;++i) snprintf(files[i].path,VIDEO_PATH_MAX,"/test_part%03d.avi",300-i);
    assert(group_video_parts(files,300)==1 && files[0].parts==300);
    free(files);
    uint32_t start[]={0,3197000,6394000,6395633};
    assert(avi_part_at(3196999,start,3)==0 && avi_part_at(3197000,start,3)==1);
    assert(avi_part_at(6394000,start,3)==2);
    video_history_t h={0}, restored;
    char data[VIDEO_HISTORY_LENGTH];
    for(int i=1;i<=30;++i) assert(history_update(&h,i,1000*i,60000));
    assert(history_find(&h,6)<0 && history_find(&h,7)==23);
    uint64_t id=video_identity("/sdcard/movie.avi",123,456,3);
    assert(id!=video_identity("/sdcard/movie.avi",123,456,2));
    assert(id!=video_identity("/sdcard/movie.avi",123,457,3));
    assert(history_update(&h,id,3300146,6395633));
    history_encode(&h,data);
    assert(strlen(data)==720);
    history_decode(&restored,data);
    assert(history_find(&restored,id)==0 && restored.records[0].pos==3300);
    assert(avi_part_at(restored.records[0].pos*1000,start,3)==1);
    assert(!history_update(&restored,id,3300146,6395633));
    assert(history_update(&restored,id,6395633,6395633) && history_find(&restored,id)<0);
    history_decode(&restored,"invalid");
    assert(!restored.records[0].id);
    test_rows();
    puts("media tests OK");
}
