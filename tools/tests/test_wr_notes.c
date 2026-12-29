#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "folio_weread_cache.h"

static bool fail_sync, fail_rename, cancel_requested;
bool folio_storage_cancelled(void) { return cancel_requested; }

static int test_fsync(int fd) {
    if (fail_sync) { errno = EIO; return -1; }
    return fsync(fd);
}
static int test_rename(const char* src, const char* dst) {
    if (fail_rename || !access(dst, F_OK)) { errno = EIO; return -1; }
    return rename(src, dst);
}
#define fsync test_fsync
#define rename test_rename
#include "../../main/net/folio_wr_notes.c"
#undef fsync
#undef rename

static char path[256];
static const uint8_t owner[32] = {1}, other[32] = {2};
static const char* raw = "<html><body><p>中A&amp;😀后</p></body></html>";

static void publish(const char* book, const char* source) {
    folio_weread_chapter_t toc[] = {{"123", "测试章节"}, {"222", "下一章"}};
    char err[256];
    folio_weread_cache_writer_t* w = folio_weread_cache_begin(book, "书名", "作者", toc, 2, err, sizeof(err));
    assert(w);
    assert(folio_weread_cache_write_chapter(w, 0, (const uint8_t*)source, strlen(source),
        FOLIO_WEREAD_XHTML, err, sizeof(err)));
    assert(folio_weread_cache_write_chapter(w, 1, (const uint8_t*)"abcdef", 6,
        FOLIO_WEREAD_TEXT, err, sizeof(err)));
    assert(folio_weread_cache_publish(w, path, sizeof(path), err, sizeof(err)));
    folio_weread_cache_close(w);
}

static size_t count(const uint8_t who[32]) {
    size_t total;
    assert(folio_wr_notes_list(path, who, 0, NULL, 0, &total));
    return total;
}

static folio_wr_note_t get(uint64_t key) {
    folio_wr_note_t r;
    assert(folio_wr_notes_get(path, owner, key, &r));
    return r;
}

static folio_wr_note_t draft(void) {
    folio_wr_note_t n = {.kind = FOLIO_WR_THOUGHT, .local_start = 3, .local_end = 9};
    strcpy(n.content, "原始想法");
    return n;
}

