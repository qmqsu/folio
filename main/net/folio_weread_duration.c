#define _POSIX_C_SOURCE 200809L
#include "folio_weread_duration.h"
#include "folio_storage.h"
#include "../book/folio_weread_paths.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// Existing cards may have an interrupted write from before chunking.
enum { RECORD_BYTES = 96, MAX_STORED_INFLIGHT = 300 };
static uint32_t crc32(const void* data,size_t size) {
    uint32_t crc=UINT32_MAX;const unsigned char* p=data;
    while(size--){crc^=*p++;for(unsigned i=0;i<8;++i)crc=(crc>>1)^((0-(crc&1u))&0xedb88320u);}
    return ~crc;
}
static void put32(unsigned char* p,uint32_t v){for(unsigned i=0;i<4;++i)p[i]=(unsigned char)(v>>(8*i));}
static uint32_t get32(const unsigned char* p){uint32_t v=0;for(unsigned i=0;i<4;++i)v|=(uint32_t)p[i]<<(8*i);return v;}
static void put64(unsigned char* p,uint64_t v){put32(p,(uint32_t)v);put32(p+4,(uint32_t)(v>>32));}
static uint64_t get64(const unsigned char* p){return get32(p)|((uint64_t)get32(p+4)<<32);}
static uint64_t add(uint64_t a,uint64_t b){return UINT64_MAX-a<b?UINT64_MAX:a+b;}
static bool has_owner(const uint8_t owner[32]) {
    unsigned any=0;for(unsigned i=0;i<32;++i)any|=owner[i];return any!=0;
}
static bool name(const char* path,char suffix,char* out,size_t cap) {
    char aux[16];
    snprintf(aux,sizeof(aux),"duration.%c",suffix);
    return folio_wr_aux(path,aux,out,cap) && folio_storage_validate_parent(out,NULL,0);
}
static bool decode(const unsigned char* data,const char* path,folio_weread_duration_t* r) {
    if(memcmp(data,"FOLIODT1",8) || get32(data+8)!=1 ||
       get32(data+88)!=crc32(path,strlen(path)) || get32(data+92)!=crc32(data,92) ||
       get32(data+40)>MAX_STORED_INFLIGHT || get32(data+44)>1 || !has_owner(data+48))return false;
    memset(r,0,sizeof(*r));
    r->generation=get32(data+12);
    r->pending=get64(data+16);
    r->confirmed=get64(data+24);
    r->uncertain=get64(data+32);
    r->inflight=get32(data+40);
    r->enabled=get32(data+44)!=0;
    memcpy(r->owner,data+48,32);
    return r->generation!=0;
}
static bool read_slot(const char* path,char slot,folio_weread_duration_t* out,bool* exists) {
    char target[288];if(!name(path,slot,target,sizeof(target))){*exists=true;return false;}
    FILE* file=fopen(target,"rb");if(!file){*exists=errno!=ENOENT;return false;}
    *exists=true;unsigned char bytes[RECORD_BYTES];size_t n=fread(bytes,1,sizeof(bytes),file);
    bool okay=n==sizeof(bytes) && fgetc(file)==EOF && !ferror(file);if(fclose(file))okay=false;
    return okay && decode(bytes,path,out);
}
bool folio_weread_duration_load(const char* path,folio_weread_duration_t* r) {
    char canonical[256];
    if(!folio_wr_identity(path,canonical,sizeof(canonical)))return false;
    path=canonical;
    if(!r)return false;
    memset(r,0,sizeof(*r));folio_weread_duration_t a,b;bool ea=false,eb=false;
    bool va=read_slot(path,'a',&a,&ea),vb=read_slot(path,'b',&b,&eb);
    // Unlike a reading bookmark, falling back across a corrupt acknowledgement
    // could resurrect already submitted seconds. Fail closed instead.
    if((ea && !va) || (eb && !vb))return false;
    if(!va && !vb)return !ea && !eb;
    if((va && !(a.generation&1)) || (vb && (b.generation&1)) ||
       (va && vb && (memcmp(a.owner,b.owner,32) ||
        (a.generation>b.generation?a.generation-b.generation:b.generation-a.generation)!=1)))return false;
    *r=va && (!vb || a.generation>=b.generation)?a:b;
    // A crash after the persisted intent may have occurred after server accept.
    // Quarantine this amount, including a lost local acknowledgement.
    if(r->inflight){r->uncertain=add(r->uncertain,r->inflight);r->inflight=0;}
    return true;
}
bool folio_weread_duration_save(const char* path,folio_weread_duration_t* r) {
    char canonical[256];
    if(!folio_wr_identity(path,canonical,sizeof(canonical)))return false;
    path=canonical;
    if(!r || r->generation==UINT32_MAX || !has_owner(r->owner) || r->inflight>MAX_STORED_INFLIGHT)return false;
    // Never overwrite a corrupt acknowledgement or roll back a newer writer.
    // A caller cannot turn a failed load into a fresh ledger by ignoring it.
    folio_weread_duration_t stored;
    if(!folio_weread_duration_load(path,&stored) || stored.generation!=r->generation ||
       (has_owner(stored.owner) && memcmp(stored.owner,r->owner,32)))return false;
    unsigned char bytes[RECORD_BYTES]={0};uint32_t next=r->generation+1;
    memcpy(bytes,"FOLIODT1",8);put32(bytes+8,1);put32(bytes+12,next);
    put64(bytes+16,r->pending);put64(bytes+24,r->confirmed);put64(bytes+32,r->uncertain);
    put32(bytes+40,r->inflight);put32(bytes+44,r->enabled?1:0);memcpy(bytes+48,r->owner,32);
    put32(bytes+88,crc32(path,strlen(path)));put32(bytes+92,crc32(bytes,92));
    char target[288],temporary[288];
    if(!name(path,(next&1)?'a':'b',target,sizeof(target)) || !name(path,'t',temporary,sizeof(temporary)))return false;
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
    // throughout. If publication fails, its inflight intent still quarantines
    // uncertain submissions on reload instead of resurrecting pending time.
    if(okay)okay=unlink(target)==0 || errno==ENOENT;
    if(okay)okay=rename(temporary,target)==0;
    if(!okay){(void)unlink(temporary);return false;}
    r->generation=next;return true;
}
bool folio_weread_duration_bind(folio_weread_duration_t* r,const uint8_t owner[32]) {
    if(!r || !owner)return false;
    unsigned existing=0,incoming=0;for(unsigned i=0;i<32;++i){existing|=r->owner[i];incoming|=owner[i];}
    if(!incoming)return false;
    if(existing)return memcmp(r->owner,owner,32)==0;
    memcpy(r->owner,owner,32);return true;
}
void folio_weread_duration_add(folio_weread_duration_t* r,uint64_t seconds) {
    if(r && r->enabled && !r->inflight && has_owner(r->owner))r->pending=add(r->pending,seconds);
}
bool folio_weread_duration_begin(const char* path,folio_weread_duration_t* r) {
    if(!r || !r->enabled || !r->pending || r->inflight || !has_owner(r->owner))return false;
    folio_weread_duration_t next=*r;
    next.inflight=folio_weread_duration_chunk(next.pending);
    next.pending-=next.inflight;
    // Both slots must exclude these seconds before sending. Losing a single
    // slot after the request can no longer resurrect a pending submission.
    if(!folio_weread_duration_save(path,&next) || !folio_weread_duration_save(path,&next))return false;
    *r=next;return true;
}
bool folio_weread_duration_finish(const char* path,folio_weread_duration_t* r,folio_wr_time_result_t result) {
    if(!r || !r->inflight)return false;
    folio_weread_duration_t next=*r;
    if(result==FOLIO_WR_TIME_ACCEPTED)next.confirmed=add(next.confirmed,next.inflight);
    else if(result==FOLIO_WR_TIME_REJECTED)next.pending=add(next.pending,next.inflight);
    else next.uncertain=add(next.uncertain,next.inflight);
    next.inflight=0;
    if(!folio_weread_duration_save(path,&next)) {
        // Keep the persisted intent in memory too. No further submit is allowed
        // until reload quarantines it; a failed acknowledgement is never retried.
        return false;
    }
    *r=next;return true;
}

