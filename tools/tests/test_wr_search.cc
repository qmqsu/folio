#include "folio_wr_search_types.h"
#include <cassert>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
extern "C" {
#include "folio_ime.h"
}
using namespace folio::weread;
namespace {
struct Sim {
    std::string url, body;
    int calls = 0, status = 200;
};
void transport(const HttpRequest& q, HttpResponse* r, CancelCheck, void* context) {
    Sim& sim = *static_cast<Sim*>(context);
    assert(q.method == "GET" && q.body.empty());
    assert(q.url.find("https://weread.qq.com/web/search/global?keyword=") == 0);
    assert(q.cookie.find("wr_vid=FICTITIOUS") != std::string::npos);
    ++sim.calls;
    sim.url = q.url;
    r->status = sim.status;
    r->body = sim.body;
}
void compose() {
    char text[128] = {};
    folio_ime_t ime;
    folio_ime_reset(&ime, true);
    auto key = [&](char c) { folio_ime_key(&ime, text, sizeof(text), c); };
    auto type = [&](const char* str) { while (*str) key(*str++); };
    type("san ti ");
    assert(!strcmp(text, "三体"));
    key('\b');
    type("tin\b ");
    assert(!strcmp(text, "三体"));
    key(',');
    type("liu ci xin ");
    assert(!strcmp(text, "三体，刘慈欣"));
    type("shi");
    assert(ime.count > 6);
    folio_ime_turn(&ime, 1);
    assert(ime.page == 1);
    char candidate[4];
    assert(folio_ime_candidate(&ime, 0, candidate));
    auto n = strlen(text);
    folio_ime_pick(&ime, text, n + 3, 0);
    assert(ime.full && strlen(text) == n && !strcmp(ime.pending, "shi"));
    folio_ime_pick(&ime, text, n + 4, 0);
    assert(!strcmp(text+n, candidate));
    key('\b');
    assert(strlen(text) == n);
    folio_ime_reset(&ime, false);
    strcpy(text, "😀");
    key('\b');
    type("A0-abc");
    assert(!strcmp(text, "A0-abc"));
}
} // namespace
int main(int argc, char** argv) {
    compose();
    Sim sim;
    Client client(transport, &sim);
    SearchPage page;
    Error error;
    auto query = [&](const std::string& term, unsigned scope = 1, const std::string& sid = "", uint32_t idx = 0) {
        return client.SearchBooks(term, scope, sid, idx, &page, &error);
    };
    assert(!query("x") && error.code == ErrorCode::NotLoggedIn && !sim.calls);
    Session s;
    strcpy(s.vid, "FICTITIOUS");
    strcpy(s.skey, "LOCAL-TEST");
    assert(client.RestoreSession(s));
    assert(!query("  ") && !query("x\r") && !query(std::string("\xc0\xbb",2)) && !query("x",4) &&
           !query("x",1,"bad sid",2) && !query("x",1,"",2) && !query(std::string(128,'a')) && !sim.calls);
    sim.body = R"({"books":[{"searchIdx":1,"bookInfo":{"bookId":"1","title":"A","author":"刘","intro":"第一行\n第二行","ispub":1}},{"searchIdx":2,"bookInfo":{"bookId":"2","title":"B","ispub":2,"soldout":1}},{"searchIdx":3,"bookInfo":{"bookId":"../","title":"bad"}}],"hasMore":1,"sid":"ABC/+"})";
    assert(query("书 &?%") && page.rows.size() == 2 && page.rows[1].sold_out && page.max_idx == 3);
    assert(page.rows[0].intro == "第一行 第二行" && page.rows[1].intro.empty());
    assert(sim.url.find("keyword=%E4%B9%A6%20%26%3F%25") != std::string::npos);
    assert(query("书", 2) && page.rows.size() == 1 && page.rows[0].book.author == "刘" && page.max_idx == 3);
    assert(query("书", 3) && page.rows.size() == 1 && page.rows[0].book.title == "B");
    assert(!query("书", 3, page.sid, page.max_idx) && error.code == ErrorCode::Malformed);
    assert(sim.url.find("&sid=ABC%2F%2B&maxIdx=3") != std::string::npos && page.rows.size() == 1);
    // Publication and serial rows use different CDNs. Preserve their actual
    // path, query and book association through filtering and pagination.
    sim.body = R"({"books":[
        {"searchIdx":1,"bookInfo":{"bookId":"a","title":"出版","ispub":1,"cover":"https://cdn.weread.qq.com/weread/cover/01/title/s_title.jpg?v=2"}},
        {"searchIdx":2,"bookInfo":{"bookId":"b","title":"网文","ispub":2,"cover":"//images.image.myqcloud.com/cover/01/42/s_42.jpg"}},
        {"searchIdx":3,"bookInfo":{"bookId":"c","title":"旧版","ispub":2,"cover":"http://img.qpic.cn/c.jpg"}}]})";
    assert(query("书") && page.rows.size() == 3);
    assert(page.rows[0].book.cover == "https://cdn.weread.qq.com/weread/cover/01/title/s_title.jpg?v=2");
    assert(query("书",3) && page.rows.size() == 2 && page.rows[0].book.id == "b");
    assert(page.rows[0].book.cover == "https://images.image.myqcloud.com/cover/01/42/s_42.jpg");
    assert(page.rows[1].book.cover == "https://img.qpic.cn/c.jpg");
    for (std::string bad : {"ftp://img.qpic.cn/a", "https:///a", "https://user@img.qpic.cn/a",
                            "https://img.qpic.cn/a\\nnext", "https://img.qpic.cn/a b"}) {
        sim.body = R"({"books":[{"bookInfo":{"bookId":"x","title":"A","cover":")" + bad + R"("}}]})";
        assert(query("书") && page.rows.size() == 1 && page.rows.front().book.cover.empty());
    }
    sim.body = R"({"books":[{"bookInfo":{"bookId":"x","title":"A","cover":"https://img.qpic.cn/)" +
               std::string(512,'x') + R"("}}]})";
    assert(query("书") && page.rows.size() == 1 && page.rows.front().book.cover.empty());
    sim.body = R"({"books":[],"hasMore":0})";
    assert(query("书") && page.rows.empty() && !page.more);
    for (auto bad : {"{}", "garbage", R"({"books":[{}]})", R"({"books":[],"hasMore":1})"}) {
        sim.body = bad;
        assert(!query("书") && error.code == ErrorCode::Malformed);
    }
    sim.body = R"({"errcode":-2012})";
    assert(!query("书") && error.code == ErrorCode::SessionExpired);
    sim.status = 429;
    assert(!query("书") && error.http_status == 429);
    sim.status = 200;
    auto calls = sim.calls;
    client.SetCancelCheck({[](void*){ return true; }, nullptr});
    assert(!query("书") && error.code == ErrorCode::Cancelled && sim.calls == calls);
    client.SetCancelCheck({});
    // Optional local snapshots of public search metadata. Never use credentials
    // or real network traffic in this test runner.
    for (int i = 1; i < argc; ++i) {
        std::ifstream file(argv[i]);
        assert(file);
        sim.body = std::string(std::istreambuf_iterator<char>(file), {});
        assert(query("public"));
        size_t total = page.rows.size();
        size_t covers = 0;
        for (const auto& row : page.rows) if (!row.book.cover.empty()) ++covers;
        assert(query("public",2));
        size_t pub = page.rows.size();
        assert(query("public",3));
        std::cout << "snapshot " << i << " matched " << total << ", covers " << covers << ", published " << pub
                  << ", serial " << page.rows.size() << ", cursor " << page.max_idx << "\n";
    }
    std::cout << "WeRead catalog search and pinyin IME passed\n";
}