static void test_local(void) {
    publish("book", raw);
    folio_wr_note_t n = draft();
    size_t total = 9;
    assert(!folio_wr_notes_list(path, (uint8_t[32]){0}, 0, NULL, 0, &total) && !total);
    assert(count(owner) == 0);
    n.local_start = 1;
    assert(!folio_wr_notes_create(path, owner, &n));
    n = draft();
    n.local_end = 15;
    assert(!folio_wr_notes_create(path, owner, &n));
    n = draft();
    strcpy(n.quote, "别的内容");
    assert(!folio_wr_notes_create(path, owner, &n));
    n = draft();
    n.revision = 99;
    assert(!folio_wr_notes_create(path, owner, &n));
    n = draft();
    assert(folio_wr_notes_create(path, owner, &n));
    assert(n.key && n.mapped && n.revision && n.source_hash && n.is_private &&
           !strcmp(n.quote, "A&😀") && !strcmp(n.chapter_uid, "123") && !strcmp(n.range, "16-24"));
    assert(n.op == FOLIO_WR_CREATE && n.state == FOLIO_WR_PENDING && !n.id[0]);
    assert(count(owner) == 1 && count(other) == 0);
    assert(!folio_wr_notes_discard_change(path, owner, &n));
    uint8_t collision[32] = {1};
    collision[31] = 2;
    assert(!folio_wr_notes_list(path, collision, 0, NULL, 0, &total) && total == 0);
    folio_wr_note_t b = draft();
    assert(!folio_wr_notes_create(path, owner, &b));
    assert(folio_wr_notes_create(path, other, &b));
    assert(!folio_wr_notes_edit(path, owner, &b));
    assert(!folio_wr_notes_delete(path, other, &n));
    assert(!folio_wr_notes_begin(path, other, &n));
    assert(folio_wr_notes_delete(path, other, &b) && count(other) == 0);

    folio_wr_note_t old = n;
    strcpy(n.content, "新想法");
    cancel_requested = true;
    assert(!folio_wr_notes_edit(path, owner, &n));
    cancel_requested = false;
    char occupied[256];
    assert(folio_wr_aux(path, "full.test", occupied, sizeof(occupied)));
    FILE* large = fopen(occupied, "wb");
    assert(large && !ftruncate(fileno(large), FOLIO_WEREAD_BOOK_BYTES) && !fclose(large));
    assert(!folio_wr_notes_edit(path, owner, &n));
    assert(!unlink(occupied) && !strcmp(get(n.key).content, old.content));
    fail_sync = true;
    assert(!folio_wr_notes_edit(path, owner, &n));
    fail_sync = false;
    assert(!strcmp(get(n.key).content, old.content));
    assert(folio_wr_notes_edit(path, owner, &n));
    assert(!folio_wr_notes_edit(path, owner, &old));
    assert(!folio_wr_notes_delete(path, owner, &old));
    assert(!strcmp(get(n.key).content, n.content));
    assert(!folio_wr_notes_begin(path, owner, &old));
    fail_rename = true;
    assert(!folio_wr_notes_begin(path, owner, &n));
    fail_rename = false;
    assert(get(n.key).state == FOLIO_WR_PENDING);
    assert(folio_wr_notes_begin(path, owner, &n));
    assert(get(n.key).state == FOLIO_WR_UNCERTAIN);
    assert(!folio_wr_notes_begin(path, owner, &n));
    assert(!folio_wr_notes_delete(path, owner, &n));
    assert(!folio_wr_notes_discard_change(path, owner, &n));
    assert(!folio_wr_notes_finish(path, owner, &n, true, NULL));
    assert(folio_wr_notes_finish(path, owner, &n, false, NULL));
    assert(folio_wr_notes_begin(path, owner, &n));
    assert(!folio_wr_notes_finish(path, owner, &n, true, "remote-id"));
    assert(folio_wr_notes_receipt(path, owner, &n, "remote-id"));
    assert(n.state == FOLIO_WR_UNCERTAIN);
    folio_wr_note_t acknowledged = n;
    acknowledged.op = FOLIO_WR_NONE;
    acknowledged.updated = 101;
    assert(folio_wr_notes_merge(path, owner, &acknowledged, 1));
    n = get(n.key);
    assert(!strcmp(n.id, "remote-id") && n.state == FOLIO_WR_SYNCED);
    folio_wr_note_t server = n;
    strcpy(n.content, "已经编辑");
    assert(folio_wr_notes_edit(path, owner, &n));
    assert(folio_wr_notes_snapshot(path, owner, n.kind, &server, 1));
    assert(n.version == get(n.key).version && get(n.key).op == FOLIO_WR_EDIT);
    assert(folio_wr_notes_begin(path, owner, &n));
    assert(folio_wr_notes_snapshot(path, owner, n.kind, &server, 1));
    assert(get(n.key).state == FOLIO_WR_UNCERTAIN);
    strcpy(server.content, n.content);
    assert(folio_wr_notes_snapshot(path, owner, n.kind, &server, 1));
    n = get(n.key);
    assert(n.state == FOLIO_WR_SYNCED);
    assert(folio_wr_notes_delete(path, owner, &n));
    n = get(n.key);
    assert(n.op == FOLIO_WR_DELETE);
    assert(folio_wr_notes_begin(path, owner, &n));
    assert(folio_wr_notes_merge(path, owner, NULL, 0) && count(owner) == 1);
    assert(folio_wr_notes_snapshot(path, owner, FOLIO_WR_HIGHLIGHT, NULL, 0) && count(owner) == 1);
    assert(folio_wr_notes_snapshot(path, owner, FOLIO_WR_THOUGHT, NULL, 0) && count(owner) == 0);
}

static folio_wr_note_t remote(const char* id, uint8_t kind) {
    folio_wr_note_t r = {.kind = kind, .updated = 100, .is_private = 1};
    strcpy(r.id, id);
    strcpy(r.book_id, "book");
    strcpy(r.chapter_uid, "123");
    strcpy(r.range, "16-24");
    strcpy(r.quote, "A&😀");
    if (kind == FOLIO_WR_THOUGHT) strcpy(r.content, "测试私密想法");
    return r;
}

