#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
static unsigned cancel_after, cancel_calls, allocation_calls, fail_at;
static size_t allocated, peak_allocated;
static uint64_t fake_time, fake_step;
static bool timeout_in_legacy, change_source, cancel_overlay_rows;
static char change_path[1400];
static uint64_t test_now(void);
static int test_fstat(int fd, struct stat* value);
static int test_stat(const char* path, struct stat* value);
static void* overlay_output_block;
static size_t overlay_peak;
static void test_free(void* ptr) {
    if (ptr == overlay_output_block) overlay_output_block = NULL;
    free(ptr);
}
static unsigned named_stat_calls, fd_stat_calls, alter_named_at, alter_fd_at;
enum { ALTER_NONE, ALTER_SIZE, ALTER_MTIME, ALTER_INODE, ALTER_DEVICE, ALTER_MODE, ALTER_MTIME_NS };
static unsigned alteration;
#define fstat(fd, value) test_fstat(fd, value)
#define stat(path, value) test_stat(path, value)
#define FOLIO_WALLPAPER_NOW_MS test_now
#define free(ptr) test_free(ptr)
#include "../../main/book/folio_wallpaper.c"
#undef free
#undef fstat
#undef stat

static void alter_stat(struct stat* value) {
    switch (alteration) {
        case ALTER_SIZE: ++value->st_size; break;
        case ALTER_MTIME: value->st_mtime += 2; break;
        case ALTER_INODE: ++value->st_ino; break;
        case ALTER_DEVICE: ++value->st_dev; break;
        case ALTER_MODE: value->st_mode = S_IFDIR | 0777; break;
        case ALTER_MTIME_NS:
#if defined(__APPLE__) && defined(st_mtime)
            value->st_mtimespec.tv_nsec = (value->st_mtimespec.tv_nsec + 1) % 1000000000L;
#elif defined(__APPLE__)
            value->st_mtimensec = (value->st_mtimensec + 1) % 1000000000L;
#else
            value->st_mtim.tv_nsec = (value->st_mtim.tv_nsec + 1) % 1000000000L;
#endif
            break;
        default: break;
    }
}
static int test_fstat(int fd, struct stat* value) {
    int result = fstat(fd, value);
    if (result) return result;
#ifdef FOLIO_WALLPAPER_TEST_FATFS
    /* Match IDF vfs_fat_fstat(): every field zero except size/mode/blksize. */
    off_t bytes = value->st_size; memset(value, 0, sizeof(*value));
    value->st_size = bytes; value->st_mode = S_IFREG | 0777; value->st_blksize = 4096;
#endif
    if (++fd_stat_calls == alter_fd_at) alter_stat(value);
    return 0;
}
static int test_stat(const char* path, struct stat* value) {
    int result = stat(path, value);
    if (result) return result;
#ifdef FOLIO_WALLPAPER_TEST_FATFS
    /* Match IDF pathname stat(): FAT supplies size/mode and real mtime, not
     * descriptor identity or ctime. Keep a nonzero timestamp in this fixture. */
    off_t bytes = value->st_size; time_t modified = value->st_mtime;
    mode_t type = value->st_mode & S_IFMT; memset(value, 0, sizeof(*value));
    value->st_size = bytes; value->st_mode = type | 0777; value->st_mtime = modified;
#endif
    if (++named_stat_calls == alter_named_at) alter_stat(value);
    return 0;
}

