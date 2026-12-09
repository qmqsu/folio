#define _POSIX_C_SOURCE 200809L
#include "folio_weread_bookmark.h"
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
int main(int argc,char** argv) {
    assert(argc==2);assert(mkdir(FOLIO_SD_ROOT,0700)==0);assert(mkdir(FOLIO_SD_ROOT "/books",0700)==0);
    assert(folio_storage_lock(100));
    test_owner_position();test_migration();test_corrupt_slots();test_paths(argv[1]);
    folio_storage_unlock();puts("WeRead bookmark: legacy migration, ownership, atomic publication and path validation passed");return 0;
}
