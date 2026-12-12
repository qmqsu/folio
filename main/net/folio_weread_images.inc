// Chapter image resources use their own connection. Only the exact WeRead
// resource endpoint receives account cookies. Redirects always start a new GET.
struct Illustration { std::string url,key; bool saved; };
static bool remember_image(void* context,const char* url,const char* key) {
    auto& images=*static_cast<std::vector<Illustration>*>(context);
    for(const auto& image:images)if(image.key==key)return true;
    if(images.size()>=512)return false;
    char path[256];
    try { images.push_back({url,key,folio_weread_image_file(book_path,key,path,sizeof(path))}); }
    catch(const std::bad_alloc&){return false;}
    return true;
}
static bool media_path(const char* name,char (&path)[256]) {
    return folio_wr_aux(book_path,name,path,sizeof(path)) && folio_storage_validate_parent(path,nullptr,0);
}
static std::string media_url(std::string value, const std::string& base = {}) {
    const size_t fragment = value.find('#');
    if (fragment != std::string::npos) value.erase(fragment);
    if (value.empty() || value.find_first_of("\r\n\\\t") != std::string::npos) return {};
    if (value.rfind("//", 0) == 0) value = "https:" + value;
    else if (value.rfind("http://", 0) == 0) value.replace(0, 7, "https://");
    else if (value.rfind("https://", 0) != 0) {
        if (value.find(':') < value.find_first_of("/?")) return {};
        if (!base.empty()) {
            // A redirect is relative to the last request, never to the book.
            std::string path = base.substr(0, base.find('?'));
            size_t root = path.find('/', 8);
            if (root == std::string::npos) { root = path.size(); path += '/'; }
            if (value.front() == '/') path.resize(root);
            else if (value.front() != '?') {
                path.resize(path.find_last_of('/') + 1);
                while (value.rfind("../", 0) == 0) {
                    value.erase(0, 3);
                    if (path.size() > root + 1) path.resize(path.find_last_of('/', path.size() - 2) + 1);
                }
                if (value.rfind("./", 0) == 0) value.erase(0, 2);
            }
            value = path + value;
        } else {
            while (value.rfind("../", 0) == 0 || value.rfind("./", 0) == 0)
                value.erase(0, value.find('/') + 1);
            if (!value.empty() && value.front() == '/') value.erase(0, 1);
            if (value.rfind("wrepub/", 0) == 0 || value.rfind("wrco/", 0) == 0)
                value = "https://res.weread.qq.com/" + value;
            else value = "https://res.weread.qq.com/wrepub/web/" + active_book.id + "/" + value;
        }
    }
    if (!cover_host(value)) return {};
    // Preserve existing escapes and signed query parameters.
    static const char hex[] = "0123456789ABCDEF";
    std::string encoded;
    for (unsigned char c : value) {
        if (c < 32 || c == 127) return {};
        if (c == ' ' || c >= 128) {
            encoded += '%'; encoded += hex[c >> 4]; encoded += hex[c & 15];
        } else encoded += (char)c;
        if (encoded.size() >= 2048) return {};
    }
    return encoded;
}
struct ImageHeaders { char location[2048]; uint32_t retry_after; };
static esp_err_t image_header(esp_http_client_event_t* ev) {
    if(ev->event_id!=HTTP_EVENT_ON_HEADER || !ev->header_key || !ev->header_value)return ESP_OK;
    auto* headers=static_cast<ImageHeaders*>(ev->user_data);
    if(!strcasecmp(ev->header_key,"Retry-After")){
        headers->retry_after=std::max(headers->retry_after,RetryAfterUtc(ev->header_value,std::time(nullptr)));
    }else if(!strcasecmp(ev->header_key,"Location")){
        auto* location=headers->location;
        size_t n=strnlen(ev->header_value,2048);
        if(n<2048)memcpy(location,ev->header_value,n+1);
    }
    return ESP_OK;
}
static bool fetch_media(std::string url,const Chapter& chapter,const char* target,size_t limit,size_t* bytes=nullptr) {
    if(!limit)return false;
    std::string referer="https://weread.qq.com/web/reader/"+crypto::EncodeId(active_book.id)+"k"+crypto::EncodeId(chapter.uid);
    auto response=std::make_unique<ImageHeaders>();
    int64_t deadline=esp_timer_get_time()+INT64_C(45000000);
    for(unsigned hop=0;hop<4 && !cancelled(nullptr) && esp_timer_get_time()<deadline;++hop){
        if(!cover_host(url) || url.find_first_of("\r\n\\ \t")!=std::string::npos)return false;
        esp_http_client_config_t cfg{};cfg.url=url.c_str();cfg.timeout_ms=5000;cfg.crt_bundle_attach=esp_crt_bundle_attach;
        cfg.disable_auto_redirect=true;cfg.event_handler=image_header;cfg.user_data=response.get();
        cfg.buffer_size=2048;cfg.buffer_size_tx=url.size()>1024?4096:3072;response->location[0]=0;response->retry_after=0;
        HttpRequest headers;
        if(hop==0 && (url.rfind("https://res.weread.qq.com/wrco/",0)==0 || url.rfind("https://res.weread.qq.com/wrepub/",0)==0)){
            Session saved;if(!client.ExportSession(&saved))return false;
            headers.cookie="wr_vid=";headers.cookie+=saved.vid;
            if(saved.skey[0]){headers.cookie+="; wr_skey=";headers.cookie+=saved.skey;}
            if(saved.gid[0]){headers.cookie+="; wr_gid=";headers.cookie+=saved.gid;}
        }
        auto http=esp_http_client_init(&cfg);if(!http)return false;
        bool okay=esp_http_client_set_header(http,"Referer",referer.c_str())==ESP_OK &&
            esp_http_client_set_header(http,"Accept","image/png,image/jpeg,*/*;q=0.8")==ESP_OK &&
            esp_http_client_set_header(http,"Accept-Encoding","identity")==ESP_OK &&
            esp_http_client_set_header(http,"Origin","https://weread.qq.com")==ESP_OK &&
            (headers.cookie.empty() || esp_http_client_set_header(http,"Cookie",headers.cookie.c_str())==ESP_OK) &&
            esp_http_client_open(http,0)==ESP_OK;
        int64_t length=-1;
        while(okay && !cancelled(nullptr) && esp_timer_get_time()<deadline){
            length=esp_http_client_fetch_headers(http);if(length!=-ESP_ERR_HTTP_EAGAIN)break;
        }
        int code=esp_http_client_get_status_code(http);
        if (okay && (code==429 || (!headers.cookie.empty() && (code==401 || code==403)))) {
            esp_http_client_close(http);esp_http_client_cleanup(http);
            Error error;error.http_status=code;error.retry_after_utc=response->retry_after;fail(error,false);return false;
        }
        if(okay && code>=300 && code<400 && response->location[0]){
            esp_http_client_close(http);esp_http_client_cleanup(http);
            url=media_url(response->location,url);continue;
        }
        okay=okay && code==200 && length>=0 && (uint64_t)length<=limit;
        FILE* file=okay?fopen(target,"wb"):nullptr;okay=file!=nullptr;
        unsigned char buffer[2048];size_t total=0;
        bool complete=false;
        while(okay && !cancelled(nullptr) && esp_timer_get_time()<deadline){
            int n=esp_http_client_read(http,(char*)buffer,sizeof(buffer));
            if(n==-ESP_ERR_HTTP_EAGAIN)continue;
            if(n<=0){complete=n==0 && esp_http_client_is_complete_data_received(http);break;}
            if((size_t)n>limit-total || fwrite(buffer,1,(size_t)n,file)!=(size_t)n){okay=false;break;}
            total+=(size_t)n;
        }
        esp_http_client_close(http);esp_http_client_cleanup(http);
        okay=okay && complete && total>8 && (length==0 || (uint64_t)length==total);
#ifdef ESP_PLATFORM
        if(!okay)ESP_LOGW("folio_wr_img","fetch failed code=%d len=%lld total=%u complete=%d",
            code,(long long)length,(unsigned)total,(int)complete);
#endif
        if(file){if(okay && (fflush(file) || fsync(fileno(file))))okay=false;if(fclose(file))okay=false;}
        if(!okay)unlink(target);
        else if(bytes)*bytes=total;
        return okay;
    }
    return false;
}
static bool install_illustration(const char* tmp,Illustration& image) {
    unsigned char sig[8];File file=open_file(tmp,"rb");
    if(!file || fread(sig,1,sizeof(sig),file.get())!=sizeof(sig))return false;
    file.reset();
    const char* ext=!memcmp(sig,"\x89PNG\r\n\x1a\n",8)?"png":sig[0]==0xff && sig[1]==0xd8?"jpg":nullptr;
#ifdef ESP_PLATFORM
    if(!ext)ESP_LOGW("folio_wr_img","unsupported image signature %02x%02x%02x%02x key=%s",
        sig[0],sig[1],sig[2],sig[3],image.key.c_str());
#endif
    if(!ext)return false;
    char name[32],path[256];snprintf(name,sizeof(name),"img-%s.%s",image.key.c_str(),ext);
    image.saved=media_path(name,path) && rename(tmp,path)==0;
    return image.saved;
}
static bool tar_octal(const unsigned char* field,size_t size,uint32_t* result) {
    size_t i=0;uint32_t n=0;while(i<size && field[i]==' ')++i;
    if(i==size || field[i]<'0' || field[i]>'7')return false;
    while(i<size && field[i]>='0' && field[i]<='7'){
        if(n>UINT32_MAX/8)return false;
        n=n*8+field[i++]-'0';
    }
    while(i<size && (field[i]==0 || field[i]==' '))++i;
    *result=n;return i==size;
}
static std::string archive_path(const std::string& url) {
    // Used for comparison only. Remote names never become filesystem paths.
    std::string path;
    size_t end = url.find_first_of("?#");
    if (end == std::string::npos) end = url.size();
    auto digit = [](char c) {
        return c >= '0' && c <= '9' ? c - '0' :
               c >= 'a' && c <= 'f' ? c - 'a' + 10 :
               c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    };
    for (size_t i = 0; i < end; ++i) {
        if (url[i] == '%' && i + 2 < end) {
            int a = digit(url[i + 1]), b = digit(url[i + 2]);
            if (a >= 0 && b >= 0) { path += (char)(a * 16 + b); i += 2; continue; }
        }
        path += url[i];
    }
    return path;
}
static size_t suffix_match(const std::string& a, const std::string& b) {
    size_t matched = 0;
    for (size_t i = 1; i <= a.size() && i <= b.size(); ++i) {
        if (a[a.size() - i] != b[b.size() - i]) break;
        if ((i == a.size() || a[a.size() - i - 1] == '/') &&
            (i == b.size() || b[b.size() - i - 1] == '/')) matched = i;
    }
    return matched;
}
static void unpack_illustrations(const char* archive,const char* tmp,std::vector<Illustration>& images,size_t& room) {
    File tar=open_file(archive,"rb");if(!tar)return;
    struct stat st;if(fstat(fileno(tar.get()),&st) || st.st_size<=0 || (uint64_t)st.st_size>=room)return;
    struct Match { std::string path; size_t score=0; long offset=0; uint32_t size=0; };
    std::vector<Match> matches(images.size());
    for (size_t i=0; i<images.size(); ++i) matches[i].path = archive_path(images[i].url);
    long offset=0;unsigned char header[512],buf[2048];
    while(!cancelled(nullptr) && fread(header,1,512,tar.get())==512 && header[0]){
        uint32_t length,check,sum=0;
        if(!tar_octal(header+124,12,&length) || !tar_octal(header+148,8,&check))return;
        for(unsigned i=0;i<512;++i)sum+=i>=148 && i<156?32:header[i];
        uint64_t end=(uint64_t)offset+512+(((uint64_t)length+511)/512)*512;
        if(check!=sum || end>(uint64_t)st.st_size)return;
        if((header[156]==0 || header[156]=='0') && length>8 && length<=2*1024*1024){
            std::string name((const char*)header,strnlen((const char*)header,100));
            if (!memcmp(header + 257, "ustar", 5) && header[345])
                name = std::string((const char*)header+345,strnlen((const char*)header+345,155)) + "/" + name;
            // Repeated basenames must not bind every URL to the first copy.
            // Ambiguous entries are left to the direct download path.
            size_t best = 0;
            Match* winner = nullptr;
            for (auto& match : matches) {
                size_t score = suffix_match(match.path, name);
                if (score > best) { winner = &match; best = score; }
                else if (score == best) winner = nullptr;
            }
            if (winner && best > winner->score) {
                winner->score = best;
                winner->offset = offset + 512;
                winner->size = length;
            } else if (winner && best == winner->score) winner->size = 0;
        }
        offset=(long)end;
        if(fseek(tar.get(),offset,SEEK_SET))return;
    }
    for (size_t i=0; i<matches.size() && !cancelled(nullptr); ++i) {
        const auto& entry = matches[i];
        if (images[i].saved || !entry.size || entry.size+(uint64_t)st.st_size>room) continue;
        if (fseek(tar.get(),entry.offset,SEEK_SET)) return;
        FILE* f=fopen(tmp,"wb");if(!f)return;
        uint32_t left=entry.size;
        while(left && !cancelled(nullptr)){
            size_t n=std::min<size_t>(left,sizeof(buf));
            if(fread(buf,1,n,tar.get())!=n || fwrite(buf,1,n,f)!=n)break;
            left-=(uint32_t)n;
        }
        bool okay=!left && !fflush(f) && !fsync(fileno(f));if(fclose(f))okay=false;
        if(okay && install_illustration(tmp,images[i]))room-=entry.size;
        else unlink(tmp);
    }
}
static bool download_images(folio_weread_cache_writer_t* writer,size_t index) {
    std::vector<Illustration> images;
    if(!folio_weread_cache_images(writer,index,remember_image,&images))return false;
    if(std::all_of(images.begin(),images.end(),[](const Illustration& i){return i.saved;})){
        return folio_weread_cache_mark_images(writer,index);
    }
    StorageLock lock;if(!lock.held)return false;
    char tmp[256],tar[256];if(!media_path("image.part",tmp) || !media_path("images.tar.part",tar))return false;
    unlink(tmp);unlink(tar);
    const Chapter& chapter=chapters[index];
    /* One directory scan per chapter instead of one per image. */
    const size_t initial_room=folio_weread_cache_media_room(writer);
    size_t room=initial_room;
    if(!chapter.resource_tar.empty() &&
       fetch_media(chapter.resource_tar,chapter,tar,std::min<size_t>(room,16u*1024*1024))){
        // If the match table cannot fit, still try the individual resources.
        try { unpack_illustrations(tar,tmp,images,room); }
        catch (const std::bad_alloc&) {}
        unlink(tar);
    }
    bool okay=true;
    for(auto& image:images){
        if(image.saved)continue;
        if(access_pause!=AccessPause::None || cancelled(nullptr)){okay=false;break;}
        size_t size=0;
        if(!fetch_media(media_url(image.url),chapter,tmp,std::min<size_t>(room,2u*1024*1024),&size) ||
           !install_illustration(tmp,image)){unlink(tmp);okay=false;continue;}
        room-=size;
    }
    folio_weread_cache_media_added(writer,initial_room-room);
    if(okay)okay=folio_weread_cache_mark_images(writer,index);
    return okay;
}
