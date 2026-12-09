#define _POSIX_C_SOURCE 200809L
#include "folio_weread_bookmark.h"
#include "folio_storage.h"
#include "../book/folio_weread_paths.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

enum { RECORD_BYTES = 128 };
static uint32_t crc32(const void* data,size_t size) {
    uint32_t crc=UINT32_MAX;const unsigned char* p=data;
    while(size--){crc^=*p++;for(unsigned i=0;i<8;++i)crc=(crc>>1)^((0-(crc&1u))&0xedb88320u);}
    return ~crc;
}
static void put32(unsigned char* p,uint32_t v){for(unsigned i=0;i<4;++i)p[i]=(unsigned char)(v>>(8*i));}
static uint32_t get32(const unsigned char* p){uint32_t v=0;for(unsigned i=0;i<4;++i)v|=(uint32_t)p[i]<<(8*i);return v;}
static void put64(unsigned char* p,uint64_t v){put32(p,(uint32_t)v);put32(p+4,(uint32_t)(v>>32));}
static uint64_t get64(const unsigned char* p){return get32(p)|((uint64_t)get32(p+4)<<32);}
static bool has_owner(const uint8_t owner[32]) {
    unsigned any=0;for(unsigned i=0;i<32;++i)any|=owner[i];return any!=0;
}
static bool name(const char* path,char slot,bool legacy,char* out,size_t cap) {
    char canonical[FOLIO_STORAGE_PATH_CAP];
    if(!folio_storage_normalize(path,canonical,sizeof(canonical),NULL,0) || strcmp(path,canonical))return false;
    size_t n=strlen(path);
    if(n<5 || strcmp(path+n-4,".wrb"))return false;
    char aux[24];
    snprintf(aux,sizeof(aux),"%s.%c",legacy?"time":"position",slot);
    if(folio_wr_aux(path,aux,out,cap)){
        if(!folio_storage_validate_parent(out,NULL,0))return false;
        if(!legacy || access(out,F_OK)==0 || errno!=ENOENT)return true;
    }
    int k=snprintf(out,cap,"%s.%s.%c",path,legacy?"wrt":"wrp",slot);
    return k>0 && (size_t)k<cap && folio_storage_validate_parent(out,NULL,0);
}
static bool read_slot(const char* path,char slot,bool legacy,folio_weread_bookmark_t* out,bool* exists) {
    char target[288];*exists=true;
    if(!name(path,slot,legacy,target,sizeof(target)))return false;
    FILE* file=fopen(target,"rb");if(!file){*exists=errno!=ENOENT;return false;}
    unsigned char bytes[RECORD_BYTES];
    bool okay=fread(bytes,1,sizeof(bytes),file)==sizeof(bytes) && fgetc(file)==EOF && !ferror(file);
    if(fclose(file))okay=false;
    if(!okay || memcmp(bytes,legacy?"FOLIORT1":"FOLIOBP1",8) || get32(bytes+8)!=1 ||
       !get32(bytes+12) || get32(bytes+20)>100 || get32(bytes+108)!=crc32(path,strlen(path)) ||
       get32(bytes+124)!=crc32(bytes,124))return false;
    // Both formats share the position, revision and account fields.
    // The legacy slots are read-only. Their other bytes are never imported.
    out->generation=get32(bytes+12);out->position=get32(bytes+16);
    out->percent=get32(bytes+20);out->book_revision=get64(bytes+24);
    memcpy(out->owner,bytes+72,32);
    return true;
}
bool folio_weread_bookmark_load(const char* path,folio_weread_bookmark_t* record) {
    if(!path || !record)return false;
    char canonical[256];if(folio_wr_identity(path,canonical,sizeof(canonical)))path=canonical;
    memset(record,0,sizeof(*record));
    for(int legacy=0;legacy<=1;++legacy){
        folio_weread_bookmark_t a={0},b={0};bool ea,eb;
        bool va=read_slot(path,'a',legacy,&a,&ea),vb=read_slot(path,'b',legacy,&b,&eb);
        if((ea && !va) || (eb && !vb))return false;
        if(va || vb){
            *record=va && (!vb || a.generation>=b.generation)?a:b;
            if(legacy)record->generation=0;
            return true;
        }
    }
    return true;
}
bool folio_weread_bookmark_save(const char* path,folio_weread_bookmark_t* r) {
    char canonical[256];if(folio_wr_identity(path,canonical,sizeof(canonical)))path=canonical;
    if(!r || r->generation==UINT32_MAX || r->percent>100)return false;
    folio_weread_bookmark_t stored;
    if(!folio_weread_bookmark_load(path,&stored) || stored.generation!=r->generation ||
       (has_owner(stored.owner) && memcmp(stored.owner,r->owner,32)))return false;
    unsigned char bytes[RECORD_BYTES]={0};uint32_t next=r->generation+1;
    memcpy(bytes,"FOLIOBP1",8);put32(bytes+8,1);put32(bytes+12,next);
    put32(bytes+16,r->position);put32(bytes+20,r->percent);put64(bytes+24,r->book_revision);
    memcpy(bytes+72,r->owner,32);
    if(!path)return false;
    put32(bytes+108,crc32(path,strlen(path)));put32(bytes+124,crc32(bytes,124));
    char target[288],temporary[288];
    if(!name(path,(next&1)?'a':'b',false,target,sizeof(target)) || !name(path,'t',false,temporary,sizeof(temporary)))return false;
    // Remove an abandoned staging name, then create our own inode exclusively.
    // Never truncate an existing regular file: on a host it could be a hardlink
    // to an unrelated file, even though FAT itself has no hardlinks.
    if(unlink(temporary)!=0 && errno!=ENOENT)return false;
    int descriptor=open(temporary,O_WRONLY|O_CREAT|O_EXCL,0600);if(descriptor<0)return false;
    FILE* file=fdopen(descriptor,"wb");
    if(!file){close(descriptor);unlink(temporary);return false;}
    bool okay=fwrite(bytes,1,sizeof(bytes),file)==sizeof(bytes) && fflush(file)==0 && fsync(fileno(file))==0;
    if(fclose(file))okay=false;
    // FatFS rename cannot replace an existing destination. Only remove the
    // older slot after staging is durable; the latest generation stays intact
    // throughout publication.
    if(okay)okay=unlink(target)==0 || errno==ENOENT;
    if(okay)okay=rename(temporary,target)==0;
    if(!okay){(void)unlink(temporary);return false;}
    r->generation=next;return true;
}
bool folio_weread_bookmark_bind(folio_weread_bookmark_t* r,const uint8_t owner[32]) {
    if(!r || !owner)return false;
    unsigned existing=0,incoming=0;for(unsigned i=0;i<32;++i){existing|=r->owner[i];incoming|=owner[i];}
    if(!incoming)return false;
    if(existing)return memcmp(r->owner,owner,32)==0;
    memcpy(r->owner,owner,32);return true;
}
