#include "folio_weread_client.h"
#include "folio_weread_crypto.h"
#include "vendor/cjson/cJSON.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <vector>
#include <algorithm>
using namespace folio::weread;
static uint64_t mock_milliseconds;
namespace folio::weread { uint64_t TestMonotonicMilliseconds(); }
uint64_t folio::weread::TestMonotonicMilliseconds(){return mock_milliseconds;}
struct Step { const char* path; std::string body; int status = 200; ErrorCode failure = ErrorCode::None; bool sent = true; std::vector<std::string> cookies; uint32_t delay_ms = 0; RequestPhase phase = RequestPhase::Complete; };
struct Mock {
    std::vector<Step> steps;
    size_t index = 0;
    std::vector<std::string> posts;
    std::vector<std::string> cookies;
    std::vector<uint32_t> timeouts;
    std::string last_reader, expected_note_source;
    bool throw_oom = false;
    static void run(const HttpRequest& q, HttpResponse* r, CancelCheck, void* ctx) {
        auto& m = *static_cast<Mock*>(ctx);
        if (m.throw_oom) throw std::bad_alloc();
        assert(q.url.rfind("https://weread.qq.com/", 0) == 0);
        assert(m.index < m.steps.size());
        const auto& s = m.steps[m.index++];
        assert(q.url.find(s.path) != std::string::npos);
        if (q.url.find("/web/reader/") != std::string::npos) m.last_reader = q.url;
        if (q.url.find("/web/book/bookmarklist?") != std::string::npos) {
            assert(q.method == "GET" && q.body.empty());
            assert(q.url == std::string("https://weread.qq.com") + s.path);
            assert(q.referer == m.expected_note_source);
        }
        m.timeouts.push_back(q.timeout_ms);
        mock_milliseconds+=std::min(q.timeout_ms,s.delay_ms);
        m.cookies.push_back(q.cookie);
        if (q.method == "POST") m.posts.push_back(q.body);
        r->status = s.status; r->failure = s.failure; r->sent = s.sent;
        r->set_cookies = s.cookies; r->phase = s.phase;
        if (!q.consume) r->body = s.body;
        else if (s.body.size() > q.max_response) r->failure = ErrorCode::Limit;
        else if (s.status == 200) {
            for (size_t i = 0; i < s.body.size() && r->failure == ErrorCode::None; i += 17)
                r->failure = q.consume(q.consume_context, s.body.data()+i, std::min<size_t>(17, s.body.size()-i));
        }
        if(s.delay_ms>q.timeout_ms){r->failure=ErrorCode::Timeout;r->body.clear();}
    }
    void reset(std::vector<Step> s) { steps = std::move(s); index = 0; posts.clear(); cookies.clear();timeouts.clear();mock_milliseconds=0; }
};
static bool fetch_shelf(Client& client, std::vector<Book>* out, Error* error) {
    struct Collector : ShelfSink {
        std::vector<Book> rows;
        bool append(const Book& b) override { rows.push_back(b); return true; }
    } sink;
    std::vector<uint16_t> order;
    out->clear();
    if (!client.FetchShelf(sink, &order, error)) return false;
    for (auto i : order) out->push_back(std::move(sink.rows[i]));
    return true;
}
static void login(Client& c, Mock& m, const char* id = "123") {
    c.Logout();
    m.reset({{"getLoginUid", "{\"uid\":\"qr_123\"}"},
             {"getLoginInfo", "{\"succeed\":true}", 200, ErrorCode::None, true, {std::string("wr_vid=") + id + "; Secure", "wr_skey=TEST_COOKIE; Secure", "wr_rt=TEST_REFRESH; Secure"}}});
    QrSession q; QrState state; Error e;
    assert(c.BeginQrLogin(&q, &e)); assert(q.url == "https://weread.qq.com/web/confirm?uid=qr_123");
    assert(c.PollQrLogin(q, "", &state, &e)); assert(state == QrState::Complete && c.LoggedIn());
}
static std::string load(const std::string& p) { std::ifstream f(p, std::ios::binary); assert(f); return {std::istreambuf_iterator<char>(f), {}}; }
static void test_session_rotation() {
    static Session stored;
    static int saves = 0;
    static bool writable = true;
    Mock m;
    Client c(Mock::run, &m, [](const Session& session) {
        ++saves;
        if (writable) stored = session;
        return writable;
    });
    login(c, m);
    assert(saves == 0 && c.ExportSession(&stored));
    std::vector<Book> shelf;
    Error e;
    m.reset({{"shelf/sync", "", 200, ErrorCode::Timeout, true, {"wr_skey=NEXT"}, 0, RequestPhase::Body}});
    assert(!fetch_shelf(c, &shelf, &e) && e.code == ErrorCode::Timeout);
    assert(saves == 1 && !std::strcmp(stored.skey, "NEXT"));
    c.Logout();
    assert(c.RestoreSession(stored));
    m.reset({{"shelf/sync", R"({"books":[]})", 200, ErrorCode::None, true, {"wr_skey=NEXT"}}});
    assert(fetch_shelf(c, &shelf, &e) && m.cookies.front().find("wr_skey=NEXT") != std::string::npos && saves == 1);
    writable = false;
    m.reset({{"shelf/sync", R"({"books":[]})", 200, ErrorCode::None, true, {"wr_skey=THIRD"}}});
    assert(fetch_shelf(c, &shelf, &e) && saves == 2);
    writable = true;
    m.reset({{"shelf/sync", R"({"books":[]})"}});
    assert(fetch_shelf(c, &shelf, &e) && saves == 3 && !std::strcmp(stored.skey, "THIRD"));
    m.reset({{"shelf/sync", "", 401, ErrorCode::None, true, {"wr_skey=REJECTED"}}});
    assert(!fetch_shelf(c, &shelf, &e) && e.code == ErrorCode::SessionExpired && saves == 3 && m.index == 1);
    m.reset({{"shelf/sync", "", 200, ErrorCode::Transport, true, {"wr_skey=PARTIAL"}, 0, RequestPhase::Headers}});
    assert(!fetch_shelf(c, &shelf, &e) && saves == 3);
    for (ErrorCode failure : {ErrorCode::Storage, ErrorCode::Malformed, ErrorCode::Limit, ErrorCode::NoMemory}) {
        int before = saves;
        const std::string rotated = "ROTATED_" + std::to_string(before);
        m.reset({{"shelf/sync", "", 200, failure, true, {"wr_skey=" + rotated}, 0, RequestPhase::Body}});
        assert(!fetch_shelf(c, &shelf, &e) && e.code == failure);
        assert(saves == before + 1 && stored.skey == rotated);
        c.Logout();
        assert(c.RestoreSession(stored));
        m.reset({{"shelf/sync", R"({"books":[]})"}});
        assert(fetch_shelf(c, &shelf, &e) && m.cookies[0].find("wr_skey=" + rotated) != std::string::npos);
    }
    QrSession qr; QrState state; Session pending;
    m.reset({{"getLoginUid", R"({"uid":"qr_pending"})", 200, ErrorCode::None, true,
              {"wr_vid=123", "wr_skey=PARTIAL_QR"}}});
    assert(c.BeginQrLogin(&qr, &e) && !c.LoggedIn() && !c.ExportSession(&pending) && !*c.AccountId());
    assert(!fetch_shelf(c, &shelf, &e) && m.index==1);
    m.reset({{"getLoginInfo", R"({"logicCode":"NEED_OTP"})",200,ErrorCode::None,true,{},65000}});
    assert(c.PollQrLogin(qr, "", &state, &e,75000) && state == QrState::NeedOtp && !c.LoggedIn());
    assert(m.index==1 && m.timeouts.front()==75000);
    m.reset({{"getLoginInfo", R"({"succeed":true})"}});
    assert(c.PollQrLogin(qr, "1234", &state, &e) && state == QrState::Complete && c.ExportSession(&pending));
    assert(m.index==1 && m.timeouts.front()==30000);
    // Confirmed JSON credentials use the same durable fields as Set-Cookie.
    m.reset({{"getLoginUid", R"({"uid":"qr_confirm"})"},
             {"getLoginInfo", R"({"data":{"succeed":true,"webLoginVid":"123","accessToken":"LONG_FIXTURE","refreshToken":"JSON_FIXTURE"}})"}});
    assert(c.BeginQrLogin(&qr,&e) && c.PollQrLogin(qr,"",&state,&e) && state==QrState::Complete);
    assert(c.ExportSession(&pending) && !strcmp(pending.rt,"JSON_FIXTURE"));
    int before=saves;
    m.reset({{"shelf/sync", R"({"books":[]})", 200, ErrorCode::None, true,
              {" wr_skey = NEW= \t; Secure", "\twr_rt=ROTATED; Secure", "ignored=abc"}}});
    assert(fetch_shelf(c,&shelf,&e) && saves==before+1 && m.cookies[0].find("wr_rt=JSON_FIXTURE")!=std::string::npos);
    assert(c.ExportSession(&pending) && !memcmp(&stored,&pending,sizeof(stored)));
    assert(!strcmp(stored.skey,"NEW=") && !strcmp(stored.rt,"ROTATED"));
    c.Logout();assert(c.RestoreSession(stored));
    m.reset({{"shelf/sync", R"({"books":[]})", 200, ErrorCode::None, true, {"wr_skey=; Max-Age=0"}}});
    assert(!fetch_shelf(c,&shelf,&e) && e.code==ErrorCode::SessionExpired && !c.LoggedIn());
    assert(m.index==1 && saves==before+1);
}
static void test_personal_notes() {
    Mock mock; Client client(Mock::run,&mock); Error error;
    std::vector<folio_wr_note_t> rows;
    bool full=true;
    mock.reset({});
    assert(!client.PersonalNotes("book1",FOLIO_WR_THOUGHT,&rows,&full,&error) && !full);
    login(client,mock);
    const char* mine="/web/review/list?bookId=book1&listType=11&mine=1&count=20&synckey=0";
    const char* marks="/web/book/bookmarklist?bookId=book1&syncKey=0";
    const char* typed="/web/book/bookmarklist?bookId=book1&type=1";
    auto get=[&](uint8_t kind){
        return client.PersonalNotes("book1",kind,&rows,&full,&error);
    };
    mock.reset({{mine,R"({"hasMore":true,"synckey":501,"reviews":[{"review":{"bookId":"book1","reviewId":"a","author":{"userVid":123},"content":"测试想法","isPrivate":1}}]})"},
                {"synckey=501",R"({"hasMore":0,"totalCount":2,"reviews":[{"userVid":"123","reviewId":"b","content":"第二条","isPrivate":true}]})"}});
    assert(get(FOLIO_WR_THOUGHT) && full && rows.size()==2 && mock.index==2 && mock.posts.empty());
    assert(!strcmp(rows[0].id,"a") && !strcmp(rows[0].content,"测试想法") && rows[0].is_private);
    for(const char* body:{
        R"({"bookId":"other","reviews":[],"hasMore":false})",
        R"({"userVid":"456","reviews":[],"hasMore":false})",
        R"({"vid":456,"reviews":[],"hasMore":false})",
        R"({"reviews":[{"vid":456,"review":{"reviewId":"a","userVid":123,"content":"wrong wrapper"}}]})",
        R"({"reviews":[],"hasMore":"bogus"})",
        R"({"reviews":[],"totalCount":"bogus","hasMore":false})",
        R"({"reviews":[{"bookId":"foreign","review":{"reviewId":"a","userVid":123,"content":"wrong wrapper"}}]})",
        R"({"reviews":[{"userVid":456,"review":{"reviewId":"a","userVid":123,"content":"wrong wrapper"}}]})",
        R"({"reviews":[{"reviewId":"r","userVid":"123","author":{"userVid":"456"},"content":"conflicting owner"}]})",
        R"({"reviews":[{"reviewId":"r","content":"no author"}]})",
        R"({"reviews":[{"userVid":"456","reviewId":"r","content":"other account"}]})",
        R"({"reviews":[{"userVid":"123","reviewId":"r","content":""}]})",
        R"({"reviews":[{"userVid":"123","reviewId":"r","bookId":"book2","content":"other book"}]})",
        R"({"reviews":[{"userVid":"123","reviewId":"r","content":"ok"},{"userVid":"456","reviewId":"s","content":"foreign"}]})",
        R"({"reviews":null})",R"({"reviews":[1]})","not json"}){
        mock.reset({{mine,body}});
        assert(!get(FOLIO_WR_THOUGHT) && !full && mock.posts.empty());
    }
    mock.reset({{mine,R"({"reviews":[{"reviewId":"a","userVid":123,"content":"A"}],"hasMore":1,"synckey":"bad/cursor"})"}});
    assert(get(FOLIO_WR_THOUGHT) && !full && rows.size()==1 && mock.index==1);
    mock.reset({{mine,R"({"reviews":[{"reviewId":"a","userVid":123,"content":"A"}],"hasMore":1,"synckey":1})"},
                {"synckey=1",R"({"reviews":[{"reviewId":"a","userVid":123,"content":"A"}],"hasMore":0})"}});
    assert(get(FOLIO_WR_THOUGHT) && !full && rows.size()==1);
    mock.reset({{marks,R"({"updated":[{"type":1,"chapterUid":12,"bookmarkId":"m","bookId":"book1","userVid":"123","markText":"正文","range":"12-14"}],"totalCount":1,"hasMore":0})"}});
    assert(get(FOLIO_WR_HIGHLIGHT) && full && rows.size()==1 && !strcmp(rows[0].quote,"正文") && !strcmp(rows[0].chapter_uid,"12"));
    mock.reset({{marks,R"({"updated":[{"bookmarkId":"m","markText":"正文"}],"totalCount":1})"}});
    assert(get(FOLIO_WR_HIGHLIGHT) && full && rows.size()==1);
    // A zero-cursor snapshot may omit totalCount and hasMore. Bookmarks
    // (type 0) are not highlights, and must never become editable records.
    mock.reset({{marks,R"({"bookId":"book1","synckey":417,"removed":[],"updated":[
        {"type":0,"bookmarkId":"skip","chapterUid":12},
        {"type":1,"bookmarkId":"m","userVid":123,"markText":"正文","range":"12-14","chapterUid":"12"}]})"}});
    assert(get(FOLIO_WR_HIGHLIGHT) && full && rows.size()==1 && !strcmp(rows[0].id,"m"));
    for(const char* body:{R"({"updated":[],"removed":[],"synckey":0})",R"({"totalCount":0})"}) {
        mock.reset({{marks,body}});
        assert(get(FOLIO_WR_HIGHLIGHT) && full && rows.empty());
    }
    // A missing list is different from an empty list and from an invalid
    // payload. Only the service may decide to make a second read.
    bool omitted=false;
    for(const char* body:{"{}",R"({"removed":[],"synckey":0,"chapters":[]})"}) {
        mock.reset({{marks,body}});
        omitted=false;
        assert(!client.PersonalNotes("book1",FOLIO_WR_HIGHLIGHT,&rows,&full,&error,false,&omitted));
        assert(omitted && !full && rows.empty() && mock.index==1 && mock.posts.empty());
    }
    for(const char* body:{R"({"errCode":42})",R"({"errcode":"bad"})",R"({"updated":null})",
                          R"({"bookId":"other"})",R"({"vid":456})",R"({"removed":["m"]})",
                          R"({"totalCount":1})",R"({"hasMore":true})","[]"}) {
        mock.reset({{marks,body}});
        omitted=true;
        assert(!client.PersonalNotes("book1",FOLIO_WR_HIGHLIGHT,&rows,&full,&error,false,&omitted));
        assert(!omitted && !full && mock.index==1 && mock.posts.empty());
    }
    const char* chapters=R"({"updated":[{"bookmarkId":"m","markText":"正文"}],"chapters":[{"chapterUid":"12"}]})";
    mock.reset({{marks,chapters}});
    assert(get(FOLIO_WR_HIGHLIGHT) && !full && rows.size()==1);
    mock.reset({{typed,chapters}});
    assert(client.PersonalNotes("book1",FOLIO_WR_HIGHLIGHT,&rows,&full,&error,true,&omitted));
    assert(!omitted && full && rows.size()==1);
    for(const char* body:{R"({"updated":[],"chapters":[],"hasMore":1})",
                          R"({"updated":[],"chapters":[],"totalCount":1})",
                          R"({"updated":[],"chapters":"bad"})"}) {
        mock.reset({{typed,body}});
        assert(client.PersonalNotes("book1",FOLIO_WR_HIGHLIGHT,&rows,&full,&error,true,&omitted));
        assert(!omitted && !full && rows.empty());
    }
    for(const char* body:{R"({"updated":[],"removed":[],"synckey":7,"hasMore":true,"totalCount":0})",
                          R"({"updated":[],"removed":[],"synckey":0,"totalCount":1,"hasMore":0})",
                          R"({"updated":[],"removed":null,"synckey":7})",
                          R"({"updated":[],"removed":[],"synckey":-1})",
                          R"({"updated":[],"removed":[],"synckey":1.5})",
                          R"({"updated":[],"removed":[],"synckey":true})"}) {
        mock.reset({{marks,body}});
        (void)get(FOLIO_WR_HIGHLIGHT);
        assert(!full && mock.posts.empty());
    }
    for(const char* body:{R"({"updated":[],"totalCount":4})",R"({"updated":[]})",R"({"updated":[],"hasMore":0,"totalCount":2})",R"({"updated":[],"hasMore":1})"}){
        mock.reset({{marks,body}});
        assert(get(FOLIO_WR_HIGHLIGHT) && !full && rows.empty());
    }
    for(const char* body:{R"({"updated":[{"type":"invalid"}]})",
                          R"({"updated":[{"bookmarkId":"b","markText":"正文","userVid":456}]})",
                          R"({"updated":[{"bookmarkId":"b","markText":"正文","userVid":false}]})",
                          R"({"updated":[{"bookmarkId":"b","markText":"正文","userVid":123,"vid":456}]})",
                          R"({"updated":[{"bookmarkId":"b","markText":"正文","bookId":"else"}]})"}){
        mock.reset({{marks,body}});
        assert(!get(FOLIO_WR_HIGHLIGHT) && !full);
    }
    mock.reset({{marks,"",429}});
    assert(!get(FOLIO_WR_HIGHLIGHT) && error.http_status==429 && !full);
    // A cached local EPUB can reach the notes screen before any remote
    // chapter was opened. A reader URL belongs only to the book that loaded it.
    mock.reset({{"/web/reader/",R"({"psvts":"reader_fixture"})"}});
    assert(client.EnsureNoteReader("book1","12",&error) && !mock.last_reader.empty());
    mock.expected_note_source=mock.last_reader;
    mock.reset({{marks,R"({"updated":[],"removed":[],"synckey":0})"},
                {typed,R"({"updated":[],"chapters":[]})"}});
    assert(client.EnsureNoteReader("book1","13",&error) && mock.index==0);
    assert(get(FOLIO_WR_HIGHLIGHT) && full);
    assert(client.PersonalNotes("book1",FOLIO_WR_HIGHLIGHT,&rows,&full,&error,true) && full && mock.index==2);
    mock.expected_note_source.clear();
    mock.reset({{"/web/book/bookmarklist?bookId=book2&syncKey=0",R"({"updated":[],"hasMore":0})"}});
    assert(client.PersonalNotes("book2",FOLIO_WR_HIGHLIGHT,&rows,&full,&error) && full);
    client.Disconnect();
    mock.reset({{marks,R"({"updated":[],"hasMore":0})"}});
    assert(get(FOLIO_WR_HIGHLIGHT) && full);
    folio_wr_note_t note{};
    note.kind=FOLIO_WR_THOUGHT;note.op=FOLIO_WR_CREATE;note.mapped=1;note.state=FOLIO_WR_UNCERTAIN;
    strcpy(note.book_id,"book1");strcpy(note.chapter_uid,"12");strcpy(note.range,"12-14");
    strcpy(note.quote,"原文");strcpy(note.content,"我的 \"记录\"\n第二行");
    std::string id;
    Chapter context;context.uid="12";context.index=7;context.book_version=19;
    auto save=[&](){return client.SaveNote(note,&id,&error,&context);};
    mock.reset({});
    assert(!save() && mock.posts.empty()); // Never publish a public thought.
    note.is_private=1;
    mock.reset({{"/web/review/add",R"({"review":{"reviewId":"r"},"succ":true})"}});
    assert(save() && id=="r" && mock.posts.size()==1);
    cJSON* body=cJSON_Parse(mock.posts.front().c_str());assert(body);
    assert(cJSON_GetObjectItem(body,"isPrivate")->valueint==1 && !strcmp(cJSON_GetObjectItem(body,"chapterUid")->valuestring,"12"));
    assert(cJSON_GetObjectItem(body,"chapterIdx")->valueint==7 && cJSON_GetObjectItem(body,"bookVersion")->valueint==19);
    assert(!strcmp(cJSON_GetObjectItem(body,"content")->valuestring,note.content));
    assert(!strcmp(cJSON_GetObjectItem(body,"abstract")->valuestring,note.quote));
    cJSON_Delete(body);
    note.op=FOLIO_WR_EDIT;strcpy(note.id,"r");
    mock.reset({{"/web/review/edit",R"({"succ":1})"}});
    assert(save() && id=="r" && mock.posts.size()==1);
    body=cJSON_Parse(mock.posts.front().c_str());assert(body);
    assert(!strcmp(cJSON_GetObjectItem(body,"reviewId")->valuestring,note.id));
    assert(!strcmp(cJSON_GetObjectItem(body,"bookId")->valuestring,note.book_id));
    assert(!strcmp(cJSON_GetObjectItem(body,"fromId")->valuestring,"123"));
    assert(!strcmp(cJSON_GetObjectItem(body,"content")->valuestring,note.content));
    for(const char* name:{"isPrivate","type","friendship","notVisibleToFriends"}) {
        const auto* value=cJSON_GetObjectItemCaseSensitive(body,name);
        assert(cJSON_IsNumber(value) && value->valuedouble==(!strcmp(name,"isPrivate") || !strcmp(name,"type")));
    }
    auto* pictures=cJSON_GetObjectItemCaseSensitive(body,"pictures");
    assert(cJSON_IsArray(pictures) && !pictures->child);
    cJSON_Delete(body);
    for(const char* reply:{R"({"reviewId":"other"})",R"({"succ":true,"success":false})","bad json"}){
        mock.reset({{"/web/review/edit",reply}});
        assert(!save() && mock.posts.size()==1);
    }
    note.op=FOLIO_WR_DELETE;
    for(const char* reply:{"{}",R"({"reviewId":"r"})",R"({"succ":0})",R"({"succ":1,"reviewId":"wrong"})"}) {
        mock.reset({{"/web/review/delete",reply}});
        assert(!save() && mock.posts.size()==1 && mock.posts.front()==R"({"reviewId":"r"})");
    }
    mock.reset({{"/web/review/delete",R"({"success":true})"}});
    assert(save() && id=="r" && mock.posts.front()==R"({"reviewId":"r"})");
    note.kind=FOLIO_WR_HIGHLIGHT;note.op=FOLIO_WR_CREATE;note.id[0]=0;note.content[0]=0;
    mock.reset({});
    assert(!client.SaveNote(note,&id,&error) && mock.posts.empty());
    context.book_version=0;assert(!save() && mock.posts.empty());
    context.book_version=19;context.uid="13";assert(!save() && mock.posts.empty());
    context.uid="12";
    mock.reset({{"/web/book/addBookmark",R"({"bookmarkId":"b","succ":true})"}});
    assert(save() && id=="b" && mock.posts[0].find("\"markText\":\"5Y6f5paH\"")!=std::string::npos);
    body=cJSON_Parse(mock.posts[0].c_str());assert(body);
    assert(cJSON_GetObjectItem(body,"chapterUid")->valueint==12 && cJSON_GetObjectItem(body,"bookVersion")->valueint==19);
    cJSON_Delete(body);
    strcpy(note.chapter_uid,"c0");mock.reset({});
    assert(!save() && mock.posts.empty());
    puts("Personal annotation client: owner/book checks, bounded pagination, private thoughts and write acknowledgements passed");
}
static const char* progress0 = "{\"book\":{\"bookId\":\"book1\",\"chapterUid\":\"c1\",\"chapterOffset\":0,\"progress\":0}}";
static const char* progress12 = "{\"book\":{\"bookId\":\"book1\",\"chapterUid\":\"c1\",\"chapterOffset\":12,\"progress\":10}}";
static const char* tokens = "<script>window.x={\"psvts\":\"p_test\",\"pclts\":\"pc_test\",\"token\":\"t_test\"}</script>";
int main(int argc, char** argv) {
    test_session_rotation();
    test_personal_notes();
    assert(argc == 2); std::string dir = argv[1];
    Mock m; Client c(Mock::run, &m); Error e; QrState state; QrSession qr;
    assert(!c.LoggedIn());
    m.reset({{"getLoginUid", "{\"uid\":\"bad&x=1\"}"}}); assert(!c.BeginQrLogin(&qr, &e));
    m.reset({{"getLoginUid", R"({"uid":"qr_123"})"}});
    assert(c.BeginQrLogin(&qr, &e));
    for (const auto& p : std::vector<std::pair<const char*, QrState>>{{"NEED_OTP", QrState::NeedOtp},{"OTP_NOT_MATCH",QrState::OtpMismatch},{"OTP_EXPIRED",QrState::Expired}}) {
        m.reset({{"getLoginInfo", std::string("{\"logicCode\":\"") + p.first + "\"}"}});
        assert(c.PollQrLogin(qr, "1234", &state, &e) && state == p.second);
    }
    assert(!c.LoggedIn()); assert(!c.PollQrLogin(qr,"12&4",&state,&e));
    login(c,m);
    std::vector<Book> shelf;
    m.reset({{"shelf/sync", "{\"books\":[{\"bookId\":\"book1\",\"title\":\"中文书\",\"author\":\"作者\",\"cover\":\"https://img.example/a.jpg\"}],\"bookProgress\":[{\"bookId\":\"book1\",\"chapterUid\":\"c1\",\"chapterOffset\":12,\"updateTime\":123}]}"}});
    assert(fetch_shelf(c,&shelf,&e) && shelf.size()==1 && !shelf[0].cover.empty());
    for(const char* url:{"http://img.qpic.cn/a.jpg","//img.qpic.cn/a.jpg"}){
        m.reset({{"shelf/sync",std::string("{\"books\":[{\"bookId\":\"book1\",\"cover\":\"")+url+"\"}]}"}});
        assert(fetch_shelf(c,&shelf,&e)&&shelf[0].cover=="https://img.qpic.cn/a.jpg");
    }
    m.reset({{"shelf/sync",R"({"books":[
        {"bookId":"b1","cover":"https://cdn.weread.qq.com/weread/cover/01/title/s_title.jpg?v=2"},
        {"bookId":"b2","cover":"https://user@img.qpic.cn/book.jpg"},
        {"bookId":"b3","cover":"https://img.qpic.cn/bad\r\nvalue"},
        {"bookId":"b4","cover":null}],"bookProgress":[{"bookId":"b4","updateTime":32}]})"}});
    assert(fetch_shelf(c,&shelf,&e) && shelf.size()==4 && shelf.front().id=="b4");
    for(const auto& book:shelf) {
        if(book.id=="b1")assert(book.cover=="https://cdn.weread.qq.com/weread/cover/01/title/s_title.jpg?v=2");
        else assert(book.cover.empty());
    }
    m.reset({{"shelf/sync",R"({"books":[
        {"bookId":"b1","coverUrl":"HTTPS://IMG.QPIC.CN:443/Title.jpg?token=KeepCase"},
        {"bookId":"b2","bookInfo":{"bookId":"b2","cover":"http://img.qpic.cn:80/2.jpg"}},
        {"bookId":"b3","bookInfo":{"bookId":"wrong","cover":"//img.qpic.cn/bad.jpg"}},
        {"bookId":"b4","cover":"https://img.qpic.cn:444/4.jpg"}]})"}});
    assert(fetch_shelf(c,&shelf,&e) && shelf.size()==4);
    for(const auto& book:shelf){
        if(book.id=="b1")assert(book.cover=="https://img.qpic.cn/Title.jpg?token=KeepCase");
        else if(book.id=="b2")assert(book.cover=="https://img.qpic.cn/2.jpg");
        else assert(book.cover.empty());
    }
    m.reset({{"shelf/sync",load(dir+"/shelf128.json")}}); assert(fetch_shelf(c,&shelf,&e)&&shelf.size()==128);
    m.reset({{"shelf/sync",load(dir+"/shelf129.json")}}); assert(fetch_shelf(c,&shelf,&e)&&shelf.size()==129);
    m.reset({{"shelf/sync",load(dir+"/shelf1024.json")}}); assert(fetch_shelf(c,&shelf,&e)&&shelf.size()==1024&&shelf.back().id=="b1023");
    m.reset({{"shelf/sync",load(dir+"/shelf6000.json")}});
    assert(fetch_shelf(c,&shelf,&e) && shelf.size()==6000 && shelf.front().id=="b5999" && shelf.back().id=="b5998");
    m.reset({{"shelf/sync",R"({"books":[],"errcode":-2012})"}});
    assert(!fetch_shelf(c,&shelf,&e) && e.code==ErrorCode::SessionExpired);
    m.reset({{"shelf/sync","{\"books\":[{\"bookId\":\"x\",\"author\":\""+std::string(511,'a')+"中\",\"cover\":\""+std::string(2100,'x')+"\"}]}"}});
    assert(fetch_shelf(c,&shelf,&e) && shelf[0].author.size()==511 && shelf[0].cover.empty());
    std::string capacity="{\"books\":[";
    for(size_t i=0;i<kMaxShelfBooks;++i){
        if(i)capacity+=',';
        capacity+="{\"bookId\":\"b"+std::to_string(i)+"\"}";
    }
    m.reset({{"shelf/sync",capacity+"]}"}});assert(fetch_shelf(c,&shelf,&e) && shelf.size()==kMaxShelfBooks);
    m.reset({{"shelf/sync",capacity+",{\"bookId\":\"extra\"}]}"}});assert(!fetch_shelf(c,&shelf,&e) && e.code==ErrorCode::Limit);
    for (auto invalid : {"{\"books\":[{\"bookId\":\"../x\"}]}","{\"books\":[{\"bookId\":\"x\"},{\"bookId\":\"x\"}]}","{}","[]","{\"books\":[]}junk"}) {
        m.reset({{"shelf/sync",invalid}}); assert(!fetch_shelf(c,&shelf,&e));
    }
    m.reset({{"shelf/sync",std::string(40,'[')+std::string(40,']')}}); assert(!fetch_shelf(c,&shelf,&e));
    m.reset({{"shelf/sync","{\"books\":[{\"bookId\":\"book1\\u0000evil\"}]}"}}); assert(!fetch_shelf(c,&shelf,&e));
    m.reset({{"shelf/sync",std::string(kMaxShelfBytes+1,'x')}}); assert(!fetch_shelf(c,&shelf,&e)&&e.code==ErrorCode::Limit);
    std::vector<Chapter> chapters;
    m.reset({{"chapterInfos",load(dir+"/chapters4096.json")}}); assert(c.FetchChapters("book1",&chapters,&e)&&chapters.size()==4096);
    m.reset({{"chapterInfos",load(dir+"/chapters4097.json")}}); assert(!c.FetchChapters("book1",&chapters,&e)&&e.code==ErrorCode::Limit&&chapters.empty());
    Progress p;
    for (auto body : {progress12,"{\"data\":{\"bookId\":\"book1\",\"chapterUid\":\"c1\",\"chapterOffset\":12}}","{\"bookProgress\":[{\"bookId\":\"other\",\"chapterUid\":\"c2\",\"chapterOffset\":1},{\"bookId\":\"book1\",\"chapterUid\":\"c1\",\"chapterOffset\":12}]}"}) {
        m.reset({{"getProgress",body}}); assert(c.FetchProgress("book1",&p,&e)&&p.has_offset&&p.chapter_offset==12);
    }
    for (auto body : {"{\"book\":{\"bookId\":\"other\",\"chapterUid\":\"c1\",\"chapterOffset\":12}}","{\"chapterUid\":\"c1\",\"progress\":80}","{\"chapterUid\":\"c1\",\"chapterOffset\":-1}","{\"chapterUid\":\"c1\",\"chapterOffset\":4294967296}"}) {
        m.reset({{"getProgress",body}}); assert(!c.FetchProgress("book1",&p,&e));
    }
    Chapter ch; ch.uid="c1";ch.index=1;ch.title="章节";
    m.reset({{"getProgress",R"({"bookId":"book1","book":{"recordReadingTime":0},"canFreeRead":0})"}});
    assert(c.FetchProgress("book1",&p,&e) && p.empty_web_record && !p.has_offset);
    m.reset({{"getProgress",R"({"bookId":"book1","book":{"recordReadingTime":23}})"}});
    assert(c.FetchProgress("book1",&p,&e) && !p.empty_web_record && !p.has_offset && p.reading_seconds==23);
    for(const char* body : {
                            R"({"bookId":"book1","book":{"chapterUid":3,"recordReadingTime":0}})",
                            R"({"bookId":"book1","book":{"progress":23,"recordReadingTime":0}})"}) {
        m.reset({{"getProgress",body}});assert(!c.FetchProgress("book1",&p,&e) && !p.empty_web_record);
    }
    m.reset({{"getProgress",R"({"data":{"book":{"bookId":"book1","recordReadingTime":"0"}}})"}});
    assert(c.FetchProgress("book1",&p,&e) && !p.empty_web_record && p.has_reading_time && !p.reading_seconds);
    for (const char* split : {
        R"({"bookId":"book1","readingTime":31,"book":{"chapterUid":"c1","chapterOffset":12}})",
        R"({"book":{"bookId":"book1","chapterUid":"c1","chapterOffset":12},"data":{"bookId":"book1","readingTime":31}})",
        R"({"book":{"bookId":"book1","chapterUid":"c1","chapterOffset":12},"data":{"bookId":"book1","recordReadingTime":31}})"}) {
        m.reset({{"getProgress",split}});
        assert(c.FetchProgress("book1",&p,&e)&&p.has_offset&&p.chapter_offset==12&&p.has_reading_time&&p.reading_seconds==31);
    }
    for (const char* unbound : {R"({"readingTime":123})",R"({"data":{"bookId":"other","book":{"readingTime":123,"chapterUid":"c1","chapterOffset":12}}})"}) {
        m.reset({{"getProgress",unbound}});assert(!c.FetchProgress("book1",&p,&e));
    }
    for (const char* split : {
        R"({"bookId":"book1","readingTime":31,"book":{"chapterUid":"c1","chapterOffset":12,"recordReadingTime":0}})",
        R"({"book":{"bookId":"book1","chapterUid":"c1","chapterOffset":12,"recordReadingTime":0},"data":{"bookId":"book1","readingTime":31}})"}) {
        m.reset({{"getProgress",split}});
        assert(c.FetchProgress("book1",&p,&e) && p.has_offset && p.chapter_offset==12 && p.reading_seconds==31 && !p.time_from_record);
    }
    m.reset({{"getProgress",progress0},{"/web/reader/",tokens},{"/web/book/read","{\"succ\":1}"},{"getProgress",progress12}});
    assert(c.WritePosition("book1",ch,12,10,&p,&e)==Submission::Confirmed && m.index==4 && m.posts.size()==1);
    for (const auto& body:m.posts) {
        assert(body.find("\"rt\"")==std::string::npos);
        cJSON* j=cJSON_Parse(body.c_str()); assert(j); std::vector<std::pair<std::string,std::string>> params;
        for(cJSON* f=j->child;f;f=f->next) { if(std::string(f->string)=="s")continue; params.emplace_back(f->string,cJSON_IsString(f)?f->valuestring:std::to_string(static_cast<uint64_t>(f->valuedouble))); }
        assert(crypto::Sign(crypto::SortedQuery(params))==cJSON_GetObjectItem(j,"s")->valuestring); cJSON_Delete(j);
    }
    m.reset({{"getProgress",progress12}}); assert(c.WritePosition("book1",ch,12,10,&p,&e)==Submission::Confirmed&&m.posts.empty());
    c.Disconnect();m.reset({{"getProgress",progress0},{"/web/reader/",tokens},{"/web/book/read","",200,ErrorCode::Timeout,true},{"getProgress",progress12}});
    assert(c.WritePosition("book1",ch,12,10,&p,&e)==Submission::Confirmed&&m.posts.size()==1);
    for (int status : {401,403,429}) {
        m.reset({{"getProgress",progress0},{"/web/book/read","",status}});
        assert(c.WritePosition("book1",ch,12,10,&p,&e)==Submission::Rejected && e.http_status==status && m.index==2);
        m.reset({{"getProgress",progress0},{"/web/book/read","{\"succ\":1}"},{"getProgress","",status}});
        assert(c.WritePosition("book1",ch,12,10,&p,&e)==Submission::Unknown && e.http_status==status && m.posts.size()==1);
    }
    const char* baseline=R"({"bookId":"book1","chapterUid":"c1","chapterOffset":12,"progress":10,"readingTime":31})";
    const char* credited=R"({"bookId":"book1","chapterUid":"c1","chapterOffset":12,"progress":10,"readingTime":42})";
    const char* different=R"({"bookId":"book1","chapterUid":"c1","chapterOffset":12,"progress":10,"recordReadingTime":42})";
    const char* ambiguous=R"({"bookId":"book1","chapterUid":"c1","chapterOffset":12,"progress":10,"readingTime":42,"book":{"readingTime":31}})";
    m.reset({{"getProgress",ambiguous}});
    assert(c.FetchProgress("book1",&p,&e) && p.has_offset && !p.has_reading_time);
    Progress expected;
    m.reset({{"getProgress",baseline}});
    assert(c.FetchProgress("book1",&expected,&e));
    for(uint32_t seconds:{0u,31u,71u,300u,301u}) {
        m.reset({});
        bool ack=true;
        assert(c.SubmitReadingTime("book1",ch,expected,seconds,&p,&e,&ack)==Submission::Rejected && !ack && m.index==0);
    }
    // A successful receipt can precede the counter update. Do not replay the POST.
    const char* plus30=R"({"bookId":"book1","chapterUid":"c1","chapterOffset":12,"progress":10,"readingTime":61})";
    m.reset({{"getProgress",baseline},{"/web/book/read",R"({"succ":1,"synckey":12})"},
             {"getProgress",baseline},{"getProgress",plus30}});
    assert(c.SubmitReadingTime("book1",ch,expected,30,&p,&e)==Submission::Confirmed);
    assert(p.reading_seconds==61 && m.posts.size()==1 && m.posts.front().find("\"rt\":30")!=std::string::npos);
    for(const char* moved:{progress0,credited,ambiguous}) {
        m.reset({{"getProgress",moved}});
        assert(c.SubmitReadingTime("book1",ch,expected,11,&p,&e)==Submission::Rejected && m.posts.empty());
    }
    const char* moved_percent=R"({"bookId":"book1","chapterUid":"c1","chapterOffset":12,"progress":11,"readingTime":42})";
    const char* missing_percent=R"({"bookId":"book1","chapterUid":"c1","chapterOffset":12,"readingTime":42})";
    for(const char* reply:{credited,different,progress0,moved_percent,missing_percent,ambiguous}) {
        m.reset({{"getProgress",baseline},{"/web/book/read",R"({"succ":1})"},{"getProgress",reply}});
        bool ack=false;
        assert(c.SubmitReadingTime("book1",ch,expected,11,&p,&e,&ack)==(reply==credited?Submission::Confirmed:Submission::Unknown));
        assert(ack && m.index==3 && m.posts.size()==1 && m.posts[0].find("\"rt\":11")!=std::string::npos);
    }
    // Only an unchanged counter in the original position permits one
    // delayed read. Server revisions can advance before credit is visible.
    const char* stale=R"({"bookId":"book1","chapterUid":"c1","chapterOffset":12,"progress":10,"readingTime":31,"synckey":2,"updateTime":1002})";
    const char* late=R"({"bookId":"book1","chapterUid":"c1","chapterOffset":12,"progress":10,"readingTime":42,"synckey":3,"updateTime":1003})";
    for(const char* reply:{late,stale,moved_percent,different}) {
        m.reset({{"getProgress",baseline},{"/web/book/read",R"({"succ":1})"},{"getProgress",stale},{"getProgress",reply}});
        bool ack=false;
        assert(c.SubmitReadingTime("book1",ch,expected,11,&p,&e,&ack)==(reply==late?Submission::Confirmed:Submission::Unknown));
        assert(ack && m.index==4 && m.posts.size()==1);
        if(reply==late)assert(p.sync_key==3 && p.update_time==1003 && p.reading_seconds==42 && p.SameTimeContext(expected));
    }
    m.reset({{"getProgress",baseline},{"/web/book/read",R"({"succ":1})"},{"getProgress",stale}});
    c.SetCancelCheck({[](void* context){return static_cast<Mock*>(context)->index==3;},&m});
    bool cancelled_ack=false;
    assert(c.SubmitReadingTime("book1",ch,expected,11,&p,&e,&cancelled_ack)==Submission::Unknown);
    assert(cancelled_ack && e.code==ErrorCode::Cancelled && m.index==3 && m.posts.size()==1);
    c.SetCancelCheck({});
    for(const char* reply:{R"({"synckey":7})",R"({"succ":1,"succeed":false})","{}"}) {
        m.reset({{"getProgress",baseline},{"/web/book/read",reply}});
        bool ack=true;
        assert(c.SubmitReadingTime("book1",ch,expected,11,&p,&e,&ack)==Submission::Unknown && !ack && m.posts.size()==1);
    }
    m.reset({{"getProgress",baseline},{"/web/book/read","",408,ErrorCode::None,true}});
    assert(c.SubmitReadingTime("book1",ch,expected,11,&p,&e)==Submission::Unknown && m.posts.size()==1);
    m.reset({{"getProgress",baseline},{"/web/book/read","",200,ErrorCode::Timeout,true}});
    bool ack=true;
    assert(c.SubmitReadingTime("book1",ch,expected,11,&p,&e,&ack)==Submission::Unknown && !ack && m.posts.size()==1);
    m.reset({{"getProgress",baseline},{"/web/book/read",R"({"succ":1})"},{"getProgress","",429}});
    assert(c.SubmitReadingTime("book1",ch,expected,11,&p,&e,&ack)==Submission::Unknown && ack && e.http_status==429);
    ChapterContent content;
    for (bool txt : {false,true}) {
        c.Disconnect();
        std::vector<Step> steps={{"/web/reader/",tokens},{"/e_0",txt?"{\"bookId\":\"book1\"}":load(dir+"/x0")}};
        steps.push_back({txt?"/t_0":"/e_1",load(dir+(txt?"/t0":"/x1"))}); steps.push_back({txt?"/t_1":"/e_3",load(dir+(txt?"/t1":"/x2"))});
        m.reset(std::move(steps)); assert(c.FetchChapter("book1",ch,&content,&e));
        assert(content.xhtml==!txt && content.bytes==load(dir+(txt?"/plain":"/xhtml")));
    }
    for(auto failure:{ErrorCode::Connection,ErrorCode::NameResolution,ErrorCode::Timeout,ErrorCode::Transport}) {
        c.Disconnect();m.reset({{"/web/reader/","",0,failure}});
        assert(!c.FetchChapter("book1",ch,&content,&e)&&m.index==1&&e.code==failure);
    }
    c.Disconnect();m.reset({{"/web/reader/","",0,ErrorCode::Certificate}});
    assert(!c.FetchChapter("book1",ch,&content,&e)&&m.index==1&&e.code==ErrorCode::Certificate);
    // A token lookup has one deadline and generates a single request.
    c.Disconnect();m.reset({{"/web/reader/","",0,ErrorCode::Timeout,true,{},60000}});
    assert(!c.FetchChapter("book1",ch,&content,&e)&&m.index==1&&e.code==ErrorCode::Timeout);
    // Completed shards retain their bytes, but the entire chapter is bounded.
    c.Disconnect();m.reset({{"/web/reader/",tokens,200,ErrorCode::None,true,{},40000},
        {"/e_0",load(dir+"/x0"),200,ErrorCode::None,true,{},40000},
        {"/e_1",load(dir+"/x1"),200,ErrorCode::None,true,{},30000},
        {"/e_3",load(dir+"/x2"),200,ErrorCode::None,true,{},20000}});
    assert(!c.FetchChapter("book1",ch,&content,&e)&&m.index==4&&e.code==ErrorCode::Timeout&&content.bytes.empty());
    assert(mock_milliseconds==120000 && m.timeouts==std::vector<uint32_t>({60000,60000,40000,10000}));
    c.Disconnect();m.reset({{"/web/reader/",tokens},{"/e_0","",0,ErrorCode::Timeout}});
    assert(!c.FetchChapter("book1",ch,&content,&e)&&m.index==2&&e.code==ErrorCode::Timeout);
    c.Disconnect(); m.reset({{"/web/reader/",tokens},{"/e_0",std::string("PK\003\004",4)}}); assert(!c.FetchChapter("book1",ch,&content,&e)&&e.code==ErrorCode::Unsupported);
    c.Disconnect(); m.reset({{"/web/reader/",tokens},{"/e_0","{\"errcode\":-2012}"}}); assert(!c.FetchChapter("book1",ch,&content,&e)&&e.code==ErrorCode::SessionExpired);
    std::vector<std::string> broken={load(dir+"/x0"),load(dir+"/x1"),load(dir+"/x2")}; broken[1][33]^=1;
    std::string decoded; assert(!crypto::DecodeShards(&broken,&decoded,kMaxChapterBytes));
    broken={load(dir+"/x0"),load(dir+"/x1"),load(dir+"/x2")}; assert(!crypto::DecodeShards(&broken,&decoded,4));
    broken={load(dir+"/x0"),load(dir+"/x1"),load(dir+"/x2"),"D41D8CD98F00B204E9800998ECF8427E"}; assert(crypto::DecodeShards(&broken,&decoded,kMaxChapterBytes)&&decoded==load(dir+"/xhtml"));

    login(c,m,"456"); assert(std::string(c.AccountId())=="456");
    m.reset({{"shelf/sync","{\"books\":[]}",200,ErrorCode::None,true,{"wr_vid=789"}}}); assert(!fetch_shelf(c,&shelf,&e)&&!c.LoggedIn());
    login(c,m); c.Disconnect(); assert(c.LoggedIn());
    m.throw_oom=true; assert(!fetch_shelf(c,&shelf,&e)&&e.code==ErrorCode::NoMemory); m.throw_oom=false;
    c.Logout(); assert(!c.LoggedIn()&&!*c.AccountId());
    assert(crypto::EncodeId("123456789")==load(dir+"/id_expected"));
    std::printf("WeRead client: login/OTP, bounded parsing, raw XHTML/TXT, signature, position-only writes, verified per-book duration, cancellation, account isolation and OOM tests passed\n");
}