static uint64_t test_now(void) {
    fake_time += timeout_in_legacy && s_wall_context && s_wall_context->legacy && s_wall_context->image.pixels ? 5000 : fake_step;
    return fake_time;
}
typedef union { size_t size; max_align_t align; } test_header_t;
bool folio_io_cancelled(void) {
    if (cancel_overlay_rows && s_wall_context && s_wall_context->overlay && s_wall_context->dh > 16) {
        const wall_context_t* c = s_wall_context;
        const uint8_t* canvas = c->image.pixels + c->image.stride * c->top + c->left + c->dw / 2;
        if (canvas[c->image.stride * 15] && !canvas[c->image.stride * (c->dh - 1)]) return true;
    }
    if (change_source && s_wall_context && s_wall_context->image.pixels) {
        FILE* f=fopen(change_path,"ab");assert(f);assert(fputc('x',f)!=EOF);assert(!fclose(f));change_source=false;
    }
    return cancel_after && ++cancel_calls >= cancel_after;
}
void* heap_caps_malloc(size_t bytes, unsigned caps) {
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) || caps == MALLOC_CAP_8BIT);
    ++allocation_calls;
    if (fail_at && allocation_calls == fail_at) return NULL;
    /* Use malloc directly: ASan/LSan account for all code, including legacy. */
    (void)allocated; (void)peak_allocated;
    void* ptr = malloc(bytes);
    wall_context_t* c = s_wall_context;
    if (c && c->overlay) {
        assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (c->image.width && !c->image.pixels) {
            assert(!overlay_output_block && !c->overlay_bytes);
            assert(bytes == c->image.width * c->image.height + sizeof(wall_allocation_t));
            overlay_output_block = ptr;
        }
        size_t total = c->live + c->overlay_bytes + bytes;
        assert(total <= FOLIO_WALLPAPER_WORK_MAX + 684u * 1216u + sizeof(wall_allocation_t));
        if (overlay_peak < total) overlay_peak = total;
    }
    return ptr;
}
int epd_rotated_display_width(void) { return 684; }
int epd_rotated_display_height(void) { return 1216; }
void epd_draw_pixel(int x, int y, uint8_t color, uint8_t* pixels) {
    assert(x >= 0 && x < 684 && y >= 0 && y < 1216 && color % 17 == 0);
    pixels[(size_t)y * 684 + x] = color;
}
bool folio_epub_cover(const char* p, uint8_t** d, size_t* s, char* e, size_t n) {
    (void)p; (void)e; (void)n; *d = NULL; *s = 0; return false;
}
bool folio_epub_image_source(const char* path, const char* key, folio_image_source_t* src) {
    (void)path; (void)key; (void)src; return false;
}
static char root[1024];
static void path_for(const char* name, char* path, size_t cap) { snprintf(path, cap, "%s/%s", root, name); }
static unsigned get_pixel(const folio_wallpaper_image_t* image, unsigned x, unsigned y) {
    unsigned p = image->pixels[(size_t)y * image->stride + x / 2];
    return x & 1 ? p & 15 : p >> 4;
}
static bool decode(const char* name, unsigned w, unsigned h, folio_wallpaper_image_t* image, char error[256]) {
    char path[1400]; path_for(name, path, sizeof(path));
    bool okay = folio_wallpaper_decode_file(path, w, h, image, error, 256);
    assert(!s_wall_context && !s_wall_last_live);
    assert(s_wall_last_peak <= FOLIO_WALLPAPER_WORK_MAX);
    if (!okay) assert(!image->pixels && !image->width && !image->height && !image->stride);
    return okay;
}
static void check(const char* name, bool expected, const char* kind) {
    folio_wallpaper_image_t image = {0}; char error[256];
    bool okay = decode(name, 620, 1040, &image, error);
    if (okay != expected) fprintf(stderr, "%s expected %d got %d: %s\n", name, expected, okay, error);
    assert(okay == expected);
    if (kind && !okay) { if (!strstr(error, kind)) fprintf(stderr, "%s wrong error: %s\n", name, error); assert(strstr(error, kind)); }
    printf("wallpaper %s: %s peak=%zu legacy=%zu %s\n", name, okay ? "OK" : "rejected", s_wall_last_peak, s_wall_last_legacy_peak, error);
    if (okay) assert(image.width == 620 && image.height == 1040 && image.stride == 310);
    folio_wallpaper_image_free(&image);
}
static void directions(void) {
    for (unsigned orientation = 1; orientation <= 8; ++orientation) {
        char name[64], error[256]; snprintf(name, sizeof(name), "exif-%u.jpg", orientation);
        unsigned w = orientation >= 5 ? 80 : 120, h = orientation >= 5 ? 120 : 80;
        folio_wallpaper_image_t image = {0}; assert(decode(name, w, h, &image, error));
        static const unsigned corners[8][4] = {{0,5,10,15},{5,0,15,10},{15,10,5,0},{10,15,0,5},{0,10,5,15},{10,0,15,5},{15,5,10,0},{5,15,0,10}};
        unsigned xs[] = {10,w-11,10,w-11}, ys[] = {10,10,h-11,h-11};
        for (unsigned i = 0; i < 4; ++i) {
            unsigned actual = get_pixel(&image, xs[i], ys[i]);
            if (actual != corners[orientation-1][i]) fprintf(stderr, "orientation %u corner %u = %u expected %u\n", orientation,i,actual,corners[orientation-1][i]);
            assert(actual == corners[orientation-1][i]);
        }
        folio_wallpaper_image_free(&image);
    }
    for (unsigned orientation = 1; orientation <= 8; orientation++) {
        char name[64], path[1400], error[256];
        snprintf(name, sizeof(name), "exif-%u.jpg", orientation);
        path_for(name, path, sizeof(path));
        folio_wallpaper_image_t image = {0};
        assert(folio_wallpaper_decode_cropped(path, 68, 122, &image, error, sizeof(error)));
        static const unsigned corners[8][4] = {{10,0,15,5},{15,5,10,0},{5,15,0,10},{0,10,5,15},
                                                {0,10,5,15},{10,0,15,5},{15,5,10,0},{5,15,0,10}};
        for (unsigned i = 0; i < 4; i++)
            assert(get_pixel(&image, i & 1 ? 60 : 7, i & 2 ? 114 : 7) == corners[orientation-1][i]);
        folio_wallpaper_image_free(&image);
    }
    folio_wallpaper_image_t big={0}, little={0};char error[256];
    assert(decode("exif-6.jpg",80,120,&big,error));assert(decode("exif-little.jpg",80,120,&little,error));
    assert(big.stride==little.stride && !memcmp(big.pixels,little.pixels,big.stride*big.height));
    folio_wallpaper_image_free(&big);folio_wallpaper_image_free(&little);
}
static void quality_and_commit(void) {
    folio_wallpaper_image_t image = {0}; char error[256];
    assert(decode("stripes.png", 684, 1216, &image, error));
    for (unsigned y = 0; y < 1216; ++y) for (unsigned x = 0; x < 684; ++x) assert(get_pixel(&image,x,y) == (x&1 ? 15 : 0));
    uint8_t* fb = malloc(684*1216); assert(fb); memset(fb,33,684*1216);
    assert(folio_wallpaper_draw_image(&image, fb, (EpdRect){10,20,100,200}));
    assert(fb[0] == 33 && fb[19*684+10] == 33 && fb[220*684+10] == 33);
    memset(fb,33,684*1216);
    assert(!folio_wallpaper_draw_image(&image, fb, (EpdRect){0,0,685,1216}));
    cancel_after = 1; cancel_calls = 0;
    assert(!folio_wallpaper_draw_image(&image, fb, (EpdRect){0,0,684,1216})); cancel_after = 0;
    for (size_t i=0;i<684*1216;++i) assert(fb[i]==33);
    folio_wallpaper_image_free(&image); free(fb);
    assert(decode("stripes.png", 342,608,&image,error));
    for (unsigned y=0;y<608;++y) for (unsigned x=0;x<342;++x) assert(get_pixel(&image,x,y)==7 || get_pixel(&image,x,y)==8);
    folio_wallpaper_image_free(&image);
    assert(decode("odd.png", 17,19,&image,error)); assert(image.stride==9);
    for(unsigned y=0;y<19;++y) { assert((image.pixels[y*image.stride+8]&15)==15); assert(get_pixel(&image,16,y)==15); }
    folio_wallpaper_image_free(&image);
}
static void errors(void) {
    char cover[1400];
    path_for("small.png", cover, sizeof(cover));
    const char* files[]={"small.png","small.jpg","progressive.jpg"};
    for(unsigned file=0;file<3;++file) {
        for(unsigned i=1;i<=12;++i) {
            folio_wallpaper_image_t image={0}; char error[256];
            fail_at=i; allocation_calls=0;
            (void)decode(files[file],620,1040,&image,error);
            folio_wallpaper_image_free(&image);
            // Even a failure in pngle_new or a later allocation must release
            // the wallpaper hooks before a cover uses the same decoder.
            fail_at=0;
            if (file == 0) assert(folio_cover_validate_file(cover));
        }
        for(unsigned i=1;i<=40;++i) {
            folio_wallpaper_image_t image={0}; char error[256];
            cancel_after=i; cancel_calls=0;
            bool okay=decode(files[file],620,1040,&image,error);
            if(!okay)assert(strstr(error,"cancelled"));
            folio_wallpaper_image_free(&image);
            cancel_after=0;
            if (file == 0) assert(folio_cover_validate_file(cover));
        }
    }
    path_for("excess.png", cover, sizeof(cover));
    assert(!folio_cover_validate_file(cover));
    check("small.png",true,NULL);
    puts("wallpaper: shared decoder switches between PNG budgets after allocation, cancellation and data errors");
    fake_step=5000; check("small.png",false,"timeout");fake_step=0;
    timeout_in_legacy=true;check("progressive.jpg",false,"timeout");timeout_in_legacy=false;
    check("small.jpg",true,NULL); /* bridge timeout callback was reset */
    char source[1400];path_for("small.png",source,sizeof(source));path_for("changing.png",change_path,sizeof(change_path));
    FILE* from=fopen(source,"rb");FILE* to=fopen(change_path,"wb");assert(from&&to);
    int b;while((b=fgetc(from))!=EOF)assert(fputc(b,to)!=EOF);assert(!fclose(from));assert(!fclose(to));
    change_source=true;check("changing.png",false,"io");assert(!change_source);
}
static void stat_contract_tests(void) {
    char path[1400]; path_for("small.jpg", path, sizeof(path));
    struct stat named, opened; FILE* file = fopen(path, "rb"); assert(file);
    assert(!test_stat(path, &named) && !test_fstat(fileno(file), &opened)); assert(!fclose(file));
#ifdef FOLIO_WALLPAPER_TEST_FATFS
    assert(named.st_mtime != 0 && opened.st_mtime == 0 && !opened.st_ino && !opened.st_dev);
    assert(!wall_same_path_metadata(&named, &opened));
#endif
    /* A successful complete real decode must tolerate FAT's asymmetric APIs. */
    check("small.jpg",true,NULL); check("rgba.png",true,NULL);
    const unsigned named_changes[] = {ALTER_SIZE, ALTER_MTIME, ALTER_MODE,
#if !defined(FOLIO_WALLPAPER_TEST_FATFS)
        ALTER_INODE, ALTER_DEVICE, ALTER_MTIME_NS,
#endif
    };
    for(unsigned i=0;i<sizeof(named_changes)/sizeof(*named_changes);++i) {
        alteration=named_changes[i]; named_stat_calls=fd_stat_calls=0; alter_named_at=2;
        check("small.jpg",false,"io"); alter_named_at=0;
    }
    const unsigned fd_changes[] = {ALTER_SIZE, ALTER_MODE,
#if !defined(FOLIO_WALLPAPER_TEST_FATFS)
        ALTER_MTIME, ALTER_INODE, ALTER_DEVICE, ALTER_MTIME_NS,
#endif
    };
    for(unsigned i=0;i<sizeof(fd_changes)/sizeof(*fd_changes);++i) {
        alteration=fd_changes[i]; named_stat_calls=fd_stat_calls=0; alter_fd_at=2;
        check("small.jpg",false,"io"); alter_fd_at=0;
    }
    /* Reject pathname/open-FIL size mismatch before allocating a canvas. */
    alteration=ALTER_SIZE; named_stat_calls=fd_stat_calls=0; alter_fd_at=1;
    check("small.jpg",false,"io");alter_fd_at=alteration=0;
#ifdef FOLIO_WALLPAPER_TEST_FATFS
    puts("wallpaper FAT API contract: real decoder accepts fstat zero mtime; path mtime/size and descriptor size/mode changes still reject");
#else
    puts("wallpaper POSIX API contract: descriptor/path inode, device, mtime, nanoseconds, size and mode protections retained");
#endif
}
static bool overlay(const char* name, unsigned w, unsigned h, folio_wallpaper_image_t* image, const char* failure) {
    char path[1400], error[256];
    path_for(name, path, sizeof(path));
    assert(!overlay_output_block);
    bool okay = folio_wallpaper_decode_overlay(path, w, h, image, error, sizeof(error));
    assert(!s_wall_context && !s_wall_last_live && s_wall_last_peak <= FOLIO_WALLPAPER_WORK_MAX);
    if (okay) {
        assert(!failure && !error[0] && overlay_output_block && image->pixels);
        assert(image->width == w && image->height == h && image->stride == w);
    } else {
        if (!failure || !strstr(error, failure)) fprintf(stderr, "overlay %s: %s\n", name, error);
        assert(failure && strstr(error, failure));
        assert(!overlay_output_block && !image->pixels && !image->width && !image->height && !image->stride);
    }
    return okay;
}