static void test_pages_and_conflicts(void) {
    folio_wr_note_t rows[4] = {
        remote("one", FOLIO_WR_HIGHLIGHT), remote("one", FOLIO_WR_THOUGHT),
        remote("two", FOLIO_WR_HIGHLIGHT), remote("three", FOLIO_WR_THOUGHT)
    };
    strcpy(rows[2].range, "16-23"); // A surrogate half cannot be a boundary.
    rows[3].is_private = 0;
    strcpy(rows[3].quote, "另一个版本");
    assert(folio_wr_notes_merge(path, owner, rows, 2));
    assert(folio_wr_notes_merge(path, owner, rows + 2, 2));
    assert(count(owner) == 4);
    assert(folio_wr_notes_merge(path, owner, rows, 2) && count(owner) == 4);
    folio_wr_note_t page[4];
    size_t total;
    assert(folio_wr_notes_list(path, owner, 0, page, 4, &total));
    assert(total == 4 && page[0].mapped && page[1].mapped && !page[2].mapped && !page[3].mapped);
    assert(page[0].local_start == 3 && page[0].local_end == 9 && !strcmp(page[1].content, rows[1].content));
    folio_wr_span_t spans[2];
    assert(folio_wr_notes_spans(path, owner, 0, spans, 1, &total));
    assert(total == 2 && spans[0].start == 3 && spans[0].end == 9 && spans[0].key == page[0].key);
    assert(folio_wr_notes_spans(path, owner, page[0].revision, spans, 2, &total) && total == 2);
    assert(folio_wr_notes_spans(path, owner, 11, spans, 2, &total) && !total);
    assert(!folio_wr_notes_edit(path, owner, &page[3]));
    assert(!folio_wr_notes_delete(path, owner, &page[3]));
    assert(!folio_wr_notes_edit(path, owner, &page[0]));
    strcpy(page[1].content, "未同步本地");
    assert(folio_wr_notes_edit(path, owner, &page[1]));
    assert(!folio_wr_notes_snapshot(path, owner, FOLIO_WR_THOUGHT, rows, 4));
    assert(count(owner) == 4);
    strcpy(rows[1].content, "其他设备已修改");
    assert(folio_wr_notes_merge(path, owner, &rows[1], 1));
    folio_wr_note_t c = get(page[1].key);
    assert(c.state == FOLIO_WR_CONFLICT && !strcmp(c.content, "未同步本地"));
    assert(!folio_wr_notes_begin(path, owner, &c));
    assert(!folio_wr_notes_begin(path, owner, &page[1]));
    assert(folio_wr_notes_delete(path, owner, &page[0]));
    assert(folio_wr_notes_spans(path, owner, 0, spans, 2, &total) && total == 1);
    rows[0].op = FOLIO_WR_DELETE;
    assert(folio_wr_notes_merge(path, owner, rows, 1) && count(owner) == 3);
    assert(folio_wr_notes_list(path, owner, 2, page, 2, &total));
    assert(total == 3 && page[0].key == page[3].key && !page[1].key);
    assert(folio_wr_notes_list(path, owner, SIZE_MAX, page, 1, &total) && !page[0].key);
    assert(folio_wr_notes_snapshot(path, owner, FOLIO_WR_HIGHLIGHT, NULL, 0) && count(owner) == 2);
    assert(folio_wr_notes_snapshot(path, owner, FOLIO_WR_THOUGHT, NULL, 0) && count(owner) == 1);
    assert(get(c.key).state == FOLIO_WR_CONFLICT);
    assert(!folio_wr_notes_discard_change(path, other, &c));
    assert(folio_wr_notes_discard_change(path, owner, &c));
    assert(count(owner) == 0);
    assert(folio_wr_notes_merge(path, owner, &rows[1], 1));
    assert(folio_wr_notes_list(path, owner, 0, page, 1, &total) && total == 1);
    assert(!strcmp(page[0].content, "其他设备已修改"));
    assert(!folio_wr_notes_discard_change(path, owner, &page[0]));
    strcpy(page[0].content, "撤销后不上传");
    assert(folio_wr_notes_edit(path, owner, &page[0]));
    assert(folio_wr_notes_discard_change(path, owner, &page[0]));
    assert(count(owner) == 0);
    assert(folio_wr_notes_merge(path, owner, &rows[1], 1));
    assert(folio_wr_notes_list(path, owner, 0, page, 1, &total) && total == 1);
    assert(folio_wr_notes_delete(path, owner, &page[0]));
    assert(!folio_wr_notes_discard_change(path, owner, &page[0]));
    page[0] = get(page[0].key);
    assert(folio_wr_notes_discard_change(path, owner, &page[0]));
    assert(count(owner) == 0);
    assert(folio_wr_notes_merge(path, owner, &rows[1], 1));
    rows[0] = rows[1];
    assert(!folio_wr_notes_merge(path, owner, rows, 2));
    rows[0].owner[0] = 5;
    assert(!folio_wr_notes_merge(path, owner, rows, 1));
    rows[0] = rows[1];
    memset(rows[0].content, 'x', sizeof(rows[0].content));
    assert(!folio_wr_notes_merge(path, owner, rows, 1));
    rows[0] = rows[1];
    strcpy(rows[0].book_id, "other-book");
    assert(!folio_wr_notes_merge(path, owner, rows, 1));
    rows[0] = rows[1];
    rows[0].quote[0] = (char)0xff;
    assert(!folio_wr_notes_merge(path, owner, rows, 1));
    rows[0] = rows[1];
    rows[0].content[0] = 0;
    assert(!folio_wr_notes_merge(path, owner, rows, 1));
    assert(!folio_wr_notes_snapshot(path, owner, FOLIO_WR_THOUGHT, NULL, 1));
    assert(!folio_wr_notes_merge(path, owner, rows, FOLIO_WR_NOTES_MAX + 1));
    assert(count(owner) == 1);
}