void folio_weread_duration_hold(folio_wr_time_receipt_t* receipt, const folio_weread_duration_t* r,
                               int64_t started_us, uint32_t baseline, uint32_t seconds,
                               bool acknowledged, bool unchanged) {
    if (!receipt) return;
    memset(receipt, 0, sizeof(*receipt));
    if (r) memcpy(receipt->owner, r->owner, sizeof(receipt->owner));
    if (!r || !acknowledged || !unchanged || started_us < 0 || !seconds || seconds > FOLIO_WR_TIME_CHUNK ||
        baseline > UINT32_MAX - seconds || !has_owner(r->owner) || !r->generation || r->inflight ||
        r->uncertain < seconds || r->uncertain == UINT64_MAX || r->confirmed > UINT64_MAX - seconds) return;
    receipt->started_us = started_us;
    receipt->confirmed = r->confirmed;
    receipt->uncertain = r->uncertain;
    receipt->generation = r->generation;
    receipt->baseline = baseline;
    receipt->seconds = seconds;
    receipt->eligible = true;
}

bool folio_weread_duration_can_check(const folio_wr_time_receipt_t* receipt, int64_t now_us) {
    return receipt && receipt->eligible && now_us >= receipt->started_us &&
           now_us - receipt->started_us <= INT64_C(120000000);
}

uint32_t folio_weread_duration_reconcile(const char* path, const char* book_id, folio_weread_duration_t* r,
                                        folio_wr_time_receipt_t* receipt, int64_t now_us,
                                        bool same_context, uint32_t total) {
    if (!receipt || !receipt->eligible) return 0;
    char actual[64];
    // New offline activity or a change to the recording switch may have advanced
    // the generation. Neither may change already confirmed or quarantined seconds.
    if (!folio_weread_duration_can_check(receipt, now_us) || !same_context || !r || !book_id ||
        !folio_wr_path_id(path, actual, sizeof(actual)) || strcmp(actual, book_id) ||
        memcmp(r->owner, receipt->owner, sizeof(r->owner)) || r->generation < receipt->generation ||
        r->inflight || r->confirmed != receipt->confirmed || r->uncertain != receipt->uncertain ||
        (total != receipt->baseline && total != receipt->baseline + receipt->seconds)) {
        // A later matching delta cannot repair an intervening conflict.
        receipt->eligible = false;
        return 0;
    }
    if (total == receipt->baseline) return 0;
    folio_weread_duration_t next = *r;
    next.uncertain -= receipt->seconds;
    next.confirmed += receipt->seconds;
    if (!folio_weread_duration_save(path, &next)) return 0;
    receipt->eligible = false;
    *r = next;
    return receipt->seconds;
}