static void overlay_tests(void) {
    folio_wallpaper_image_t image = {0};
    // Clear white and solid black at 50% coverage should have zero gray, not a white fringe.
    assert(overlay("overlay-edge.png", 1, 1, &image, NULL) && image.pixels[0] == 0x08);
    folio_wallpaper_image_free(&image);
    const char* samples[] = {"overlay-gray.png", "overlay-palette.png"};
    for (unsigned i = 0; i < 2; ++i) {
        assert(overlay(samples[i], 3, 3, &image, NULL));
        const uint8_t expected[] = {0,0,0, 0,0xa8,0xff, 0,0,0};
        assert(!memcmp(image.pixels, expected, sizeof(expected)));
        folio_wallpaper_image_free(&image);
    }
    assert(overlay("overlay-rgb-key.png", 2, 1, &image, NULL));
    assert(image.pixels[0] == 0 && image.pixels[1] == 0x9f);
    folio_wallpaper_image_free(&image);
    assert(overlay("overlay-gray-key.png", 3, 1, &image, NULL));
    assert(!image.pixels[0] && image.pixels[1] == 255 && !image.pixels[2]);
    folio_wallpaper_image_free(&image);
    // Alpha accumulation exceeds 32 bits. The source itself is never buffered.
    assert(overlay("overlay-max-pixels.png", 1, 1, &image, NULL) && image.pixels[0] == 0xac);
    folio_wallpaper_image_free(&image);
    for (unsigned i = 0; i < 2; ++i) {
        unsigned w = i ? 1216 : 684, h = i ? 684 : 1216;
        assert(overlay("overlay-wide.png", w, h, &image, NULL));
        unsigned rows = w / 64, top = (h - rows) / 2;
        for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x)
            assert(image.pixels[y * w + x] == (y >= top && y < top + rows ? 0x58 : 0));
        printf("overlay %ux%u work=%zu canvas=%zu\n", w, h, s_wall_last_peak, image.stride * h);
        folio_wallpaper_image_free(&image);
        assert(!overlay_output_block);
    }
    const struct { const char* file; const char* reason; } invalid[] = {
        {"small.jpg","[format]"}, {"picture.bmp","[format]"}, {"small.png","[opaque]"},
        {"split-idat.png","[opaque]"}, {"overlay-unused.png","[opaque]"}, {"rgba.png","[transparent]"},
        {"overlay-crc.png","[corrupt]"}, {"overlay-truncated.png","[corrupt]"},
        {"overlay-bad-key.png","[corrupt]"}, {"overlay-bad-palette.png","[corrupt]"},
        {"overlay-excess.png","[corrupt]"}, {"interlaced.png","[format]"}, {"animation.png","[format]"},
        {"too-large.png","[size]"}, {"too-wide.png","[dimensions]"}, {"too-many-pixels.png","[pixels]"}
    };
    for (size_t i=0; i<sizeof(invalid)/sizeof(invalid[0]); ++i)
        assert(!overlay(invalid[i].file, 684, 1216, &image, invalid[i].reason));
    assert(!overlay("overlay-edge.png", 685, 1216, &image, "[arguments]"));
    assert(!overlay("overlay-edge.png", 1216, 685, &image, "[arguments]"));
    assert(!overlay("overlay-edge.png", 0, 0, &image, "[arguments]"));
    allocation_calls = 0;
    assert(overlay("overlay-palette.png", 3, 1, &image, NULL));
    unsigned count = allocation_calls;
    folio_wallpaper_image_free(&image);
    for (unsigned i = 1; i <= count; ++i) {
        allocation_calls = 0; fail_at = i;
        assert(!overlay("overlay-palette.png", 3, 1, &image, "[memory]"));
    }
    fail_at = 0;
    cancel_calls = 0; cancel_after = UINT_MAX;
    assert(overlay("overlay-edge.png", 3, 3, &image, NULL));
    count = cancel_calls;
    folio_wallpaper_image_free(&image);
    for (unsigned i = 1; i <= count; ++i) {
        cancel_calls = 0; cancel_after = i;
        assert(!overlay("overlay-edge.png", 3, 3, &image, "[cancelled]"));
    }
    cancel_after = 0;
    cancel_overlay_rows = true;
    assert(!overlay("overlay-gray.png", 1216, 684, &image, "[cancelled]"));
    cancel_overlay_rows = false;
    fake_step = 5000;
    assert(!overlay("overlay-edge.png", 3, 3, &image, "[timeout]"));
    fake_step = 0;
    named_stat_calls = 0; alter_named_at = 2; alteration = ALTER_SIZE;
    assert(!overlay("overlay-edge.png", 3, 3, &image, "[io]"));
    alter_named_at = alteration = 0;
    char error[256];
    assert(decode("overlay-edge.png", 2, 2, &image, error));
    assert(image.stride == 1 && image.pixels[0] == 0xf0 && image.pixels[1] == 0x0f);
    folio_wallpaper_image_free(&image);
    assert(!overlay_output_block);
    printf("overlay: bounded GA44 fit, transparent edges, palette, keys and error cleanup passed; peak=%zu\n", overlay_peak);
}

