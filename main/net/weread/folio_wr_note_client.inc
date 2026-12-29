// The existing HTTPS origin, session lifecycle, access pauses and cancellation
// apply to personal annotations as well. Never fall back to community results.
namespace {
constexpr size_t kNoteWindow = 160;
template<size_t N> bool note_string(char (&buffer)[N], const std::string& value) {
    if (value.size() >= N) return false;
    std::memcpy(buffer, value.c_str(), value.size() + 1);
    return true;
}
bool parse_note(cJSON* object, uint8_t kind, const std::string& book, const char* owner,
                folio_wr_note_t& row) {
    const bool thought = kind == FOLIO_WR_THOUGHT;
    if (thought && field(object,"review")) {
        if ((field(object,"bookId") && string(object,"bookId",63)!=book) ||
            (field(object,"userVid") && string(object,"userVid",63)!=owner) ||
            (field(object,"vid") && string(object,"vid",63)!=owner)) return false;
        object=field(object,"review");
    }
    if (!cJSON_IsObject(object)) return false;
    if (field(object,"bookId") && string(object,"bookId",63)!=book) return false;
    const auto author=field(object,"author");
    bool identified=false;
    for(auto* subject:{object,author}){
        if (!subject) continue;
        for(auto name:{"userVid","vid"})if(field(subject,name)){
            if(string(subject,name,63)!=owner)return false;
            identified=true;
        }
    }
    if(thought && !identified)return false;
    row.kind=kind;
    row.is_private=ack_flag(field(object,"isPrivate"))==AckFlag::Yes;
    uint32_t updated=0;
    if (!number(field(object,"updateTime"),&updated)) number(field(object,"createTime"),&updated);
    row.updated=updated;
    return note_string(row.book_id,book) &&
        note_string(row.id,string(object,thought?"reviewId":"bookmarkId",95)) && row.id[0] &&
        note_string(row.chapter_uid,string(object,"chapterUid",63)) &&
        note_string(row.range,string(object,"range",47)) &&
        note_string(row.quote,string(object,thought?"abstract":"markText",511)) &&
        (!thought || note_string(row.content,string(object,"content",1023))) &&
        (thought ? !!row.content[0] : !!row.quote[0]);
}
}
bool Client::PersonalNotes(const std::string& book, uint8_t kind, std::vector<folio_wr_note_t>* out,
                           bool* complete, Error* e, bool whole_book, bool* unlisted) noexcept { try {
    if(unlisted)*unlisted=false;
    clear(e);
    if (!out || !complete || (kind!=FOLIO_WR_HIGHLIGHT && kind!=FOLIO_WR_THOUGHT))
        return fail(e,ErrorCode::InvalidArgument,"笔记查询参数无效");
    *complete=false;
    out->clear();
    if (!Ready(book,e)) return false;
    const std::string owner=AccountId();
    const bool thought=kind==FOLIO_WR_THOUGHT;
    std::string cursor="0";
    for (unsigned page=0;page<8;++page) {
        const std::string path=thought ?
            "/web/review/list?bookId="+book+"&listType=11&mine=1&count=20&synckey="+cursor :
            "/web/book/bookmarklist?bookId="+book+(whole_book?"&type=1":"&syncKey=0");
        // Use the genuine reader context for this book only. Standalone reads
        // have no source page. Never substitute an unrelated page or account.
        const std::string source=thought ? kHost : (token_book_==book?reader_page_:std::string());
        auto r=Request("GET",path,{},source,e);
        if (!response_ok(r,e)) return false;
        Json j=parse(r.body);
        if (!j || !LoggedIn() || owner!=AccountId())
            return fail(e,ErrorCode::Malformed,"个人笔记响应无效");
        if (!server_ok(j.get(),e)) return false;
        if (!cJSON_IsObject(j.get())) return fail(e,ErrorCode::Malformed,"无效的笔记响应");
        for (auto name:{"errcode","errCode"}) {
            uint32_t code=0;
            if (field(j.get(), name) && (!number(field(j.get(), name), &code) || code))
                return fail(e,ErrorCode::Malformed,"笔记查询未确认");
        }
        if((field(j.get(),"bookId") && string(j.get(),"bookId",63)!=book) ||
           (field(j.get(),"userVid") && string(j.get(),"userVid",63)!=owner) ||
           (field(j.get(),"vid") && string(j.get(),"vid",63)!=owner))
            return fail(e,ErrorCode::Conflict,"笔记所属账号或书籍不一致");
        cJSON* rows=field(j.get(),thought?"reviews":"updated");
        // A zero-cursor web snapshot normally has updated + removed + synckey.
        // Missing updated does not by itself prove an empty notebook.
        const auto* removed = field(j.get(),"removed");
        const auto cursorText = thought ? std::string() : string(j.get(),"synckey",32);
        const bool snapshot = !thought && cJSON_IsArray(removed) && !cursorText.empty() &&
                              cursorText.find_first_not_of("0123456789")==std::string::npos;
        if (!cJSON_IsArray(rows)) {
            uint32_t total=1;
            if (!thought && !rows && number(field(j.get(),"totalCount"),&total) && total==0 &&
                (!field(j.get(),"hasMore") || ack_flag(field(j.get(),"hasMore"))==AckFlag::No)) {
                *complete=true;
                return true;
            }
            if (!thought && !rows && unlisted && !field(j.get(),"hasMore") && !field(j.get(),"totalCount")) {
                // Some untouched notebooks omit the field. Keep this distinct
                // from a proven empty list, even on the unpaginated endpoint.
                bool blank=true;
                for (auto* child=j->child;child;child=child->next) {
                    const std::string key=child->string?child->string:"";
                    uint32_t v=1;
                    if ((key=="removed"||key=="chapters") && cJSON_IsArray(child) && !child->child)continue;
                    if ((key=="synckey"||key=="errCode"||key=="errcode") && number(child,&v) && !v)continue;
                    if (key=="bookId"||key=="vid"||key=="userVid")continue;
                    if (key=="book" && string(child,"bookId",63)==book)continue;
                    blank=false;
                }
                *unlisted=blank;
            }
            return fail(e,ErrorCode::Malformed,"未返回个人笔记列表");
        }
        size_t before=out->size();
        for (auto* item=rows->child;item;item=item->next) {
            if (!thought && field(item,"type")) {
                uint32_t type;
                if (!number(field(item,"type"),&type)) return fail(e,ErrorCode::Malformed,"划线类型无效");
                if (type!=1) continue;
            }
            if (out->size()>=kNoteWindow) return true;
            out->emplace_back();
            auto& row=out->back();
            if (!parse_note(item,kind,book,owner.c_str(),row))
                return fail(e,ErrorCode::Malformed,"无法核实笔记所属账号或内容，保留本机记录");
            for(size_t i=0;i+1<out->size();++i)
                if (!std::strcmp(row.id,(*out)[i].id)) {
                    out->pop_back(); return true;
                }
        }
        const AckFlag more=ack_flag(field(j.get(),"hasMore"));
        uint32_t total=0;
        const bool counted=number(field(j.get(),"totalCount"),&total);
        if((!counted && field(j.get(),"totalCount")) || more==AckFlag::Invalid)
            return fail(e,ErrorCode::Malformed,"笔记分页信息无效");
        // Require either an explicit end or a matching total for the whole query.
        if (more!=AckFlag::Yes) {
            *complete=counted ? out->size()==total : (more==AckFlag::No || snapshot ||
                      (!thought && whole_book && !field(j.get(),"hasMore") && cJSON_IsArray(field(j.get(),"chapters"))));
            return true;
        }
        if (!thought || out->size()==before || out->size()>=kNoteWindow) return true;
        auto next=string(j.get(),"synckey",32);
        if(next.empty() || next==cursor || next=="0" || next.find_first_not_of("0123456789")!=std::string::npos)
            return true;
        cursor=next;
    }
    return true;
} WR_CATCH_BOOL(e) }

