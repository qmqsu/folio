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
    bool throw_oom = false;
    static void run(const HttpRequest& q, HttpResponse* r, CancelCheck, void* ctx) {
        auto& m = *static_cast<Mock*>(ctx);
        if (m.throw_oom) throw std::bad_alloc();
        assert(q.url.rfind("https://weread.qq.com/", 0) == 0);
        assert(m.index < m.steps.size());
        const auto& s = m.steps[m.index++];
        assert(q.url.find(s.path) != std::string::npos);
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
static const char* progress0 = "{\"book\":{\"bookId\":\"book1\",\"chapterUid\":\"c1\",\"chapterOffset\":0,\"progress\":0}}";
static const char* progress12 = "{\"book\":{\"bookId\":\"book1\",\"chapterUid\":\"c1\",\"chapterOffset\":12,\"progress\":10}}";
static const char* tokens = "<script>window.x={\"psvts\":\"p_test\",\"pclts\":\"pc_test\",\"token\":\"t_test\"}</script>";
int main(int argc, char** argv) {
    test_session_rotation();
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
    for(const char* body : {R"({"bookId":"book1","book":{"recordReadingTime":23}})",
                            R"({"bookId":"book1","book":{"chapterUid":3,"recordReadingTime":0}})",
                            R"({"bookId":"book1","book":{"progress":23,"recordReadingTime":0}})"}) {
        m.reset({{"getProgress",body}});assert(!c.FetchProgress("book1",&p,&e) && !p.empty_web_record);
    }
    m.reset({{"getProgress",R"({"data":{"book":{"bookId":"book1","recordReadingTime":"0"}}})"}});
    assert(!c.FetchProgress("book1",&p,&e) && !p.empty_web_record);
    for (const char* split : {
        R"({"bookId":"book1","readingTime":31,"book":{"chapterUid":"c1","chapterOffset":12}})",
        R"({"book":{"bookId":"book1","chapterUid":"c1","chapterOffset":12},"data":{"bookId":"book1","readingTime":31}})",
        R"({"book":{"bookId":"book1","chapterUid":"c1","chapterOffset":12},"data":{"bookId":"book1","recordReadingTime":31}})"}) {
        m.reset({{"getProgress",split}});
        assert(c.FetchProgress("book1",&p,&e)&&p.has_offset&&p.chapter_offset==12);
    }
    for (const char* unbound : {R"({"readingTime":123})",R"({"data":{"bookId":"other","book":{"readingTime":123,"chapterUid":"c1","chapterOffset":12}}})"}) {
        m.reset({{"getProgress",unbound}});assert(!c.FetchProgress("book1",&p,&e));
    }
    for (const char* split : {
        R"({"bookId":"book1","readingTime":31,"book":{"chapterUid":"c1","chapterOffset":12,"recordReadingTime":0}})",
        R"({"book":{"bookId":"book1","chapterUid":"c1","chapterOffset":12,"recordReadingTime":0},"data":{"bookId":"book1","readingTime":31}})"}) {
        m.reset({{"getProgress",split}});
        assert(c.FetchProgress("book1",&p,&e) && p.has_offset && p.chapter_offset==12);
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
    std::printf("WeRead client: login/OTP, bounded parsing, raw XHTML/TXT, signature, position-only writes, readback, cancellation, account isolation and OOM tests passed\n");
}