static void mutation_tests(void) {
    uint32_t random=0x831C0DEu;
    const char* names[]={"small.jpg","small.png","progressive.jpg"};
    for(unsigned kind=0;kind<3;++kind) {
        char path[1400];path_for(names[kind],path,sizeof(path));FILE* file=fopen(path,"rb");assert(file);
        assert(!fseek(file,0,SEEK_END));long n=ftell(file);assert(n>0 && n<65536);rewind(file);
        uint8_t* bytes=malloc((size_t)n);uint8_t* copy=malloc((size_t)n);assert(bytes&&copy);
        assert(fread(bytes,1,(size_t)n,file)==(size_t)n);assert(!fclose(file));
        path_for("mutant.bin",path,sizeof(path));
        for(unsigned iteration=0;iteration<1500;++iteration) {
            memcpy(copy,bytes,(size_t)n);
            for(unsigned j=0;j<1+iteration%4;++j) {random=random*1664525u+1013904223u;size_t pos=random%(size_t)n;random=random*1664525u+1013904223u;copy[pos]^=(uint8_t)(1u<<(random%8));}
            file=fopen(path,"wb");assert(file);assert(fwrite(copy,1,(size_t)n,file)==(size_t)n);assert(!fclose(file));
            folio_wallpaper_image_t image={0};char error[256];
            (void)decode("mutant.bin",64,96,&image,error);folio_wallpaper_image_free(&image);
        }
        free(bytes);free(copy);
    }
    puts("wallpaper: 4500 deterministic malformed-input mutations passed");
}
int main(int argc,char**argv) {
    assert(argc==2); snprintf(root,sizeof(root),"%s",argv[1]);
    overlay_tests();
    const char* good[]={"small.png","small.jpg","large.png","large.jpg","large-gray.jpg","max-bytes.png","max-bytes.jpg","odd.jpg","tiny.jpg","gray.jpg","progressive.jpg","cmyk.jpg","rgba.png","palette.png","restart.jpg","split-idat.png","exif-little.jpg"};
    for(unsigned i=0;i<sizeof(good)/sizeof(*good);++i)check(good[i],true,NULL);
    const char* bad[]={"truncated.png","bad-crc.png","excess.png","short.png","truncated.jpg","missing-eoi.jpg","extra-entropy.jpg","no-scan.jpg","two-sof.jpg","bad-exif.jpg","bad-dht.jpg","bad-restart.jpg","tail.png"};
    for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i)check(bad[i],false,NULL);
    check("too-large.png",false,"size"); check("too-many-pixels.png",false,"pixels");check("too-wide.png",false,"dimensions");
    check("interlaced.png",false,"format");check("depth16.png",false,"format");check("animation.png",false,"format");
    check("large-progressive.jpg",false,"format");check("picture.bmp",false,"format");
    check("max-pixels.png",true,NULL);check("max-width.png",true,NULL);
    const char* extremes[]={"wide-rgba.png","wide.jpg","large-gray.jpg","large-gray.jpg"};
    for(unsigned i=0;i<4;++i) {
        folio_wallpaper_image_t image={0};char error[256];
        unsigned w=i<2?684:i==2?400:64,h=i<2?1216:i==2?600:96;
        assert(decode(extremes[i],w,h,&image,error));
        printf("wallpaper full/scale stress %s %ux%u peak=%zu\n",extremes[i],w,h,s_wall_last_peak);
        folio_wallpaper_image_free(&image);
    }
    directions();quality_and_commit();errors();stat_contract_tests();mutation_tests();
    puts("wallpaper: real large PNG/JPEG, 32MiB boundaries, EXIF1-8, area filtering, failure cleanup, cancellation and timeout passed");
    return 0;
}