static void test_uncertain_and_stale(void) {
    publish("rev", raw);
    folio_wr_note_t a = draft(), b = draft();
    b.local_start = 0;
    b.local_end = 3;
    b.kind = FOLIO_WR_HIGHLIGHT;
    b.content[0] = 0;
    assert(folio_wr_notes_create(path, owner, &a));
    assert(folio_wr_notes_create(path, owner, &b));
    assert(folio_wr_notes_begin(path, owner, &a));
    assert(folio_wr_notes_snapshot(path, owner, a.kind, NULL, 0));
    assert(get(a.key).state == FOLIO_WR_UNCERTAIN);
    folio_wr_note_t r = remote("server", a.kind);
    strcpy(r.book_id, a.book_id);
    strcpy(r.content, a.content);
    assert(folio_wr_notes_snapshot(path, owner, a.kind, &r, 1));
    assert(get(a.key).state == FOLIO_WR_CONFLICT && count(owner) == 3);
    assert(!folio_wr_notes_finish(path, owner, &a, true, r.id));
    publish("rev", "<html><body><p>中B&amp;😀后</p></body></html>");
    assert(folio_weread_cache_revision(path) != b.revision);
    assert(!get(b.key).mapped);
    assert(!folio_wr_notes_begin(path, owner, &b));
    assert(folio_wr_notes_delete(path, owner, &b));
}

