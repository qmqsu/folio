// Native e-paper flow: static QR, explicit sync direction, no animation/poll redraw.
static EpdRect wr_left(int y){return (EpdRect){48,y,280,96};}
static EpdRect wr_right(int y){return (EpdRect){356,y,280,96};}
static EpdRect wr_secondary(void){return (EpdRect){48,984,588,96};}
static EpdRect wr_download_button(void){
    return s_wr_status.can_read ? reading_choice(984,2) : wr_secondary();
}
static EpdRect wr_repair_button(void){return (EpdRect){448,872,188,96};}
static bool wr_can_repair(void){
    return s_wr_status.state==FOLIO_WR_BOOK && s_wr_status.can_read && s_wr_status.downloaded &&
           s_wr_status.item_count && !s_wr_status.busy;
}
static EpdRect wr_digit(unsigned i){return (EpdRect){48+(int)(i%3)*200,440+(int)(i/3)*112,188,96};}
static bool wr_can_relogin(void) {
    return !s_wr_status.busy && !s_wr_leaving &&
        (s_wr_status.login_required || s_wr_status.state==FOLIO_WR_SHELF);
}
// Metadata and input share the same definition of visible text.
static const char* wr_text_or(const char* text, const char* fallback) {
    while (*text) {
        const char* start = text;
        uint32_t cp = folio_utf8_next(&text);
        if (cp > ' ' && cp != 0xa0 && cp != 0x3000) return start;
    }
    return fallback;
}
static int wr_paragraph(int x,int baseline,int right,int size,int leading,unsigned lines,uint8_t color,const char* value) {
    return paragraph(x,baseline,right,size,leading,lines,color,value);
}
static void wr_message(int y,unsigned lines,const char* value){wr_paragraph(72,y,612,26,42,lines,MUTED,value);}
// The shelf and results remember their own layout for this boot.
static bool s_wr_list[2]={false,true};
static bool s_wr_account_open;
static bool wr_filtered(void){return s_wr_status.search_scope || s_wr_status.query[0];}
static bool wr_list_view(void){return s_wr_list[wr_filtered()?1:0];}
static EpdRect wr_menu(void){return (EpdRect){508,92,140,96};}
static EpdRect wr_layout(void){return (EpdRect){352,92,152,96};}
static EpdRect wr_search_target(bool global){return global?wr_left(194):wr_right(194);}
static EpdRect wr_search_edit(void){return (EpdRect){48,194,588,96};}
static EpdRect wr_more(void){return (EpdRect){416,984,220,96};}
static EpdRect wr_account(unsigned i){return (EpdRect){48,286+160*(int)i,588,152};}
static EpdRect wr_row(unsigned i){
    if(s_wr_status.state==FOLIO_WR_BOOK)return (EpdRect){48,284+(int)i*97,588,96};
    if(wr_list_view())return (EpdRect){48,302+(int)i*112,588,112};
    return (EpdRect){48+(int)(i%3)*206,320+(int)(i/3)*336,176,320};
}
static void wr_head(const char* title,const char* subtitle){
    epd_hl_set_all_white(&s_hw.hl);rail(s_wr_leaving?NULL:"返回");
    label(48,148,636,48,INK,title);
    if(subtitle && *subtitle)label(48,199,636,26,MUTED,subtitle);
}
static void wr_btn(EpdRect r,const char* text,bool enabled){
    EpdRect content={r.x+10,r.y,r.width-20,r.height};
    folio_gfx_fill_round_rect(fb(),r,UI_RADIUS,PAPER);
    panel_state(r,false,enabled);
    centered_in(content,30,enabled?INK:RULE,text);
}
static void wr_link(EpdRect r,const char* text,bool enabled){
    centered_in(r,28,enabled?INK:RULE,text);
}
static void wr_pager(size_t page,size_t count,size_t per){
    if(count>per)draw_page_bar(page,1+(count-1)/per,false,s_view==VIEW_WEREAD);
}
// A full status includes six titles and paths. Keep just one scratch copy on
// the UI task, off the stack, including for debug status and privacy checks.
static folio_weread_status_t s_wr_sample;
static bool s_wr_jump;
static unsigned s_wr_number;
static unsigned wr_pages(void){
    return (unsigned)((s_wr_status.count+FOLIO_WR_PAGE_SIZE-1)/FOLIO_WR_PAGE_SIZE);
}
static void wr_number_pad(bool has_input, bool allow_digits){
    const char* keys[]={"1","2","3","4","5","6","7","8","9","清空","0","退格"};
    for(unsigned i=0;i<12;i++){
        EpdRect r=wr_digit(i);
        bool edit=i==9 || i==11;
        bool enabled=!s_wr_status.busy && (edit?has_input:allow_digits);
        folio_gfx_fill_rect(fb(),r,PAPER);
        centered_in(r,edit?28:40,enabled?INK:RULE,keys[i]);
        if(i<9)rule_at(r.x+12,r.y+104,r.width-24,RULE);
    }
}
static bool wr_number_valid(void){return s_wr_number && s_wr_number<=wr_pages();}
static void wr_jump_field(void){
    EpdRect r={48,260,588,148};
    folio_gfx_fill_rect(fb(),r,PAPER);
    char input[60];
    if(s_wr_number)snprintf(input,sizeof(input),"%u",s_wr_number);
    centered_in(r,s_wr_number?56:32,s_wr_number?INK:MUTED,s_wr_number?input:"输入页码");
    rule_at(48,404,588,INK);
}
static void wr_jump_warning(void){
    folio_gfx_fill_rect(fb(),(EpdRect){48,932,588,96},PAPER);
    if(s_wr_number>wr_pages())centered_in((EpdRect){48,932,588,96},28,INK,"超过总页数，请重新输入");
}
static void wr_jump_draw(void){
    char range[88];
    snprintf(range,sizeof(range),"当前第 %u 页    共 %u 页",(unsigned)s_wr_status.page+1,wr_pages());
    wr_head("跳转到指定页",range);
    wr_number_pad(s_wr_number!=0,s_wr_number<10000);
    wr_jump_field();wr_jump_warning();wr_btn(done_rect(),"跳转",wr_number_valid());
}
static void wr_jump_tap(int x,int y){
    if(hit(done_rect(),x,y)){
        if(!wr_number_valid())return;
        if(s_wr_number==s_wr_status.page+1){
            s_wr_jump=false;show_view(VIEW_WEREAD,false);
        }else if(folio_weread_command(FOLIO_WR_PAGE,s_wr_number-1,NULL))s_wr_jump=false;
        return;
    }
    for(unsigned i=0;i<12;i++)if(hit(wr_digit(i),x,y)){
        unsigned old=s_wr_number;
        bool valid=wr_number_valid(),overflow=old>wr_pages();
        if(i==9)s_wr_number=0;
        else if(i==11)s_wr_number/=10;
        else if(old<10000)s_wr_number=10*old+(i==10?0:i+1);
        if(old==s_wr_number)return;
        wr_jump_field();
        EpdRect dirty={48,260,588,148};
        if((old==0)!=(s_wr_number==0) || (old<10000)!=(s_wr_number<10000)){
            wr_number_pad(s_wr_number!=0,s_wr_number<10000);
            dirty.height=wr_digit(11).y+wr_digit(11).height-dirty.y;
        }
        present_region(dirty);
        if(overflow!=(s_wr_number>wr_pages())){wr_jump_warning();present_region((EpdRect){48,932,588,96});}
        if(valid!=wr_number_valid()){
            folio_gfx_fill_rect(fb(),done_rect(),PAPER);
            wr_btn(done_rect(),"跳转",wr_number_valid());present_region(done_rect());
        }
        return;
    }
}
#include "folio_wr_search_ui.inc"
#include "folio_wr_sync_ui.inc"
static bool s_wr_details;
static void wr_clear_selection(void) {
    s_wr_aux=s_wr_confirm=0;
    s_wr_jump=s_wr_account_open=s_wr_remove_note=s_wr_private_note=s_wr_details=false;
    memset(s_wr_upload,0,sizeof(s_wr_upload));
}
static bool wr_has_details(void) {
    return s_wr_status.state==FOLIO_WR_BOOK && s_wr_status.search_scope &&
        !s_wr_status.busy && !s_wr_leaving;
}
static void wr_progress(int y,uint32_t done,uint32_t total){
    folio_gfx_fill_rect(fb(),(EpdRect){48,y,588,6},0xD0);
    if(!total || !done)return;
    int filled=done>=total?588:(int)((uint64_t)588*done/total);
    folio_gfx_fill_rect(fb(),(EpdRect){48,y,filled?filled:1,6},INK);
}
static EpdRect wr_cover_area(unsigned i){
    EpdRect r=wr_row(i);
    return wr_list_view()?(EpdRect){r.x,r.y+11,66,90}:(EpdRect){r.x+6,r.y,164,212};
}
static unsigned s_wr_cover_retry, s_wr_cover_decode_failed;
static void wr_cover(EpdRect r,const char* path,unsigned slot){
    const unsigned bit=1u<<slot;
    s_wr_cover_retry&=~bit;
    folio_gfx_fill_rect(fb(),r,PAPER);
    if(path && *path && folio_storage_lock(60)){
        bool drawn=folio_cover_draw_image_fit(path,fb(),r);
        folio_storage_unlock();
        if(drawn){
            s_wr_cover_decode_failed&=~bit;
            folio_gfx_round_rect(fb(),r,1,RULE,1);
            return;
        }
        // A validated thumbnail may still fail while TLS owns the heap.
        // Retry the local file once on the next UI tick, without a new request.
        if(!(s_wr_cover_decode_failed&bit))s_wr_cover_retry|=bit;
        s_wr_cover_decode_failed|=bit;
    }
    else if(path && *path)s_wr_cover_retry|=bit;
    // A neutral spine marks missing artwork. The title is always real text.
    int spine=r.width/12,size=r.width*2/5;
    const uint8_t cover_paper=0xE0;
    folio_gfx_fill_rect(fb(),r,cover_paper);
    folio_gfx_fill_rect(fb(),(EpdRect){r.x+spine,r.y,2,r.height},RULE);
    EpdRect symbol={r.x+(r.width+spine-size)/2,r.y+(r.height-size)/2,size,size};
    folio_gfx_icon_on(fb(),symbol,FOLIO_ICON_BOOK,UI_BORDER,cover_paper);
    folio_gfx_round_rect(fb(),r,1,RULE,1);
}
// Balance the two lines at a token boundary. Keep a closing mark with the
// preceding word. A long edition suffix should not hide the book's title.
static void wr_grid_title(EpdRect r,const char* text){
    const int size=26,wide=r.width;
    int total=text_width(size,text);
    if(total<=wide){
        centered_in((EpdRect){r.x,r.y+220,wide,64},size,INK,text);return;
    }
    const char* cut=text;
    int used=0,best=wide*3;
    for(const char* p=text;*p && *p!='\n';){
        int n=0;const char* next=ui_token(p,wide,&n);
        if(next<=p || used+n>wide)break;
        used+=n;
        int cost=abs(total-2*used);
        if(total-used>wide)cost+=wide;
        if(!strncmp(next,"（",strlen("（")))cost-=wide;
        if(!strncmp(p,"（",strlen("（")))cost+=wide;
        if(cost<best || cut==text){best=cost;cut=next;}
        p=next;
    }
    char first[sizeof(s_wr_status.items[0].title)];
    size_t bytes=(size_t)(cut-text);
    if(bytes>=sizeof(first)) {
        book_title((EpdRect){r.x,r.y+220,wide,64},size,text,true);
        return;
    }
    memcpy(first,text,bytes);first[bytes]=0;
    centered_in((EpdRect){r.x,r.y+220,wide,32},size,INK,first);
    centered_in((EpdRect){r.x,r.y+252,wide,32},size,INK,wr_text_or(cut,""));
}
static void wr_draw_shelf(void){
    bool filter=wr_filtered();
    bool list=wr_list_view();
    epd_hl_set_all_white(&s_hw.hl);rail("返回");
    const char* heading=filter?"书架搜索":"云书架";
    if(s_wr_status.search_scope){
        const char* scope=s_wr_status.search_scope==2?"出版书":s_wr_status.search_scope==3?"网文":"全站搜书";
        heading=wr_text_or(s_wr_status.title,scope);
    }
    label(48,154,342,filter ? 44 : 46,INK,heading);
    if (!filter) setting_divider(505,118,44);
    icon_label(wr_layout(),list?FOLIO_ICON_GRID:FOLIO_ICON_LIST,32,26,INK,list?"封面":"列表");
    if(filter)wr_link(wr_menu(),"回书架",true);
    else icon_label(wr_menu(),FOLIO_ICON_ACCOUNT,32,26,INK,"账号");
    if(filter){
        EpdRect field=wr_search_edit();
        const char* change="修改搜索";
        int center=field.y+field.height/2;
        panel(field);
        label(72,baseline_for_center_y(32,s_wr_status.query,center),612-text_width(26,change)-16,32,INK,s_wr_status.query);
        right_label(612,baseline_for_center_y(26,change,center),26,MUTED,change);
    }else{
        panel(wr_search_edit());
        setting_divider(342,214,56);
        icon_label(wr_search_target(true), FOLIO_ICON_SEARCH, 36, 30, INK, "全站搜书");
        icon_label(wr_search_target(false), FOLIO_ICON_SHELF, 36, 30, INK, "搜书架");
    }
    for(unsigned i=0;i<s_wr_status.item_count;i++){
        const folio_weread_item_t* item=&s_wr_status.items[i];
        EpdRect r=wr_row(i);
        const char* title=wr_text_or(item->title,"书名未知");
        const char* author=wr_text_or(item->subtitle,"作者未知");
        wr_cover(wr_cover_area(i),item->cover_path,i);
        if(list){
            label(138,baseline_for_center_y(32,title,r.y+36),596,32,INK,title);
            label(138,baseline_for_center_y(24,author,r.y+78),596,24,MUTED,author);
            icon((EpdRect){612,r.y+44,24,24},FOLIO_ICON_CHEVRON_RIGHT,MUTED);
            if(i+1<s_wr_status.item_count)rule_at(138,r.y+111,498,RULE);
        }else{
            wr_grid_title(r,title);
            centered_in((EpdRect){r.x,r.y+286,r.width,34},22,MUTED,author);
        }
    }
    if(!s_wr_status.item_count){
        icon((EpdRect){294,460,96,96},FOLIO_ICON_BOOK,MUTED);
        centered_in((EpdRect){48,590,588,68},36,INK,filter?"没有匹配的书":"书架为空");
        wr_message(738,4,wr_text_or(s_wr_status.message,filter?"请换个书名或作者。":"可先在微信读书添加书籍。"));
    }
    char count[48];
    snprintf(count,sizeof(count),s_wr_status.search_scope?"已显示 %u 本":"共 %u 本",(unsigned)s_wr_status.count);
    if(!s_wr_status.item_count)count[0]=0;
    const char* note=s_wr_status.message;
    if(filter && (!s_wr_status.search_scope || !strcmp(note,s_wr_status.query)))note="";
    if(!strncmp(note,"最近阅读优先",strlen("最近阅读优先")))note="最近阅读优先";
    if(!strncmp(note,"上次同步的书架",strlen("上次同步的书架")))note="上次同步的书架";
    if(s_wr_status.item_count && *note){
        int right=filter && !s_wr_status.search_more?636:wr_more().x-12;
        label(48,1021,right,26,INK,count);label(48,1063,right,24,MUTED,note);
    }else label(48,1042,410,26,MUTED,count);
    if(!filter)icon_label(wr_more(),FOLIO_ICON_REFRESH,32,27,INK,"刷新书架");
    else if(s_wr_status.search_more)wr_btn(wr_more(),"加载更多",true);
    wr_pager(s_wr_status.page,s_wr_status.count,FOLIO_WR_PAGE_SIZE);
}
static void wr_draw_account(void){
    wr_head("账号管理","微信读书");
    rule_at(48,284,588,RULE);
    for(unsigned i=0;i<2;i++){
        EpdRect r=wr_account(i);
        const char* name=i?"退出登录":"重新登录";
        const char* description=i?"清除本机登录信息":"扫码更新本机登录信息";
        label(48,baseline_for_center_y(32,name,r.y+48),596,32,INK,name);
        label(48,baseline_for_center_y(24,description,r.y+104),596,24,MUTED,description);
        icon((EpdRect){612,r.y+64,24,24},FOLIO_ICON_CHEVRON_RIGHT,MUTED);
        rule_at(48,r.y+157,588,RULE);
    }
    label(48,692,636,26,MUTED,"已下载的书籍和阅读记录会保留。");
    wr_btn(done_rect(),"返回书架",true);
}
static EpdRect wr_book_cover(void){
    return s_wr_details?(EpdRect){48,216,190,254}:(EpdRect){48,104,102,136};
}
static void wr_show_details(void){
    char count[96];
    snprintf(count,sizeof(count),"共 %u 章 · 已下载 %u 章",(unsigned)s_wr_status.count,(unsigned)s_wr_status.downloaded);
    wr_head("书籍详情",NULL);
    wr_cover(wr_book_cover(),s_wr_status.cover_path,0);
    wr_paragraph(268,254,636,36,48,3,INK,wr_text_or(s_wr_status.title,"书名未知"));
    label(268,410,636,26,MUTED,wr_text_or(s_wr_status.book_author,"作者未知"));
    label(268,462,636,24,MUTED,count);
    rule_at(48,516,588,RULE);
    label(48,582,636,32,INK,"内容简介");
    wr_paragraph(48,648,636,28,44,10,INK,wr_text_or(s_wr_status.book_intro,"暂无简介"));
    wr_btn(done_rect(),"返回目录",true);
}
static void wr_draw_toc(void){
    epd_hl_set_all_white(&s_hw.hl);rail("返回");
    wr_cover(wr_book_cover(),s_wr_status.cover_path,0);
    label(176,158,636,38,INK,wr_text_or(s_wr_status.title,"书名未知"));
    char count[64];snprintf(count,sizeof(count),"已下载 %u / %u 章",(unsigned)s_wr_status.downloaded,(unsigned)s_wr_status.count);
    label(176,222,wr_has_details()?500:636,26,MUTED,count);
    if(wr_has_details()){
        right_label(596,222,26,INK,"简介");
        icon((EpdRect){612,200,24,24},FOLIO_ICON_CHEVRON_RIGHT,MUTED);
    }
    wr_progress(264,s_wr_status.downloaded,s_wr_status.count);
    for(unsigned i=0;i<s_wr_status.item_count;i++){
        const folio_weread_item_t* item=&s_wr_status.items[i];
        EpdRect r=wr_row(i);
        char fallback[32];
        snprintf(fallback,sizeof(fallback),"第 %u 章",(unsigned)s_wr_status.page*FOLIO_WR_PAGE_SIZE+i+1);
        const char* title=wr_text_or(item->title,fallback);
        const char* status=item->cached?"已下载":"下载";
        int center=r.y+r.height/2;
        int status_x=636-text_width(26,status);
        if(item->cached){
            status_x-=36;
            icon((EpdRect){status_x,center-12,24,24},FOLIO_ICON_CHECK,MUTED);
        }
        label(48,baseline_for_center_y(30,title,center),status_x-16,30,INK,title);
        right_label(636,baseline_for_center_y(26,status,center),26,item->cached?MUTED:INK,status);
        rule_at(48,r.y+r.height,588,RULE);
    }
    const char* note=s_wr_status.message;
    if(!s_wr_status.count){
        icon((EpdRect){306,412,72,72},FOLIO_ICON_LIST,INK);
        centered_in((EpdRect){48,530,588,72},38,INK,"暂无章节目录");
    }else if((!strncmp(note,"已下载 ",strlen("已下载 ")) && strstr(note," 章。") && !strstr(note,"失败")) || !strcmp(note,"已下载章节可从本地书架打开。"))
        note="点已下载的章节可重新下载";
    wr_paragraph(48,910,wr_can_repair()?430:636,24,38,2,MUTED,note);
    if(wr_can_repair())icon_label(wr_repair_button(),FOLIO_ICON_REFRESH,28,26,INK,"补插图");
    const char* download=s_wr_status.partial?"继续下载":
        (s_wr_status.downloaded && s_wr_status.downloaded==s_wr_status.count?"重新下载":"下载整书");
    if(s_wr_status.can_read){
        wr_btn(reading_choice(984,0),"继续阅读",true);
        wr_btn(reading_choice(984,1),"同步进度",true);
    }
    wr_btn(wr_download_button(),download,s_wr_status.count!=0);
    wr_pager(s_wr_status.page,s_wr_status.count,FOLIO_WR_PAGE_SIZE);
}
static bool wr_otp_ready(void) {
    return !s_wr_status.busy && strlen(s_wr_otp)==4;
}
static void wr_code(void){
    folio_gfx_fill_rect(fb(),(EpdRect){48,328,588,88},PAPER);
    size_t n=strlen(s_wr_otp);
    for(unsigned i=0;i<4;i++){
        int x=102+124*(int)i;
        if(i<n){
            char digit[2]={s_wr_otp[i],0};
            centered_in((EpdRect){x,328,108,72},46,INK,digit);
        }
        folio_gfx_fill_rect(fb(),(EpdRect){x,407,108,4},i<=n?INK:RULE);
    }
}
static void draw_weread(void) {
    s_wr_cover_retry=s_wr_cover_decode_failed=0;
    folio_weread_get_status(&s_wr_status);
    folio_weread_state_t state=s_wr_status.state;
    if(s_wr_leaving){
        wr_head("正在关闭连接",NULL);
        wr_paragraph(48,356,636,32,52,4,INK,"正在保存已下载的章节，请稍候。");return;
    }
    if(state!=FOLIO_WR_SHELF || s_wr_status.busy)s_wr_account_open=s_wr_searching=false;
    if(s_wr_jump && !s_wr_status.busy && (state==FOLIO_WR_SHELF || state==FOLIO_WR_BOOK)){
        wr_jump_draw();return;
    }
    s_wr_jump=false;
    if(s_wr_details && wr_has_details()){wr_show_details();return;}
    s_wr_details=false;
    if(s_wr_searching){wr_search_draw();return;}
    if(state==FOLIO_WR_PAUSED){
        bool confirming=s_wr_confirm==6;
        wr_head(confirming?"恢复账号访问？":"账号访问已暂停","微信读书");
        wr_paragraph(48,354,636,32,52,6,INK,confirming?
            "请先在微信读书官方客户端确认账号可用，并遵守平台提示的等待时间。":s_wr_status.message);
        rule_at(48,688,588,RULE);
        wr_paragraph(48,760,636,27,44,2,MUTED,"已下载的书籍可在本地书架继续阅读。");
        // A second tap at the same location must cancel, never resume access.
        if(confirming){
            wr_btn(wr_secondary(),s_wr_status.login_required?"确认并重新登录":"确认并重新连接",!s_wr_status.busy);
            wr_link(done_rect(),"取消",!s_wr_status.busy);
        }else wr_btn(done_rect(),"核查后恢复",!s_wr_status.busy);
        return;
    }
    if(state==FOLIO_WR_SYNC && !s_wr_status.busy){
        wr_head(s_wr_aux==1?"阅读时长":s_wr_aux==2?"同步笔记":"同步进度",s_wr_status.title);
        if(s_wr_confirm==4 || s_wr_confirm>=7)wr_confirm_extra();
        else if(s_wr_aux)wr_aux_draw();
        else wr_sync_draw();
        return;
    }
    if((s_wr_confirm==5 && wr_can_relogin()) || (s_wr_confirm==3 && state==FOLIO_WR_SHELF && !s_wr_status.busy)){
        const bool logout=s_wr_confirm==3;
        wr_head(logout?"退出登录？":"重新登录？","微信读书");
        wr_paragraph(48,352,636,32,52,5,INK,logout?"将清除这台设备保存的登录信息。":
            "请用微信扫码，在手机上确认后才会替换本机登录信息。");
        rule_at(48,646,588,RULE);
        wr_paragraph(48,722,636,28,44,3,MUTED,"已下载的书籍和阅读记录会保留。");
        wr_link(wr_secondary(),"取消",true);
        wr_btn(done_rect(),logout?"确认退出登录":"重新扫码",true);return;
    }
    s_wr_confirm=0;
    if(state==FOLIO_WR_LOGIN){
        wr_head("登录微信读书","用微信扫一扫，在手机上确认登录");
        draw_transfer_qr(s_wr_status.qr_url,(EpdRect){122,290,440,440});
        rule_at(48,786,588,RULE);
        icon((EpdRect){48,828,36,36}, FOLIO_ICON_WARNING, INK);
        setting_label(100,846,636,30,INK,"登录须知");
        wr_paragraph(48,930,636,27,46,3,MUTED,"本机使用非官方接入，账号可能受限。扫码后，登录信息会保存在设备上。");
        panel_state(done_rect(),false,!s_wr_status.busy);
        icon_label(done_rect(), FOLIO_ICON_REFRESH, 36, 30, s_wr_status.busy ? RULE : INK, "重新获取二维码");
        return;
    }
    if(state==FOLIO_WR_OTP){
        wr_head("输入验证码",NULL);
        wr_paragraph(48,232,636,27,42,2,MUTED,s_wr_status.message);
        wr_code();
        wr_number_pad(s_wr_otp[0]!=0,strlen(s_wr_otp)<4);
        wr_btn(done_rect(),"提交验证码",wr_otp_ready());return;
    }
    if(state==FOLIO_WR_DOWNLOAD_ERROR && !s_wr_status.busy){
        wr_head("下载未完成",s_wr_status.title);
        wr_paragraph(48,350,636,31,48,8,INK,s_wr_status.message);
        rule_at(48,814,588,RULE);
        label(48,884,636,27,MUTED,"已保存的章节仍可离线阅读。");
        wr_btn(wr_left(1096),"返回目录",true);
        wr_btn(wr_right(1096),s_wr_status.partial?"继续下载":"重试下载",true);return;
    }
    if(s_wr_status.busy || state==FOLIO_WR_WORK || state==FOLIO_WR_CONNECTING){
        wr_head(s_wr_status.title[0]?s_wr_status.title:"微信读书",NULL);
        icon((EpdRect){48,320,64,64},state==FOLIO_WR_CONNECTING?FOLIO_ICON_WIFI:FOLIO_ICON_HOURGLASS,INK);
        wr_paragraph(48,472,636,32,48,5,INK,s_wr_status.message);
        if(s_wr_status.total){
            char progress[64];snprintf(progress,sizeof(progress),"%u / %u 章",(unsigned)s_wr_status.completed,(unsigned)s_wr_status.total);
            label(48,788,636,34,INK,progress);wr_progress(836,s_wr_status.completed,s_wr_status.total);
        }
        wr_btn(done_rect(),"取消并返回",true);return;
    }
    if(state==FOLIO_WR_SHELF){
        if(s_wr_account_open)wr_draw_account();else wr_draw_shelf();
        return;
    }
    if(state==FOLIO_WR_BOOK){wr_draw_toc();return;}
    wr_head(s_wr_status.login_required?"登录已过期":state==FOLIO_WR_ERROR?"操作未完成":"微信读书",NULL);
    wr_paragraph(48,328,636,32,50,8,INK,s_wr_status.message[0]?s_wr_status.message:
        "连接已保存的 Wi-Fi 后，用手机扫码登录。关机重启后无需重复扫码。");
    rule_at(48,806,588,RULE);
    wr_paragraph(48,876,636,27,44,3,MUTED,s_wr_status.login_required?
        "已下载的书籍和阅读记录会保留，重新扫码后即可继续。":"如需更换 Wi-Fi，请返回设置。");
    wr_btn(done_rect(),wr_can_relogin()?"重新登录":"重试",true);
}
static void enter_weread(void) {
    if(!s_card_ready || !s_font){show_error("请先准备可用的 TF 卡与字体。",VIEW_DEVICE);return;}
    folio_transfer_status_t transfer;folio_transfer_get_status(&transfer);
    if(transfer.running && !stop_transfer()) {s_wr_leaving=true;s_wr_target=VIEW_WEREAD;return;}
    if(!save_reader() || !activity_flush() || !catalog_save())return;
    if(!s_wr_reader_path[0]){s_wr_aux=0;s_wr_upload[0]=0;}
    s_wr_jump=s_wr_account_open=s_wr_details=false;close_reader();folio_cover_clear_cache();s_wr_confirm=0;s_wr_searching=false;s_wr_otp[0]=0;s_wr_leaving=false;
    // Reuse the connected native STA; start_station checks AP ownership and TLS time.
    s_view=VIEW_WEREAD;
    char error[192];
    if(s_wr_reader_path[0])(void)folio_weread_start_sync(s_wr_reader_path,error,sizeof(error));
    else (void)folio_weread_start(error,sizeof(error));
    show_view(VIEW_WEREAD,true);
}
static void open_progress_sync(void) {
    wr_clear_selection();
    enter_reader_sync();
}
static void enter_reader_sync(void) {
    char id[64];
    if(!s_reader || !folio_wr_path_id(s_current_book,id,sizeof(id))){
        show_error("这本书未关联微信读书。请从微信读书下载后使用同步进度。",VIEW_TOOLS);return;
    }
    if(!save_reader())return;
    activity_record_book();
    if(!activity_flush() || !catalog_save() || !folio_weread_flush()){
        show_error("阅读记录尚未保存，请检查 TF 卡后重试同步。",VIEW_TOOLS);return;
    }
    snprintf(s_wr_reader_path,sizeof(s_wr_reader_path),"%s",s_current_book);
    s_wr_reader_position=folio_reader_anchor(s_reader);s_wr_reader_cover=s_reader_cover;
    enter_weread();
}
static void weread_finish_open(void) {
    char path[256];snprintf(path,sizeof(path),"%s",s_wr_open_path);uint32_t position=s_wr_open_position;
    bool reader_return=s_wr_reader_path[0]!=0;
    bool restore_cover=s_wr_reader_path[0] && !strcmp(path,s_wr_reader_path) && position==s_wr_reader_position && s_wr_reader_cover;
    s_wr_aux=0;s_wr_upload[0]=0;
    s_wr_reader_path[0]=0;s_wr_open_pending=s_wr_leaving=false;
    char relocated[256];if(folio_weread_cache_public_path(path,relocated,sizeof(relocated)))snprintf(path,sizeof(path),"%s",relocated);
    bool known=false;
    for(size_t i=0;i<s_book_count;++i)if(!strcmp(path,s_books[i].path)){known=true;break;}
    // Sync only changes the position ledger, so the existing shelf is current.
    // Downloads still rescan to pick up new/replaced EPUBs and covers.
    if(!reader_return || !known)refresh_library();
    folio_book_t downloaded;
    const folio_book_t* book = resolve_book(path, &downloaded);
    if (!book) { show_error("本机未找到已下载的书籍，请检查 TF 卡。", VIEW_DEVICE);return; }
    open_book(book,true);
    if(s_reader && s_view!=VIEW_ERROR && position!=UINT32_MAX){
        if(!folio_reader_seek_anchor(s_reader,position) || !folio_reader_save(s_reader)){show_error(folio_reader_error(s_reader),VIEW_READING);return;}
        s_reader_cover=restore_cover;activity_record_book();
        show_view(VIEW_READING,true);activity_flush();
    }
}
static void weread_open(const char* path,uint32_t position) {
    snprintf(s_wr_open_path,sizeof(s_wr_open_path),"%s",path);s_wr_open_position=position;s_wr_open_pending=true;
    if(folio_weread_stop())weread_finish_open();
    else {s_wr_leaving=true;s_wr_target=VIEW_READING;show_view(VIEW_WEREAD,false);}
}
// Covers arrive independently of the page. Never repaint the keyboard, a
// confirmation, or another book with background results.
static bool wr_same_visible_page(const folio_weread_status_t* a,const folio_weread_status_t* b){
    if((a->state!=FOLIO_WR_SHELF && a->state!=FOLIO_WR_BOOK) || a->busy ||
       b->state!=a->state || b->busy || a->item_count>FOLIO_WR_PAGE_SIZE)return false;
    if(memcmp(&a->state,&b->state,offsetof(folio_weread_status_t,cover_path)-offsetof(folio_weread_status_t,state)))return false;
    for(size_t i=0;i<a->item_count;i++){
        if(memcmp(&a->items[i],&b->items[i],offsetof(folio_weread_item_t,cover_path)))return false;
    }
    return true;
}
static void wr_read_input_status(void){
    folio_weread_get_status(&s_wr_sample);
    if(!wr_same_visible_page(&s_wr_status,&s_wr_sample)){
        s_wr_status=s_wr_sample;
    }
}
static bool wr_update_covers(const folio_weread_status_t* current){
    if(!wr_same_visible_page(&s_wr_status,current))return false;
    bool toc=current->state==FOLIO_WR_BOOK;
    int x=684,y=1216,right=0,bottom=0;
    if(!s_wr_searching && !s_wr_account_open && !s_wr_confirm && !s_wr_jump){
        for(unsigned i=0;i<(toc?1:current->item_count);i++){
            const char* path=toc?current->cover_path:current->items[i].cover_path;
            const char* old=toc?s_wr_status.cover_path:s_wr_status.items[i].cover_path;
            if(strcmp(path,old))s_wr_cover_decode_failed&=~(1u<<i);
            else if(!(s_wr_cover_retry&(1u<<i)))continue;
            EpdRect area=toc?wr_book_cover():wr_cover_area(i);
            wr_cover(area,path,i);
            if(s_wr_cover_retry&(1u<<i))continue;
            if(area.x<x)x=area.x;
            if(area.y<y)y=area.y;
            if(area.x+area.width>right)right=area.x+area.width;
            if(area.y+area.height>bottom)bottom=area.y+area.height;
        }
    }
    s_wr_status=*current;
    if(right>x && bottom>y){
        int64_t idle=s_last_activity;
        present_region((EpdRect){x,y,right-x,bottom-y});
        s_last_activity=idle;
    }
    return true;
}
static void weread_back(void) {
    if(s_wr_leaving)return;
    if(s_wr_jump){s_wr_jump=false;show_view(VIEW_WEREAD,false);return;}
    if(s_wr_details){s_wr_details=false;show_view(VIEW_WEREAD,false);return;}
    if(s_wr_searching){s_wr_searching=false;show_view(VIEW_WEREAD,false);return;}
    if(s_wr_confirm){s_wr_confirm=0;show_view(VIEW_WEREAD,false);return;}
    if(s_wr_account_open){s_wr_account_open=false;show_view(VIEW_WEREAD,false);return;}
    folio_weread_get_status(&s_wr_status);
    if(!s_wr_status.busy && s_wr_status.state==FOLIO_WR_SHELF && s_wr_status.query[0]){
        folio_weread_command(FOLIO_WR_SEARCH,0,"");return;
    }
    if(s_wr_aux && s_wr_status.state==FOLIO_WR_SYNC){s_wr_aux=0;s_wr_upload[0]=0;show_view(VIEW_WEREAD,false);return;}
    if(s_wr_reader_path[0]){weread_open(s_wr_reader_path,s_wr_reader_position);return;}
    if(!s_wr_status.busy && s_wr_status.running && s_wr_status.state==FOLIO_WR_OTP){
        memset(s_wr_otp,0,sizeof(s_wr_otp));folio_weread_command(FOLIO_WR_NEW_QR,0,NULL);show_view(VIEW_WEREAD,true);return;
    }
    if(!s_wr_status.busy && s_wr_status.running && s_wr_status.state==FOLIO_WR_DOWNLOAD_ERROR){folio_weread_command(FOLIO_WR_RETURN_TOC,0,NULL);return;}
    if(!s_wr_status.busy && s_wr_status.running && s_wr_status.state==FOLIO_WR_SYNC){folio_weread_command(FOLIO_WR_SELECT_BOOK,s_wr_book_index,NULL);return;}
    if(!s_wr_status.busy && s_wr_status.running && s_wr_status.state==FOLIO_WR_BOOK){folio_weread_command(FOLIO_WR_RETURN_SHELF,0,NULL);return;}
    s_wr_leaving=true;s_wr_target=VIEW_SYSTEM;
    if(folio_weread_stop()){s_wr_leaving=false;show_view(VIEW_SYSTEM,true);}else show_view(VIEW_WEREAD,false);
}
static void weread_page(int direction) {
    wr_read_input_status();
    if(s_wr_status.busy || s_wr_leaving || s_wr_confirm || s_wr_searching || s_wr_details || s_wr_account_open || s_wr_jump)return;
    if(s_wr_status.state!=FOLIO_WR_BOOK && s_wr_status.state!=FOLIO_WR_SHELF)return;
    if(direction<0 && s_wr_status.page)folio_weread_command(FOLIO_WR_PAGE,s_wr_status.page-1,NULL);
    if(direction>0 && (s_wr_status.page+1)*FOLIO_WR_PAGE_SIZE<s_wr_status.count)folio_weread_command(FOLIO_WR_PAGE,s_wr_status.page+1,NULL);
}
static void weread_tap(int x,int y) {
    if(s_wr_leaving)return;
    wr_read_input_status();
    if(s_wr_status.state==FOLIO_WR_PAUSED){
        if(s_wr_status.busy)return;
        if(s_wr_confirm==6 && hit(wr_secondary(),x,y)){
            s_wr_confirm=0;folio_weread_command(FOLIO_WR_RESUME,0,NULL);
        }else if(hit(done_rect(),x,y))s_wr_confirm=s_wr_confirm==6?0:6;
        else return;
        show_view(VIEW_WEREAD,false);return;
    }
    if(s_wr_jump){
        if(!s_wr_status.busy && (s_wr_status.state==FOLIO_WR_SHELF || s_wr_status.state==FOLIO_WR_BOOK))wr_jump_tap(x,y);
        return;
    }
    if(s_wr_details){
        if(hit(done_rect(),x,y))weread_back();
        return;
    }
    if(!s_wr_confirm && wr_has_details() && hit((EpdRect){48,104,588,152},x,y)){
        s_wr_details=true;show_view(VIEW_WEREAD,false);return;
    }
    if(s_wr_searching){wr_search_tap(x,y);return;}
    if(s_wr_confirm){
        if(hit(wr_secondary(),x,y)){s_wr_confirm=0;show_view(VIEW_WEREAD,false);}
        else if(hit(done_rect(),x,y)){
            if((s_wr_confirm==4 || s_wr_confirm>=7) && !wr_can_confirm_sync(s_wr_confirm))return;
            bool multiple=false;
            if(s_wr_confirm==9 && wr_time_multiple()){
                multiple=hit(wr_right(1096),x,y);
                if(!multiple && !hit(wr_left(1096),x,y))return;
            }
            unsigned confirmation=s_wr_confirm;s_wr_confirm=0;
            if(confirmation>=7){wr_submit_extra(confirmation,multiple);return;}
            if(s_wr_status.busy || (confirmation==3 && s_wr_status.state!=FOLIO_WR_SHELF) ||
               (confirmation==5 && !wr_can_relogin()) ||
               (confirmation==4 && (s_wr_status.state!=FOLIO_WR_SYNC || !s_wr_status.sync_local)) ||
               (confirmation!=3 && confirmation!=4 && confirmation!=5)){show_view(VIEW_WEREAD,false);return;}
            s_wr_account_open=false;
            if(confirmation==5 && !s_wr_status.running){
                enter_weread();folio_weread_get_status(&s_wr_status);
                if(!s_wr_status.running)return;
            }
            folio_weread_command(confirmation==3?FOLIO_WR_LOGOUT:confirmation==5?FOLIO_WR_RELOGIN:
                FOLIO_WR_UPLOAD_POSITION,0,NULL);
            show_view(VIEW_WEREAD,false);
        }return;
    }
    // A disabled login control must never cancel the active request.
    if(s_wr_status.busy && (s_wr_status.state==FOLIO_WR_LOGIN || s_wr_status.state==FOLIO_WR_OTP))return;
    if(s_wr_status.busy || s_wr_status.state==FOLIO_WR_WORK || s_wr_status.state==FOLIO_WR_CONNECTING){
        if(hit(done_rect(),x,y))weread_back();
        return;
    }
    if(s_wr_status.state==FOLIO_WR_DOWNLOAD_ERROR){
        if(hit(wr_left(1096),x,y))folio_weread_command(FOLIO_WR_RETURN_TOC,0,NULL);
        else if(hit(wr_right(1096),x,y))folio_weread_command(FOLIO_WR_RETRY_DOWNLOAD,0,NULL);
        return;
    }
    if(s_wr_status.state==FOLIO_WR_LOGIN){if(hit(done_rect(),x,y))folio_weread_command(FOLIO_WR_NEW_QR,0,NULL);return;}
    if(s_wr_status.state==FOLIO_WR_OTP){
        for(unsigned i=0;i<12;++i)if(hit(wr_digit(i),x,y)){
            size_t n=strlen(s_wr_otp);
            if(i<9 && n<4){s_wr_otp[n]=(char)('1'+i);s_wr_otp[n+1]=0;}
            else if(i==9 && n)s_wr_otp[0]=0;
            else if(i==10 && n<4){s_wr_otp[n]='0';s_wr_otp[n+1]=0;}
            else if(i==11 && n)s_wr_otp[n-1]=0;
            else return;
            wr_code();
            EpdRect dirty={48,328,588,88};
            bool ready=wr_otp_ready();
            if((n==0)!=(s_wr_otp[0]==0) || (n==4)!=ready){
                wr_number_pad(s_wr_otp[0]!=0,!ready);
                dirty.height=wr_digit(11).y+wr_digit(11).height-dirty.y;
            }
            present_region(dirty);
            if((n==4)!=ready){
                folio_gfx_fill_rect(fb(), done_rect(), PAPER);
                wr_btn(done_rect(),"提交验证码",ready);
                present_region(done_rect());
            }
            return;
        }
        if(hit(done_rect(),x,y) && wr_otp_ready()){folio_weread_command(FOLIO_WR_SUBMIT_OTP,0,s_wr_otp);memset(s_wr_otp,0,sizeof(s_wr_otp));show_view(VIEW_WEREAD,true);}return;
    }
    if(s_wr_status.state==FOLIO_WR_SHELF || s_wr_status.state==FOLIO_WR_BOOK){
        if(s_wr_account_open){
            if(hit(done_rect(),x,y)){weread_back();return;}
            if(hit(wr_account(0),x,y) && wr_can_relogin())s_wr_confirm=5;
            else if(hit(wr_account(1),x,y))s_wr_confirm=3;
            else return;
            show_view(VIEW_WEREAD,false);return;
        }
        if(y>=1080){
            int footer=footer_hit(x,y);
            if(footer==0 || footer==2)weread_page(footer==0?-1:1);
            else if(footer==1 && wr_pages()>1){s_wr_jump=true;s_wr_number=0;show_view(VIEW_WEREAD,false);}
            return;
        }
        for(size_t i=0;i<s_wr_status.item_count;++i)if(hit(wr_row((unsigned)i),x,y)){
            size_t index=s_wr_status.page*FOLIO_WR_PAGE_SIZE+i;
            if(s_wr_status.state==FOLIO_WR_SHELF){s_wr_book_index=index;folio_weread_command(FOLIO_WR_SELECT_BOOK,index,NULL);}
            else if(folio_weread_command(FOLIO_WR_DOWNLOAD_CHAPTER,index,NULL))show_view(VIEW_WEREAD,false);
            return;
        }
        if(s_wr_status.state==FOLIO_WR_SHELF){
            bool filter=wr_filtered();
            if(hit(wr_menu(),x,y)){
                if(filter)folio_weread_command(FOLIO_WR_SEARCH,0,"");
                else {s_wr_account_open=true;show_view(VIEW_WEREAD,false);}
            }else if(hit(wr_layout(),x,y)){
                s_wr_list[filter?1:0]=!wr_list_view();show_view(VIEW_WEREAD,false);
            }else if(filter ? hit(wr_search_edit(),x,y) :
                     (hit(wr_search_target(true),x,y) || hit(wr_search_target(false),x,y))){
                snprintf(s_wr_query,sizeof(s_wr_query),"%s",s_wr_status.query);
                wr_search_begin();
                if(!filter && hit(wr_search_target(true),x,y)){s_wr_scope=1;wr_ime_reset(true);}
                s_wr_searching=true;show_view(VIEW_WEREAD,false);
            }else if(hit(wr_more(),x,y)){
                if(!filter)folio_weread_command(FOLIO_WR_REFRESH,0,NULL);
                else if(s_wr_status.search_more)folio_weread_command(FOLIO_WR_SEARCH_MORE,0,NULL);
            }
        }else {
            if(wr_can_repair() && hit(wr_repair_button(),x,y)){
                if(folio_weread_command(FOLIO_WR_REPAIR_IMAGES,s_wr_status.page*FOLIO_WR_PAGE_SIZE,NULL))
                    show_view(VIEW_WEREAD,false);
            }else if(s_wr_status.can_read && hit(reading_choice(984,0),x,y))weread_open(s_wr_status.local_path,UINT32_MAX);
            else if(s_wr_status.can_read && hit(reading_choice(984,1),x,y))folio_weread_command(FOLIO_WR_CHECK_SYNC,0,NULL);
            else if(hit(wr_download_button(),x,y) && s_wr_status.count && folio_weread_command(FOLIO_WR_DOWNLOAD_ALL,0,NULL))show_view(VIEW_WEREAD,false);
        }return;
    }
    if(s_wr_status.state==FOLIO_WR_SYNC){
        if(s_wr_aux)wr_aux_tap(x,y);else wr_sync_tap(x,y);
        return;
    }
    if(hit(done_rect(),x,y)){
        if(wr_can_relogin()){s_wr_confirm=5;show_view(VIEW_WEREAD,false);return;}
        if(s_wr_status.running)folio_weread_command(FOLIO_WR_RETRY,0,NULL);
        else enter_weread();
    }
}
static void refresh_weread(void) {
    static int64_t next;
    if(s_view!=VIEW_WEREAD && !s_wr_leaving)return;
    if(esp_timer_get_time()<next)return;
    next=esp_timer_get_time()+500000;
    if(!s_wr_open_pending && folio_weread_take_open(s_wr_open_path,sizeof(s_wr_open_path),&s_wr_open_position)){
        s_wr_reader_cover=false;s_wr_open_pending=true;s_wr_leaving=true;s_wr_target=VIEW_READING;
        int64_t last=s_last_activity;show_view(VIEW_WEREAD,false);s_last_activity=last;
    }
    if(s_wr_leaving){
        if(!folio_weread_stop())return;
        s_wr_leaving=false;
        if(s_wr_open_pending){weread_finish_open();return;}
        if(s_wr_target==VIEW_WIFI){enter_wifi_from_weread();return;}
        if(s_wr_target==VIEW_WEREAD){enter_weread();return;}
        refresh_library();show_view(s_wr_target,true);return;
    }
    folio_weread_get_status(&s_wr_sample);
    if(s_wr_cover_retry || s_wr_sample.revision!=s_wr_status.revision){
        if(wr_update_covers(&s_wr_sample))return;
        static int64_t last_draw;
        // Every chapter bumps the revision, and every redraw is a panel refresh
        // that costs more than the chapter itself. While a job runs, refresh the
        // progress a few times per second and always on a state change.
        const int64_t now=esp_timer_get_time();
        if(s_wr_sample.busy&&s_wr_status.busy&&s_wr_sample.state==s_wr_status.state&&now-last_draw<1200000){
            s_last_activity=now;return;
        }
        last_draw=now;
        int64_t last=s_last_activity;
        // A running job must never be interrupted by the idle lock: the export
        // stage keeps `completed` fixed while the worker is still busy.
        bool progressed=s_wr_sample.busy || s_wr_sample.completed!=s_wr_status.completed;
        show_view(VIEW_WEREAD,false);s_last_activity=progressed?esp_timer_get_time():last;
    }
}
