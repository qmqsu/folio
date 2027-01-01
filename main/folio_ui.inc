// Folio native UI: 684 x 1216 portrait, restrained ink, generous touch areas.
// Included by app_main.c so rendering and hit geometry share the same state.
#define INK 0x00
#define MUTED 0x40
#define RULE 0xA0
#define PAPER 0xF0
#define UI_RADIUS 12
#define UI_BORDER 0x60
#define GUTTER 48
#define LIST_TOP 240
#define LIST_ROW 108
static unsigned library_page_size(void) { return s_settings.library_list ? 7 : 6; }
static size_t library_pages(void) {
    return s_shelf_count ? 1+(s_shelf_count-1)/library_page_size() : 1;
}

static int width(void) { return epd_rotated_display_width(); }
static int height(void) { return epd_rotated_display_height(); }
static enum EpdRotation reading_rotation(void) {
    static const enum EpdRotation rotations[FOLIO_READ_ORIENTATION_COUNT] = {
        EPD_ROT_INVERTED_PORTRAIT, EPD_ROT_PORTRAIT, EPD_ROT_LANDSCAPE, EPD_ROT_INVERTED_LANDSCAPE
    };
    return rotations[s_settings.read_orientation];
}

// USB taps and the touch controller use upright, glass-relative coordinates.
static void screen_to_view(int* x,int* y) {
    int px=*x,py=*y;
    switch(epd_get_rotation()) {
        case EPD_ROT_PORTRAIT: *x=epd_height()-1-px; *y=epd_width()-1-py; break;
        case EPD_ROT_LANDSCAPE: *x=py; *y=epd_height()-1-px; break;
        case EPD_ROT_INVERTED_LANDSCAPE: *x=epd_width()-1-py; *y=px; break;
        default: break;
    }
}
static size_t list_rows(void) { return 7; }
static uint8_t* fb(void) { return s_hw.framebuffer; }
static bool draw_inline_image(const char* book, const char* key, uint8_t* frame, int x, int y, int size) {
    char path[FOLIO_BOOK_PATH_CAP];
    return folio_weread_image_file(book, key, path, sizeof(path)) &&
           folio_cover_draw_image_fit(path, frame, (EpdRect){x, y, size, size});
}
static folio_reader_options_t reader_options(void) {
    bool landscape=s_settings.read_orientation>=FOLIO_READ_LEFT;
    return (folio_reader_options_t){.viewport_width=landscape?epd_width():epd_height(),
        .viewport_height=landscape?epd_height():epd_width(),.margin=s_settings.margin, .line_gap=s_settings.line_gap,
        .paragraph_gap=s_settings.paragraph_gap, .justify=s_settings.justify != 0,
        .disable_indent=!FOLIO_FIRST_LINE_INDENT(&s_settings),
        .image_info=folio_cover_image_info, .draw_inline=draw_inline_image,
        .hide_footer=s_settings.footer_hidden!=0, .underline=s_settings.underline, .underline_shade=s_settings.underline_shade};
}
static bool hit(EpdRect r, int x, int y) {
    return x >= r.x && x < r.x+r.width && y >= r.y && y < r.y+r.height;
}
static EpdRect back_rect(void) { return (EpdRect){32, 8, 96, 96}; }
static EpdRect library_tool(unsigned i) { return (EpdRect){348+(int)i*96,112,96,96}; }
static EpdRect done_rect(void) { return (EpdRect){48, 1096, 588, 96}; }
static EpdRect tool_rect(unsigned i) {
    if(width()>height())return (EpdRect){56+(int)i*186,358,176,116};
    return (EpdRect){56+(int)(i%3)*196,640+(int)(i/3)*144,180,128};
}
static EpdRect tool_text_column(unsigned i) {
    EpdRect column=tool_rect(i);
    return (EpdRect){column.x,944,column.width,96};
}
static EpdRect tool_bottom(unsigned i) {
    if(width()>height())return (EpdRect){56+(int)i*372,503,356,110};
    if(i==2)return (EpdRect){56,1064,572,112};
    if(folio_reader_wr_native(s_reader))return tool_text_column(i);
    return (EpdRect){56+(int)i*294,944,278,96};
}
static EpdRect mark_menu_rect(void) {
    if(width()<height())return tool_text_column(2);
    EpdRect r=tool_bottom(2);
    return (EpdRect){r.x,r.y,r.width/2-8,r.height};
}
static EpdRect resume_rect(void) {
    EpdRect r = tool_bottom(2);
    if (width()>height() && folio_reader_wr_native(s_reader)) {
        int inset = mark_menu_rect().width + 16;
        r.x += inset;
        r.width -= inset;
    }
    return r;
}
// Settings rows use their center Y for both drawing and touch targets.
enum {
    TYPE_FIRST_Y = 548, TYPE_INDENT_Y = 1120,
    POWER_FIRST_Y = 388, POWER_RESUME_Y = 612, POWER_SHUTDOWN_Y = 764, POWER_DELAY_Y = 932,
    TURN_AREA_Y = 436, TURN_NEXT_Y = 555, TURN_SHAKE_Y = 752, TURN_STYLE_Y = 1000,
    DISPLAY_FOOTER_Y = 381, DISPLAY_MODE_Y = 493, DISPLAY_SCOPE_Y = 605,
    DISPLAY_LINE_Y = 786, DISPLAY_SHADE_Y = 947, DISPLAY_DIRECTION_Y = 1108,
    TOGGLE_LEFT = 344, TOGGLE_WIDTH = 292
};