static void test_receipts(void) {
    publish("receipt", raw);
    folio_wr_note_t a = draft();
    a.kind = FOLIO_WR_HIGHLIGHT;
    a.content[0] = 0;
    assert(folio_wr_notes_create(path, owner, &a));
    assert(!folio_wr_notes_receipt(path, owner, &a, "too-early"));
    assert(folio_wr_notes_begin(path, owner, &a));
    folio_wr_note_t legacy = get(a.key);
    assert(!legacy.id[0] && legacy.state == FOLIO_WR_UNCERTAIN);
    assert(!folio_wr_notes_receipt(path, owner, &a, NULL));
    assert(!folio_wr_notes_receipt(path, owner, &a, ""));
    assert(!folio_wr_notes_receipt(path, owner, &a, "a b"));
    assert(!folio_wr_notes_receipt(path, other, &a, "cross-account"));
    fail_sync = true;
    assert(!folio_wr_notes_receipt(path, owner, &a, "failed"));
    fail_sync = false;
    assert(!get(a.key).id[0] && !folio_wr_notes_begin(path, owner, &a));
    assert(folio_wr_notes_receipt(path, owner, &a, "new-id"));
    assert(!folio_wr_notes_receipt(path, owner, &legacy, "stale"));
    a = get(a.key);
    assert(a.version != legacy.version && !strcmp(a.id, "new-id"));
    assert(a.op == FOLIO_WR_CREATE && a.state == FOLIO_WR_UNCERTAIN);
    assert(!folio_wr_notes_receipt(path, owner, &a, "other-id"));
    assert(!folio_wr_notes_finish(path, owner, &a, false, NULL));
    assert(!folio_wr_notes_finish(path, owner, &a, true, "new-id"));
    assert(!folio_wr_notes_begin(path, owner, &a));
    assert(!folio_wr_notes_delete(path, owner, &a));
    assert(!folio_wr_notes_discard_change(path, owner, &a));
    assert(folio_wr_notes_snapshot(path, owner, a.kind, NULL, 0));
    assert(get(a.key).state == FOLIO_WR_UNCERTAIN);
    folio_wr_note_t r = remote("unrelated", a.kind);
    strcpy(r.book_id, a.book_id);
    assert(folio_wr_notes_merge(path, owner, &r, 1));
    assert(count(owner) == 2 && get(a.key).state == FOLIO_WR_UNCERTAIN);
    strcpy(r.id, a.id);
    strcpy(r.chapter_uid, "222");
    assert(folio_wr_notes_merge(path, owner, &r, 1));
    assert(get(a.key).state == FOLIO_WR_CONFLICT);
    strcpy(r.chapter_uid, a.chapter_uid);
    strcpy(r.range, "16-22");
    assert(folio_wr_notes_merge(path, owner, &r, 1));
    assert(get(a.key).state == FOLIO_WR_CONFLICT);
    strcpy(r.range, a.range);
    strcpy(r.quote, "另一个摘录");
    assert(folio_wr_notes_merge(path, owner, &r, 1));
    assert(get(a.key).state == FOLIO_WR_CONFLICT);
    strcpy(r.quote, a.quote);
    assert(folio_wr_notes_snapshot(path, owner, a.kind, &r, 1));
    a = get(a.key);
    assert(count(owner) == 1 && a.state == FOLIO_WR_SYNCED && !a.op && a.updated == r.updated);
    assert(!strcmp(a.id, r.id) && a.mapped);

    // A receipt must never co-opt a different existing record.
    folio_wr_note_t b = draft();
    b.kind = FOLIO_WR_HIGHLIGHT;
    b.content[0] = 0;
    b.local_start = 0;
    b.local_end = 3;
    assert(folio_wr_notes_create(path, owner, &b));
    assert(folio_wr_notes_begin(path, owner, &b));
    assert(!folio_wr_notes_receipt(path, owner, &b, a.id));
    assert(!get(b.key).id[0] && get(b.key).state == FOLIO_WR_UNCERTAIN);

    // An ID shared by two kinds is scoped to its original kind.
    folio_wr_note_t thought = draft();
    assert(folio_wr_notes_create(path, owner, &thought));
    assert(folio_wr_notes_begin(path, owner, &thought));
    assert(folio_wr_notes_receipt(path, owner, &thought, a.id));
    assert(folio_wr_notes_merge(path, owner, &r, 1));
    assert(get(thought.key).state == FOLIO_WR_UNCERTAIN);
    r.kind = FOLIO_WR_THOUGHT;
    strcpy(r.content, thought.content);
    r.is_private = 0;
    assert(folio_wr_notes_merge(path, owner, &r, 1));
    assert(get(thought.key).state == FOLIO_WR_CONFLICT);
    r.is_private = 1;
    strcpy(r.content, "另一条想法");
    assert(folio_wr_notes_merge(path, owner, &r, 1));
    assert(get(thought.key).state == FOLIO_WR_CONFLICT);
    strcpy(r.content, thought.content);
    assert(folio_wr_notes_merge(path, owner, &r, 1));
    thought = get(thought.key);
    assert(thought.state == FOLIO_WR_SYNCED && !strcmp(thought.id, a.id));

    // A changed version cannot authorize a deletion even if the text matches.
    assert(folio_wr_notes_delete(path, owner, &thought));
    thought = get(thought.key);
    ++r.updated;
    assert(folio_wr_notes_merge(path, owner, &r, 1));
    assert(!folio_wr_notes_begin(path, owner, &thought));
    thought = get(thought.key);
    assert(thought.state == FOLIO_WR_CONFLICT && !folio_wr_notes_begin(path, owner, &thought));
    assert(folio_wr_notes_snapshot(path, owner, thought.kind, NULL, 0));
    assert(get(thought.key).state == FOLIO_WR_CONFLICT);
    assert(folio_wr_notes_discard_change(path, owner, &thought));
    assert(folio_wr_notes_delete(path, owner, &a));
    a = get(a.key);
    assert(folio_wr_notes_begin(path, owner, &a));
    assert(!folio_wr_notes_finish(path, owner, &a, true, "wrong-id"));
    assert(folio_wr_notes_finish(path, owner, &a, true, a.id));
    assert(count(owner) == 1 && get(b.key).state == FOLIO_WR_UNCERTAIN);
}

