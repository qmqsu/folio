#define _POSIX_C_SOURCE 200809L
#include "folio_weread_bookmark.h"
#include "folio_weread_duration.h"
#include "folio_storage.h"
#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

// Match FatFS: unlike POSIX rename, an existing destination is not replaced.
static bool fail_publish;
#ifdef __CYGWIN__
static bool short_write;
size_t folio_test_time_fwrite(const void* data,size_t size,size_t count,FILE* file) {
    return fwrite(data,size,short_write && count>64?64:count,file);
}
#endif
int folio_test_time_rename(const char* from,const char* to) {
    if(fail_publish){fail_publish=false;errno=EIO;return -1;}
    struct stat st;
    if(!lstat(to,&st)){errno=EEXIST;return -1;}
    if(errno!=ENOENT)return -1;
    return rename(from,to);
}

static const uint8_t owner_a[32]={1,3,5,7},owner_b[32]={2,4,6,8};
static void write_text(const char* path,const char* text) {
    FILE* f=fopen(path,"wb");assert(f);assert(fwrite(text,1,strlen(text),f)==strlen(text));assert(fclose(f)==0);
}
static void book_path(char out[256],const char* name) {
    int n=snprintf(out,256,FOLIO_SD_ROOT "/books/%s.wrb",name);assert(n>0&&n<256);
    write_text(out,"test book pointer");
}
static void sidecar(char out[288],const char* path,char slot) {
    int n=snprintf(out,288,"%s.wrp.%c",path,slot);assert(n>0&&n<288);
}
static folio_weread_bookmark_t fresh(const char* path) {
    folio_weread_bookmark_t r;assert(folio_weread_bookmark_load(path,&r));
    assert(!r.generation);
    assert(folio_weread_bookmark_bind(&r,owner_a));return r;
}
static void test_owner_position(void) {
    char path[256];book_path(path,"owner");folio_weread_bookmark_t r=fresh(path),loaded;
    assert(folio_weread_bookmark_bind(&r,owner_a));assert(!folio_weread_bookmark_bind(&r,owner_b));
    const uint8_t zero[32]={0};assert(!folio_weread_bookmark_bind(&r,zero));assert(!folio_weread_bookmark_bind(NULL,owner_a));
    r.position=UINT32_C(0xfedcba98);r.percent=87;r.book_revision=UINT64_C(0x123456789abcdef0);
    assert(folio_weread_bookmark_save(path,&r));
    assert(folio_weread_bookmark_load(path,&loaded));
    assert(loaded.position==r.position && loaded.percent==87 && loaded.book_revision==r.book_revision);
    assert(!memcmp(loaded.owner,owner_a,32));
    memcpy(loaded.owner,owner_b,32);assert(!folio_weread_bookmark_save(path,&loaded));
    assert(folio_weread_bookmark_load(path,&loaded));folio_weread_bookmark_t stale=loaded;
    loaded.position=123;loaded.book_revision=456;assert(folio_weread_bookmark_save(path,&loaded));
    assert(!folio_weread_bookmark_save(path,&stale));assert(folio_weread_bookmark_load(path,&r));
    assert(r.position==123 && r.book_revision==456);
}
static uint32_t checksum(const void* data,size_t n) {
    uint32_t crc=UINT32_MAX;const uint8_t* p=data;
    while(n--){crc^=*p++;for(int i=0;i<8;++i)crc=(crc>>1)^((0-(crc&1u))&0xedb88320u);}
    return ~crc;
}
static void store32(uint8_t* p,uint32_t v){for(int i=0;i<4;++i)p[i]=(uint8_t)(v>>(8*i));}
static void test_migration(void) {
    char path[256],old[288],current[288];book_path(path,"legacy");
    uint8_t bytes[128]={0},copy[128];memcpy(bytes,"FOLIORT1",8);
    store32(bytes+8,1);store32(bytes+12,5);store32(bytes+16,344);store32(bytes+20,27);
    store32(bytes+24,54321);store32(bytes+32,315);store32(bytes+48,600);
    store32(bytes+64,172);store32(bytes+68,1);memcpy(bytes+72,owner_a,32);
    store32(bytes+108,checksum(path,strlen(path)));store32(bytes+124,checksum(bytes,124));
    snprintf(old,sizeof(old),"%s.wrt.a",path);
    FILE* f=fopen(old,"wb");assert(f && fwrite(bytes,1,128,f)==128 && !fclose(f));
    folio_weread_bookmark_t r;assert(folio_weread_bookmark_load(path,&r));
    assert(!r.generation && r.position==344 && r.percent==27 && r.book_revision==54321 && !memcmp(r.owner,owner_a,32));
    r.position=999;assert(folio_weread_bookmark_save(path,&r) && r.generation==1);
    assert(folio_weread_bookmark_load(path,&r) && r.position==999);
    f=fopen(old,"rb");assert(f && fread(copy,1,128,f)==128 && !fclose(f) && !memcmp(copy,bytes,128));
    sidecar(current,path,'a');f=fopen(current,"rb");assert(f && fread(copy,1,128,f)==128 && !fclose(f));
    for(unsigned i=32;i<72;++i)assert(copy[i]==0);
    r.position=1234;fail_publish=true;assert(!folio_weread_bookmark_save(path,&r));
    assert(folio_weread_bookmark_load(path,&r) && r.position==999);
#ifdef __CYGWIN__
    short_write=true;assert(!folio_weread_bookmark_save(path,&r));short_write=false;
    assert(folio_weread_bookmark_load(path,&r) && r.position==999);
#endif
}
static void corrupt_byte(const char* path) {
    FILE* f=fopen(path,"r+b");assert(f);assert(fseek(f,40,SEEK_SET)==0);int v=fgetc(f);assert(v!=EOF);
    assert(fseek(f,40,SEEK_SET)==0&&fputc(v^0x80,f)!=EOF&&fclose(f)==0);
}
static void test_corrupt_slots(void) {
    for(unsigned variant=0;variant<4;++variant) {
        char path[256],slot[288],name[32];snprintf(name,sizeof(name),"corrupt-%u",variant);book_path(path,name);
        folio_weread_bookmark_t r=fresh(path),loaded;
        assert(folio_weread_bookmark_save(path,&r));r.position=32;assert(folio_weread_bookmark_save(path,&r));
        sidecar(slot,path,variant==1?'b':'a');
        if(variant<2)corrupt_byte(slot);
        else if(variant==2)assert(truncate(slot,20)==0);
        else {FILE* f=fopen(slot,"ab");assert(f&&fputc(0,f)!=EOF&&fclose(f)==0);}
        memset(&loaded,0xaa,sizeof(loaded));assert(!folio_weread_bookmark_load(path,&loaded));
        assert(!loaded.generation && !folio_weread_bookmark_save(path,&r));
    }
}
static void test_paths(const char* outside) {
    char path[256],bad[288],target[288],sentinel[288];book_path(path,"paths");folio_weread_bookmark_t r=fresh(path),loaded;
    snprintf(sentinel,sizeof(sentinel),"%s/sentinel",outside);write_text(sentinel,"PRESERVE");
    const char* fixed[]={NULL,"relative.wrb",FOLIO_SD_ROOT "/../escape.wrb",FOLIO_SD_ROOT "/books/../escape.wrb",FOLIO_SD_ROOT "/books/./paths.wrb",FOLIO_SD_ROOT "/books//paths.wrb",FOLIO_SD_ROOT "/books/evil\\x.wrb",FOLIO_SD_ROOT "/books/no.txt"};
    for(unsigned i=0;i<sizeof(fixed)/sizeof(fixed[0]);++i){assert(!folio_weread_bookmark_save(fixed[i],&r));assert(!folio_weread_bookmark_load(fixed[i],&loaded));}
    snprintf(bad,sizeof(bad),"%s/outside.wrb",outside);assert(!folio_weread_bookmark_save(bad,&r));
    snprintf(bad,sizeof(bad),FOLIO_SD_ROOT "/books/link");assert(symlink(outside,bad)==0);
    snprintf(bad,sizeof(bad),FOLIO_SD_ROOT "/books/link/outside.wrb");assert(!folio_weread_bookmark_save(bad,&r));
    sidecar(target,path,'t');assert(symlink(sentinel,target)==0);assert(!folio_weread_bookmark_save(path,&r));assert(unlink(target)==0);
    sidecar(target,path,'a');assert(symlink(sentinel,target)==0);assert(!folio_weread_bookmark_load(path,&loaded));assert(!folio_weread_bookmark_save(path,&r));assert(unlink(target)==0);
    // Existing staging hardlinks must be unlinked, never truncated in place.
    sidecar(target,path,'t');assert(link(sentinel,target)==0);assert(folio_weread_bookmark_save(path,&r));
    memset(bad,'x',sizeof(bad));bad[sizeof(bad)-1]=0;assert(!folio_weread_bookmark_save(bad,&r));
    char check[9]={0};FILE* f=fopen(sentinel,"rb");assert(f&&fread(check,1,8,f)==8&&!strcmp(check,"PRESERVE")&&fclose(f)==0);
    assert(folio_weread_bookmark_save(path,&r));
    // A copied sidecar cannot become a ledger for a different book path.
    char other[256],source[288];book_path(other,"copy");sidecar(source,path,'a');sidecar(target,other,'a');
    unsigned char bytes[128];f=fopen(source,"rb");assert(f&&fread(bytes,1,sizeof(bytes),f)==sizeof(bytes)&&fclose(f)==0);
    f=fopen(target,"wb");assert(f&&fwrite(bytes,1,sizeof(bytes),f)==sizeof(bytes)&&fclose(f)==0);
    assert(!folio_weread_bookmark_load(other,&loaded));
}
static void test_duration(void) {
    const char* path=FOLIO_SD_ROOT "/books/wr-41.wrb";
    const char* folder=FOLIO_SD_ROOT "/.folio/weread/41";
    assert(mkdir(FOLIO_SD_ROOT "/.folio",0700)==0);
    assert(mkdir(FOLIO_SD_ROOT "/.folio/weread",0700)==0);
    assert(mkdir(folder,0700)==0);
    write_text(FOLIO_SD_ROOT "/.folio/weread/41/time.a","legacy");
    folio_weread_duration_t t,r;
    assert(!folio_weread_duration_load(FOLIO_SD_ROOT "/books/regular.epub",&t));
    assert(folio_weread_duration_load(path,&t) && !t.enabled && !t.pending && !t.uncertain);
    assert(!folio_weread_duration_save(path,&t));
    assert(folio_weread_duration_bind(&t,owner_a) && !folio_weread_duration_bind(&t,owner_b));
    folio_weread_duration_add(&t,12);
    assert(!t.pending && !folio_weread_duration_begin(path,&t));
    t.enabled=true;
    folio_weread_duration_add(&t,65);
    assert(folio_weread_duration_save(path,&t));
    r=t;
    fail_publish=true;
    assert(!folio_weread_duration_begin(path,&t) && t.pending==65);
    assert(folio_weread_duration_begin(path,&t) && t.pending==35 && t.inflight==30);
    assert(!folio_weread_duration_save(path,&r) && !folio_weread_duration_begin(path,&t));
    assert(folio_weread_duration_finish(path,&t,FOLIO_WR_TIME_ACCEPTED) && t.confirmed==30);
    assert(folio_weread_duration_begin(path,&t) && t.inflight==30 && t.pending==5);
    assert(folio_weread_duration_finish(path,&t,FOLIO_WR_TIME_REJECTED) && t.pending==35);
    assert(folio_weread_duration_begin(path,&t) && t.inflight==30 && t.pending==5);
    fail_publish=true;
    assert(!folio_weread_duration_finish(path,&t,FOLIO_WR_TIME_ACCEPTED));
    assert(folio_weread_duration_load(path,&r) && r.pending==5 && r.uncertain==30 && !r.inflight);
    assert(folio_weread_duration_begin(path,&r) && r.inflight==5);
    // Loss of the newest slot after the POST must not resurrect those 5s.
    char slot[288];snprintf(slot,sizeof(slot),"%s/duration.%c",folder,(r.generation&1)?'a':'b');
    assert(unlink(slot)==0);
    assert(folio_weread_duration_load(path,&t) && !t.pending && t.uncertain==35 && t.confirmed==30);
    assert(!folio_weread_duration_begin(path,&t));
    assert(folio_weread_duration_save(path,&t));
    memcpy(t.owner,owner_b,32);
    assert(!folio_weread_duration_save(path,&t));
    corrupt_byte(slot);
    assert(!folio_weread_duration_load(path,&t));
    puts("WeRead duration: opt-in, crash quarantine, isolated legacy data and generation guards passed");
}
static void test_duration_batches(void) {
    const char* path = FOLIO_SD_ROOT "/books/wr-43.wrb";
    assert(mkdir(FOLIO_SD_ROOT "/.folio/weread/43", 0700) == 0);
    folio_weread_duration_t t;
    assert(folio_weread_duration_load(path, &t) && folio_weread_duration_bind(&t, owner_a));
    t.enabled = true;
    t.uncertain = 71; // A previous submission was acknowledged but never verified.
    assert(folio_weread_duration_save(path, &t));
    assert(folio_weread_duration_load(path, &t) && !folio_weread_duration_begin(path, &t));

    // Only newly accrued seconds can be submitted, even if the totals coincide.
    folio_weread_duration_add(&t, 71);
    const uint32_t batches[] = {30, 30, 11};
    uint32_t accepted = 0;
    for (size_t i = 0; i < sizeof(batches) / sizeof(batches[0]); ++i) {
        assert(folio_weread_duration_begin(path, &t));
        assert(t.inflight == batches[i] && t.uncertain == 71 && t.confirmed == accepted);
        accepted += batches[i];
        assert(t.pending == 71 - accepted);
        assert(folio_weread_duration_finish(path, &t, FOLIO_WR_TIME_ACCEPTED));
        assert(folio_weread_duration_load(path, &t));
        assert(!t.inflight && t.pending == 71 - accepted && t.confirmed == accepted && t.uncertain == 71);
    }
    assert(accepted == 71 && !folio_weread_duration_begin(path, &t));
    puts("WeRead duration: new 71s credited as 30 + 30 + 11, prior 71s still isolated");
}
static void test_legacy_inflight(void) {
    const char* path = FOLIO_SD_ROOT "/books/wr-44.wrb";
    assert(mkdir(FOLIO_SD_ROOT "/.folio/weread/44", 0700) == 0);
    // Construct a v1 slot independently of the current writer's batch limit.
    uint8_t bytes[96] = {0};
    memcpy(bytes, "FOLIODT1", 8);
    store32(bytes + 8, 1);
    store32(bytes + 12, 1);
    store32(bytes + 16, 35);
    store32(bytes + 40, 300);
    store32(bytes + 44, 1);
    memcpy(bytes + 48, owner_a, 32);
    store32(bytes + 88, checksum(path, strlen(path)));
    store32(bytes + 92, checksum(bytes, 92));
    FILE* file = fopen(FOLIO_SD_ROOT "/.folio/weread/44/duration.a", "wb");
    assert(file && fwrite(bytes, 1, sizeof(bytes), file) == sizeof(bytes) && !fclose(file));

    folio_weread_duration_t t;
    assert(folio_weread_duration_load(path, &t));
    assert(t.enabled && !t.inflight && t.uncertain == 300 && t.pending == 35);
    assert(folio_weread_duration_begin(path, &t) && t.inflight == 30 && t.pending == 5);
    assert(folio_weread_duration_finish(path, &t, FOLIO_WR_TIME_ACCEPTED));
    assert(folio_weread_duration_load(path, &t) && t.confirmed == 30 && t.pending == 5 && t.uncertain == 300);
    assert(folio_weread_duration_begin(path, &t) && t.inflight == 5);
    assert(folio_weread_duration_finish(path, &t, FOLIO_WR_TIME_ACCEPTED));
    assert(folio_weread_duration_load(path, &t) && t.confirmed == 35 && t.uncertain == 300);
    assert(!t.pending && !t.inflight && !folio_weread_duration_begin(path, &t));
    puts("WeRead duration: legacy 300s inflight quarantined, pending 35s credited as 30 + 5");
}
static void test_time_receipt(void) {
    const char* path = FOLIO_SD_ROOT "/books/wr-42.wrb";
    const int64_t start = INT64_C(4567000000), deadline = start + INT64_C(120000000);
    assert(mkdir(FOLIO_SD_ROOT "/.folio/weread/42", 0700) == 0);
    folio_weread_duration_t t, loaded;
    assert(folio_weread_duration_load(path, &t) && folio_weread_duration_bind(&t, owner_a));
    t.enabled = true;
    t.pending = 47;
    t.confirmed = 20;
    t.uncertain = 6; // A prior, unrelated loss must stay quarantined.
    assert(folio_weread_duration_begin(path, &t) && t.inflight == 30);
    assert(folio_weread_duration_finish(path, &t, FOLIO_WR_TIME_UNKNOWN));
    assert(t.uncertain == 36 && t.pending == 17 && !t.inflight);
    folio_wr_time_receipt_t receipt, copy;
    folio_weread_duration_hold(&receipt, &t, start, 100, 30, false, true);
    assert(!folio_weread_duration_can_check(&receipt, start));
    assert(!folio_weread_duration_reconcile(path, "B", &t, &receipt, start, true, 130));
    folio_weread_duration_hold(&receipt, &t, start, 100, 30, true, false);
    assert(!folio_weread_duration_can_check(&receipt, start));
    folio_weread_duration_hold(&receipt, &t, start, UINT32_MAX - 29, 30, true, true);
    assert(!folio_weread_duration_can_check(&receipt, start));

    folio_weread_duration_hold(&receipt, &t, start, 100, 30, true, true);
    assert(folio_weread_duration_can_check(&receipt, start));
    assert(folio_weread_duration_can_check(&receipt, deadline));
    assert(!folio_weread_duration_can_check(&receipt, start - 1));
    assert(!folio_weread_duration_can_check(&receipt, deadline + 1));
    const uint32_t generation = t.generation;
    for (unsigned i = 0; i < 11; i++) {
        loaded = t;
        copy = receipt;
        const char* book = "B";
        int64_t now = start + 5;
        bool same_context = true;
        uint32_t total = 130;
        switch (i) {
            case 0: now = deadline + 1; break;
            case 1: now = start - 1; break;
            case 2: same_context = false; break; // Position or counter source changed.
            case 3: total = 129; break;
            case 4: total = 131; break;
            case 5: total = 99; break;
            case 6: book = "A"; break;
            case 7: memcpy(loaded.owner, owner_b, 32); break;
            case 8: loaded.generation--; break;
            case 9: loaded.uncertain++; break;
            case 10: loaded.confirmed++; break;
        }
        assert(!folio_weread_duration_reconcile(path, book, &loaded, &copy, now, same_context, total));
        assert(!folio_weread_duration_can_check(&copy, deadline));
        assert(!folio_weread_duration_reconcile(path, "B", &t, &copy, deadline, true, 130));
        assert(t.generation == generation && t.confirmed == 20 && t.uncertain == 36);
    }
    assert(!folio_weread_duration_reconcile(path, "B", &t, &receipt, start + 3, true, 100));
    assert(t.generation == generation && folio_weread_duration_can_check(&receipt, deadline));
    // Save new local activity while the read-only check is outstanding.
    folio_weread_duration_add(&t, 25);
    t.enabled = false;
    assert(folio_weread_duration_save(path, &t));
    fail_publish = true;
    assert(!folio_weread_duration_reconcile(path, "B", &t, &receipt, deadline - 1, true, 130));
    assert(!fail_publish && t.pending == 42 && t.confirmed == 20 && t.uncertain == 36);
    assert(folio_weread_duration_load(path, &loaded) && loaded.uncertain == 36);
    copy = receipt;
    assert(folio_weread_duration_reconcile(path, "B", &loaded, &receipt, deadline, true, 130) == 30);
    assert(!folio_weread_duration_reconcile(path, "B", &loaded, &receipt, deadline, true, 130));
    assert(!folio_weread_duration_reconcile(path, "B", &loaded, &copy, deadline, true, 130));
    assert(folio_weread_duration_load(path, &t) && t.confirmed == 50 && t.uncertain == 6);
    assert(t.pending == 42 && !t.inflight && !t.enabled);
    puts("WeRead delayed time: explicit ACK, owner, exact delta, deadline, conflict and durable single credit passed");
}
int main(int argc,char** argv) {
    assert(argc==2);assert(mkdir(FOLIO_SD_ROOT,0700)==0);assert(mkdir(FOLIO_SD_ROOT "/books",0700)==0);
    assert(folio_storage_lock(100));
    test_duration();test_duration_batches();test_legacy_inflight();test_time_receipt();
    test_owner_position();test_migration();test_corrupt_slots();test_paths(argv[1]);
    folio_storage_unlock();puts("WeRead bookmark: legacy migration, ownership, atomic publication and path validation passed");return 0;
}
