// Called on the WeRead worker. No note body crosses the command queue.
// A confirmation is for one exact local version and the account that opened it.
static bool same_note_text(const folio_wr_note_t& a,const folio_wr_note_t& b) {
    return a.kind==b.kind && !strcmp(a.book_id,b.book_id) &&
           !strcmp(a.chapter_uid,b.chapter_uid) && !strcmp(a.range,b.range) &&
           !strcmp(a.quote,b.quote) && (a.kind!=FOLIO_WR_THOUGHT ||
           (a.is_private && b.is_private && !strcmp(a.content,b.content)));
}
static bool same_note_owner(const uint8_t owner[32]) {
    uint8_t check[32];
    return owner_digest(check) && !memcmp(check,owner,32);
}
static bool still_note_owner(const uint8_t owner[32]) {
    if(cancelled(nullptr))return false;
    if(same_note_owner(owner))return true;
    fail("账号已变化，笔记操作停止。");
    return false;
}
static bool load_remote_notes(const uint8_t owner[32],uint8_t kind,std::vector<folio_wr_note_t>& rows,
                              bool& full,bool* omitted_on_download=nullptr) {
    rows.clear();
    full=false;
    if(omitted_on_download)*omitted_on_download=false;
    Error error;
    const bool highlight=kind==FOLIO_WR_HIGHLIGHT;
    if(!still_note_owner(owner))return false;
    if(highlight){
        const Chapter* chapter=active_book.id==local_anchor.book_id?find_chapter(local_anchor.chapter_uid):nullptr;
        if(!chapter && cloud.book_id==active_book.id)chapter=find_chapter(cloud.chapter_uid.c_str());
        if(!chapter && !chapters.empty())chapter=&chapters.front();
        if(!chapter){fail("本书缺少可核对的章节，未查询划线。");return false;}
        if(!client.EnsureNoteReader(active_book.id,chapter->uid,&error)){
            if(!cancelled(nullptr))fail(error);
            return false;
        }
        if(!still_note_owner(owner))return false;
    }
    bool omitted=false;
    bool ok=client.PersonalNotes(active_book.id,kind,&rows,&full,&error,false,&omitted);
    if(!ok && !(highlight && omitted)) {
        if(!cancelled(nullptr))fail(error);
        return false;
    }
    if(!still_note_owner(owner))return false;
    if(!highlight || (ok && full))return ok;
    // One whole-book read can complete a partial zero-cursor read. Missing
    // fields are not evidence of absence, even after two successful HTTP calls.
    std::vector<folio_wr_note_t> other;
    bool whole=false,second_omitted=false;
    if(!client.PersonalNotes(active_book.id,kind,&other,&whole,&error,true,&second_omitted)){
        // Only an explicit manual pull may continue to independent thoughts.
        // The client sets both flags only for successful, validated envelopes.
        if(omitted_on_download && omitted && second_omitted && error.code==ErrorCode::Malformed &&
           (!error.http_status || error.http_status==200) && !error.server_code){
            if(!still_note_owner(owner))return false;
            rows.clear();
            full=false;
            *omitted_on_download=true;
            return true;
        }
        if(!cancelled(nullptr)){
            if(omitted && second_omitted)fail("微信读书未返回划线列表，保留本机记录。");
            else fail(error);
        }
        return false;
    }
    if(!still_note_owner(owner))return false;
    for(const auto& prior:rows){
        if(std::none_of(other.begin(),other.end(),[&](const folio_wr_note_t& next){
            return !strcmp(prior.id,next.id) && prior.updated==next.updated && same_note_text(prior,next);
        })){
            full=false;
            if(!omitted_on_download){fail("两次查询的划线不一致，请重新下载核对。");return false;}
            return true;
        }
    }
    rows=std::move(other);
    full=whole;
    return true;
}
static bool merge_remote_notes(const uint8_t owner[32],uint8_t kind,const std::vector<folio_wr_note_t>& rows,bool full) {
    bool saved=full ? folio_wr_notes_snapshot(book_path,owner,kind,rows.data(),rows.size()) :
        (rows.empty() || folio_wr_notes_merge(book_path,owner,rows.data(),rows.size()));
    if(!saved)fail("本机笔记未能更新，请检查存储卡和正文版本。");
    return saved;
}
static void sync_notes(const char* ticket) {
    uint8_t owner[32];
    if(selected==SIZE_MAX || !book_path[0] || status.state!=FOLIO_WR_SYNC || !owner_digest(owner)){
        fail("请重新打开本书的同步页面。");return;
    }
    retry_task=RetryTask::Sync;
    if(!connected())return;
    work(ticket?"正在核对这条笔记":"正在读取我的划线和想法");
    std::vector<folio_wr_note_t> rows;
    bool full=false;
    if(!ticket) {
        bool all=true,unlisted=false;
        for(uint8_t kind:{FOLIO_WR_HIGHLIGHT,FOLIO_WR_THOUGHT}){
            const bool marks=kind==FOLIO_WR_HIGHLIGHT;
            if(!load_remote_notes(owner,kind,rows,full,marks?&unlisted:nullptr))return;
            if(marks && unlisted)continue;
            if(!merge_remote_notes(owner,kind,rows,full))return;
            all=all&&full;
        }
        if(unlisted){
            publish(FOLIO_WR_SYNC,full?"未返回划线列表，保留本机划线。想法已更新。":
                "未返回划线列表，保留本机划线。已合并返回的想法，保留其他记录。",false,FOLIO_WR_NOTICE_NOTES);
            return;
        }
        publish(FOLIO_WR_SYNC,all?"笔记已更新。返回本书查看划线和想法。":"已合并返回的笔记。未确认完整列表，保留其他记录。",false,FOLIO_WR_NOTICE_NOTES);
        return;
    }
    unsigned long long key=0,version=0;
    char expected[192];
    if(std::sscanf(ticket,"%16llx-%16llx",&key,&version)!=2){fail("请重新确认要上传的笔记。");return;}
    int n=snprintf(expected,sizeof(expected),"%016llx-%016llx-",key,version);
    for(int i=0;i<32;++i)snprintf(expected+n+2*i,3,"%02x",owner[i]);
    snprintf(expected+n+64,sizeof(expected)-n-64,"/%s",active_book.id.c_str());
    auto row=std::make_unique<folio_wr_note_t>();
    if(strcmp(expected,ticket) || !folio_wr_notes_get(book_path,owner,key,row.get()) ||
       row->version!=version || row->state!=FOLIO_WR_PENDING || active_book.id!=row->book_id){
        fail("笔记或账号已变化，请返回本书重新确认。");return;
    }
    const uint8_t kind=row->kind;
    if(kind==FOLIO_WR_THOUGHT && !row->is_private) {fail("仅支持自己的私密想法。");return;}
    if(!load_remote_notes(owner,kind,rows,full))return;
    bool found=false;
    for(const auto& remote:rows){
        if(row->op==FOLIO_WR_CREATE && same_note_text(*row,remote)){
            fail("云端已有相同笔记，请先下载核对。");return;
        }
        if(row->id[0] && !strcmp(remote.id,row->id)){
            if(kind==FOLIO_WR_THOUGHT && !remote.is_private){fail("想法可见范围已改变，未提交。");return;}
            found=true;
        }
    }
    if(row->op!=FOLIO_WR_CREATE && !found) {fail("未找到对应的云端笔记，未修改。");return;}
    if(row->op==FOLIO_WR_CREATE) {
        if(!full){fail("笔记列表不完整，无法排除已有记录，未提交。");return;}
        folio_weread_position_t pos{};
        char error_text[96];Error error;
        if(!row->mapped || !folio_weread_cache_local_to_cloud(book_path,row->local_start,&pos,error_text,sizeof(error_text)) ||
           strcmp(pos.chapter_uid,row->chapter_uid) || pos.source_hash!=row->source_hash || !verify_source(pos,&error)){
            if(error.code!=ErrorCode::None)fail(error);else fail("原文已改变或缺失，保留本地笔记。");
            return;
        }
    } else {
        if(!merge_remote_notes(owner,kind,rows,false))return;
        if(!folio_wr_notes_get(book_path,owner,key,row.get()) || row->state!=FOLIO_WR_PENDING || row->version!=version){
            fail("手机已修改笔记，请先核对。");return;
        }
    }
    if(!still_note_owner(owner))return;
    if(!folio_wr_notes_begin(book_path,owner,row.get())){fail("无法保存待核对记录，未联网写入。");return;}
    Error error;
    std::string remote_id;
    const bool removal=row->op==FOLIO_WR_DELETE;
    if(!client.SaveNote(*row,&remote_id,&error,find_chapter(row->chapter_uid))){
        // A rejected local validation has no side effects. All ambiguous writes stay quarantined.
        if(error.code==ErrorCode::InvalidArgument || error.code==ErrorCode::Unsupported)
            (void)folio_wr_notes_finish(book_path,owner,row.get(),false,nullptr);
        if(!cancelled(nullptr))fail(error);
        return;
    }
    if(!same_note_owner(owner)){fail("账号已变化，本次结果待核对。");return;}
    if(row->op==FOLIO_WR_CREATE){
        // Record the server-assigned identity before a readback can fail or
        // be cancelled. Never claim an id which predated this operation.
        if(remote_id.empty() || std::any_of(rows.begin(),rows.end(),[&](const folio_wr_note_t& previous){
            return remote_id==previous.id;
        }) || !folio_wr_notes_receipt(book_path,owner,row.get(),remote_id.c_str())){
            fail("未能保存新的笔记编号，结果待核实，不会自动重发。");return;
        }
    }
    if(!load_remote_notes(owner,kind,rows,full))return;
    const folio_wr_note_t* match=nullptr;
    for(const auto& remote:rows){
        if(!strcmp(remote.id,row->id)){
            if(match){fail("云端笔记编号重复，结果待核实。");return;}
            match=&remote;
        }
    }
    // A partial list can prove a positive match but cannot prove a deletion.
    // Merge the exact readback so the next edit checks its cloud timestamp.
    const bool verified=removal ?
        (full && !match && folio_wr_notes_finish(book_path,owner,row.get(),true,remote_id.c_str())) :
        (match && same_note_text(*row,*match) && folio_wr_notes_merge(book_path,owner,match,1) &&
            folio_wr_notes_get(book_path,owner,key,row.get()) && row->state==FOLIO_WR_SYNCED &&
            !strcmp(row->id,match->id) && same_note_text(*row,*match));
    if(!verified){
        publish(FOLIO_WR_SYNC,"写入尚未核实，请下载笔记核对。不会自动重发。",false,FOLIO_WR_NOTICE_NOTES);return;
    }
    publish(FOLIO_WR_SYNC,removal?"已核对云端删除结果。":"云端笔记已经回读核对。",false,FOLIO_WR_NOTICE_NOTES);
}
