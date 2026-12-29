#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <sys/stat.h>
#include "../../main/book/folio_cover.c"

static int fail_allocations;
static size_t largest_block = SIZE_MAX;
static unsigned rejected_blocks;
static unsigned epub_calls, clipped;
static const char* fixture_root;
static uint8_t framebuffer[684*1216];
void* heap_caps_malloc(size_t size, unsigned caps) {
    (void)caps;
    if (fail_allocations) return NULL;
    if (size > largest_block) { ++rejected_blocks; return NULL; }
    return malloc(size);
}
int epd_rotated_display_width(void) { return 684; }
int epd_rotated_display_height(void) { return 1216; }
void epd_draw_pixel(int x, int y, uint8_t color, uint8_t* buffer) {
    if (x<0 || y<0 || x>=684 || y>=1216) { ++clipped; return; }
    assert(color % 17 == 0); buffer[(size_t)y*684+x]=color;
}
static uint8_t* read_fixture(const char* name, size_t* size) {
    char path[1024]; snprintf(path,sizeof(path),"%s/%s",fixture_root,name);
    return cover_read(path,size);
}
bool folio_epub_cover(const char* path, uint8_t** data, size_t* size, char* error, size_t capacity) {
    ++epub_calls; *data=NULL; *size=0; if (capacity) *error=0;
    if (strstr(path,"embedded") || strstr(path,"duplicate")) *data=read_fixture("rgba.png",size);
    return *data != NULL;
}
static void path_for(const char* name,char path[1024]) { snprintf(path,1024,"%s/%s",fixture_root,name); }
static void touch_book(const char* name) {
    char path[1024]; path_for(name,path); FILE* file=fopen(path,"ab"); assert(file); assert(fputc('x',file)!=EOF); assert(fclose(file)==0);
}
static void test_decode(const char* name, bool expected, unsigned wanted_w,unsigned wanted_h) {
    size_t length; uint8_t* bytes=read_fixture(name,&length); assert(bytes);
    unsigned w=0,h=0; uint8_t* result=cover_decode(bytes,length,&w,&h);
    assert((result != NULL)==expected);
    if (result) { assert(w==wanted_w && h==wanted_h); free(result); }
    free(bytes); assert(s_work_live==0);
    printf("cover decode: %s %s\n",name,expected?"accepted":"rejected");
}
static void copy_fixture(const char* from,const char* to) {
    size_t size; uint8_t* data=read_fixture(from,&size); assert(data);
    char path[1024];path_for(to,path);FILE*f=fopen(path,"wb");assert(f);assert(fwrite(data,1,size,f)==size);assert(fclose(f)==0);free(data);
}
static void test_cache_and_layout(void) {
    EpdRect rect={50,60,192,288}; char path[1024];
    path_for("embedded.epub",path);touch_book("embedded.epub");
    unsigned before=epub_calls;
    assert(folio_cover_draw(path,framebuffer,rect)); assert(folio_cover_draw(path,framebuffer,rect)); assert(epub_calls==before+1);
    assert(folio_cover_draw_cached(path,framebuffer,rect)==FOLIO_COVER_DRAWN && epub_calls==before+1);
    folio_cover_begin_shelf();
    assert(folio_cover_draw_cached(path,framebuffer,rect)==FOLIO_COVER_UNCHECKED);
    touch_book("embedded.epub"); assert(folio_cover_draw(path,framebuffer,rect)); assert(epub_calls==before+2);
    path_for("duplicate.epub",path);touch_book("duplicate.epub");assert(folio_cover_draw(path,framebuffer,rect));
    unsigned images=0;for(unsigned i=0;i<COVER_IMAGES;++i)images+=s_images[i].pixels!=NULL;assert(images==1);
    path_for("absent.epub",path);touch_book("absent.epub");before=epub_calls;
    assert(!folio_cover_draw(path,framebuffer,rect));assert(!folio_cover_draw(path,framebuffer,rect));assert(epub_calls==before+1);
    assert(folio_cover_draw_cached(path,framebuffer,rect)==FOLIO_COVER_ABSENT && epub_calls==before+1);
    folio_cover_begin_shelf();
    assert(folio_cover_draw_cached(path,framebuffer,rect)==FOLIO_COVER_UNCHECKED);
    assert(!folio_cover_prepare(path) && epub_calls==before+2);
    assert(!folio_cover_prepare(path) && epub_calls==before+2);
    copy_fixture("wide.png","absent.png");assert(folio_cover_draw(path,framebuffer,rect));assert(epub_calls==before+3);
    path_for("retry.epub",path);touch_book("retry.epub");copy_fixture("wide.png","retry.png");
    fail_allocations=1;assert(!folio_cover_prepare(path));fail_allocations=0;
    assert(folio_cover_draw_cached(path,framebuffer,rect)==FOLIO_COVER_ABSENT);
    folio_cover_begin_shelf();
    assert(folio_cover_draw(path,framebuffer,rect));
    path_for("wide.txt",path);touch_book("wide.txt");
    memset(framebuffer,33,sizeof(framebuffer));assert(folio_cover_draw(path,framebuffer,rect));
    assert(framebuffer[60*684+50]==255); assert(framebuffer[204*684+146]==0);
    assert(framebuffer[59*684+50]==33 && framebuffer[348*684+50]==33);
    assert(folio_cover_draw(path,framebuffer,(EpdRect){1,1,1,1}));
    assert(folio_cover_draw(path,framebuffer,(EpdRect){1,1,500,20}));
    assert(folio_cover_draw(path,framebuffer,(EpdRect){1,1,20,500}));
    assert(!folio_cover_draw(path,framebuffer,(EpdRect){-1,0,20,20}));
    assert(!folio_cover_draw(path,framebuffer,(EpdRect){683,0,2,20}));
    path_for("jpeg.txt",path);touch_book("jpeg.txt");copy_fixture("large.jpg","jpeg.jpeg");assert(folio_cover_draw(path,framebuffer,rect));
    // A different book must not receive the prior book's cover or negative cache.
    path_for("unrelated.txt",path);touch_book("unrelated.txt");assert(!folio_cover_draw(path,framebuffer,rect));
    folio_cover_clear_cache();assert(!clipped && s_work_live==0);
}
static void test_scale_coordinates(void) {
    uint8_t pixels[9*13];
    for(size_t i=0;i<sizeof(pixels);++i)pixels[i]=(uint8_t)((i%16)*17);
    cover_image_t image={.pixels=pixels,.width=9,.height=13};
    const EpdRect rects[]={{19,21,48,72},{3,17,51,12},{7,5,12,51},{3,6,1,1},{0,0,160,240}};
    for(unsigned k=0;k<sizeof(rects)/sizeof(rects[0]);++k)for(unsigned fill=0;fill<2;++fill) {
        EpdRect r=rects[k];
        int w=r.width,h=image.height*w/image.width;
        if(fill?h<r.height:h>r.height){h=r.height;w=image.width*h/image.height;}
        if(!w)w=1;if(!h)h=1;
        int left=r.x+(r.width-w)/2,top=r.y+(r.height-h)/2;
        cover_paint(&image,framebuffer,r,fill);
        for(int y=r.y;y<r.y+r.height;++y)for(int x=r.x;x<r.x+r.width;++x) {
            uint8_t expected=255;
            if(x>=left && x<left+w && y>=top && y<top+h)
                expected=pixels[((y-top)*image.height/h)*image.width+(x-left)*image.width/w];
            assert(framebuffer[y*684+x]==expected);
        }
    }
}
static void test_wallpaper(void) {
    char path[1024];path_for("wallpaper.png",path);
    assert(folio_cover_draw_image(path,framebuffer,(EpdRect){0,0,684,1216}));
    // One-pixel vertical stripes prove that wallpaper bypasses cover thumbnails.
    for(unsigned y=0;y<1216;++y)for(unsigned x=0;x<684;++x)assert(framebuffer[y*684+x]==(x%2?255:0));
    path_for("truncated.png",path);memset(framebuffer,33,sizeof(framebuffer));
    assert(!folio_cover_draw_image(path,framebuffer,(EpdRect){0,0,684,1216}));
    for(size_t i=0;i<sizeof(framebuffer);++i)assert(framebuffer[i]==33);
    path_for("large.jpg",path);assert(folio_cover_draw_image(path,framebuffer,(EpdRect){0,0,684,1216}));
    assert(!folio_cover_draw_image(path,framebuffer,(EpdRect){0,0,685,1216}));
    fail_allocations=1;assert(!folio_cover_draw_image(path,framebuffer,(EpdRect){0,0,684,1216}));fail_allocations=0;
    assert(!s_work_live && !clipped);
}
static void test_packed_png(void) {
    for (unsigned depth = 1; depth <= 4; depth *= 2) {
        for (unsigned indexed = 0; indexed <= 1; ++indexed) {
            char name[32];
            snprintf(name, sizeof(name), "%s-%u.png", indexed ? "indexed" : "gray", depth);
            size_t size; unsigned w, h;
            uint8_t* source = read_fixture(name, &size); assert(source);
            uint8_t* pixels = cover_decode(source, size, &w, &h);
            assert(pixels && w == 11 && h == 3 && !s_png_remaining && s_png_finished);
            unsigned mask = (1u << depth) - 1;
            for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) {
                unsigned gray = ((x + y) & mask) * 255u / mask;
                // A fully transparent black and a half-transparent red on white.
                if (indexed) gray = (x + y) & 1 ? 166 : 255;
                assert(pixels[y * w + x] == gray);
            }
            assert(folio_cover_draw_bytes_fit(source, size, framebuffer, (EpdRect){2, 2, 11, 3}));
            free(pixels); free(source); assert(!s_work_live);
        }
    }
    size_t size; unsigned w, h;
    uint8_t* source = read_fixture("gray-key.png", &size); assert(source);
    uint8_t* pixels = cover_decode(source, size, &w, &h);
    assert(pixels && pixels[0] == 255 && pixels[1] == 85 && pixels[2] == 170 && pixels[3] == 255);
    free(pixels); free(source);
    const char* invalid[] = {"packed-long.png", "packed-short.png", "packed-index.png", "packed-alpha.png",
                             "packed-bad-key.png", "packed-rgb.png", "packed-interlaced.png"};
    for (size_t i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) test_decode(invalid[i], false, 0, 0);
}
static void test_large_illustrations(void) {
    const EpdRect area = {42, 58, 576, 400};
    const char* names[] = {"diagram.png", "panorama.jpg"};
    largest_block = 192 * 1024; // The reduced canvas fits, a source plane does not.
    rejected_blocks = 0;
    for (size_t i = 0; i < 2; ++i) {
        char path[1024];
        path_for(names[i], path);
        size_t size;
        uint8_t* source = read_fixture(names[i], &size);
        assert(source);
        unsigned w, h;
        uint8_t* thumb = cover_decode(source, size, &w, &h);
        assert(thumb && w == COVER_W && h > 0 && h <= COVER_H);
        free(thumb);
        assert(folio_cover_validate_file(path));
        assert(!folio_cover_draw_bytes(source, size, framebuffer, area));
        memset(framebuffer, 33, sizeof(framebuffer));
        assert(folio_cover_draw_bytes_fit(source, size, framebuffer, area));
        assert(framebuffer[58*684+42] == 255 && framebuffer[258*684+41] == 33);
        if (i == 0) {
            assert(framebuffer[258*684+50] == 17 && framebuffer[258*684+600] == 238);
        } else {
            uint8_t gray = framebuffer[258*684+50];
            assert(gray == 119 || gray == 136);
        }
        assert(folio_cover_draw_image_fit(path, framebuffer, area));
        assert(!folio_cover_draw_bytes_fit(source, size-1, framebuffer, area));
        assert(!s_work_live && !clipped && !rejected_blocks);
        printf("illustration: %s passed file and byte rendering\n", names[i]);
        free(source);
    }
    largest_block = SIZE_MAX;
    const char* invalid[] = {"too-wide.png", "too-wide.jpg", "too-large.png"};
    for (size_t i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
        char path[1024];
        path_for(invalid[i], path);
        unsigned w, h;
        assert(!folio_cover_image_info(path, &w, &h, NULL));
        assert(!folio_cover_draw_image_fit(path, framebuffer, area));
    }
}
static void test_fragmented_illustration(void) {
    size_t size;
    uint8_t* source = read_fixture("large.jpg", &size); assert(source);
    const EpdRect page = {0, 0, 684, 1216};
    largest_block = 800000; // Fits a display-sized image, not the full 800x1200 planes.
    rejected_blocks = 0;
    memset(framebuffer, 33, sizeof(framebuffer));
    assert(folio_cover_draw_bytes_fit(source, size, framebuffer, page));
    assert(rejected_blocks && !s_work_live && !clipped);
    assert(framebuffer[0] == 255 && framebuffer[1215*684] == 255);
    assert(framebuffer[608*684+342] != 255 && framebuffer[608*684+342] != 33);
    // Thumbnails can recover without full-size planes. Wallpaper policy is unchanged.
    unsigned tw, th;
    uint8_t* thumb = cover_decode(source, size, &tw, &th);
    assert(thumb && tw == COVER_W && th == COVER_H);
    free(thumb);
    assert(!folio_cover_draw_bytes(source, size, framebuffer, page));
    assert(!folio_cover_draw_bytes_fit(source, size/2, framebuffer, page));
    char path[1024]; path_for("large.jpg", path);
    assert(folio_cover_draw_image_fit(path, framebuffer, page));
    unsigned w, h;
    assert(!folio_cover_decode_legacy_jpeg_file(path, 684, 1216, &w, &h, NULL, NULL, NULL));
    path_for("missing-restart.jpg", path);
    assert(!folio_cover_draw_image_fit(path, framebuffer, page));
    largest_block = SIZE_MAX; free(source); assert(!s_work_live);
}
static void test_image_info(void) {
    const struct { const char* name; unsigned w, h; bool clear; } cases[] = {
        {"large.jpg", 800, 1200, false}, {"wide.png", 400, 100, false},
        {"diagram.png", 1920, 1080, false}, {"panorama.jpg", 4608, 512, false},
        {"rgba.png", 600, 900, false}, {"transparent.png", 100, 50, true},
        {"clear.png", 720, 436, true}, {"last-dot.png", 720, 436, false},
        {"clear-indexed.png", 11, 3, true}, {"indexed-1.png", 11, 3, false},
        {"clear-large.png", 720, 436, false}
    };
    char path[1024];
    unsigned w, h;
    bool clear;
    for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
        path_for(cases[i].name, path);
        clear = !cases[i].clear;
        assert(folio_cover_image_info(path, &w, &h, &clear));
        assert(w == cases[i].w && h == cases[i].h && clear == cases[i].clear && !s_work_live);
    }
    const char* invalid[] = {"missing.png", "bad.jpg", "clear-bad-crc.png", "clear-short.png", "truncated.png"};
    for (size_t i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
        path_for(invalid[i], path);
        clear = true;
        (void)folio_cover_image_info(path, &w, &h, &clear);
        assert(!clear && !s_work_live);
    }
    path_for("clear.png", path);
    clear = true;
    largest_block = 16384; // Insufficient for PNGLE's inflate window.
    assert(folio_cover_image_info(path, &w, &h, &clear) && !clear && !s_work_live);
    largest_block = SIZE_MAX;
    assert(folio_cover_image_info(path, &w, &h, &clear) && clear && !s_work_live);
}
int main(int argc,char**argv) {
    assert(argc==2);fixture_root=argv[1];
    test_decode("rgba.png",true,192,288);
    test_decode("rgba-large.png",true,192,288);
    test_decode("large.jpg",true,192,288);
    test_decode("palette.png",true,100,100);
    test_decode("transparent.png",true,100,50);
    test_decode("wide.png",true,192,48);
    test_decode("bad-crc.png",false,0,0);
    test_decode("truncated.png",false,0,0);
    test_decode("huge.png",false,0,0);
    test_decode("too-many-pixels.png",false,0,0);
    test_decode("excess-inflate.png",false,0,0);
    test_decode("short-inflate.png",false,0,0);
    test_decode("missing-adler.png",false,0,0);
    test_decode("interlaced.png",false,0,0);
    test_decode("depth16.png",false,0,0);
    test_decode("truncated.jpg",false,0,0);
    test_decode("bad.jpg",false,0,0);
    test_decode("no-scan.jpg",false,0,0);
    test_decode("missing-restart.jpg",false,0,0);
    test_decode("bad-post-sof.jpg",false,0,0);
    size_t size;uint8_t* bytes=read_fixture("transparent.png",&size);assert(bytes);unsigned w,h;
    uint8_t* pixels=cover_decode(bytes,size,&w,&h);assert(pixels);
    for(size_t i=0;i<(size_t)w*h;i++)assert(pixels[i]==255);free(pixels);
    fail_allocations=1;assert(!cover_decode(bytes,size,&w,&h));fail_allocations=0;free(bytes);assert(s_work_live==0);
    assert(!cover_work_alloc(COVER_WORK_MAX+1));
    test_cache_and_layout();
    test_scale_coordinates();
    test_wallpaper();
    test_packed_png();
    test_large_illustrations();
    test_fragmented_illustration();
    test_image_info();
    // Deterministic corruption of the original PNG and JPEG under ASan/UBSan.
    const char* names[]={"rgba.png","large.jpg"};uint32_t random=0x12345678;
    for(unsigned kind=0;kind<2;++kind) {
        bytes=read_fixture(names[kind],&size);assert(bytes);
        uint8_t* mutated=malloc(size);assert(mutated);
        for(unsigned i=0;i<100;++i){memcpy(mutated,bytes,size);random=random*1664525+1013904223;size_t pos=random%size;mutated[pos]^=1u<<(random%8);pixels=cover_decode(mutated,size,&w,&h);free(pixels);assert(s_work_live==0);}
        free(mutated);free(bytes);
    }
    printf("cover: PNG/JPEG/alpha/limits/corruption/cache/dedup/contain passed; peak decoder heap %zu bytes\n",s_work_peak);
    return 0;
}
