// LVGL objects are only touched on the display thread.
#define FAV_FILE "/sdcard/config/books_fav.txt"
static lv_obj_t *tiles[3], *covers[3], *stars[3], *tabs[3], *counter;
static lv_img_dsc_t images[3];
static book_progress_set_t *fav, *marks;
static int tab, first_book, num_books, art_slot;
static void drop_art(void)
{
    for(int i=0;i<3;i++) {
        lv_obj_add_flag(covers[i],LV_OBJ_FLAG_HIDDEN);
        if(images[i].data) {
            lv_img_cache_invalidate_src(&images[i]);
            free((void*)images[i].data);
            images[i].data=NULL;
        }
    }
}
static void next_art(void)
{
    while(s_shelf && art_slot<3 && visible[art_slot]>=0) {
        int i=art_slot++;
        const char *path=s_shelf->paths[visible[i]];
        if(books_suffix_ci(path,".epub") && books_send_cmd(CMD_ART,path,i)) return;
    }
}
static void library_refresh(void)
{
    if(!counter) return;
    drop_art();
    int ids[BOOK_SHELF_MAX];
    num_books=0;
    if(s_shelf && tab==1 && s_progress) {
        for(int j=0;j<s_progress->count;j++)
            for(int i=0;i<s_shelf->count;i++)
                if(!strcmp(s_progress->entries[j].path,s_shelf->paths[i])) {
                    ids[num_books++]=i;break;
                }
    } else if(s_shelf && tab!=1) {
        for(int i=0;i<s_shelf->count;i++)
            if(tab==0 || (fav && book_progress_find(fav,s_shelf->paths[i]))) ids[num_books++]=i;
    }
    if(first_book>=num_books) first_book=num_books?(num_books-1)/3*3:0;
    for(int i=0;i<3;i++) {
        theme_menu_select(tabs[i],i==tab);
        int idx=first_book+i<num_books?ids[first_book+i]:-1;
        visible[i]=idx;
        if(idx<0) {
            lv_obj_add_flag(tiles[i],LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(stars[i],LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_clear_flag(tiles[i],LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(stars[i],LV_OBJ_FLAG_HIDDEN);
        books_bind_shelf_row(theme_button_label(tiles[i]),idx);
        bool liked=fav && book_progress_find(fav,s_shelf->paths[idx]);
        books_set_label(theme_button_label(stars[i]),liked?"★ 已收藏":"☆ 收藏");
    }
    if(num_books) lv_label_set_text_fmt(counter,"%d / %d",first_book/3+1,(num_books+2)/3);
    else books_set_label(counter,tab==1?"暂无最近阅读":tab==2?"暂无收藏":"");
    art_slot=0;
    if(num_books && s_shown && !s_busy) next_art();
}
static bool toggle_entry(book_progress_set_t *set,const char *file,const char *key,int ch,uint32_t offset)
{
    if(!set) return false;
    const book_progress_entry_t *p=book_progress_find(set,key);
    if(p) {
        int i=p-set->entries;
        memmove(&set->entries[i],&set->entries[i+1],(set->count-i-1)*sizeof(*p));
        --set->count;
    } else {
        if(set->count>=BOOK_PROGRESS_MAX) return false;
        book_progress_update_anchor(set,key,ch,0,offset);
    }
    if(book_progress_save(file,set)==BOOK_OK) return true;
    book_progress_clear(set);
    book_progress_load(file,set);
    return false;
}
static void shelf_action(lv_event_t *e)
{
    if(s_busy || !s_shelf) return;
    int n=(intptr_t)lv_event_get_user_data(e);
    if(n<3) {tab=n;first_book=0;}
    else if(n==3 && first_book>0) first_book-=3;
    else if(n==4 && first_book+3<num_books) first_book+=3;
    else if(n>=5 && visible[n-5]>=0) {
        if(!toggle_entry(fav,FAV_FILE,s_shelf->paths[visible[n-5]],0,0)) {
            books_set_label(counter,"已满或写入失败");return;
        }
    } else return;
    books_next_gen();
    library_refresh();
}
static void library_build(void)
{
    fav=books_alloc(sizeof(*fav));
    if(fav) {book_progress_clear(fav);book_progress_load(FAV_FILE,fav);}
    lv_obj_t *p=s_shelf_view;
    lv_obj_clear_flag(p,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(p,0,0);
    const char *tab_ids[]={"tab0","tab1","tab2"};
    const char *book_ids[]={"book0Value","book1Value","book2Value"};
    const char *star_ids[]={"star0Value","star1Value","star2Value"};
    for(int i=0;i<3;i++) {
        tabs[i]=theme_menu_bind(p,tab_ids[i],shelf_action,i);
        tiles[i]=theme_menu_bind(p,book_ids[i],books_shelf_row_cb,i);
        lv_obj_t *title=theme_button_label(tiles[i]);
        lv_obj_set_width(title,LV_PCT(94));
        lv_label_set_long_mode(title,LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(title,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_align(title,LV_ALIGN_BOTTOM_MID,0,-5);
        lv_obj_t *placeholder=books_label(tiles[i],"图书",&cjk_font_24,0,0,64,32,C_MUTED);
        lv_obj_set_style_text_align(placeholder,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_align(placeholder,LV_ALIGN_CENTER,0,-14);
        covers[i]=lv_img_create(tiles[i]);
        lv_obj_clear_flag(covers[i],LV_OBJ_FLAG_CLICKABLE);
        int w=lv_obj_get_style_width(tiles[i],0)-8;
        int h=lv_obj_get_style_height(tiles[i],0)-42;
        int scale_x=w*256/ART_W, scale_y=h*256/ART_H;
        int scale=scale_x<scale_y?scale_x:scale_y;
        lv_img_set_zoom(covers[i],scale<1?1:scale);
        lv_obj_align(covers[i],LV_ALIGN_CENTER,0,-15);
        stars[i]=theme_menu_bind(p,star_ids[i],shelf_action,5+i);
        lv_obj_add_flag(tiles[i],LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(stars[i],LV_OBJ_FLAG_HIDDEN);
    }
    theme_menu_bind(p,"prev",shelf_action,3);
    theme_menu_bind(p,"next",shelf_action,4);
    counter=theme_menu_item(p,"pageValue");
    lv_obj_set_style_text_align(counter,LV_TEXT_ALIGN_CENTER,0);
}

// Bookmarks store chapter and byte anchor, independent of pagination.
static lv_obj_t *tools_panel,*query,*keyboard,*ime,*results,*heading,*entries[5],*remove_btn[5],*more,*again;
static int mode,mark_first;
static char mark_file[96],term[128];
static book_batch_t *hits;
static bool finding;
static bool library_visible(void)
{
    return tools_panel && !lv_obj_has_flag(tools_panel,LV_OBJ_FLAG_HIDDEN);
}
static void library_status(void)
{
    if(finding) lv_label_set_text_fmt(heading,"搜索 %d/%d  返回取消",
                                      atomic_load(&find_chapter),s_chapter_count);
}
static void tools_event(lv_event_t *e);
static void library_close(void)
{
    if(finding) books_next_gen();
    finding=false;
    if(tools_panel) lv_obj_add_flag(tools_panel,LV_OBJ_FLAG_HIDDEN);
}
// LVGL 8 keeps an unfinished syllable in a fixed-size input_char array.
// Long Latin queries should remain ordinary textarea text.
static void ime_guard(lv_event_t *e)
{
    (void)e;
    lv_ime_pinyin_t *p=(lv_ime_pinyin_t*)ime;
    if(p->ta_count>=sizeof(p->input_char)-2 || strlen(p->input_char)>=sizeof(p->input_char)-2) {
        memset(p->input_char,0,sizeof(p->input_char));
        p->ta_count=0;
        lv_obj_add_flag(p->cand_panel,LV_OBJ_FLAG_HIDDEN);
    }
}
static void tools_make(void)
{
    tools_panel=lv_obj_create(s_reader_view);
    lv_obj_remove_style_all(tools_panel);
    lv_obj_set_size(tools_panel,460,460);
    lv_obj_set_style_bg_color(tools_panel,C_BG,0);
    lv_obj_set_style_bg_opa(tools_panel,LV_OPA_COVER,0);
    lv_obj_clear_flag(tools_panel,LV_OBJ_FLAG_SCROLLABLE);
    heading=books_label(tools_panel,"",&cjk_font_24,12,14,340,36,C_TEXT);
    books_button(tools_panel,"返回",356,6,94,44,tools_event,(void*)1);
    query=lv_textarea_create(tools_panel);
    lv_obj_set_style_text_font(query,&cjk_font_24,0);
    lv_textarea_set_one_line(query,true);
    lv_textarea_set_max_length(query,30);
    lv_textarea_set_text(query,"");
    lv_obj_set_pos(query,12,68);
    lv_obj_set_size(query,436,54);
    lv_textarea_set_placeholder_text(query,"输入关键词，拼音选字");
    ime=lv_ime_pinyin_create(tools_panel);
    keyboard=lv_keyboard_create(tools_panel);
    lv_obj_set_style_text_font(keyboard,&lv_font_montserrat_16,LV_PART_ITEMS);
    lv_obj_set_size(keyboard,460,222);
    lv_obj_align(keyboard,LV_ALIGN_BOTTOM_MID,0,0);
    lv_obj_add_event_cb(keyboard,ime_guard,LV_EVENT_VALUE_CHANGED,NULL);
    lv_ime_pinyin_set_keyboard(ime,keyboard);
    lv_keyboard_set_textarea(keyboard,query);
    lv_obj_t *cand=lv_ime_pinyin_get_cand_panel(ime);
    lv_obj_set_parent(cand,tools_panel);
    lv_obj_set_style_text_font(cand,&cjk_font_24,LV_PART_ITEMS);
    lv_obj_set_size(cand,460,52);
    lv_obj_align(cand,LV_ALIGN_TOP_LEFT,0,182);
    lv_obj_add_event_cb(keyboard,tools_event,LV_EVENT_READY,(void*)2);
    books_button(tools_panel,"搜索",12,128,436,46,tools_event,(void*)2);
    results=lv_obj_create(tools_panel);
    lv_obj_remove_style_all(results);
    lv_obj_set_size(results,460,406);
    lv_obj_set_pos(results,0,54);
    lv_obj_set_style_bg_color(results,C_BG,0);
    lv_obj_set_style_bg_opa(results,LV_OPA_COVER,0);
    lv_obj_clear_flag(results,LV_OBJ_FLAG_SCROLLABLE);
    for(int i=0;i<5;i++) {
        entries[i]=books_button(results,"",10,4+68*i,440,62,tools_event,(void*)(intptr_t)(10+i));
        lv_obj_t *l=lv_obj_get_child(entries[i],0);
        lv_label_set_long_mode(l,LV_LABEL_LONG_DOT);
        lv_obj_set_height(l,54);
        remove_btn[i]=books_button(results,"删除",360,4+68*i,90,62,tools_event,(void*)(intptr_t)(20+i));
    }
    again=books_button(results,"",10,350,210,46,tools_event,(void*)3);
    more=books_button(results,"",238,350,212,46,tools_event,(void*)4);
    marks=books_alloc(sizeof(*marks));
    hits=books_alloc(sizeof(*hits));
}
static void list_results(void)
{
    lv_obj_clear_flag(results,LV_OBJ_FLAG_HIDDEN);
    for(int i=0;i<5;i++) {
        bool valid=mode?(!finding && i<hits->count):mark_first+i<marks->count;
        lv_obj_add_flag(remove_btn[i],LV_OBJ_FLAG_HIDDEN);
        if(!valid) {lv_obj_add_flag(entries[i],LV_OBJ_FLAG_HIDDEN);continue;}
        lv_obj_clear_flag(entries[i],LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_width(entries[i],mode?440:340);
        lv_obj_t *l=lv_obj_get_child(entries[i],0);
        lv_obj_set_width(l,mode?420:320);
        if(mode) lv_label_set_text_fmt(l,"第%d章  %s",hits->hits[i].chapter+1,hits->hits[i].line);
        else {
            lv_obj_clear_flag(remove_btn[i],LV_OBJ_FLAG_HIDDEN);
            book_progress_entry_t *m=&marks->entries[mark_first+i];
            const char *snippet=strchr(m->path,' ');
            lv_label_set_text_fmt(l,"第%d章  %s",m->chapter+1,snippet?snippet+1:"");
        }
    }
    books_set_label(lv_obj_get_child(again,0),mode?"重新搜索":"添加本页");
    books_set_label(lv_obj_get_child(more,0),mode?"更多结果":"下页 / 循环");
    if(mode && (finding || hits->chapter>=s_chapter_count)) lv_obj_add_state(more,LV_STATE_DISABLED);
    else lv_obj_clear_state(more,LV_STATE_DISABLED);
    if(!mode) lv_label_set_text_fmt(heading,"书签  %d / %d   共%d条",mark_first/5+1,
                                   marks->count?(marks->count+4)/5:1,marks->count);
    else if(finding) books_set_label(heading,"正在搜索，返回可取消");
    else lv_label_set_text_fmt(heading,"%s · %s",hits->count?"点击定位":"没有更多匹配",
         hits->skipped?"部分章节跳过":hits->chapter>=s_chapter_count?"已搜完":"可继续");
}
static void library_tools(lv_event_t *e)
{
    if(s_busy || s_paginating || !s_page_count) return;
    if(!tools_panel) tools_make();
    if(!hits || !marks) return;
    mode=(intptr_t)lv_event_get_user_data(e);
    books_menu_set(false);
    lv_obj_clear_flag(tools_panel,LV_OBJ_FLAG_HIDDEN);
    if(mode) {
        lv_obj_add_flag(results,LV_OBJ_FLAG_HIDDEN);
        books_set_label(heading,mode==1?"搜索章节名":"搜索正文");
    } else {
        uint64_t hash=14695981039346656037ULL;
        for(const unsigned char *p=(void*)s_current_path;*p;p++) hash=(hash^*p)*1099511628211ULL;
        snprintf(mark_file,sizeof(mark_file),"/sdcard/config/bm_%08x%08x.txt",(unsigned)(hash>>32),(unsigned)hash);
        mark_first=0;
        book_progress_clear(marks);
        book_progress_load(mark_file,marks);
        list_results();
    }
}
static void tools_event(lv_event_t *e)
{
    int k=(intptr_t)lv_event_get_user_data(e);
    if(k==1) {library_close();return;}
    if(k==3 && mode) {
        if(finding) books_next_gen();
        finding=false;
        lv_obj_add_flag(results,LV_OBJ_FLAG_HIDDEN);
        books_set_label(heading,mode==1?"搜索章节名":"搜索正文");
        return;
    }
    if(finding) return;
    if(mode && (k==2 || k==4)) {
        if(k==2) {
            snprintf(term,sizeof(term),"%s",lv_textarea_get_text(query));
            if(!term[0]) {books_set_label(heading,"请先输入关键词");return;}
            memset(hits,0,sizeof(*hits));
        }
        find_offset=hits->offset;
        atomic_store(&find_chapter,hits->chapter+1);
        finding=books_send_cmd(mode==1?CMD_TITLE:CMD_TEXT,term,hits->chapter);
        list_results();
        if(!finding) books_set_label(heading,"队列忙，请重试");
    } else if(!mode && k==4) {
        mark_first+=5;
        if(mark_first>=marks->count) mark_first=0;
        list_results();
    } else if(!mode && (k==3 || k>=20)) {
        char key[BOOK_PATH_MAX];
        uint32_t pos=s_page_offsets[s_page_idx];
        if(k==3) {
            int n=snprintf(key,sizeof(key),"%d:%u ",s_chapter_idx,(unsigned)pos);
            book_excerpt(key+n,120,s_chapter_text+pos);
            if(book_progress_find(marks,key)) {books_set_label(heading,"本页已有书签");return;}
            mark_first=0;
        } else {
            int i=mark_first+k-20;
            if(i>=marks->count) return;
            snprintf(key,sizeof(key),"%s",marks->entries[i].path);
        }
        bool ok=toggle_entry(marks,mark_file,key,s_chapter_idx,pos);
        if(mark_first>=marks->count) mark_first=0;
        list_results();
        if(!ok) books_set_label(heading,"已满或写入失败");
    } else if(k>=10 && k<15) {
        int i=k-10;
        if(mode?i>=hits->count:mark_first+i>=marks->count) return;
        int ch=mode?hits->hits[i].chapter:marks->entries[mark_first+i].chapter;
        uint32_t pos=mode?hits->hits[i].offset:marks->entries[mark_first+i].anchor;
        if(ch>=s_chapter_count) return;
        library_close();
        books_start_chapter(ch,0);
        s_anchor=pos;
        s_anchor_valid=true;
    }
}
static void library_result(books_result_t *r)
{
    if(r->type==CMD_ART) {
        int i=r->chapter_index;
        if(r->text && i>=0 && i<3) {
            images[i]=(lv_img_dsc_t){.header.cf=LV_IMG_CF_TRUE_COLOR,.header.w=ART_W,.header.h=ART_H,
                .data_size=ART_W*ART_H*sizeof(lv_color_t),.data=(uint8_t*)r->text};
            r->text=NULL;
            lv_img_set_src(covers[i],&images[i]);
            lv_obj_clear_flag(covers[i],LV_OBJ_FLAG_HIDDEN);
        }
        next_art();
    } else if(finding) {
        finding=false;
        if(r->text) *hits=*(book_batch_t*)r->text;
        list_results();
        if(!r->text) books_set_label(heading,"搜索失败，请重试");
    }
}
