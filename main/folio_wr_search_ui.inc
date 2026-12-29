// Shared search / note editor. No network traffic on keystrokes, candidate
// paging or scope changes. The local catalog and Wi-Fi keyboard are separate.
#include "folio_ime.h"
static folio_ime_t s_wr_ime;
static unsigned s_wr_scope;
static void wr_note_submit(const char* text);
static EpdRect wr_scope_rect(unsigned i) { return (EpdRect){48 + (int)i * 150, 232, 138, 84}; }
static EpdRect wr_ime_mode(void) { return (EpdRect){48, 440, 164, 76}; }
static EpdRect wr_ime_option(unsigned i) { return (EpdRect){48 + (int)i * 74, 528, 70, 88}; }
static const char wr_punctuation[] = ",.!?:;";
static bool wr_ime_ready(void) { return !s_wr_ime.pending[0]; }
static void wr_ime_reset(bool chinese) {
    s_wr_search_keys = 0;
    folio_ime_reset(&s_wr_ime, chinese);
}
static bool wr_search_all(void) {
    return !s_wr_scope && !s_wr_query[0] && s_wr_status.query[0];
}
static bool wr_search_enabled(void) {
    return wr_ime_ready() && (s_wr_query[strspn(s_wr_query," ")] || wr_search_all());
}
static void wr_search_submit(void) {
    const char* name = wr_search_all() ? "显示全部" : s_wr_scope ? "联网搜索" : "搜索书架";
    wr_btn(done_rect(), name, true, wr_search_enabled());
}
static void wr_ime_field(const char* text, bool note) {
    EpdRect box = note ? (EpdRect){48,244,588,184} : (EpdRect){48,338,588,90};
    folio_gfx_round_rect(fb(), box, 12, UI_BORDER, 2);
    const int left = note ? 70 : 118, right = 612, size = note ? 28 : 32;
    int baseline = note ? 286 : 395;
    if (!note) {
        folio_gfx_circle(fb(),83,379,13,MUTED,3);
        folio_gfx_line(fb(),93,389,104,400,MUTED,3);
    }
    if (!*text) {
        label(left+10,baseline,right,size,RULE,note ? "写下你的想法" : "输入书名或作者");
        folio_gfx_fill_rect(fb(),(EpdRect){left,baseline-size+3,2,size+3},INK);
        return;
    }
    // A note wraps from the beginning so typing never shifts a completed
    // line. Retain only its last four rows and the final caret position.
    (void)folio_font_set_size(s_font,size);
    const char* rows[4]={text};
    unsigned row=0;
    int used=0;
    const char* p=text;
    if (note) {
        while (*p) {
            const char* start=p;
            uint32_t cp=folio_utf8_next(&p);
            int w=cp=='\n' ? 0 : folio_font_advance(s_font,cp,0);
            if (cp=='\n' || used+w>right-left) {
                rows[++row%4]=cp=='\n' ? p : start;
                used=0;
            }
            used+=w;
        }
        unsigned first=row>3 ? row-3 : 0;
        if (first) folio_gfx_fill_rect(fb(),(EpdRect){56,260,3,18},RULE);
        for (unsigned i=first;i<=row;++i) {
            baseline=286+37*(int)(i-first);
            const char* start=rows[i%4];
            const char* end=i==row ? p : rows[(i+1)%4];
            // Terminate at the real line break to prevent label() eliding
            // the last glyph of a naturally wrapped row.
            char line[256];
            size_t n=(size_t)(end-start);
            if (n<sizeof(line)) {
                memcpy(line,start,n);
                line[n]=0;
                label(left,baseline,right,size,INK,line);
            } else label(left,baseline,right,size,INK,start);
        }
    } else {
        // Horizontal scroll for a long title, never split a UTF-8 character.
        p=text+strlen(text);
        while (p>text) {
            const char* start=p;
            do { --start; } while (start>text && ((unsigned char)*start&0xc0)==0x80);
            const char* next=start;
            int w=folio_font_advance(s_font,folio_utf8_next(&next),0);
            if (used+w>right-left) break;
            p=start;
            used+=w;
        }
        label(left,baseline,right,size,INK,p);
    }
    folio_gfx_fill_rect(fb(),(EpdRect){left+used+3,baseline-size+3,2,size+3},INK);
}
static void wr_ime_strip(void) {
    const bool pending=!wr_ime_ready(), zh=s_wr_ime.chinese;
    label(48,488,208,26,pending?RULE:INK,zh ? "切换英文" : "切换拼音");
    folio_gfx_fill_rect(fb(),(EpdRect){184,463,1,30},RULE);
    if (s_wr_ime.full) right_label(636,488,25,INK,"输入已满，请先退格");
    else if (pending) {
        label(210,489,416,32,INK,s_wr_ime.pending);
        if (s_wr_ime.count) {
            char page[52];
            snprintf(page,sizeof(page),"点字选入   %u / %u",s_wr_ime.page+1,
                     (s_wr_ime.count+FOLIO_IME_CHOICES-1)/FOLIO_IME_CHOICES);
            right_label(636,488,24,MUTED,page);
        }
    } else right_label(636,488,24,MUTED,zh ? "逐字输入拼音，ü 用 v" : "英文、数字与符号");
    rule_at(48,523,588,RULE);
    rule_at(48,621,588,RULE);
    if (pending && !s_wr_ime.count) {
        centered_in((EpdRect){48,528,588,88},26,MUTED,"继续拼写，或退格修改");
        return;
    }
    const char* zh_marks[]={"，","。","！","？","：","；"};
    for (unsigned i=0;i<FOLIO_IME_CHOICES;++i) {
        char value[4]={wr_punctuation[i],0};
        if (pending && !folio_ime_candidate(&s_wr_ime,i,value)) break;
        EpdRect option=wr_ime_option(i+1);
        if (i) folio_gfx_fill_rect(fb(),(EpdRect){option.x-2,560,1,24},0xc0);
        centered_in(option,pending?39:34,INK,!pending && zh ? zh_marks[i] : value);
    }
    if (pending) {
        icon((EpdRect){67,556,32,32}, FOLIO_ICON_CHEVRON_LEFT, s_wr_ime.page ? INK : RULE);
        icon((EpdRect){585,556,32,32}, FOLIO_ICON_CHEVRON_RIGHT,
             (s_wr_ime.page+1)*FOLIO_IME_CHOICES<s_wr_ime.count ? INK : RULE);
    }
}
static void wr_keyboard(void) {
    const char* letters=keyboard_letters(s_wr_search_keys);
    for (unsigned i=0;i<26;++i) {
        EpdRect key=catalog_key(i);
        char name[2]={letters[i],0};
        // A common baseline keeps ascenders and descenders aligned.
        centered(key.x+key.width/2,key.y+58,key.width,38,INK,name);
        if (i && i!=10 && i!=19)
            folio_gfx_fill_rect(fb(),(EpdRect){key.x-3,key.y+33,1,26},0xc0);
    }
    rule_at(48,738,588,0xc0);
    rule_at(80,842,524,0xc0);
    const unsigned mode=s_wr_search_keys;
    const char* controls[]={"空格","退格","清空",mode<2?"123":"ABC",
                            mode==0?"大写":mode==1?"小写":mode==2?"#+=":"123"};
    for (unsigned i=26;i<31;++i) {
        EpdRect r=catalog_key(i);
        r.y+=5;r.height-=10;
        if (i==26) {
            folio_gfx_round_rect(fb(),r,10,RULE,2);
            centered_in(r,26,MUTED,controls[0]);
        } else {
            folio_gfx_fill_round_rect(fb(),r,10,0xe0);
            centered_on(r,25,INK,0xe0,controls[i-26]);
        }
    }
}
static void wr_ime_draw(const char* text, bool note) {
    wr_ime_field(text,note);
    wr_ime_strip();
    wr_keyboard();
}
static bool wr_ime_tap(int x, int y, char* text, size_t capacity, bool note) {
    const size_t length=strlen(text);
    const unsigned page=s_wr_ime.page;
    const bool full=s_wr_ime.full, chinese=s_wr_ime.chinese;
    const bool can_submit=note ? (wr_ime_ready() && text[0]) : wr_search_enabled();
    const bool all=!note && wr_search_all();
    bool redraw_keys = false;
    const size_t prior = strlen(s_wr_ime.pending);
    if (hit(wr_ime_mode(), x, y)) {
        if (!wr_ime_ready()) return true;
        redraw_keys = s_wr_search_keys != 0;
        wr_ime_reset(!s_wr_ime.chinese);
    } else if (y >= 528 && y < 616) {
        unsigned i = 0;
        while (i < 8 && !hit(wr_ime_option(i), x, y)) ++i;
        if (i == 8) return false;
        if (!i || i == 7) folio_ime_turn(&s_wr_ime, i ? 1 : -1);
        else if (wr_ime_ready()) folio_ime_key(&s_wr_ime, text, capacity, wr_punctuation[i - 1]);
        else folio_ime_pick(&s_wr_ime, text, capacity, i - 1);
    } else {
        unsigned i = 0;
        while (i < 31 && !hit(catalog_key(i), x, y)) ++i;
        if (i == 31) return false;
        if (i == 28) {
            if (wr_ime_ready()) text[0] = 0;
            folio_ime_reset(&s_wr_ime, s_wr_ime.chinese);
        } else if (i == 29 || i == 30) {
            if (!wr_ime_ready()) return true;
            if (i == 29) s_wr_search_keys = s_wr_search_keys < 2 ? 2 : 0;
            else s_wr_search_keys ^= 1;
            redraw_keys = true;
        } else {
            char key = i == 27 ? '\b' : i == 26 ? ' ' : keyboard_letters(s_wr_search_keys)[i];
            folio_ime_key(&s_wr_ime, text, capacity, key);
        }
    }
    // The built-in fallback face covers fewer Hanzi than the full resources.
    // Never offer an unrenderable glyph as a selectable question mark.
    if (prior != strlen(s_wr_ime.pending) && s_wr_ime.count) {
        unsigned kept = 0;
        for (unsigned i = 0; i < s_wr_ime.count; ++i) {
            uint16_t cp = s_wr_ime.candidates[i];
            if (folio_font_has_glyph(s_font, cp)) s_wr_ime.candidates[kept++] = cp;
        }
        s_wr_ime.count = kept;
    }
    // Restrict a keystroke to changed content. Candidate paging never
    // touches the editing area, keys, or the primary action.
    const bool field=length!=strlen(text);
    const bool strip=prior!=strlen(s_wr_ime.pending) || page!=s_wr_ime.page ||
                     full!=s_wr_ime.full || chinese!=s_wr_ime.chinese;
    const bool enabled=note ? (wr_ime_ready() && text[0]) : wr_search_enabled();
    const bool footer=can_submit!=enabled || (!note && all!=wr_search_all());
    if (!field && !strip && !redraw_keys && !footer) return true;
    int top=field ? (note?244:338) : strip ? 440 : 640;
    int bottom=redraw_keys ? 1044 : strip ? 624 : 428;
    EpdRect dirty={24,top,636,bottom-top};
    folio_gfx_fill_rect(fb(),dirty,PAPER);
    if (field) wr_ime_field(text,note);
    if (strip || (field && redraw_keys)) wr_ime_strip();
    if (redraw_keys) wr_keyboard();
    if (footer) {
        folio_gfx_fill_rect(fb(),done_rect(),PAPER);
        if (note) wr_note_submit(text);
        else wr_search_submit();
        dirty.height=done_rect().y+done_rect().height-dirty.y;
    }
    present_region(dirty);
    return true;
}
static void wr_search_begin(void) {
    s_wr_scope=s_wr_status.search_scope;
    wr_ime_reset(s_wr_scope!=0);
}
static void wr_search_tabs(void) {
    const char* names[]={"云书架","全站","出版书","网文"};
    rule_at(48,313,588,RULE);
    for (unsigned i=0;i<4;++i) {
        const bool selected=s_wr_scope==i;
        EpdRect r=wr_scope_rect(i);
        centered_in(r,30,selected?INK:MUTED,names[i]);
        if (selected)
            folio_gfx_fill_rect(fb(),(EpdRect){r.x+(r.width-98)/2,310,98,5},INK);
    }
}
static void wr_search_draw(void) {
    wr_head("查找书籍","按书名或作者查找，云书架也支持拼音");
    wr_search_tabs();
    wr_ime_draw(s_wr_query,false);
    wr_search_submit();
}
static void wr_search_tap(int x,int y) {
    if (hit(done_rect(),x,y)) {
        if (!wr_search_enabled()) return;
        if (folio_weread_command(FOLIO_WR_SEARCH,s_wr_scope,s_wr_query)) {
            s_wr_searching=false;
            show_view(VIEW_WEREAD,false);
        }
        return;
    }
    for (unsigned i=0;i<4;++i) if (hit(wr_scope_rect(i),x,y)) {
        if (s_wr_scope==i) return;
        const bool shelf_change=!i || !s_wr_scope;
        const bool reset=wr_ime_ready() && shelf_change;
        const bool keys=reset && s_wr_search_keys!=0;
        if (reset) wr_ime_reset(i!=0);
        s_wr_scope=i;
        folio_gfx_fill_rect(fb(),(EpdRect){48,232,588,84},PAPER);
        wr_search_tabs();
        if (reset) {
            folio_gfx_fill_rect(fb(),(EpdRect){24,440,636,184},PAPER);
            wr_ime_strip();
        }
        if (keys) {
            folio_gfx_fill_rect(fb(),(EpdRect){24,640,636,404},PAPER);
            wr_keyboard();
        }
        if (shelf_change) {
            folio_gfx_fill_rect(fb(),done_rect(),PAPER);
            wr_search_submit();
            present_region((EpdRect){24,232,636,960});
        } else present_region((EpdRect){48,232,588,84});
        return;
    }
    (void)wr_ime_tap(x,y,s_wr_query,sizeof(s_wr_query),false);
}
