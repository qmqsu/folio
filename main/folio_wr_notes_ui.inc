// The reader owns this cache only while its book is open and the network
// worker is stopped. Keep the visible rows and compact locations in PSRAM.
enum { WR_LIST, WR_DETAIL, WR_SELECTION, WR_COMPOSE, WR_REMOVE, WR_DROP };
enum { WR_NOTE_PAGE=5 };
typedef struct {
    uint8_t owner[32];
    folio_wr_note_t items[WR_NOTE_PAGE], current;
    size_t page, count, spans;
    unsigned mode, text_page, text_pages;
    int action_top;
    uint32_t first, last;
    bool selecting;
    char draft[1024];
    folio_wr_span_t marks[FOLIO_WR_NOTES_MAX];
} wr_annotation_view_t;
static wr_annotation_view_t* s_marks;
static bool marks_selecting(void){return s_marks && s_marks->selecting;}

static void marks_forget(void) {
    if(s_marks){memset(s_marks,0,sizeof(*s_marks));free(s_marks);s_marks=NULL;}
}
static bool marks_reload(void) {
    if(!s_marks)return false;
    s_marks->spans=0;
    return folio_wr_notes_spans(s_current_book,s_marks->owner,folio_reader_wr_revision(s_reader),s_marks->marks,
        FOLIO_WR_NOTES_MAX,&s_marks->spans);
}
static void marks_open(void) {
    marks_forget();
    uint8_t owner[32];
    if(!folio_reader_wr_native(s_reader) || !folio_weread_note_owner(owner))return;
    s_marks=calloc(1,sizeof(*s_marks));
    if(!s_marks)return;
    memcpy(s_marks->owner,owner,32);
    if(!marks_reload())marks_forget();
}
static void marks_draw(void) {
    if(!s_marks)return;
    for(size_t i=0;i<s_marks->spans;++i){
        const folio_wr_span_t* m=&s_marks->marks[i];
        folio_reader_mark_range(s_reader,fb(),m->start,m->end,m->kind==FOLIO_WR_THOUGHT);
    }
    if(s_marks->selecting) {
        folio_reader_mark_range(s_reader,fb(),s_marks->first,s_marks->last,true);
        // A hidden footer leaves only 24 px below the reflowed text.
        bool above=s_settings.footer_hidden;
        EpdRect r=above?(EpdRect){24,0,width()-48,44}:(EpdRect){24,height()-62,width()-48,56};
        folio_gfx_fill_rect(fb(),r,PAPER);
        rule_at(GUTTER,above?r.height-1:r.y,width()-2*GUTTER,RULE);
        centered_in(r,24,INK,"点末字完成选取    按键翻页    中键取消");
    }
}
static bool mark_owner_valid(void) {
    uint8_t owner[32];
    return s_marks && folio_weread_note_owner(owner) && !memcmp(owner,s_marks->owner,sizeof(owner));
}
static bool mark_access(void) {
    if(mark_owner_valid())return true;
    marks_forget();
    show_error("请登录微信读书并保留本书原始章节缓存，再打开本书。",VIEW_READING);
    return false;
}
static void marks_show(unsigned mode) {
    s_marks->mode=mode;
    if(mode==WR_LIST || mode==WR_DETAIL || mode==WR_SELECTION)s_marks->text_page=0;
    show_view(VIEW_WR_NOTES,true);
}
static void marks_list(size_t page) {
    if(!mark_access())return;
    wr_annotation_view_t* v=s_marks;
    if(!folio_wr_notes_list(s_current_book,v->owner,page*WR_NOTE_PAGE,v->items,WR_NOTE_PAGE,&v->count)){
        show_error("无法读取本书笔记，请检查存储卡。",VIEW_READING);return;
    }
    if(page && page*WR_NOTE_PAGE>=v->count){marks_list(v->count?(v->count-1)/WR_NOTE_PAGE:0);return;}
    v->selecting=false;v->page=page;
    marks_show(WR_LIST);
}
static EpdRect mark_row(unsigned i){return (EpdRect){48,238+(int)i*144,588,136};}
static void mark_detail(uint64_t key) {
    if(!mark_access())return;
    if(!folio_wr_notes_get(s_current_book,s_marks->owner,key,&s_marks->current)){
        show_error("这条笔记已改变。请重新打开笔记列表。",VIEW_READING);return;
    }
    marks_show(WR_DETAIL);
}
static const char* mark_status(const folio_wr_note_t* note) {
    if(note->state==FOLIO_WR_UNCERTAIN)return "待核对";
    if(note->state==FOLIO_WR_CONFLICT)return "有冲突";
    if(note->op==FOLIO_WR_DELETE)return "待删除";
    if(note->state==FOLIO_WR_PENDING)return note->op==FOLIO_WR_EDIT?"已修改":"仅本机";
    return note->mapped?"已同步":"仅摘录";
}
static bool mark_writable(const folio_wr_note_t* n) {
    return (n->kind==FOLIO_WR_HIGHLIGHT || n->is_private) &&
        n->state<=FOLIO_WR_PENDING && n->op!=FOLIO_WR_DELETE;
}
static bool mark_can_drop(const folio_wr_note_t* n) {
    return n->state==FOLIO_WR_CONFLICT || (n->state==FOLIO_WR_PENDING &&
        (n->op==FOLIO_WR_EDIT || n->op==FOLIO_WR_DELETE));
}
static int mark_action_top(void) { return s_marks->action_top; }
static EpdRect mark_sync_rect(void) {
    size_t rows=s_marks->count-s_marks->page*WR_NOTE_PAGE;
    if(rows>WR_NOTE_PAGE)rows=WR_NOTE_PAGE;
    return (EpdRect){48,rows?252+144*(int)rows:628,588,96};
}
static void wr_note_submit(const char* text) {
    wr_btn(done_rect(),"保存到本机",wr_note_enabled(text));
}
static const char* mark_hint(const folio_wr_note_t* n) {
    if(n->state==FOLIO_WR_UNCERTAIN)return "上传结果待核对，请先下载本书笔记。";
    if(n->state==FOLIO_WR_CONFLICT)return "与云端记录不一致，已暂停上传。";
    if(n->op==FOLIO_WR_DELETE)return "上传并确认后，才会删除云端记录。";
    if(n->state==FOLIO_WR_PENDING)return "已保存到本机，尚未上传。";
    if(!n->mapped)return "无法定位原文，已保留摘录。";
    if(n->kind==FOLIO_WR_THOUGHT && !n->is_private)return "仅可在微信读书中修改这条想法。";
    return NULL;
}
// Reserve a whole line for the start of each section. Keep the controls
// fixed across all pages, including a short final page.
static unsigned mark_text_pages(const folio_wr_note_t* n,bool render) {
    enum { ROWS=10, LEADING=47 };
    unsigned page=0,row=0;
    for(unsigned section=0;section<2;++section){
        bool quote=section==0;
        const char* p=quote?n->quote:n->content;
        if(!*p)continue;
        bool first=true;
        int left=quote?76:48;
        int size=quote && n->content[0]?29:32;
        while(*p){
            if(first || row==ROWS){
                if(row+2>ROWS){++page;row=0;}
                if(render && page==s_marks->text_page)
                    label(48,266+(int)row*LEADING,315,24,MUTED,
                        quote?(first?"原文":"原文 · 续"):(first?"想法":"想法 · 续"));
                ++row;
                first=false;
            }
            const char* start=p;
            int advance=0;
            (void)folio_font_set_size(s_font,size);
            while(*p && *p!='\n'){
                int w;
                const char* next=ui_token(p,636-left,&w);
                if(p!=start && (advance+w>636-left || next-start>=240))break;
                advance+=w;
                p=next;
            }
            if(render && page==s_marks->text_page){
                int baseline=266+(int)row*LEADING;
                if(quote)folio_gfx_fill_rect(fb(),(EpdRect){48,baseline-32,4,LEADING},INK);
                char line[240];
                size_t bytes=(size_t)(p-start);
                if(bytes<sizeof(line)){
                    memcpy(line,start,bytes);line[bytes]=0;
                    label(left,baseline,636,size,INK,line);
                }
            }
            ++row;
            if(*p=='\n')++p;
        }
    }
    if(render){
        // Side keys are routed as page taps at y=484.
        int top=826;
        if(!page && row<10)top=356+(int)row*LEADING;
        s_marks->action_top=top<512?512:top;
        if(page){
            char hint[88];
            snprintf(hint,sizeof(hint),"点左右翻页    %u / %u",s_marks->text_page+1,page+1);
            right_label(636,266,24,MUTED,hint);
        }
    }
    return page+1;
}
static void mark_notebook(wr_annotation_view_t* v) {
    char info[88];
    snprintf(info,sizeof(info),"本书共 %u 条    长按正文添加笔记",(unsigned)v->count);
    wr_head("我的笔记",v->count?info:"本书的划线与想法");
    if(!v->count){
        label(48,344,636,38,INK,"还没有笔记");
        label(48,420,636,28,MUTED,"长按正文首字，再点末字。");
        label(48,468,636,28,MUTED,"选好原文后，划线或写下私密想法。");
        rule_at(48,532,588,RULE);
        label(48,598,636,26,MUTED,"手机上已有笔记？可从微信读书下载。");
    }
    for(unsigned i=0;i<WR_NOTE_PAGE && v->page*WR_NOTE_PAGE+i<v->count;++i){
        const folio_wr_note_t* item=&v->items[i];
        EpdRect r=mark_row(i);
        bool thought=item->kind==FOLIO_WR_THOUGHT;
        label(48,r.y+34,364,24,MUTED,thought?(item->is_private?"私密想法":"想法"):"划线");
        right_label(636,r.y+34,24,item->state==FOLIO_WR_SYNCED?MUTED:INK,mark_status(item));
        if(!thought)folio_gfx_fill_rect(fb(),(EpdRect){48,r.y+58,4,44},INK);
        const char* text=wr_text_or(item->content,wr_text_or(item->quote,"暂不可用"));
        label(thought?48:72,baseline_for_center_y(32,text,r.y+80),596,32,INK,text);
        icon((EpdRect){612,r.y+68,24,24},FOLIO_ICON_CHEVRON_RIGHT,MUTED);
        rule_at(48,r.y+131,588,RULE);
    }
    wr_btn(mark_sync_rect(),"同步本书笔记",true);
    wr_pager(v->page,v->count,WR_NOTE_PAGE);
}
static void mark_confirm(const folio_wr_note_t* n,bool drop) {
    bool local=n->op==FOLIO_WR_CREATE;
    bool thought=n->kind==FOLIO_WR_THOUGHT;
    wr_head(drop?"放弃本机更改？":thought?"删除这条想法？":"删除这条划线？",
        drop?"云端记录不会改动":local?"仅删除本机记录":"先标记为待删除");
    label(48,278,636,24,MUTED,thought?"想法":"原文");
    int bottom=wr_paragraph(76,340,636,31,48,6,INK,n->content[0]?n->content:n->quote);
    folio_gfx_fill_rect(fb(),(EpdRect){48,308,4,bottom-294},INK);
    rule_at(48,bottom+56,588,RULE);
    wr_paragraph(48,bottom+120,636,28,46,4,MUTED,drop?
        "本机这条记录将移除。重新下载本书笔记，可取回云端仍保留的版本。":
        local?"这条笔记尚未上传，删除后无法恢复。":
        "本次只在本机标记。要从微信读书删除，还需上传这条更改并再次确认。");
    wr_link(wr_secondary(),"取消",true);
    wr_btn(done_rect(),drop?"确认放弃本机更改":local?"删除本机笔记":"标记为待删除",true);
}
static void draw_marks(void) {
    if(!s_marks){wr_head("笔记不可用","请返回阅读页");return;}
    wr_annotation_view_t* v=s_marks;
    const folio_wr_note_t* n=&v->current;
    if(v->mode==WR_LIST){mark_notebook(v);return;}
    if(v->mode==WR_COMPOSE){
        wr_head(n->key && n->kind==FOLIO_WR_THOUGHT?"修改想法":"写想法","仅自己可见    保存后可选择上传");
        wr_ime_draw(v->draft,true);
        wr_note_submit(v->draft);return;
    }
    if(v->mode==WR_REMOVE || v->mode==WR_DROP){mark_confirm(n,v->mode==WR_DROP);return;}
    bool select=v->mode==WR_SELECTION;
    bool thought=n->kind==FOLIO_WR_THOUGHT;
    wr_head(select?"选中的文字":thought?(n->is_private?"私密想法":"我的想法"):"我的划线",
        select?"划线或为这段原文写下想法":mark_status(n));
    v->text_pages=mark_text_pages(n,true);
    int top=mark_action_top();
    if(select){
        rule_at(48,top-20,588,RULE);
        label(48,top+52,636,26,MUTED,"笔记先保存在本机，上传时另行确认。");
        wr_btn(wr_left(top+120),"划线",true);
        wr_btn(wr_right(top+120),"写想法",true);
        wr_link(done_rect(),"取消选择",true);return;
    }
    const char* hint=mark_hint(n);
    if(hint)label(48,top-40,636,25,MUTED,hint);
    rule_at(48,top-14,588,RULE);
    bool jump=n->mapped && n->op!=FOLIO_WR_DELETE;
    bool edit=mark_writable(n) && (thought || n->mapped);
    bool pending=n->state==FOLIO_WR_PENDING;
    if(jump)wr_link(wr_left(top),"回到原文",true);
    if(edit)wr_link(wr_right(top),thought?"修改想法":"写想法",true);
    if(mark_can_drop(n)||mark_writable(n))
        wr_link(wr_left(top+120),mark_can_drop(n)?"放弃本机更改":"删除",true);
    if(pending)wr_btn(wr_right(top+120),n->op==FOLIO_WR_DELETE?"同步删除":"上传本条",true);
    else if(n->state==FOLIO_WR_UNCERTAIN)wr_btn(wr_right(top+120),"核对云端",true);
    wr_link(done_rect(),"全部笔记",true);
}
static void marks_back(void) {
    if(!s_marks || s_marks->mode==WR_LIST || s_marks->mode==WR_SELECTION){show_view(VIEW_READING,true);return;}
    if(s_marks->mode==WR_DETAIL){marks_list(s_marks->page);return;}
    // Cancel editing or confirming without losing the page being read.
    s_marks->mode=s_marks->current.key?WR_DETAIL:WR_SELECTION;
    show_view(VIEW_WR_NOTES,true);
}
static void marks_sync(bool push) {
    if(!mark_access())return;
    const folio_wr_note_t* n=&s_marks->current;
    s_wr_upload[0]=0;
    if(push) {
        if(n->state!=FOLIO_WR_PENDING)return;
        int p=snprintf(s_wr_upload,sizeof(s_wr_upload),"%016llx-%016llx-",
            (unsigned long long)n->key,(unsigned long long)n->version);
        for(unsigned i=0;i<32;++i)snprintf(s_wr_upload+p+i*2,3,"%02x",s_marks->owner[i]);
        snprintf(s_wr_upload+p+64,sizeof(s_wr_upload)-p-64,"/%s",n->book_id);
        s_wr_remove_note=n->op==FOLIO_WR_DELETE;s_wr_private_note=n->kind==FOLIO_WR_THOUGHT;
    }
    s_wr_aux=2;
    enter_reader_sync();
    if(s_view!=VIEW_WEREAD){s_wr_aux=0;s_wr_upload[0]=0;}
}
static void mark_save(bool thought) {
    if(!mark_access())return;
    // The list is reloaded when reopened. Reuse one row for the pending
    // change so that a failed save cannot replace the last displayed record.
    folio_wr_note_t* n=&s_marks->items[0];
    *n=s_marks->current;
    if(thought && n->kind==FOLIO_WR_HIGHLIGHT){n->key=0;n->id[0]=0;}
    n->kind=thought?FOLIO_WR_THOUGHT:FOLIO_WR_HIGHLIGHT;
    if(thought)snprintf(n->content,sizeof(n->content),"%s",s_marks->draft);
    else n->content[0]=0;
    bool ok=n->key?folio_wr_notes_edit(s_current_book,s_marks->owner,n):
        folio_wr_notes_create(s_current_book,s_marks->owner,n);
    if(!ok){show_error("无法保存，请检查选区、重复笔记或存储卡。",VIEW_WR_NOTES);return;}
    (void)marks_reload();
    mark_detail(n->key);
}
static void mark_compose(void) {
    folio_wr_note_t* n=&s_marks->current;
    snprintf(s_marks->draft,sizeof(s_marks->draft),"%s",n->kind==FOLIO_WR_THOUGHT?n->content:"");
    wr_ime_reset(true);marks_show(WR_COMPOSE);
}
static void marks_tap(int x,int y) {
    wr_annotation_view_t* v=s_marks;
    if(!v || hit(back_rect(),x,y)){marks_back();return;}
    folio_wr_note_t* n=&v->current;
    if(v->mode==WR_LIST){
        int part=footer_hit(x,y);
        if(part==0 && v->page)marks_list(v->page-1);
        else if(part==2 && (v->page+1)*WR_NOTE_PAGE<v->count)marks_list(v->page+1);
        else if(hit(mark_sync_rect(),x,y))marks_sync(false);
        else for(unsigned i=0;i<WR_NOTE_PAGE && i+v->page*WR_NOTE_PAGE<v->count;++i)
            if(hit(mark_row(i),x,y)){mark_detail(v->items[i].key);break;}
        return;
    }
    if(v->mode==WR_COMPOSE){
        if(wr_ime_tap(x,y,v->draft,sizeof(v->draft),true))return;
        if(hit(done_rect(),x,y) && wr_note_enabled(v->draft))mark_save(true);
        return;
    }
    if(v->mode==WR_REMOVE || v->mode==WR_DROP) {
        if(hit(wr_secondary(),x,y)){marks_back();return;}
        if(!hit(done_rect(),x,y) || !mark_access())return;
        bool ok=v->mode==WR_DROP?folio_wr_notes_discard_change(s_current_book,v->owner,n):
            folio_wr_notes_delete(s_current_book,v->owner,n);
        if(!ok){show_error("本机笔记未更改，请重新打开确认。",VIEW_READING);return;}
        (void)marks_reload();marks_list(v->page);return;
    }
    int top=mark_action_top();
    if(y>=232 && y<top-14){
        if(x<342 && v->text_page)--v->text_page;
        else if(x>=342 && v->text_page+1<v->text_pages)++v->text_page;
        else return;
        show_view(VIEW_WR_NOTES,false);return;
    }
    if(v->mode==WR_SELECTION){
        if(hit(wr_left(top+120),x,y))mark_save(false);
        else if(hit(wr_right(top+120),x,y))mark_compose();
        else if(hit(done_rect(),x,y))marks_back();
        return;
    }
    if(hit(wr_left(top),x,y) && n->mapped && n->op!=FOLIO_WR_DELETE){
        if(!folio_reader_seek_anchor(s_reader,n->local_start)){show_error("无法定位原文。",VIEW_WR_NOTES);return;}
        s_reader_cover=false;
        show_view(VIEW_READING,true);
        (void)save_reader();
    }else if(hit(wr_right(top),x,y) && mark_writable(n) && (n->kind==FOLIO_WR_THOUGHT || n->mapped))mark_compose();
    else if(hit(wr_left(top+120),x,y) && (mark_can_drop(n)||mark_writable(n)))marks_show(mark_can_drop(n)?WR_DROP:WR_REMOVE);
    else if(hit(wr_right(top+120),x,y) && n->state==FOLIO_WR_PENDING)marks_sync(true);
    else if(hit(wr_right(top+120),x,y) && n->state==FOLIO_WR_UNCERTAIN)marks_sync(false);
    else if(hit(done_rect(),x,y))marks_list(v->page);
}
static bool marks_reading_tap(int x,int y,bool held) {
    if(!s_marks || s_note_open || s_reader_cover)return false;
    uint32_t a,b;
    bool found=folio_reader_text_hit(s_reader,x,y,&a,&b);
    if(s_marks->selecting){
        s_marks->selecting=false;
        if(!found){show_view(VIEW_READING,false);return true;}
        folio_wr_note_t* n=&s_marks->current;
        memset(n,0,sizeof(*n));
        n->revision=folio_reader_wr_revision(s_reader);
        n->local_start=a<s_marks->first?a:s_marks->first;
        n->local_end=b>s_marks->last?b:s_marks->last;
        if(!folio_reader_excerpt(s_reader,n->local_start,n->local_end,n->quote,sizeof(n->quote))){
            show_error("请缩短选区，避开插图和特殊标记。",VIEW_READING);return true;
        }
        marks_show(WR_SELECTION);return true;
    }
    if(!found)return false;
    if(held){
        s_marks->first=a;s_marks->last=b;s_marks->selecting=true;
        show_view(VIEW_READING,false);return true;
    }
    // A thought attached to a highlight shares the same text range.
    uint64_t key=0;
    for(size_t i=0;i<s_marks->spans;++i){
        const folio_wr_span_t* m=&s_marks->marks[i];
        if(a<m->start || a>=m->end)continue;
        if(m->kind==FOLIO_WR_THOUGHT){key=m->key;break;}
        if(!key)key=m->key;
    }
    if(!key)return false;
    mark_detail(key);return true;
}