// The web highlight format uses conventional Base64 of the selected UTF-8 bytes.
static std::string mark_base64(const char* text) {
    constexpr char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const size_t length=std::strlen(text);
    std::string out;
    for(size_t i=0;i<length;i+=3) {
        const uint8_t* b=reinterpret_cast<const uint8_t*>(text+i);
        uint32_t v=(uint32_t)b[0]<<16;
        if (i+1<length) v|=(uint32_t)b[1]<<8;
        if (i+2<length) v|=b[2];
        out+=alphabet[v>>18];out+=alphabet[(v>>12)&63];
        out+=i+1<length?alphabet[(v>>6)&63]:'=';
        out+=i+2<length?alphabet[v&63]:'=';
    }
    return out;
}
bool Client::SaveNote(const folio_wr_note_t& note, std::string* id, Error* e, const Chapter* chapter) noexcept { try {
    clear(e);
    if (!id || !Ready(note.book_id,e)) return false;
    id->clear();
    const bool thought=note.kind==FOLIO_WR_THOUGHT;
    const bool create=note.op==FOLIO_WR_CREATE;
    const bool remove=note.op==FOLIO_WR_DELETE;
    if ((!thought && note.kind!=FOLIO_WR_HIGHLIGHT) ||
        (!create && !remove && !(thought && note.op==FOLIO_WR_EDIT)) ||
        (create && note.id[0]) || (!create && !note.id[0]) ||
        (thought && (!note.is_private || (!remove && !note.content[0]))) ||
        (create && (!note.mapped || !note.quote[0] || !note.range[0] || !safe_id(note.chapter_uid))))
        return fail(e,ErrorCode::InvalidArgument,"笔记未确认或不属于私密想法");
    const char* path=thought ? (remove?"/web/review/delete":create?"/web/review/add":"/web/review/edit") :
                               (remove?"/web/book/removeBookmark":"/web/book/addBookmark");
    Json obj(cJSON_CreateObject());
    if (!obj) throw std::bad_alloc();
    const auto str=[&](const char* key,const char* v){if(!cJSON_AddStringToObject(obj.get(),key,v))throw std::bad_alloc();};
    const auto num=[&](const char* key,uint32_t v){if(!cJSON_AddNumberToObject(obj.get(),key,v))throw std::bad_alloc();};
    if (create) {
        const char* p=note.chapter_uid;
        uint64_t uid=0;
        for (;*p;++p) if(*p<'0'||*p>'9'||(uid=uid*10+(*p-'0'))>UINT32_MAX)
            return fail(e,ErrorCode::Unsupported,"本章编号不支持笔记写入");
        if((chapter && chapter->uid!=note.chapter_uid) || (!thought && (!chapter || !chapter->book_version)))
            return fail(e,ErrorCode::Unsupported,"缺少已核对的书籍版本，保留本机划线");
        str("bookId",note.book_id);
        if(thought)str("chapterUid",note.chapter_uid);else num("chapterUid",(uint32_t)uid);
        if(chapter) {
            num("chapterIdx",chapter->index);
            if(chapter->book_version)num("bookVersion",chapter->book_version);
        }
        str("range",note.range);
        if(thought)str("abstract",note.quote);else str("markText",mark_base64(note.quote).c_str());
        num("type",1);
        if (!thought) {num("style",1);num("colorStyle",0);}
    } else if (thought) str("reviewId",note.id);
    else str("bookmarkId",note.id);
    if (thought && !remove) {
        str("content",note.content);num("isPrivate",1);
        if (!create) {
            str("bookId",note.book_id);num("type",1);
            num("friendship",0);num("notVisibleToFriends",0);
            str("fromId",AccountId());
            if (!cJSON_AddArrayToObject(obj.get(),"pictures")) throw std::bad_alloc();
        }
    }
    std::unique_ptr<char,decltype(&cJSON_free)> text(cJSON_PrintUnformatted(obj.get()),cJSON_free);
    if (!text) throw std::bad_alloc();
    if(std::strlen(text.get())>8192) return fail(e,ErrorCode::Limit,"笔记过长");
    const std::string owner=AccountId();
    auto r=Request("POST",path,text.get(),kHost,e);
    if(!response_ok(r,e)) return false;
    Json reply=parse(r.body);
    if (!reply || !LoggedIn() || owner!=AccountId())
        return fail(e,ErrorCode::Uncertain,"笔记结果待核实");
    if (!server_ok(reply.get(),e)) return false;
    if (!cJSON_IsObject(reply.get())) return fail(e,ErrorCode::Uncertain,"缺少可核对的回执");
    if (remove && ack_flag(field(reply.get(),"succ"))!=AckFlag::Yes &&
        ack_flag(field(reply.get(),"success"))!=AckFlag::Yes)
        return fail(e,ErrorCode::Uncertain,"未收到明确的删除回执");
    cJSON* result=reply.get();
    const char* key=thought?"reviewId":"bookmarkId";
    *id=string(result,key,95);
    if (id->empty()) *id=string(field(result,thought?"review":"bookmark"),key,95);
    for (auto name:{"succ","success","succeed"}) {
        if (field(result,name) && ack_flag(field(result,name))!=AckFlag::Yes)
            return fail(e,ErrorCode::Uncertain,"提交未确认，需回读笔记");
    }
    if (!create && !id->empty() && *id!=note.id) return fail(e,ErrorCode::Uncertain,"笔记编号不一致");
    if (!create) *id=note.id;
    // Neither an HTTP 200 nor an ID alone credits a change. Caller verifies a fresh list.
    return true;
} WR_CATCH_BOOL(e) }