static void test_limits_and_damage(void) {
    publish("stress", raw);
    folio_wr_note_t* rows = calloc(FOLIO_WR_NOTES_MAX, sizeof(*rows));
    assert(rows);
    for (size_t i = 0; i < FOLIO_WR_NOTES_MAX; ++i) {
        snprintf(rows[i].id, sizeof(rows[i].id), "comment-%zu", i);
        strcpy(rows[i].book_id, "stress");
        strcpy(rows[i].content, "云端想法");
        rows[i].kind = FOLIO_WR_THOUGHT;
        rows[i].is_private = 1;
    }
    assert(folio_wr_notes_snapshot(path, owner, rows[0].kind, rows, FOLIO_WR_NOTES_MAX));
    assert(count(owner) == FOLIO_WR_NOTES_MAX);
    strcpy(rows[0].id, "extra");
    assert(!folio_wr_notes_merge(path, owner, rows, 1));
    assert(count(owner) == FOLIO_WR_NOTES_MAX);
    size_t total;
    assert(folio_wr_notes_list(path, owner, FOLIO_WR_NOTES_MAX - 1, rows, 2, &total));
    assert(!strcmp(rows->id, "comment-2047") && !rows[1].key);
    assert(folio_wr_notes_edit(path, owner, rows));
    strcpy(rows->content, "改动");
    assert(folio_wr_notes_edit(path, owner, rows));
    assert(folio_wr_notes_begin(path, owner, rows));
    store_t* s = open_store(path, owner, false);
    assert(s);
    char name[FOLIO_STORAGE_PATH_CAP];
    strcpy(name, s->names[s->current.generation & 1]);
    close_store(s);
    FILE* f = fopen(name, "r+b");
    assert(f && !fseek(f, -1, SEEK_END));
    int c = fgetc(f);
    assert(c != EOF && !fseek(f, -1, SEEK_END) && fputc(c ^ 1, f) != EOF && !fclose(f));
    assert(!folio_wr_notes_list(path, owner, FOLIO_WR_NOTES_MAX - 1, rows, 2, &total));
    assert(!total && !rows->key);
    assert(!folio_wr_notes_snapshot(path, owner, FOLIO_WR_THOUGHT, NULL, 0));
    assert(!unlink(name));
    assert(!symlink(path, name));
    assert(!folio_wr_notes_list(path, owner, 0, NULL, 0, &total));
    free(rows);
}

int main(void) {
    assert(!mkdir(FOLIO_SD_ROOT, 0777));
    test_local();
    test_pages_and_conflicts();
    test_uncertain_and_stale();
    test_receipts();
    test_limits_and_damage();
    puts("WeRead notes tests passed");
    return 0;
}
