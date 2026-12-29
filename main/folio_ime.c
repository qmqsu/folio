#include "folio_ime.h"
#include "book/folio_gbk_table.h"
#include "book/folio_text.h"
#include <string.h>

// Short, hand-selected ordering for frequent prose, book and author names.
// The remainder comes from the reader's existing GB2312 level 1/2 rows.
static const char priority[] =
    "的我你他她是一这了不在有和个对人中书想说也时看读三体刘慈欣"
    "记点写发出要到与能过成就上去而很没它好都只得可为如还让来"
    "年天日生地经学子大手作多意文下自理心后开会里但用无从些何"
    "最长道再因比感爱家以事前真觉们应知世界问题思考理解明白现"
    "段话作者故事人物第一实之二四五六七八九十百千万小王子红楼梦"
    "西游水传记历史中国世界小说哲学生物心理时间简史人类未来"
    "雨果金庸余华活着鲁迅张李陈林杨江南东西北方龙山海风花雪月"
    "走万路百孤独平凡美情意外部回忆母亲父亲朋友孩女希望喜欢"
    "经常用没有反然改变重要难易句话让我联想很有意思精彩值得再读"
    "划线笔记关系统观点启示原因问题思维方式选择行动态并更少别"
    "每次本此被现需问如果或许原来才吗啊给身边听相似命运社会"
    "经济管理教育工作技术自由国家文化城市居民钱财富通往现代"
    "豪杰战斗古代唐宋神话文学诗词经典散集全集翻译长篇短篇名著"
    "寻找答案意义带未见写得错完结尾读完感受读者分析应该确实";
static void add_candidate(folio_ime_t* ime, uint16_t cp) {
    if (ime->count >= sizeof(ime->candidates) / sizeof(ime->candidates[0])) return;
    for (unsigned i = 0; i < ime->count; ++i) if (ime->candidates[i] == cp) return;
    ime->candidates[ime->count++] = cp;
}
static void add_if_match(folio_ime_t* ime, uint16_t cp) {
    const char* syllable = folio_catalog_pinyin(cp);
    if (syllable && !strcmp(ime->pending, syllable)) add_candidate(ime, cp);
}
static void lookup(folio_ime_t* ime) {
    ime->count = ime->page = 0;
    if (!ime->pending[0]) return;
    // Common polyphonic alternatives beyond Unihan's single default.
    static const struct { char key[7]; uint16_t cp; } extra[] = {
        {"zhang", 0x957f}, {"chang", 0x957f}, {"chong", 0x91cd}, {"zhong", 0x91cd},
        {"hang", 0x884c}, {"xing", 0x884c}, {"yue", 0x4e50}, {"le", 0x4e50},
        {"huan", 0x8fd8}, {"hai", 0x8fd8}, {"de", 0x5730}, {"de", 0x5f97},
        {"zhu", 0x8457}, {"zhe", 0x7740}, {"zhao", 0x7740}, {"liao", 0x4e86}
    };
    for (const char* p = priority; *p;) add_if_match(ime, (uint16_t)folio_utf8_next(&p));
    for (size_t i = 0; i < sizeof(extra) / sizeof(extra[0]); ++i)
        if (!strcmp(extra[i].key, ime->pending)) add_candidate(ime, extra[i].cp);
    for (unsigned i = 0; i < 72 * 94; ++i) {
        uint16_t cp = folio_gbk_hanzi[i];
        if (cp) add_if_match(ime, cp);
    }
}
void folio_ime_reset(folio_ime_t* ime, bool chinese) {
    memset(ime, 0, sizeof(*ime));
    ime->chinese = chinese;
}
void folio_ime_turn(folio_ime_t* ime, int direction) {
    if (direction < 0 && ime->page) --ime->page;
    if (direction > 0 && (ime->page + 1) * FOLIO_IME_CHOICES < ime->count) ++ime->page;
}
bool folio_ime_candidate(const folio_ime_t* ime, unsigned choice, char out[4]) {
    unsigned pos = ime->page * FOLIO_IME_CHOICES + choice;
    if (choice >= FOLIO_IME_CHOICES || pos >= ime->count) return false;
    uint16_t cp = ime->candidates[pos];
    out[0] = (char)(0xe0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 63));
    out[2] = (char)(0x80 | (cp & 63));
    out[3] = 0;
    return true;
}
static bool append(folio_ime_t* ime, char* text, size_t cap, const char* value) {
    size_t n = strlen(text), bytes = strlen(value);
    ime->full = n >= cap || bytes >= cap - n;
    if (ime->full) return false;
    memcpy(text + n, value, bytes + 1);
    return true;
}
void folio_ime_pick(folio_ime_t* ime, char* text, size_t cap, unsigned choice) {
    char utf8[4];
    if (folio_ime_candidate(ime, choice, utf8) && append(ime, text, cap, utf8)) {
        ime->pending[0] = 0;
        lookup(ime);
    }
}
void folio_ime_key(folio_ime_t* ime, char* text, size_t cap, char key) {
    size_t n = strlen(ime->pending);
    ime->full = false;
    if (key == '\b') {
        if (n) {
            ime->pending[n - 1] = 0;
            lookup(ime);
        } else {
            size_t end = strlen(text);
            if (end) {
                do { --end; } while (end && ((unsigned char)text[end] & 0xc0) == 0x80);
                text[end] = 0;
            }
        }
    } else if (ime->chinese && key >= 'a' && key <= 'z') {
        if (n + 1 < sizeof(ime->pending)) {
            ime->pending[n] = key;
            ime->pending[n + 1] = 0;
            lookup(ime);
        }
    } else if (n) {
        if (key == ' ') folio_ime_pick(ime, text, cap, 0);
    } else if (key >= ' ' && key <= '~') {
        const char ascii[2] = {key, 0};
        const char* value = ascii;
        if (ime->chinese) {
            if (key == ',') value = "，";
            if (key == '.') value = "。";
            if (key == '!') value = "！";
            if (key == '?') value = "？";
            if (key == ':') value = "：";
            if (key == ';') value = "；";
        }
        (void)append(ime, text, cap, value);
    }
}