static EpdRect ui_step_rect(int cy, int direction) {
    return (EpdRect){direction < 0 ? 332 : 540, cy - 48, 96, 96};
}
static int setting_center(int row) {
    return (s_settings_tab == 1 ? POWER_FIRST_Y : TYPE_FIRST_Y) + 112 * row;
}
static EpdRect setting_step(int row, int direction) {
    return ui_step_rect(setting_center(row), direction);
}
static EpdRect ui_segment_rect(EpdRect group, int count, int index) {
    int left = group.x + index * group.width / count;
    int right = group.x + (index + 1) * group.width / count;
    return (EpdRect){left, group.y, right - left, group.height};
}
static EpdRect ui_segment_target(int x, int cy, int w, int count, int index) {
    return ui_segment_rect((EpdRect){x, cy - 48, w, 96}, count, index);
}
static int ui_segment_hit(int x, int cy, int w, int count, int px, int py) {
    for (int i = 0; i < count; ++i)
        if (hit(ui_segment_target(x, cy, w, count, i), px, py)) return i;
    return -1;
}
static EpdRect toggle_rect(int cy, bool on) {
    return ui_segment_target(TOGGLE_LEFT, cy, TOGGLE_WIDTH, 2, on);
}
// Only on/off labels flip a switch. Each segment requests a specific value.
static int toggle_hit(int cy, int x, int y, bool on) {
    if (hit((EpdRect){48, cy - 48, 292, 96}, x, y)) return !on;
    return ui_segment_hit(TOGGLE_LEFT, cy, TOGGLE_WIDTH, 2, x, y);
}
static const uint16_t auto_shutdown_minutes[] = {30,180,360};
#define AUTO_SHUTDOWN_CHOICES (sizeof(auto_shutdown_minutes)/sizeof(auto_shutdown_minutes[0]))
static EpdRect auto_shutdown_choice(unsigned i) {
    return ui_segment_target(48, POWER_DELAY_Y, 588, AUTO_SHUTDOWN_CHOICES, i);
}
static EpdRect jump_step(unsigned i) { return (EpdRect){48+(int)i*150, 600, 138, 104}; }
static int footer_hit(int x, int y) {
    if (hit((EpdRect){32,1080,160,112},x,y)) return 0;
    if (hit((EpdRect){208,1080,268,112},x,y)) return 1;
    if (hit((EpdRect){492,1080,160,112},x,y)) return 2;
    return -1;
}
static EpdRect list_row_rect(unsigned row) {
    return (EpdRect){GUTTER, LIST_TOP + (int)row * LIST_ROW, 588, 96};
}
static int list_hit(int x, int y) {
    if (y < LIST_TOP) return -1;
    unsigned row = (unsigned)(y - LIST_TOP) / LIST_ROW;
    return row < list_rows() && hit(list_row_rect(row), x, y) ? (int)row : -1;
}
static EpdRect library_item(unsigned row) {
    if (s_settings.library_list) return (EpdRect){48,232+(int)row*110,588,96};
    return (EpdRect){48+(int)(row%3)*208,248+(int)(row/3)*376,172,340};
}
static int library_hit(int x,int y) {
    for (unsigned i=0;i<library_page_size();++i) if(hit(library_item(i),x,y)) return (int)i;
    return -1;
}
static void rule_at(int x,int y,int length,uint8_t color) {
    folio_gfx_fill_rect(fb(), (EpdRect){x,y,length,1}, color);
}
static void panel_state(EpdRect r, bool selected, bool enabled) {
    uint8_t ink = enabled ? (selected ? INK : UI_BORDER) : RULE;
    folio_gfx_round_rect(fb(), r, UI_RADIUS, ink, enabled && selected ? 3 : 2);
}
static void panel(EpdRect r) { panel_state(r, false, true); }
static void selected_panel(EpdRect r,bool selected) {
    panel_state(r, selected, true);
}
static int text_width(int size,const char* value) {
    (void)folio_font_set_size(s_font,size);
    int sum=0; const char* cursor=value;
    while(cursor && *cursor) { uint32_t cp=folio_utf8_next(&cursor); if(cp=='\n') break; sum+=folio_font_advance(s_font,cp,0); }
    return sum;
}
// Reserve the ellipsis only if a visible line actually overflows.
static bool line_overflows(const char* text, int available) {
    while (*text && *text != '\n') {
        available -= folio_font_advance(s_font, folio_utf8_next(&text), 0);
        if (available < 0) return true;
    }
    return false;
}
static void label(int x,int baseline,int right,int size,uint8_t color,const char* value) {
    if (!s_font || !value || right<=x) return;
    (void)folio_font_set_size(s_font,size);
    const char* cursor=value;
    bool truncate = line_overflows(value, right - x);
    int dots = truncate ? 3 * folio_font_advance(s_font, '.', 0) : 0;
    if (dots > right - x) return;
    while(*cursor) {
        uint32_t cp=folio_utf8_next(&cursor); if(cp=='\n') break;
        int advance=folio_font_advance(s_font,cp,0);
        if(x+advance+(truncate?dots:0)>right) {
            if(truncate) for(int i=0;i<3;++i) { (void)folio_font_draw_glyph_color(s_font,fb(),x,baseline,'.',color,PAPER); x+=folio_font_advance(s_font,'.',0); }
            break;
        }
        (void)folio_font_draw_glyph_color(s_font,fb(),x,baseline,cp,color,PAPER); x+=advance;
    }
}
static void centered(int center,int baseline,int max_width,int size,uint8_t color,const char* value) {
    int used=text_width(size,value); if(used>max_width) used=max_width;
    label(center-used/2,baseline,center+max_width/2,size,color,value);
}
static void right_label(int right,int baseline,int size,uint8_t color,const char* value) {
    label(right-text_width(size,value),baseline,right,size,color,value);
}
typedef struct {
    uint32_t codepoints[128];
    size_t count;
    int advance,left,top,right,bottom;
    bool ink;
} ui_text_run_t;
static void measure_ui_text(int size,const char* value,int max_width,ui_text_run_t* run) {
    memset(run,0,sizeof(*run));
    if(!s_font || !value || max_width<=0)return;
    (void)folio_font_set_size(s_font,size);
    const char* cursor=value;
    while(*cursor && run->count<125 && run->advance<=max_width) {
        uint32_t cp=folio_utf8_next(&cursor); if(cp=='\n')break;
        run->codepoints[run->count++]=cp;
        run->advance+=folio_font_advance(s_font,cp,0);
    }
    bool truncated=run->advance>max_width || (run->count==125 && *cursor && *cursor!='\n');
    if(truncated) {
        int dots=3*folio_font_advance(s_font,'.',0);
        while(run->count && run->advance+dots>max_width)
            run->advance-=folio_font_advance(s_font,run->codepoints[--run->count],0);
        if(dots<=max_width) {
            for(unsigned i=0;i<3;++i)run->codepoints[run->count++]='.';
            run->advance+=dots;
        }
    }
    int pen=0;
    for(size_t i=0;i<run->count;++i) {
        int left,top,right,bottom;
        uint32_t cp=run->codepoints[i];
        if(folio_font_glyph_bounds(s_font,cp,&left,&top,&right,&bottom)) {
            left+=pen; right+=pen;
            if(!run->ink) {run->left=left;run->top=top;run->right=right;run->bottom=bottom;run->ink=true;}
            else {
                if(left<run->left)run->left=left;
                if(top<run->top)run->top=top;
                if(right>run->right)run->right=right;
                if(bottom>run->bottom)run->bottom=bottom;
            }
        }
        pen+=folio_font_advance(s_font,cp,0);
    }
}
static int baseline_for_center_y(int size,const char* value,int center_y) {
    ui_text_run_t run; measure_ui_text(size,value,32767,&run);
    return run.ink?center_y-run.top-(run.bottom-run.top)/2:center_y;
}
static void centered_on(EpdRect rect,int size,uint8_t color,uint8_t background,const char* value) {
    ui_text_run_t run; measure_ui_text(size,value,rect.width,&run);
    if(!run.ink || rect.height<=0)return;
    int x=rect.x+(rect.width-(run.right-run.left))/2-run.left;
    int baseline=rect.y+(rect.height-(run.bottom-run.top))/2-run.top;
    for(size_t i=0;i<run.count;++i) {
        uint32_t cp=run.codepoints[i];
        (void)folio_font_draw_glyph_color(s_font,fb(),x,baseline,cp,color,background);
        x+=folio_font_advance(s_font,cp,0);
    }
}
static void centered_in(EpdRect rect,int size,uint8_t color,const char* value) {
    centered_on(rect,size,color,PAPER,value);
}
static void ascii_centered_in(EpdRect rect,int scale,const char* value) {
    if(!value || !*value || scale<1)return;
    int ink_width=(int)(strlen(value)*6u-1u)*scale;
    folio_gfx_text(fb(),rect.x+(rect.width-ink_width)/2,rect.y+(rect.height-7*scale)/2,scale,value,INK);
}
static bool ui_ascii_word(uint32_t cp) {
    return (cp>='a' && cp<='z') || (cp>='A' && cp<='Z') || (cp>='0' && cp<='9') || cp=='-' || cp=='_';
}
static bool ui_closing(uint32_t cp) {
    return folio_is_closing_punctuation(cp) || cp=='.' || cp==',' || cp=='!' || cp=='?' || cp==';' || cp==':' || cp==')' || cp==']';
}
// Share explanatory-text wrapping across native pages. Keep short words and
// following punctuation together; oversized tokens retain scalar fallback.
static const char* ui_token(const char* start,int limit,int* width) {
    const char* first=start;uint32_t cp=folio_utf8_next(&first);
    int initial=folio_font_advance(s_font,cp,0);*width=initial;
    if(cp=='\n')return first;
    const char* end=first;unsigned letters=1;
    if(ui_ascii_word(cp))while(*end && ui_ascii_word((unsigned char)*end) && letters++<32){
        *width+=folio_font_advance(s_font,(unsigned char)*end,0);++end;
    }
    while(*end){
        const char* after=end;uint32_t next=folio_utf8_next(&after);if(!ui_closing(next))break;
        *width+=folio_font_advance(s_font,next,0);end=after;
    }
    if(*width>limit){*width=initial;return first;}
    return end;
}
static int paragraph(int x,int baseline,int right,int size,int leading,unsigned lines,uint8_t color,const char* value) {
    if(!s_font || !value || right<=x)return baseline;
    (void)folio_font_set_size(s_font,size);int left=x;unsigned row=0;const char* p=value;
    int dots = 0;
    while(*p && row<lines){
        // Reserve dots only on a last line that really omits visible content.
        if (row + 1 == lines && x == left) {
            p += strspn(p, " \t");
            const char* endline = strchr(p, '\n');
            if (line_overflows(p, right - left) ||
                (endline && endline[strspn(endline, " \r\n\t")])) {
                dots = 3 * folio_font_advance(s_font, '.', 0);
                if (dots > right - left) return baseline;
            }
        }
        if (dots && *p == '\n') break;
        if(*p=='\n'){++p;x=left;baseline+=leading;++row;continue;}
        if (!*p) break;
        if(x==left && (*p==' ' || *p=='\t')){++p;continue;}
        int width;const char* end=ui_token(p,right-left-dots,&width);
        if (dots && x + width + dots > right) break;
        if(width>right-left)break;
        if(x+width>right){x=left;baseline+=leading;if(++row==lines)break;continue;}
        while(p<end){uint32_t cp=folio_utf8_next(&p);
            (void)folio_font_draw_glyph_color(s_font,fb(),x,baseline,cp,color,PAPER);x+=folio_font_advance(s_font,cp,0);}
    }
    if (dots) label(x,baseline,right,size,color,"...");
    return baseline;
}
static void icon(EpdRect rect,folio_icon_t kind,uint8_t color) { folio_gfx_icon(fb(),rect,kind,color); }
static void search_field_icon(EpdRect field) {
    // Center in the 70 px leading column before the editable text.
    icon((EpdRect){field.x + 14, field.y + (field.height - 42) / 2, 42, 42}, FOLIO_ICON_SEARCH, MUTED);
}
static void empty_state(folio_icon_t kind, const char* title, const char* hint) {
    icon((EpdRect){302,404,80,80},kind,INK);
    centered_in((EpdRect){48,524,588,68},38,INK,title);
    centered_in((EpdRect){48,600,588,56},26,MUTED,hint);
}
static void icon_label(EpdRect rect,folio_icon_t kind,int icon_size,int size,uint8_t color,const char* title) {
    int gap=16,available=rect.width-icon_size-gap;
    int text=text_width(size,title); if(text>available)text=available;
    int left=rect.x+(rect.width-icon_size-gap-text)/2;
    icon((EpdRect){left,rect.y+(rect.height-icon_size)/2,icon_size,icon_size},kind,color);
    centered_in((EpdRect){left+icon_size+gap,rect.y,text,rect.height},size,color,title);
}
static void action_state(EpdRect rect,const char* title,bool primary,bool enabled) {
    panel_state(rect,primary,enabled);
    centered_in((EpdRect){rect.x+16,rect.y,rect.width-32,rect.height},32,enabled?INK:RULE,title);
}
static void action(EpdRect rect,const char* title,bool primary) { action_state(rect,title,primary,true); }
static void ui_tab_state(EpdRect r, const char* title, bool selected, bool enabled) {
    centered_in(r, 32, enabled ? (selected ? INK : MUTED) : RULE, title);
    if (selected) folio_gfx_fill_round_rect(fb(), (EpdRect){
        r.x + r.width/2 - 48, r.y + r.height - 8, 96, 5}, 2, enabled ? INK : RULE);
}
static void ui_tab(EpdRect r, const char* title, bool selected) {
    ui_tab_state(r, title, selected, true);
}
static void text_action(EpdRect rect,const char* title) {
    action(rect,title,false);
}
static void ui_clock(char* out,size_t cap);
static const char* ui_period(void) {
    struct tm t;
    if(!FOLIO_CLOCK_12H(&s_settings) || !folio_power_datetime(&t,s_settings.timezone_minutes))return "";
    // Local civil time: dawn [00,06), morning [06,12), afternoon [12,18), evening [18,24).
    if(t.tm_hour<6)return "凌晨";
    if(t.tm_hour<12)return "上午";
    if(t.tm_hour<18)return "下午";
    return "晚上";
}
static bool s_rail_clock_visible;
static uint32_t s_rail_clock_minute;
static void draw_rail_clock(void) {
    char power[48],old[32],clock[24]; folio_power_status(old,sizeof(old),s_settings.timezone_minutes);ui_clock(clock,sizeof(clock));
    const char* battery=strrchr(old,' ');const char* period=ui_period();
    snprintf(power,sizeof(power),"%s%s%s  %s",period,*period?" ":"",clock,battery?battery+1:"--%");
    right_label(636,62,24,MUTED,power);
    s_rail_clock_visible=true;
    s_rail_clock_minute=folio_power_unix_time()/60;
}
static void rail(const char* back) {
    if(back) { icon((EpdRect){64,40,32,32},FOLIO_ICON_BACK,INK); }
    else label(48,62,300,26,INK,"页间  /  FOLIO");
    draw_rail_clock();
}
static void page_header(const char* back,const char* title,const char* subtitle) {
    epd_hl_set_all_white(&s_hw.hl); rail(back);
    label(48,152,636,52,INK,title);
    if(subtitle) label(48,200,636,26,MUTED,subtitle);
}
static void draw_page_bar_state(size_t page,size_t pages,bool above_nav,bool jump,bool enabled) {
    // The root shelf has an extra navigation row. Keep each icon on its touch target.
    EpdRect bar=above_nav?(EpdRect){48,1016,588,72}:(EpdRect){48,1096,588,96};
    int center=bar.y+bar.height/2, inset=above_nav?48:64;
    panel_state(bar, false, enabled);
    icon((EpdRect){bar.x+inset-16,center-16,32,32},FOLIO_ICON_CHEVRON_LEFT,enabled && page?INK:RULE);
    icon((EpdRect){bar.x+bar.width-inset-16,center-16,32,32},FOLIO_ICON_CHEVRON_RIGHT,enabled && page+1<pages?INK:RULE);
    char value[40];
    snprintf(value,sizeof(value),"%u / %u%s",(unsigned)page+1,(unsigned)pages,jump?"   跳页":"");
    centered_in((EpdRect){208,bar.y,268,bar.height},26,enabled?MUTED:RULE,value);
}
static void draw_page_bar(size_t page,size_t pages,bool above_nav,bool jump) {
    draw_page_bar_state(page, pages, above_nav, jump, true);
}
static void pager(size_t page,size_t count,size_t per_page) {
    draw_page_bar(page,count?1+(count-1)/per_page:1,false,false);
}
static unsigned s_partial_updates;
static unsigned s_ripple_attempts, s_ripple_successes, s_ripple_cleanups;
static void present_frame_area(bool full, bool clear_panel, const EpdRect* area) {
    unsigned refresh_every=s_settings.refresh_every ? s_settings.refresh_every : 8;
    if(!full && s_partial_updates+1>=refresh_every)full=true;
    bool clean=full || s_first_present;
    epd_poweron(); int temperature=(int)epd_ambient_temperature(); enum EpdDrawError error;
    if(clear_panel) epd_clear();
    if(clear_panel || s_first_present) error=epd_hl_update_screen_from_white(&s_hw.hl,MODE_GC16,temperature);
    else if(full) error=epd_hl_update_screen_full(&s_hw.hl,MODE_GC16,temperature);
    else if(area) error=epd_hl_update_area(&s_hw.hl,MODE_GL16,temperature,*area);
    else error=epd_hl_update_screen(&s_hw.hl,MODE_GL16,temperature);
    epd_poweroff(); s_first_present=error!=EPD_DRAW_SUCCESS;
    s_partial_updates=clean || s_first_present ? 0 : s_partial_updates+1;
    if(error!=EPD_DRAW_SUCCESS) ESP_LOGW(TAG,"display update: 0x%x",error);
    s_last_activity=esp_timer_get_time();
}
static void present_frame(bool full, bool clear_panel) { present_frame_area(full,clear_panel,NULL); }
static void present(bool full) { present_frame(full, false); }
static void present_reader_turn(bool next) {
    unsigned refresh_every=s_settings.refresh_every ? s_settings.refresh_every : 8;
    bool cleanup=s_first_present || s_partial_updates+1>=refresh_every;
    const folio_turn_style_t style=s_settings.page_animation;
    if(style==FOLIO_TURN_RIPPLE && cleanup)s_ripple_cleanups++;
    if(style!=FOLIO_TURN_NORMAL && !cleanup) {
        if(style==FOLIO_TURN_RIPPLE)s_ripple_attempts++;
        bool animated=folio_page_turn_animate(&s_hw.hl,s_hw.hl.waveform,
            (int)epd_ambient_temperature(),style,next);
        if(animated) {
            if(style==FOLIO_TURN_RIPPLE)s_ripple_successes++;
            s_partial_updates++;
            s_first_present=false;
            s_last_activity=esp_timer_get_time();
            return;
        }
        // A failed scan can leave the panel between two known gray states.
        if(folio_page_turn_last_result()>0){present_frame(true,true);return;}
    }
    present(false);
}
static void present_region(EpdRect area) {
    if (s_first_present) { present(true); return; }
    epd_poweron();
    enum EpdDrawError error=epd_hl_update_area(&s_hw.hl,MODE_GL16,(int)epd_ambient_temperature(),area);
    epd_poweroff();
    if(error!=EPD_DRAW_SUCCESS){s_first_present=true;ESP_LOGW(TAG,"region update: 0x%x",error);}
    s_last_activity=esp_timer_get_time();
    if(s_font)(void)folio_font_set_size(s_font,s_settings.font_size);
}
static void show_error(const char* message,view_t return_view) {
    snprintf(s_error,sizeof(s_error),"%s",message && *message ? message : "操作未完成，请重试");
    s_error_return=return_view==VIEW_ERROR ? s_error_return : return_view; show_view(VIEW_ERROR,true);
}
static void show_busy_hint(const char* message,const char* hint) {
    if(folio_power_shutdown_pending())return;
    activity_track(false,false);
    enum EpdRotation previous=epd_get_rotation();
    epd_set_rotation(EPD_ROT_INVERTED_PORTRAIT);
    page_header(NULL,"请稍候",NULL);
    panel((EpdRect){48,280,588,460});
    icon((EpdRect){310,394,64,64},FOLIO_ICON_HOURGLASS,INK);
    centered(342,540,540,36,INK,message);
    centered(342,602,540,26,MUTED,hint?hint:"正在处理，请稍候"); present(false);
    epd_set_rotation(previous);
}
static void show_busy(const char* message) { show_busy_hint(message,NULL); }
static void draw_missing_font(void) {
    epd_hl_set_all_white(&s_hw.hl);
    folio_gfx_text(fb(),48,52,3,"FOLIO",INK); rule_at(48,104,588,RULE);
    panel((EpdRect){48,220,588,504});
    icon((EpdRect){294,286,96,96},FOLIO_ICON_TYPE,INK);
    folio_gfx_text(fb(),72,488,3,"FONT UNAVAILABLE",INK);
    folio_gfx_text(fb(),72,582,2,"SAVED FONT CHOICE IS KEPT",INK);
    folio_gfx_text(fb(),72,640,2,s_card_ready?"RETRY OR ADD A TTF TO /FONTS":"RESTART OR INSERT A FONT CARD",INK);
    if(s_card_ready){panel((EpdRect){48,984,588,96});ascii_centered_in((EpdRect){48,984,588,96},2,"WI-FI TRANSFER");}
    else if(card_needs_format()){panel((EpdRect){48,984,588,96});ascii_centered_in((EpdRect){48,984,588,96},2,"FORMAT SD CARD");}
    selected_panel(done_rect(),true); ascii_centered_in(done_rect(),3,"TRY AGAIN");
}
// Set after a full card scan; cleared by any screen that can add, remove or
// rewrite books. Root navigation otherwise reuses the shelf already in RAM.
static bool s_library_fresh;
static void refresh_library(void);
static void refresh_library_if_stale(view_t target) {
    if (!s_library_fresh || !s_card_ready) { refresh_library(); return; }
    if (target != VIEW_LIBRARY || !catalog_selection_changed()) return;
    catalog_select();
    size_t pages = library_pages();
    if (s_shelf_page >= pages) s_shelf_page = pages - 1;
}
static void scan_library(bool migrate) {
    folio_cover_begin_shelf();
    s_library_fresh=false;
    if(!s_card_ready){s_book_count=s_shelf_count=0;return;}
    /* Migration re-exports every pending .wrb on this (the main) task and takes
     * the storage lock for the whole book. Never do that while the WeRead worker
     * is downloading or exporting: it would fight for the lock and stack another
     * streaming export on a 16 KiB task. The next refresh after the worker stops
     * picks the pending file up. */
    if(migrate && !s_reader && !folio_weread_busy())folio_weread_cache_migrate();
    s_library_incomplete=false;
    for(;;){
        if(s_library_capacity)s_book_count=folio_library_scan(s_books,s_library_capacity);
        if(s_book_count<s_library_capacity)break;
        size_t capacity=s_library_capacity?s_library_capacity*2:FOLIO_LIBRARY_INITIAL_CAPACITY;
        if(capacity<=s_library_capacity || capacity>SIZE_MAX/sizeof(*s_books)){s_library_incomplete=true;break;}
        folio_book_t* books=heap_caps_calloc(capacity,sizeof(*books),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        size_t* indexes=heap_caps_calloc(capacity,sizeof(*indexes),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!books || !indexes){free(books);free(indexes);s_library_incomplete=true;break;}
        free(s_books);free(s_shelf_indexes);
        s_books=books;s_shelf_indexes=indexes;s_library_capacity=capacity;
    }
    for(size_t i=0;i<s_book_count;++i){char old[256];
        if(folio_wr_identity(s_books[i].path,old,sizeof(old)) && strcmp(old,s_books[i].path)){
            (void)folio_catalog_relocate(s_catalog,old,s_books[i].path);
            folio_activity_relocate(s_activity,old,s_books[i].path);
        }}
    if(s_activity)(void)folio_activity_save(s_activity);
    if(s_catalog) {
        (void)folio_catalog_sync(s_catalog,s_books,s_book_count,folio_power_unix_time(),false);
        (void)catalog_save();
    }
    catalog_select();
    size_t pages=library_pages();
    if(s_shelf_page>=pages)s_shelf_page=pages-1;
    s_library_fresh=migrate;
}
static void refresh_library(void) { scan_library(true); }
static const char* book_format(const char* path) {
    const char* ext = strrchr(path, '.');
    if (ext && !strcasecmp(ext, ".pdf")) return "PDF";
    if (ext && !strcasecmp(ext, ".mobi")) return "MOBI";
    if (ext && !strcasecmp(ext, ".epub")) return "EPUB";
    if (ext && !strcasecmp(ext, ".wrb")) return "微信读书";
    return "TXT";
}
static void book_size(char* out,size_t cap,uint64_t bytes) {
    const unsigned mb=1024*1024;
    if(bytes<mb){
        unsigned kb=(unsigned)(bytes/1024);
        snprintf(out,cap,"%u KB",bytes && !kb?1:kb);
        return;
    }
    uint64_t tenths=(bytes/mb)*10+((bytes%mb)*10+mb/2)/mb;
    snprintf(out,cap,"%llu.%u MB",(unsigned long long)(tenths/10),(unsigned)(tenths%10));
}
// Balance short titles across two lines without splitting a UTF-8 sequence.
static void book_title(EpdRect rect, int size, const char* title, bool align_center) {
    int total = text_width(size, title);
    int used = 0;
    const char* split = title;
    char first[128];
    while (*split && *split != '\n') {
        int width;
        const char* next = ui_token(split, rect.width, &width);
        if (used + width > rect.width || (size_t)(next-title) >= sizeof(first)) break;
        used += width;
        split = next;
        if (total > rect.width && used * 2 >= total) break;
    }
    size_t bytes = (size_t)(split - title);
    memcpy(first, title, bytes);
    first[bytes] = 0;
    while (*split == ' ' || *split == '\n') ++split;
    int leading = size + 10;
    int center = rect.y + rect.height/2 - (*split ? leading/2 : 0);
    for (int line = 0; line < (*split ? 2 : 1); ++line) {
        const char* value = line ? split : first;
        if (align_center)
            centered_in((EpdRect){rect.x, center - leading/2, rect.width, leading}, size, INK, value);
        else
            label(rect.x, baseline_for_center_y(size, value, center), rect.x+rect.width, size, INK, value);
        center += leading;
    }
}

static void cover_placeholder(EpdRect r,const char* title,const char* format,bool missing_label) {
    folio_gfx_fill_rect(fb(), r, PAPER);
    folio_gfx_outline(fb(),r,RULE);
    int spine = r.width >= 100 ? 8 : 4;
    folio_gfx_fill_rect(fb(), (EpdRect){r.x,r.y,spine,r.height}, MUTED);
    int center = r.x + (r.width + spine)/2;
    if(r.width>=100) {
        int body = r.width - spine - 16;
        centered_in((EpdRect){center-56,r.y+14,112,32},20,MUTED,format);
        rule_at(center-22,r.y+54,44,RULE);
        book_title((EpdRect){center-body/2,r.y+60,body,r.height-120},30,title,true);
        if(missing_label)centered_in((EpdRect){center-60,r.y+r.height-54,120,40},20,MUTED,"暂无封面");
        else icon((EpdRect){center-14,r.y+r.height-48,28,28},FOLIO_ICON_BOOK,MUTED);
    } else icon((EpdRect){center-14,r.y+(r.height-28)/2,28,28},FOLIO_ICON_BOOK,MUTED);
}
// White segmented controls. The inset stroke denotes an active value, not an action.
enum { UI_SEGMENT_TEXT, UI_SEGMENT_LINE, UI_SEGMENT_SHADE, UI_SEGMENT_DISABLED };

static void setting_label(int x, int cy, int right, int size, uint8_t color, const char* text) {
    label(x, baseline_for_center_y(size, text, cy), right, size, color, text);
}
static void setting_detail(int right, int cy, int size, const char* text) {
    right_label(right, baseline_for_center_y(size, text, cy), size, MUTED, text);
}
static void setting_divider(int x, int y, int height) {
    folio_gfx_fill_rect(fb(), (EpdRect){x, y, 1, height}, RULE);
}
static EpdRect ui_segment_cell(EpdRect group, int count, int index, int selected, bool enabled) {
    EpdRect cell = ui_segment_rect(group, count, index);
    if (index == 0) panel_state(group, false, enabled);
    else setting_divider(cell.x, group.y + group.height / 4, group.height / 2);
    if (index == selected) {
        int left = index == 0 ? 6 : 5;
        int right = index == count - 1 ? 6 : 5;
        EpdRect marker = {cell.x + left, cell.y + 6, cell.width - left - right, cell.height - 12};
        folio_gfx_round_rect(fb(), marker, 6, enabled ? INK : MUTED, 3);
    }
    return cell;
}
static void ui_segments(int x, int cy, int w, int count, const char* const labels[],
                        int selected, int size, int mode) {
    EpdRect group = {x, cy - 42, w, 84};
    bool enabled = mode != UI_SEGMENT_DISABLED;
    for (int i = 0; i < count; ++i) {
        EpdRect cell = ui_segment_cell(group, count, i, selected, enabled);
        uint8_t ink = !enabled ? RULE : i == selected ? INK : MUTED;
        if (mode == UI_SEGMENT_SHADE || (mode == UI_SEGMENT_LINE && i > 0)) {
            // Same gray levels and dash spacing as the reader's underline.
            static const uint8_t shades[] = {0xb0, 0x80, 0x40};
            uint8_t color = mode == UI_SEGMENT_LINE ? ink : shades[i];
            int start = cell.x + (cell.width - text_width(size, labels[i]) - 60) / 2;
            if (mode == UI_SEGMENT_LINE && i == 2) {
                for (int j = 0; j < 4; ++j)
                    folio_gfx_fill_rect(fb(), (EpdRect){start + 12 * j, cy - 1, 7, 3}, color);
            } else {
                folio_gfx_fill_rect(fb(), (EpdRect){start, cy - 1, 46, 3}, color);
            }
            setting_label(start + 60, cy, cell.x + cell.width - 10, size, ink, labels[i]);
        } else {
            centered_in((EpdRect){cell.x + 9, cell.y, cell.width - 18, cell.height}, size, ink, labels[i]);
        }
    }
}
static void ui_toggle(int cy, const char* name, int selected, const char* left, const char* right) {
    const char* labels[] = {left, right};
    setting_label(48, cy, 332, 30, INK, name);
    ui_segments(TOGGLE_LEFT, cy, TOGGLE_WIDTH, 2, labels, selected, 28, UI_SEGMENT_TEXT);
}
static void ui_stepper(int cy, const char* name, const char* value, bool less, bool more) {
    setting_label(48, cy, 314, 32, INK, name);
    if (!value) {
        setting_detail(636, cy, 26, "当前字体固定");
        return;
    }
    panel((EpdRect){336, cy - 44, 300, 88});
    setting_divider(424, cy - 24, 48);
    setting_divider(548, cy - 24, 48);
    int size = 34;
    while (size > 22 && text_width(size, value) > 110) size -= 2;
    centered_in((EpdRect){429, cy - 44, 114, 88}, size, INK, value);
    icon((EpdRect){362, cy - 18, 36, 36}, FOLIO_ICON_MINUS, less ? INK : RULE);
    icon((EpdRect){574, cy - 18, 36, 36}, FOLIO_ICON_PLUS, more ? INK : RULE);
}

static void settings_tabs(void);
static unsigned s_shelf_pending_covers, s_shelf_loaded_covers;
// Preserve validated entries across navigation. Scans reset the generation.
static bool root_cover(const char* path, EpdRect rect, unsigned row, bool defer) {
    folio_cover_result_t result = folio_cover_draw_cached(path, fb(), rect);
    if (result != FOLIO_COVER_UNCHECKED) return result == FOLIO_COVER_DRAWN;
    if (!defer) return folio_cover_draw(path, fb(), rect);
    s_shelf_pending_covers |= 1u << row;
    return false;
}
#include "folio_home.inc"
static EpdRect shelf_thumbnail_rect(unsigned row) {
    EpdRect r=library_item(row);
    return s_settings.library_list ? (EpdRect){r.x,r.y+12,48,72} : (EpdRect){r.x+6,r.y,160,240};
}
static void draw_library(bool defer_covers) {
    s_shelf_pending_covers=s_shelf_loaded_covers=0;
    const char* filters[]={"全部","最近","未读"};
    char count[40]; snprintf(count,sizeof(count),"%s · %u 本%s",filters[s_catalog_options.filter],
        (unsigned)s_shelf_count,*s_search?" · 搜索中":"");
    page_header(NULL,"书架",NULL);
    label(48, 200, 332, 26, MUTED, s_library_incomplete ? "内存不足 · 部分书籍" : count);
    bool list=s_settings.library_list!=0;
    panel((EpdRect){348,112,288,96});
    for(unsigned i=0;i<3;++i) {
        EpdRect r=library_tool(i);
        if(i)folio_gfx_fill_rect(fb(), (EpdRect){r.x,r.y+24,1,48}, RULE);
        if(i==0) icon((EpdRect){r.x+30,r.y+26,36,36},FOLIO_ICON_SEARCH,INK);
        else icon((EpdRect){r.x+32,r.y+28,32,32},i==1?FOLIO_ICON_GRID:FOLIO_ICON_LIST,INK);
        if((i==1&&!list)||(i==2&&list))folio_gfx_fill_round_rect(fb(),(EpdRect){r.x+36,r.y+76,24,3},1,INK);
    }
    const unsigned per_page=library_page_size();
    for(unsigned row=0;row<per_page;++row) {
        size_t i=s_shelf_page*per_page+row; if(i>=s_shelf_count)break;
        EpdRect r=library_item(row); const folio_book_t* book=&s_books[s_shelf_indexes[i]];
        const folio_catalog_metadata_t* metadata=folio_catalog_metadata(s_catalog,book->path);
        const char* title=metadata && *metadata->title ? metadata->title : book->title;
        bool current=strcmp(book->path,s_current_book)==0;
        const char* byline=metadata && metadata->author[0] ? metadata->author : NULL;
        EpdRect thumb=shelf_thumbnail_rect(row);
        bool drawn = root_cover(book->path, thumb, row, defer_covers);
        const char* format = book_format(book->path);
        if(!drawn)cover_placeholder(thumb,title,format,false);
        if(list) {
            char size[32],meta[56];
            book_size(size,sizeof(size),book->size);
            const char* detail = byline ? byline : current ? "上次阅读" : format;
            if (byline || current) snprintf(meta,sizeof(meta),"%s  ·  %s",format,size);
            else snprintf(meta,sizeof(meta),"%s",size);
            int right = r.x + r.width;
            int detail_right = right - text_width(22,meta) - 16;
            label(r.x+72,baseline_for_center_y(32,title,r.y+32),right-12,32,INK,title);
            label(r.x+72,baseline_for_center_y(22,detail,r.y+72),detail_right,22,current?INK:MUTED,detail);
            right_label(right,baseline_for_center_y(22,meta,r.y+72),22,MUTED,meta);
            if(row+1<per_page && i+1<s_shelf_count)rule_at(r.x+72,r.y+103,r.width-72,RULE);
        } else {
            centered_in((EpdRect){r.x+6,r.y+256,160,40},28,INK,title);
            centered_in((EpdRect){r.x+6,r.y+304,160,30},22,current?INK:MUTED,byline ? byline : current ? "上次阅读" : format);
        }
        if (current) {
            if (list) folio_gfx_fill_round_rect(fb(),(EpdRect){r.x-16,r.y+18,5,60},2,INK);
            else folio_gfx_fill_round_rect(fb(),(EpdRect){r.x+70,r.y+336,32,4},2,INK);
        }
    }
    if(!s_shelf_count) {
        empty_state(FOLIO_ICON_BOOK,s_book_count?"没有符合条件的书":"从第一本书开始",
            s_book_count?"试试更短的书名、拼音或首字母":"将 TXT、EPUB、MOBI 或 PDF 放进 books 目录");
        text_action((EpdRect){174,704,336,96},s_book_count?"修改筛选条件":"重新扫描书架");
    }
    draw_page_bar(s_shelf_page,library_pages(),true,false);
    draw_root_nav(VIEW_LIBRARY);
}
static const char* root_cover_path(unsigned row) {
    if (s_view == VIEW_HOME) {
        const folio_recent_book_t* book = folio_activity_recent(s_activity, row);
        return book ? book->path : NULL;
    }
    size_t i = s_shelf_page * library_page_size() + row;
    return i < s_shelf_count ? s_books[s_shelf_indexes[i]].path : NULL;
}
static void refresh_library_covers(void) {
    bool home = s_view == VIEW_HOME;
    if ((!home && s_view != VIEW_LIBRARY) || !s_shelf_pending_covers || !s_card_ready ||
        s_card_detaching || read_pico_sd_media_lost() || esp_timer_get_time() - s_last_activity < 200000) return;
    unsigned row = 0;
    while (!(s_shelf_pending_covers & (1u << row))) ++row;
    const char* path = root_cover_path(row);
    s_loading_shelf_cover = true;
    bool loaded = path && folio_cover_prepare(path);
    s_loading_shelf_cover = false;
    if (s_shelf_touch.touched || read_pico_sd_media_lost() || folio_power_shutdown_pending()) return;
    s_shelf_pending_covers &= ~(1u << row);
    if (loaded) s_shelf_loaded_covers |= 1u << row;
    if (s_shelf_pending_covers || !s_shelf_loaded_covers) return;

    // Only one panel update. The first recent book also occupies the large tile.
    int left = 684, top = 1216, right = 0, bottom = 0;
    unsigned count = home ? FOLIO_RECENT_LIMIT : library_page_size();
    for (row = 0; row < count; ++row) {
        if (!(s_shelf_loaded_covers & (1u << row))) continue;
        path = root_cover_path(row);
        if (!path) continue;
        for (unsigned tile = 0; tile < (home && row == 0 ? 2u : 1u); ++tile) {
            EpdRect r = home ? home_thumbnail_rect(row, tile != 0) : shelf_thumbnail_rect(row);
            if (folio_cover_draw_cached(path, fb(), r) != FOLIO_COVER_DRAWN) continue;
            if (r.x < left) left = r.x;
            if (r.y < top) top = r.y;
            if (r.x + r.width > right) right = r.x + r.width;
            if (r.y + r.height > bottom) bottom = r.y + r.height;
        }
    }
    s_shelf_loaded_covers = 0;
    if (right > left) {
        int64_t activity = s_last_activity;
        present_frame_area(false, false, &(EpdRect){left, top, right-left, bottom-top});
        s_last_activity = activity;
    }
}
static void ui_clock(char* out,size_t cap) {
    struct tm t;
    if(!folio_power_datetime(&t,s_settings.timezone_minutes)){snprintf(out,cap,"--:--");return;}
    if(FOLIO_CLOCK_12H(&s_settings))snprintf(out,cap,"%d:%02d",t.tm_hour%12?t.tm_hour%12:12,t.tm_min);
    else snprintf(out,cap,"%02d:%02d",t.tm_hour,t.tm_min);
}
static void reader_chapter_label(size_t chapter,int size,int max_width,char* out,size_t cap) {
    folio_reader_chapter_label(s_reader,chapter,out,cap);
    const char* raw=folio_reader_chapter_title(s_reader,chapter);
    if(!out[0] || !strcmp(out,raw) || text_width(size,out)<=max_width)return;
    // Keep the section number visible when its parent title is too long.
    char suffix[144];
    snprintf(suffix,sizeof(suffix)," · %s",raw);
    size_t length=strlen(out),tail=strlen(suffix);
    if(length<tail || strcmp(out+length-tail,suffix))return;
    length -= tail;
    while(length) {
        --length;while(length && ((unsigned char)out[length]&0xc0)==0x80)--length;
        if (length + 3 + tail >= cap) continue;
        memcpy(out + length, "...", 3);
        memcpy(out + length + 3, suffix, tail + 1);
        if(text_width(size,out)<=max_width)return;
    }
    snprintf(out,cap,"%s",raw);
}
static EpdRect reader_clock_rect(void) { return (EpdRect){0,height()-56,216,56}; }
static EpdRect reader_footer_rect(void) { return (EpdRect){0,height()-56,width(),56}; }
static uint32_t s_reader_clock_minute;
static void draw_reader_clock(void) {
    s_reader_clock_minute = folio_power_unix_time() / 60;
    char clock[24],power[32];ui_clock(clock,sizeof(clock));
    folio_power_status(power,sizeof(power),s_settings.timezone_minutes);
    const char* battery=strrchr(power,' ');battery=battery?battery+1:"--%";
    const char* period=ui_period();
    if(*period){
        int size=22,period_width=text_width(20,period);
        if(text_width(size,clock)+text_width(size,battery)+period_width+14>178)size=20;
        int clock_x=32+period_width+6;
        label(32,height()-18,32+period_width,20,MUTED,period);
        label(clock_x,height()-18,clock_x+text_width(size,clock),size,MUTED,clock);
        label(clock_x+text_width(size,clock)+8,height()-18,210,size,MUTED,battery);
    }else{
        int time_width=text_width(22,clock);
        label(32,height()-18,132,22,MUTED,clock);label(32+time_width+14,height()-18,210,22,MUTED,battery);
    }
}
static void draw_reader_footer(void) {
    if(s_settings.footer_hidden)return;
    folio_gfx_fill_rect(fb(), reader_footer_rect(), PAPER);
    draw_reader_clock();
    size_t chapter=folio_reader_current_chapter(s_reader);
    char chapter_label[192], page[40];
    unsigned mode=FOLIO_READER_FOOTER(&s_settings);
    if(mode==2)snprintf(page,sizeof(page),"%u%%",s_settings.progress_chapter?folio_reader_chapter_percent(s_reader):folio_reader_percent(s_reader));
    else {
        (void)folio_font_set_size(s_font,s_settings.font_size);
        uint32_t n=s_settings.progress_chapter?folio_reader_chapter_page_number(s_reader):folio_reader_page_number(s_reader);
        uint32_t total=folio_reader_page_total(s_reader,s_settings.progress_chapter!=0);
        if(total)snprintf(page,sizeof(page),"%lu/%lu",(unsigned long)n,(unsigned long)total);
        else snprintf(page,sizeof(page),"%lu/—",(unsigned long)n);
    }
    int side = text_width(22,page) + 48;
    if (side < 222) side = 222;
    int available = width() - 2 * side;
    if (available >= 44) {
        reader_chapter_label(chapter,22,available,chapter_label,sizeof(chapter_label));
        const char* heading=chapter==SIZE_MAX?folio_reader_title(s_reader):chapter_label;
        centered_in((EpdRect){side,height()-38,available,30},22,MUTED,heading);
    }
    right_label(width()-32,height()-18,22,MUTED,page);
}
static void draw_reader_body(folio_reader_t* reader,const char* book) {
    const folio_reader_image_t* image = folio_reader_image_at(reader, 0);
    if (!image || image->height) folio_reader_draw(reader, fb());
    for (size_t i = 0; image; image = folio_reader_image_at(reader, ++i)) {
        int w = image->height ? image->width : width() - 2 * s_settings.margin;
        int h = image->height ? image->height : height() - 120;
        EpdRect area = {(width() - w) / 2, image->top, w, h};
        char path[FOLIO_BOOK_PATH_CAP];
        bool drawn = folio_weread_image_file(book, image->key, path, sizeof(path)) &&
                     folio_cover_draw_image_fit(path, fb(), area);
        if (!drawn) drawn = folio_cover_draw_illustration(book, image->key, fb(), area);
        if (!drawn && h >= 32) {
            int size = folio_font_pixel_height(s_font);
            area.x = s_settings.margin;
            area.width = width() - 2 * s_settings.margin;
            centered_in(area, 24, MUTED, folio_wr_path_id(book, path, sizeof(path)) ?
                "插图暂不可用，可在微信读书目录补插图" : "插图暂不可用");
            (void)folio_font_set_size(s_font, size);
        }
    }
}
/* Inline annotation popup. The page stays visible around a paper panel; the
 * note body is paginated by measured lines, taps on either half flip pages and
 * a tap outside closes it. */
#define NOTE_LINE_CAP 512
// Keep these measurements independent of the font used by the reader footer.
static EpdRect s_note_panel;
static int s_note_line_height;
static unsigned s_note_rows;
// Keep the image key indivisible in both the line breaker and the painter.
static uint32_t note_token(const char** p) {
    uint32_t cp = folio_utf8_next(p);
    if (cp == 0x1e) {
        if (strspn(*p, "0123456789abcdef") < 16) return 0x25a1;
        *p += 16;
    }
    return cp;
}
static void note_layout(void) {
    s_note_line_count = 0; s_note_pages = 1; s_note_page = 0;
    if (!s_font || !s_note_text[0]) return;
    (void)folio_font_set_size(s_font, 30);
    s_note_panel = (EpdRect){32, 0, width() - 64, 0};
    int max = s_note_panel.width - 56, used = 0;
    const char* p = s_note_text;
    size_t start = 0;
    while (*p) {
        const char* at = p;
        uint32_t cp = note_token(&p);
        if (cp == '\n') {
            if (s_note_line_count < NOTE_LINE_CAP) s_note_line_start[s_note_line_count++] = (uint16_t)start;
            start = (size_t)(p - s_note_text); used = 0; continue;
        }
        int advance = cp == 0x1e ? 30 : folio_font_advance(s_font, cp, 0);
        if (used > 0 && used + advance > max) {
            if (s_note_line_count < NOTE_LINE_CAP) s_note_line_start[s_note_line_count++] = (uint16_t)start;
            start = (size_t)(at - s_note_text); used = 0;
        }
        used += advance;
    }
    if (start < (size_t)(p - s_note_text) && s_note_line_count < NOTE_LINE_CAP)
        s_note_line_start[s_note_line_count++] = (uint16_t)start;
    // Leave at least a sixth of the display free above and below. Fit short
    // notes to their text and keep the same tap bounds on every longer page.
    const int header_footer = 176;
    s_note_line_height = folio_font_line_height(s_font) + 8;
    int rows = (height() - 2 * (height() / 6) - header_footer) / s_note_line_height;
    s_note_rows = rows > 0 ? (unsigned)rows : 1;
    unsigned visible = s_note_line_count < s_note_rows ? s_note_line_count : s_note_rows;
    s_note_panel.height = header_footer + (int)visible * s_note_line_height;
    s_note_panel.y = (height() - s_note_panel.height) / 2;
    s_note_pages = (uint16_t)((s_note_line_count + s_note_rows - 1) / s_note_rows);
    if (!s_note_pages) s_note_pages = 1;
}
static bool note_open(const char* key) {
    if (!s_reader || !key || !key[0]) return false;
    if (!folio_reader_note_text(s_reader, key, s_note_text, sizeof(s_note_text))) return false;
    memcpy(s_note_key, key, 17);
    note_layout();
    s_note_open = true;
    return true;
}
static void draw_note_popup(void) {
    EpdRect box = s_note_panel;
    folio_gfx_fill_rect(fb(), box, PAPER);
    panel(box);
    int right = box.x + box.width - 28;
    label(box.x + 28, box.y + 58, right, 34, INK, "注释");
    (void)folio_font_set_size(s_font, 30);
    folio_gfx_fill_rect(fb(), (EpdRect){box.x + 24, box.y + 84, box.width - 48, 1}, RULE);
    size_t first = (size_t)s_note_page * s_note_rows;
    int baseline = box.y + 132;
    for (size_t i = first; i < s_note_line_count && i < first + s_note_rows; ++i) {
        size_t start = s_note_line_start[i];
        size_t end = (i + 1 < s_note_line_count) ? s_note_line_start[i + 1] : strlen(s_note_text);
        int x = box.x + 28;
        const char* p = s_note_text + start;
        while (p < s_note_text + end && x < right) {
            uint32_t cp = note_token(&p);
            if (cp == 0x1e) {
                char key[17] = {0};
                memcpy(key, p - 16, 16);
                int top = baseline - folio_font_ascent(s_font) + (folio_font_line_height(s_font) - 30) / 2;
                if (!draw_inline_image(s_current_book, key, fb(), x, top, 30))
                    folio_font_draw_glyph(s_font, fb(), x, baseline, 0x25a1);
                x += 30;
            } else if (cp >= 32) {
                folio_font_draw_glyph_color(s_font, fb(), x, baseline, cp, INK, PAPER);
                x += folio_font_advance(s_font, cp, 0);
            }
        }
        baseline += s_note_line_height;
    }
    char footer[96];
    if (s_note_pages > 1) snprintf(footer, sizeof(footer), "%u / %u　点两侧翻页，点框外关闭",
        (unsigned)s_note_page + 1, (unsigned)s_note_pages);
    else snprintf(footer, sizeof(footer), "点框外关闭");
    label(box.x + 28, box.y + box.height - 34, right, 24, MUTED, footer);
}
static void note_tap(int x, int y) {
    EpdRect box = s_note_panel;
    if (x < box.x || x >= box.x + box.width || y < box.y || y >= box.y + box.height) {
        s_note_open = false;
        show_view(VIEW_READING, false);
        return;
    }
    if (s_note_pages <= 1) return;
    if (x >= box.x + box.width / 2) s_note_page = (uint16_t)(s_note_page + 1 < s_note_pages ? s_note_page + 1 : 0);
    else if (s_note_page > 0) --s_note_page;
    show_view(VIEW_READING, false);
}
static void draw_reader_notice(void) {
    if(!s_reader_notice)return;
    EpdRect r={(width()-400)/2,height()-192,400,80};
    folio_gfx_fill_round_rect(fb(),r,UI_RADIUS,PAPER);
    panel(r);
    centered_in(r,28,INK,s_reader_notice);
}
static void draw_reader(void) {
    epd_hl_set_all_white(&s_hw.hl);
    if(folio_reader_page_number(s_reader)!=1)s_reader_cover=false;
    if(s_reader_cover){
        if(folio_cover_draw(s_current_book,fb(),(EpdRect){48,48,width()-96,height()-96})){
            draw_reader_notice();
            return;
        }
        s_reader_cover=false;
    }
    (void)folio_font_set_size(s_font,s_settings.font_size);draw_reader_body(s_reader,s_current_book);
    draw_reader_footer();
    marks_draw();
    draw_reader_notice();
    if(s_note_open)draw_note_popup();
}
static void refresh_reader_pagination(void) {
    if(s_view!=VIEW_READING || !s_reader || s_reader_cover || s_reader_notice || marks_selecting() ||
       s_settings.footer_hidden || FOLIO_READER_FOOTER(&s_settings)==2 ||
       !folio_reader_pagination_pending(s_reader))return;
    // Leave the input loop free immediately after a gesture or display refresh.
    if(esp_timer_get_time()-s_last_activity < 750000)return;
    (void)folio_font_set_size(s_font,s_settings.font_size);
    uint32_t before=folio_reader_page_total(s_reader,s_settings.progress_chapter!=0);
    (void)folio_reader_paginate_step(s_reader,1);
    if(before!=folio_reader_page_total(s_reader,s_settings.progress_chapter!=0)) {
        int64_t activity=s_last_activity;draw_reader_footer();present_region(reader_footer_rect());s_last_activity=activity;
    }
}
static void draw_tools(void) {
    bool wide=width()>height();
    int top=wide?202:480;
    draw_reader();
    int edge=s_reader_cover ? top : folio_reader_overlay_top(s_reader,top);
    folio_gfx_fill_rect(fb(), (EpdRect){0,edge,width(),height()-edge}, PAPER);
    panel((EpdRect){32,top+8,width()-64,height()-top-24});
    const folio_catalog_metadata_t* metadata=folio_catalog_metadata(s_catalog,s_current_book);
    label(56,top+72,width()-264,38,INK,folio_reader_title(s_reader));
    char position[64];
    snprintf(position,sizeof(position),"第 %lu 页 · %u%%",
             (unsigned long)folio_reader_page_number(s_reader),folio_reader_percent(s_reader));
    label(56,top+120,width()-264,26,MUTED,position);
    uint64_t seconds=metadata?metadata->reading_seconds:0;char duration[48];
    home_duration(seconds,duration,sizeof(duration));
    int duration_size=38;while(duration_size>24 && text_width(duration_size,duration)>184)duration_size-=2;
    right_label(width()-56,top+72,duration_size,INK,duration);
    right_label(width()-56,top+120,26,MUTED,"累计阅读");
    rule_at(56,tool_rect(0).y-18,width()-112,RULE);
    bool marked = folio_reader_is_bookmarked(s_reader);
    const char* names[]={"目录","书签",marked?"移除书签":"添加书签","同步进度","排版","字体"};
    const folio_icon_t icons[]={FOLIO_ICON_LIST,FOLIO_ICON_BOOKMARK,
        marked ? FOLIO_ICON_BOOKMARK_REMOVE : FOLIO_ICON_BOOKMARK_ADD,
        FOLIO_ICON_SYNC,FOLIO_ICON_LAYOUT,FOLIO_ICON_TYPE};
    for(unsigned i=0;i<6;++i) {
        EpdRect r=tool_rect(i); selected_panel(r,i==2 && marked);
        ui_text_run_t title; measure_ui_text(30,names[i],r.width-24,&title);
        int title_height=title.ink?title.bottom-title.top:30;
        int top=r.y+(r.height-44-16-title_height)/2;
        icon((EpdRect){r.x+(r.width-44)/2,top,44,44},icons[i],INK);
        centered_in((EpdRect){r.x+12,top+60,r.width-24,title_height},30,INK,names[i]);
    }
    action(tool_bottom(0),"回到书架",false);
    action(tool_bottom(1),"刷新",false);
    if(folio_reader_wr_native(s_reader)) {
        action(mark_menu_rect(),"我的笔记",false);
    }
    action(resume_rect(),"继续阅读",true);
}
static void ui_list_end(size_t page,size_t total) {
    if (total>list_rows()) {
        pager(page,total,list_rows());
        return;
    }
    if (!total) return;
    char summary[48];
    snprintf(summary,sizeof(summary),"共 %u 项",(unsigned)total);
    centered_in((EpdRect){48,1096,588,80},22,MUTED,summary);
}
static void ui_list_separator(size_t row,bool more) {
    if (more && row+1<list_rows()) rule_at(64,list_row_rect(row).y+102,572,RULE);
}
// The small visible key is right-aligned within a full-height touch target.
static EpdRect ui_list_action_rect(EpdRect row) {
    return (EpdRect){row.x+row.width-96,row.y,96,row.height};
}
static void ui_list_icon_button(EpdRect row,folio_icon_t icon_id) {
    EpdRect target=ui_list_action_rect(row);
    EpdRect button={target.x+target.width-68,target.y+(target.height-64)/2,68,64};
    folio_gfx_round_rect(fb(),button,8,UI_BORDER,2);
    icon((EpdRect){button.x+18,button.y+16,32,32},icon_id,INK);
}
static void draw_contents(bool bookmarks) {
    size_t count=bookmarks?folio_reader_bookmark_count(s_reader):folio_reader_chapter_count(s_reader);
    page_header("阅读",bookmarks?"书签":"目录",folio_reader_title(s_reader));
    if(!bookmarks){
        uint32_t words;
        char value[48];
        if(folio_reader_word_count(s_reader,&words)) snprintf(value,sizeof(value),"全书 %lu 字",(unsigned long)words);
        else snprintf(value,sizeof(value),"扫描版 · 无文字层");
        right_label(636,152,26,MUTED,value);
    }
    for(size_t row=0;row<list_rows();++row) {
        size_t i=s_list_page*list_rows()+row; if(i>=count)break;
        EpdRect r = list_row_rect(row);
        int y=r.y;
        char chapter_label[192];
        if (!bookmarks) reader_chapter_label(i,32,500,chapter_label,sizeof(chapter_label));
        const char* title=bookmarks?folio_reader_bookmark_title(s_reader,i):chapter_label;
        bool current=!bookmarks && folio_reader_current_chapter(s_reader)==i;
        char ordinal[20]; snprintf(ordinal,sizeof(ordinal),"%02u",(unsigned)i+1);
        int center_y=y+(current?32:48);
        centered_in((EpdRect){54,center_y-22,60,44},24,MUTED,ordinal);
        int right=bookmarks?ui_list_action_rect(r).x-16:628;
        int size=bookmarks && text_width(32,title)>right-128?30:32;
        label(128,baseline_for_center_y(size,title,center_y),right,size,INK,title);
        if(current)label(128,baseline_for_center_y(22,"正在阅读",y+72),628,22,MUTED,"正在阅读");
        if(bookmarks)ui_list_icon_button(r,FOLIO_ICON_TRASH);
        ui_list_separator(row,i+1<count);
    }
    if(!count) {
        empty_state(bookmarks?FOLIO_ICON_BOOKMARK:FOLIO_ICON_LIST,bookmarks?"留住想再读的一页":"这本书没有目录",
            bookmarks?"在阅读菜单中添加当前页书签":"这本书暂时没有章节目录");
    }
    ui_list_end(s_list_page,count);
}
static void toggle_row(int cy, const char* name, bool on) {
    ui_toggle(cy, name, on, "关闭", "开启");
}
static bool power_group(void) { return s_view==VIEW_HOME_SETTINGS || s_settings_tab==1; }
static const unsigned reading_tabs[] = {0, 3, 2};
static EpdRect reading_choice(int y, unsigned i) { return (EpdRect){48+(int)i*200,y,188,96}; }
static bool tap_layout_vertical(folio_tap_layout_t layout) {
    return layout == FOLIO_TAP_NEXT_TOP || layout == FOLIO_TAP_NEXT_BOTTOM;
}
static bool tap_next_second_half(folio_tap_layout_t layout) {
    return layout == FOLIO_TAP_NEXT_RIGHT || layout == FOLIO_TAP_NEXT_BOTTOM;
}
static EpdRect turn_choice(unsigned row, unsigned column) {
    return row ? toggle_rect(TURN_NEXT_Y, column != 0) : ui_segment_target(48, TURN_AREA_Y, 588, 2, column);
}
static EpdRect power_tab_rect(unsigned i) { return (EpdRect){48+(int)i*300,216,288,96}; }
static EpdRect orientation_choice(unsigned i) {
    return ui_segment_target(48, DISPLAY_DIRECTION_Y, 588, FOLIO_READ_ORIENTATION_COUNT, i);
}
static EpdRect animation_choice(unsigned style) {
    return ui_segment_target(48, TURN_STYLE_Y + 100 * (int)(style / 3), 588, 3, style % 3);
}
static void settings_tabs(void) {
    const char* reading[] = {"排版","翻页","阅读显示"};
    const char* power[] = {"外观","电源"};
    bool display = power_group();
    rule_at(48, 306, 588, RULE);
    for (unsigned i = 0; i < (display ? 2u : 3u); ++i) {
        EpdRect tab = display ? power_tab_rect(i) : reading_choice(216,i);
        bool selected = display ? i == (unsigned)(s_view == VIEW_SETTINGS) : s_settings_tab == reading_tabs[i];
        ui_tab(tab, display ? power[i] : reading[i], selected);
    }
}
static EpdRect type_preview_rect(void) { return (EpdRect){48, 328, 588, 152}; }
static void draw_typography_settings(void) {
    panel(type_preview_rect());
    const char* face = folio_font_builtin_label(s_active_font);
    icon((EpdRect){70, 342, 32, 32}, FOLIO_ICON_TYPE, MUTED);
    setting_label(114, 358, 370, 24, MUTED, "字体");
    setting_detail(576, 358, 24, face ? face : "TF 卡字体");
    icon((EpdRect){588, 345, 26, 26}, FOLIO_ICON_CHEVRON_RIGHT, MUTED);
    const char* sample = "慢慢读，读到字里行间。";
    if (text_width(s_settings.font_size, sample) > 540) sample = "慢慢读，慢慢想。";
    setting_label(72, 428, 612, s_settings.font_size, INK, sample);

    const char* names[] = {"字号", "行距", "段距", "页边距"};
    const int values[] = {s_settings.font_size, s_settings.line_gap, s_settings.paragraph_gap, s_settings.margin};
    const int minimum[] = {24, 0, 0, 24}, maximum[] = {FOLIO_READING_FONT_MAX, 24, 32, 80}, step[] = {2, 2, 4, 8};
    for (int i = 0; i < 4; ++i) {
        int cy = setting_center(i);
        char value[16];
        snprintf(value, sizeof(value), "%d", values[i]);
        ui_stepper(cy, names[i], value, values[i] - step[i] >= minimum[i], values[i] + step[i] <= maximum[i]);
        rule_at(48, cy + 56, 588, RULE);
    }
    int weight = s_settings.weight_step;
    const char* weights[] = {"细", "偏细", "默认", "偏粗", "粗"};
    ui_stepper(setting_center(4), "字重", folio_font_has_weight(s_font) ? weights[weight + 2] : NULL,
               weight > -2, weight < 2);
    rule_at(48, setting_center(4) + 56, 588, RULE);
    toggle_row(TYPE_INDENT_Y, "首行统一缩进两字", FOLIO_FIRST_LINE_INDENT(&s_settings));
}
static void draw_turn_settings(void) {
    bool vertical = tap_layout_vertical(s_settings.tap_layout);
    setting_label(48, 355, 636, 30, INK, "翻页区域");
    for (int i = 0; i < 2; ++i) {
        EpdRect cell = ui_segment_cell((EpdRect){48, TURN_AREA_Y - 48, 588, 96}, 2, i, vertical, true);
        icon_label(cell, i ? FOLIO_ICON_SPLIT_TB : FOLIO_ICON_SPLIT_LR, 50, 30,
                   vertical == i ? INK : MUTED, i ? "上下半屏" : "左右半屏");
    }
    ui_toggle(TURN_NEXT_Y, "下一页", tap_next_second_half(s_settings.tap_layout),
              vertical ? "上半屏" : "左半屏", vertical ? "下半屏" : "右半屏");
    setting_label(48, 640, 636, 25, MUTED, "轻点屏幕中央打开菜单");
    rule_at(48, 686, 588, RULE);
    toggle_row(TURN_SHAKE_Y, "晃动翻页", s_settings.shake_next);
    setting_label(48, 832, 636, 25, MUTED, s_hw.sensor_ready ? "向右轻甩翻下一页，向左轻甩翻上一页" :
                  "传感器未就绪，开启后会在阅读时重试");
    rule_at(48, 872, 588, RULE);
    setting_label(48, 920, 636, 30, INK, "翻页动画");
    const char* styles[FOLIO_TURN_COUNT] = {"普通", "水波纹", "斜掠", "翻页阴影", "百叶窗", "折线翻页"};
    int style = s_settings.page_animation;
    for (int row = 0; row < 2; ++row)
        ui_segments(48, TURN_STYLE_Y + 100 * row, 588, 3, styles + 3 * row,
                    style / 3 == row ? style % 3 : -1, 30, UI_SEGMENT_TEXT);
}
static void draw_reader_display_settings(void) {
    toggle_row(DISPLAY_FOOTER_Y, "底部状态", !s_settings.footer_hidden);
    rule_at(48, DISPLAY_FOOTER_Y + 56, 588, RULE);
    ui_toggle(DISPLAY_MODE_Y, "显示方式", FOLIO_READER_FOOTER(&s_settings) == 2, "页码", "百分比");
    rule_at(48, DISPLAY_MODE_Y + 56, 588, RULE);
    ui_toggle(DISPLAY_SCOPE_Y, "计算范围", s_settings.progress_chapter, "整本书", "当前章节");
    rule_at(48, DISPLAY_SCOPE_Y + 56, 588, RULE);
    const char* styles[] = {"关闭", "直线", "虚线"};
    const char* shades[] = {"浅", "中", "深"};
    const char* directions[] = {"正向", "倒向", "左横屏", "右横屏"};
    setting_label(48, DISPLAY_LINE_Y - 77, 636, 29, INK, "文字下划线");
    ui_segments(48, DISPLAY_LINE_Y, 588, 3, styles, s_settings.underline, 30, UI_SEGMENT_LINE);
    setting_label(48, DISPLAY_SHADE_Y - 77, 636, 29, INK, "下划线深浅");
    ui_segments(48, DISPLAY_SHADE_Y, 588, 3, shades, s_settings.underline_shade, 30, UI_SEGMENT_SHADE);
    setting_label(48, DISPLAY_DIRECTION_Y - 77, 636, 29, INK, "阅读方向");
    ui_segments(48, DISPLAY_DIRECTION_Y, 588, FOLIO_READ_ORIENTATION_COUNT, directions,
                s_settings.read_orientation, 28, UI_SEGMENT_TEXT);
}
static void draw_power_settings(void) {
    char value[32];
    snprintf(value, sizeof(value), "%u 页", s_settings.refresh_every);
    ui_stepper(setting_center(0), "全刷间隔", value, s_settings.refresh_every > 1, s_settings.refresh_every < 32);
    rule_at(48, setting_center(0) + 56, 588, RULE);
    snprintf(value, sizeof(value), "%u 分钟", s_settings.idle_minutes);
    ui_stepper(setting_center(1), "空闲锁屏", value, s_settings.idle_minutes > FOLIO_IDLE_MINUTES_MIN,
               s_settings.idle_minutes < FOLIO_IDLE_MINUTES_MAX);
    rule_at(48, setting_center(1) + 56, 588, RULE);
    toggle_row(POWER_RESUME_Y, "开机继续阅读", s_settings.auto_resume);
    rule_at(48, 690, 588, RULE);
    bool enabled = s_settings.auto_shutdown_enabled;
    toggle_row(POWER_SHUTDOWN_Y, "锁屏后自动关机", enabled);
    setting_label(48, 849, 636, 25, MUTED, enabled ? "从锁屏开始计时，唤醒后取消" : "已关闭，保留上次选择的时长");
    const char* durations[AUTO_SHUTDOWN_CHOICES] = {"30 分钟", "3 小时", "6 小时"};
    unsigned selected = 0;
    for (unsigned i = 0; i < AUTO_SHUTDOWN_CHOICES; ++i)
        if (auto_shutdown_minutes[i] == s_settings.auto_shutdown_minutes) selected = i;
    ui_segments(48, POWER_DELAY_Y, 588, AUTO_SHUTDOWN_CHOICES, durations, selected, 30,
                enabled ? UI_SEGMENT_TEXT : UI_SEGMENT_DISABLED);

    // Read-only timeline. A disabled timer ends at the lock screen.
    int x = enabled ? 342 : 586;
    int y = 1070;
    icon((EpdRect){68, y - 24, 48, 48}, FOLIO_ICON_BOOK, INK);
    icon((EpdRect){x - 24, y - 24, 48, 48}, FOLIO_ICON_LOCK, INK);
    rule_at(148, y, x - 206, RULE);
    icon((EpdRect){x - 72, y - 14, 28, 28}, FOLIO_ICON_CHEVRON_RIGHT, MUTED);
    centered_in((EpdRect){136, y + 8, x - 178, 56}, 23, MUTED, value);
    centered_in((EpdRect){48, y + 36, 88, 40}, 24, INK, "空闲");
    centered_in((EpdRect){x - 45, y + 36, 90, 40}, 24, INK, "锁屏");
    if (enabled) {
        rule_at(400, y, 134, RULE);
        icon((EpdRect){520, y - 14, 28, 28}, FOLIO_ICON_CHEVRON_RIGHT, MUTED);
        icon((EpdRect){568, y - 24, 48, 48}, FOLIO_ICON_POWER, INK);
        centered_in((EpdRect){388, y + 8, 162, 56}, 23, MUTED, durations[selected]);
        centered_in((EpdRect){548, y + 36, 88, 40}, 24, INK, "关机");
    }
}
static void draw_settings(void) {
    page_header(s_settings_return == VIEW_SYSTEM ? "设置" : "阅读",
                power_group() ? "显示与电源" : "阅读与排版", "调整会自动保存");
    settings_tabs();
    if (s_settings_tab == 0) draw_typography_settings();
    else if (s_settings_tab == 1) draw_power_settings();
    else if (s_settings_tab == 3) draw_turn_settings();
    else draw_reader_display_settings();
}
static EpdRect resource_action(EpdRect row) {
    return (EpdRect){470,row.y,166,row.height};
}
static void resource_row(EpdRect r,const char* name,const char* detail,bool current,const char* command) {
    EpdRect target=resource_action(r);
    int right = command ? target.x-20 : current ? 568 : 636;
    label(64,baseline_for_center_y(32,name,r.y+32),right,32,INK,name);
    label(64,baseline_for_center_y(22,detail,r.y+72),right,22,MUTED,detail);
    if (command) {
        EpdRect button={target.x+target.width-144,target.y+(target.height-56)/2,144,56};
        folio_gfx_round_rect(fb(),button,8,UI_BORDER,2);
        centered_in(button,26,INK,command);
    } else if (current) icon((EpdRect){588,r.y+32,32,32},FOLIO_ICON_CHECK,INK);
}
static bool font_action_available(size_t index) {
    return index > 0 && index < s_font_count && index < FOLIO_FONT_BUILTIN_COUNT &&
        strcmp(s_fonts[index],s_active_font) &&
        (s_font_repair_face==index || !folio_font_builtin_installed(s_fonts[index]));
}
static void draw_fonts(void) {
    const char* back=s_fonts_return==VIEW_SETTINGS?"排版":s_fonts_return==VIEW_SYSTEM?"设置":"阅读";
    const char* desired=s_settings.font_path[0]?s_settings.font_path:FOLIO_FONT_BUILTIN_PATH;
    bool fallback=strcmp(desired,s_active_font)!=0;
    page_header(back,"字体",fallback?"暂用其他字体 · 已保留原选择":"宋体随固件提供 · 其他三款可按需下载");
    for(size_t row=0;row<list_rows();++row) {
        size_t i=s_list_page*list_rows()+row; if(i>=s_font_count)break;
        const char* name=folio_font_builtin_label(s_fonts[i]);
        if(!name){name=strrchr(s_fonts[i],'/');name=name?name+1:s_fonts[i];}
        bool current=strcmp(s_fonts[i],s_active_font)==0;
        bool remembered=strcmp(s_fonts[i],desired)==0;
        bool missing=font_action_available(i);
        bool repair=missing && s_font_repair_face==i;
        const char* state=current?(fallback?"当前使用 · 临时回退":"当前使用"):
            repair?"加载失败":remembered?"已记住 · 暂未加载":!strcmp(s_fonts[i],FOLIO_FONT_BUILTIN_PATH)?"设备内置":
            missing?"未安装":folio_font_is_builtin_path(s_fonts[i])?"配套字库 · 已安装":"TF 卡字体";
        resource_row(list_row_rect(row),name,state,current,repair?"修复":missing?"下载":NULL);
        ui_list_separator(row,i+1<s_font_count);
    }
    if(!s_font_count)empty_state(FOLIO_ICON_TYPE,"字体列表暂时无法加载","请返回后重试，原选择已保留");
    ui_list_end(s_list_page,s_font_count);
}
static EpdRect system_row(unsigned i) {return (EpdRect){48,232+(int)i*112,588,96};}
static void system_entry(unsigned index, folio_icon_t kind, const char* name, const char* detail) {
    EpdRect row = system_row(index);
    panel(row);
    icon((EpdRect){72, row.y+32, 32, 32}, kind, INK);
    setting_label(128, row.y+48, 362, 32, INK, name);
    setting_detail(564, row.y+48, 24, detail);
    icon((EpdRect){588, row.y+36, 24, 24}, FOLIO_ICON_CHEVRON_RIGHT, MUTED);
}
static void draw_system(void) {
    page_header(NULL,"设置",NULL);
    const char* names[]={"阅读与排版","无线传书","微信读书","显示与电源","系统设置"};
    const folio_icon_t icons[]={FOLIO_ICON_LAYOUT,FOLIO_ICON_WIFI,FOLIO_ICON_BOOK,FOLIO_ICON_DISPLAY,FOLIO_ICON_SETTINGS};
    char layout[48], idle[48];
    snprintf(layout,sizeof(layout),"字号 %u",s_settings.font_size);
    snprintf(idle,sizeof(idle),"%u 分钟锁屏",s_settings.idle_minutes);
    const char* detail[] = {layout,"手机 · 电脑","云书架",idle,esp_app_get_description()->version};
    for(unsigned i=0;i<5;++i) system_entry(i, icons[i], names[i], detail[i]);
    EpdRect lock={48,936,282,96},off={354,936,282,96};panel(lock);panel(off);
    icon_label(lock,FOLIO_ICON_LOCK,32,30,INK,"锁屏");icon_label(off,FOLIO_ICON_POWER,32,30,INK,"关机");
    draw_root_nav(VIEW_SYSTEM);
}
static void draw_jump(void) {
    page_header("阅读","阅读进度",folio_reader_title(s_reader));
    panel((EpdRect){48,256,588,184});
    char value[32]; snprintf(value,sizeof(value),"%u%%",s_jump_percent); centered_in((EpdRect){72,256,540,184},72,INK,value);
    rule_at(48,480,588,RULE); folio_gfx_fill_rect(fb(), (EpdRect){48,478,(int)(588*s_jump_percent/100),4}, INK);
    int handle=48+(int)(588*s_jump_percent/100); folio_gfx_circle(fb(),handle,480,8,INK,3);
    label(48,534,200,24,MUTED,"0%"); centered(342,534,100,24,MUTED,"50%"); right_label(636,534,24,MUTED,"100%");
    const char* steps[]={"-10%","-1%","+1%","+10%"};
    for(unsigned i=0;i<4;++i)action_state(jump_step(i),steps[i],false,i<2?s_jump_percent>0:s_jump_percent<100);
    centered(342,792,588,26,MUTED,"轻点刻度定位，再确认跳转"); action(done_rect(),"读到这里",true);
}
static void draw_confirmation(bool bookmark) {
    page_header("返回",bookmark?"删除书签":"暂别书页",NULL);
    panel((EpdRect){48,280,588,512});
    icon((EpdRect){306,342,72,72},bookmark?FOLIO_ICON_TRASH:FOLIO_ICON_POWER,INK);
    centered(342,518,540,40,INK,bookmark?"删除这条书签？":"现在关机？");
    if(bookmark) {
        const char* title=folio_reader_bookmark_title(s_reader,s_pending_bookmark);
        if (title && (strchr(title,'\n') || text_width(28,title)>540)) paragraph(72,596,612,28,44,3,MUTED,title);
        else centered(342,596,540,28,MUTED,title);
    } else { centered(342,596,540,28,MUTED,"阅读进度会妥善保存"); centered(342,650,540,26,MUTED,"下次按电源键，继续这段阅读"); }
    text_action((EpdRect){48,984,588,96},"取消"); action(done_rect(),bookmark?"删除书签":"保存并关机",true);
}
static void draw_lock_time(void) {
    label(48,102,400,38,INK,"页间 Folio");
    char status[48];folio_power_status(status,sizeof(status),s_settings.timezone_minutes);
    const char* battery=strrchr(status,' ');battery=battery?battery+1:"--%";
    right_label(636,100,26,MUTED,battery);
    panel((EpdRect){48,144,588,280});
    char clock[24];ui_clock(clock,sizeof(clock));
    centered_in((EpdRect){72,170,540,164},144,INK,clock);
    struct tm local;bool valid=folio_power_datetime(&local,s_settings.timezone_minutes);
    char date[80];const char* weekdays[]={"周日","周一","周二","周三","周四","周五","周六"};
    const char* period=ui_period();
    if(valid)snprintf(date,sizeof(date),"%s%s%d年%d月%d日 · %s",period,*period?" · ":"",local.tm_year+1900,local.tm_mon+1,local.tm_mday,weekdays[local.tm_wday]);
    else snprintf(date,sizeof(date),"时间尚未设置");
    centered_in((EpdRect){72,350,540,50},28,MUTED,date);
    panel((EpdRect){48,456,588,584});
    if(!valid){centered_in((EpdRect){72,650,540,100},28,MUTED,"请在日期与时间中校准");return;}
    char month[48];snprintf(month,sizeof(month),"%d年 %d月",local.tm_year+1900,local.tm_mon+1);
    centered_in((EpdRect){72,480,540,64},34,INK,month);
    const char* weeks[]={"一","二","三","四","五","六","日"};
    for(int i=0;i<7;++i)centered_in((EpdRect){62+i*80,560,80,44},24,MUTED,weeks[i]);
    rule_at(72,612,540,RULE);
    int first=((local.tm_wday-local.tm_mday+1)%7+7+6)%7;
    int days=folio_clock_days(local.tm_year+1900,local.tm_mon+1);
    for(int day=1;day<=days;++day){
        int cell=first+day-1;EpdRect r={76+(cell%7)*80,632+(cell/7)*64,52,52};
        bool today=day==local.tm_mday;char number[12];snprintf(number,sizeof(number),"%d",day);
        if(today)folio_gfx_fill_round_rect(fb(),r,UI_RADIUS,INK);
        centered_on(r,30,today?PAPER:INK,today?INK:PAPER,number);
    }
}
static void draw_off_default(void) {
    label(48,112,636,38,INK,"页间 Folio");
    panel((EpdRect){48,192,588,824});
    icon((EpdRect){286,396,112,112},FOLIO_ICON_BOOK,INK);
    centered_in((EpdRect){72,572,540,88},40,INK,"把这一页");
    centered_in((EpdRect){72,676,540,88},40,INK,"留给下一次");
    rule_at(294,836,96,RULE);
}
static bool draw_selected_wallpaper(EpdRect rect) {
    folio_wallpaper_image_t image = {0};
    if (folio_storage_wallpaper_cache_load(&image.pixels, &image.width, &image.height)) {
        image.stride = (image.width + 1u) / 2u;
        bool drawn = folio_wallpaper_draw_image(&image, fb(), rect);
        free(image.pixels); // The storage cache returns ordinary malloc-compatible memory.
        return drawn;
    }
    if (folio_power_shutdown_pending()) return false;
    // Old small selections remain readable; never rebuild a large image here.
    char path[256];
    return folio_storage_wallpaper_load_legacy(path, sizeof(path)) &&
        folio_cover_draw_image(path, fb(), rect);
}
static bool draw_selected_overlay(void) {
    uint8_t* pixels = NULL;
    unsigned w = 0, h = 0;
    if (!folio_storage_overlay_cache_load(&pixels, &w, &h)) return false;
    // The page keeps its reading direction. The cover stays upright on the glass.
    bool drawn = !folio_power_shutdown_pending() &&
        folio_gfx_blend_overlay(fb(), pixels, w, h, EPD_ROT_INVERTED_PORTRAIT);
    free(pixels);
    return drawn;
}
static bool draw_lock(bool shutdown) {
    unsigned style=shutdown?FOLIO_OFF_STYLE(&s_settings):FOLIO_LOCK_STYLE(&s_settings);
    epd_set_rotation(style==1?reading_rotation():EPD_ROT_INVERTED_PORTRAIT);
    epd_hl_set_all_white(&s_hw.hl);
    const folio_recent_book_t* recent=folio_activity_recent(s_activity,0);
    const char* path=s_reader?s_current_book:recent?recent->path:NULL;
    const char* title=s_reader?folio_reader_title(s_reader):recent?recent->title:"页间 Folio";
    bool body_drawn=false;
    if(style==1){
        (void)folio_font_set_size(s_font,s_settings.font_size);
        if(s_reader){draw_reader_body(s_reader,path);body_drawn=true;}
        else if(path){
            folio_book_t book={0};snprintf(book.path,sizeof(book.path),"%s",path);
            snprintf(book.title,sizeof(book.title),"%s",title);
            folio_reader_options_t options=reader_options();
            folio_reader_t* preview=folio_reader_open_with_options(&book,s_font,&options);
            if(preview){draw_reader_body(preview,path);folio_reader_discard(preview);body_drawn=true;}
        }
        // A custom design owns the whole canvas. Don't paint a badge over it.
        if (!shutdown && draw_selected_overlay()) return true;
    }
    if(!body_drawn)epd_set_rotation(EPD_ROT_INVERTED_PORTRAIT);
    if(body_drawn){}
    else if(style==0 && path && folio_cover_draw(path,fb(),(EpdRect){70,96,544,936})){}
    else if(shutdown && style==2 && draw_selected_wallpaper((EpdRect){0,0,width(),height()}))return true;
    else if(!shutdown && style==2)draw_lock_time();
    else draw_off_default();
    EpdRect badge={48,height()-112,width()-96,80};folio_gfx_fill_rect(fb(), badge, PAPER);panel(badge);
    icon((EpdRect){72,height()-88,32,32},shutdown?FOLIO_ICON_POWER:FOLIO_ICON_LOCK,INK);
    const char* state=shutdown?"已关机":"已锁屏";
    const char* hint=shutdown?"按电源键开机":"按电源键继续阅读";
    int center=badge.y+badge.height/2;
    label(124,baseline_for_center_y(28,state,center),290,28,INK,state);
    right_label(width()-72,baseline_for_center_y(24,hint,center),24,MUTED,hint);
    return false;
}
static void refresh_lock_preview(void) {
    if(s_view!=VIEW_LOCK_PREVIEW || s_lock_preview_off || FOLIO_LOCK_STYLE(&s_settings)!=2)return;
    uint32_t minute=folio_power_unix_time()/60;
    if(minute==s_lock_preview_minute)return;
    s_lock_preview_minute=minute;int64_t idle=s_last_activity;
    draw_lock(false);present(false);s_last_activity=idle;
}
static void draw_wallpapers(void) {
    if (s_overlay_picker)
        page_header("显示与电源","透明书封","选择透明 PNG，锁屏时叠在阅读正文上");
    else page_header("显示与电源","关机壁纸","PNG / JPG · 最大 32 MiB");
    for(size_t i=0;i<s_wallpaper_count;++i){
        bool selected=!strcmp(s_wallpaper_path,s_file_entries[i].path);
        const char* source=!strncmp(s_file_entries[i].path,FOLIO_PICTURE_ROOT "/",strlen(FOLIO_PICTURE_ROOT "/"))?"picture":"wallpapers";
        char detail[64];uint64_t bytes=s_file_entries[i].bytes;
        if(bytes>=1024u*1024u)snprintf(detail,sizeof(detail),"%s · %llu.%u MiB",source,
            (unsigned long long)(bytes/(1024u*1024u)),(unsigned)((bytes%(1024u*1024u))*10u/(1024u*1024u)));
        else snprintf(detail,sizeof(detail),"%s · %llu KiB",source,(unsigned long long)((bytes+1023u)/1024u));
        resource_row(list_row_rect(i),s_file_entries[i].name,detail,selected,NULL);
        ui_list_separator(i,i+1<s_wallpaper_count);
    }
    if (s_overlay_picker && !s_wallpaper_count) {
        empty_state(FOLIO_ICON_IMAGE,"添加一张透明书封","将透明 PNG 上传到 picture 目录");
        centered_in((EpdRect){64,676,556,56},24,MUTED,"建议尺寸 684 × 1216 · 最大 32 MiB");
        centered_in((EpdRect){64,766,556,56},24,MUTED,"未选择书封时保留阅读正文");
    } else if(!s_wallpaper_count){
        empty_state(FOLIO_ICON_IMAGE,"放入一张喜欢的图片","支持无线传书 · 上传到 picture");
        centered_in((EpdRect){64,676,556,56},26,MUTED,"PNG / JPG ≤ 32 MiB · 最多 3200 万像素");
        centered_in((EpdRect){64,736,556,48},24,MUTED,"最长边 8192 · 选择时自动适配屏幕");
        centered_in((EpdRect){64,824,556,56},24,MUTED,"未选择图片时使用 Folio 默认画面");
    }
    if (s_overlay_picker && s_wallpaper_path[0])
        action((EpdRect){48,996,588,76},"取消书封，保留正文",false);
    ui_list_end(s_wallpaper_page,s_wallpaper_total);
}
#include "folio_manage_ui.inc"
static bool apply_pending_reflow(bool feedback) {
    if(!s_reflow_pending || !s_reader)return s_reflow_pending=false,true;
    s_reflow_pending=false;
    if(feedback && folio_reader_page_number(s_reader)>8)show_busy("正在重新排版");
    (void)folio_font_set_size(s_font,s_settings.font_size);
    folio_reader_options_t options=reader_options();
    s_reflow_pending=!folio_reader_set_options(s_reader,&options);
    return !s_reflow_pending;
}
static void show_view(view_t view,bool full) {
    if(view!=VIEW_READING)s_reader_notice=NULL;
    if(view!=VIEW_READING)s_note_open=false;
    if(s_reflow_pending && (view==VIEW_READING || view==VIEW_TOOLS || view==VIEW_TOC || view==VIEW_BOOKMARKS) &&
       !apply_pending_reflow(true)) {
        snprintf(s_error,sizeof(s_error),"%s","这次排版调整未能应用，请重试。");
        s_error_return=VIEW_READING; view=VIEW_ERROR; full=true;
    }
    if(folio_power_shutdown_pending()){emergency_shutdown();return;}
    if(s_view==VIEW_WEREAD && view!=VIEW_WEREAD &&
       !folio_weread_stop()){
        s_wr_leaving=true;s_wr_target=view;return;
    }
    if (s_view == VIEW_TRANSFER && view != VIEW_TRANSFER && !stop_transfer()) {
        defer_transfer_exit(view);
        return;
    }
    if (view != VIEW_TRANSFER) s_transfer_exit_retry = 0;
    // Local file deletion invalidates at commit. Browsing tools is read-only.
    if (view == VIEW_TRANSFER || view == VIEW_WEREAD) s_library_fresh = false;
    activity_track(false,false);
    if(!s_reader && (view==VIEW_WR_NOTES || view==VIEW_READING || view==VIEW_TOOLS || view==VIEW_TOC || view==VIEW_BOOKMARKS || view==VIEW_JUMP || view==VIEW_BOOKMARK_DELETE)) view=VIEW_LIBRARY;
    if (view == VIEW_OFF_CONFIRM && s_view != VIEW_OFF_CONFIRM)
        s_power_return = s_view == VIEW_TRANSFER ? VIEW_SYSTEM : s_view;
    if((s_view==VIEW_TOC || s_view==VIEW_JUMP || s_view==VIEW_BOOKMARKS) && view==VIEW_READING)s_reader_cover=false;
    bool defer_covers = (s_view != view && (s_view == VIEW_SYSTEM || s_view == VIEW_HOME ||
        s_view == VIEW_LIBRARY || s_view == VIEW_DEVICE || s_view == VIEW_HOME_SETTINGS)) ||
        (view == VIEW_LIBRARY && s_view == VIEW_LIBRARY && !full);
    if (view != s_view && s_shelf_touch.touched) {
        s_shelf_touch=(cst836u_touch_t){0};
        s_ignore_until_release=true;
    }
    s_view=view;
    epd_set_rotation(view==VIEW_READING || view==VIEW_TOOLS ? reading_rotation() : EPD_ROT_INVERTED_PORTRAIT);
    s_rail_clock_visible=false;
    if (view == VIEW_TRANSFER && s_transfer_exit_retry) {
        memset(&s_transfer_status, 0, sizeof(s_transfer_status));
        epd_hl_set_all_white(&s_hw.hl);
        icon((EpdRect){310,440,64,64},FOLIO_ICON_WIFI,INK);
        if (s_font) {
            centered(342,596,588,38,INK,"正在关闭无线传书");
            centered(342,662,588,26,MUTED,"请稍候，不要拔卡");
        } else ascii_centered_in((EpdRect){48,540,588,96},3,"STOPPING WI-FI TRANSFER");
    } else if(!s_font && view==VIEW_OFF_CONFIRM) {
        epd_hl_set_all_white(&s_hw.hl); folio_gfx_text(fb(),48,156,3,"POWER OFF?",INK);
        folio_gfx_text(fb(),48,268,2,"PRESS POWER TO START AGAIN",INK);
        panel((EpdRect){48,984,588,96}); ascii_centered_in((EpdRect){48,984,588,96},2,"CANCEL");
        selected_panel(done_rect(),true); ascii_centered_in(done_rect(),3,"POWER OFF");
    } else if(!s_font && view==VIEW_TRANSFER)draw_transfer_ascii();
    else if(!s_font && (view==VIEW_FORMAT_CONFIRM || view==VIEW_FORMAT_FINAL))draw_format_ascii(view==VIEW_FORMAT_FINAL);
    else if(!s_font && view==VIEW_ERROR) {
        epd_hl_set_all_white(&s_hw.hl);folio_gfx_text(fb(),48,180,3,"OPERATION FAILED",INK);
        folio_gfx_text(fb(),48,360,2,"RETRY OR RESTART THE DEVICE",INK);
        selected_panel(done_rect(),true);ascii_centered_in(done_rect(),3,"TRY AGAIN");
    }
    else if(!s_font) draw_missing_font();
    else switch(view) {
        case VIEW_HOME:draw_home(defer_covers);break; case VIEW_HOME_SETTINGS:draw_home_settings();break;
        case VIEW_LIBRARY:draw_library(defer_covers);break; case VIEW_READING:draw_reader();break;
        case VIEW_LOCK_PREVIEW:s_lock_preview_minute=folio_power_unix_time()/60;draw_lock(s_lock_preview_off);break;
        case VIEW_WALLPAPERS:draw_wallpapers();break;
        case VIEW_TOOLS:draw_tools();break; case VIEW_TOC:draw_contents(false);break;
        case VIEW_BOOKMARKS:draw_contents(true);break; case VIEW_SETTINGS:draw_settings();break;
        case VIEW_FONTS:draw_fonts();break; case VIEW_SYSTEM:draw_system();break;
        case VIEW_JUMP:draw_jump();break; case VIEW_OFF_CONFIRM:draw_confirmation(false);break;
        case VIEW_BOOKMARK_DELETE:draw_confirmation(true);break;
        case VIEW_CATALOG:draw_catalog();break;case VIEW_DEVICE:draw_device();break;
        case VIEW_TRANSFER:draw_transfer();break;case VIEW_STORAGE:draw_storage();break;
        case VIEW_FILES:draw_files();break;case VIEW_FILE_ACTION:draw_file_action();break;
        case VIEW_DELETE_CONFIRM:draw_delete_confirmation();break;
        case VIEW_FORMAT_CONFIRM:draw_format_confirmation(false);break;
        case VIEW_FORMAT_FINAL:draw_format_confirmation(true);break;
        case VIEW_UPDATE:draw_update();break;
        case VIEW_WR_NOTES:draw_marks();break;
        case VIEW_WEREAD:draw_weread();break;
        case VIEW_WIFI:draw_wifi();break;case VIEW_WIFI_EDIT:draw_wifi_edit();break;
        case VIEW_TIME:draw_time();break;case VIEW_TIME_EDIT:draw_time_edit();break;
        case VIEW_ERROR:
            page_header("返回","没能完成这一步",NULL); panel((EpdRect){48,280,588,624}); icon((EpdRect){310,336,64,64},FOLIO_ICON_WARNING,INK);
            paragraph(72,504,612,32,52,6,INK,s_error); action(done_rect(),"知道了",true);break;
    }
    if(view==VIEW_LOCK_PREVIEW && folio_power_shutdown_pending()){emergency_shutdown();return;}
    // Previews flash the panel clean once, as the real lock/off screens do.
    if(view==VIEW_LOCK_PREVIEW)present_frame(true,true);
    else if(view==VIEW_READING && s_page_turn_pending && !full)present_reader_turn(s_page_turn_next);
    else present(full);
    if(s_font)(void)folio_font_set_size(s_font,s_settings.font_size);
    if(view==VIEW_READING) {activity_record_book();activity_track(true,false);}
}
