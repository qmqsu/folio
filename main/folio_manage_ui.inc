// Additional native screens reuse the approved Folio type, border and spacing.
static void draw_transfer_qr(const char* value,EpdRect rect) {
    uint8_t code[qrcodegen_BUFFER_LEN_FOR_VERSION(8)],temporary[qrcodegen_BUFFER_LEN_FOR_VERSION(8)];
    if(!value || !*value || !qrcodegen_encodeText(value,temporary,code,qrcodegen_Ecc_MEDIUM,1,8,qrcodegen_Mask_AUTO,true))return;
    int size=qrcodegen_getSize(code),scale=rect.width/(size+8);
    if(rect.height/(size+8)<scale)scale=rect.height/(size+8);
    if(scale<1)return;
    int left=rect.x+(rect.width-size*scale)/2,top=rect.y+(rect.height-size*scale)/2;
    folio_gfx_fill_rect(fb(), rect, PAPER);
    for(int y=0;y<size;++y)for(int x=0;x<size;++x)
        if(qrcodegen_getModule(code,x,y))folio_gfx_fill_rect(fb(), (EpdRect){left+x*scale,top+y*scale,scale,scale}, INK);
}
// Shared QWERTY keyboard: staggered 10/9/7 rows, Shift and Backspace,
// then mode, space and clear. Drawing and hit-testing share these rectangles.
static EpdRect catalog_key(unsigned i) {
    if(i<10)return (EpdRect){24+(int)i*64,640,58,92};
    if(i<19)return (EpdRect){56+(int)(i-10)*64,744,58,92};
    if(i<26)return (EpdRect){120+(int)(i-19)*64,848,58,92};
    if(i==26)return (EpdRect){140,952,404,92};
    if(i==27)return (EpdRect){576,848,84,92};
    if(i==28)return (EpdRect){556,952,104,92};
    if(i==29)return (EpdRect){24,952,104,92};
    return (EpdRect){24,848,84,92};
}
static const char* keyboard_letters(unsigned mode) {
    const char* sets[]={"qwertyuiopasdfghjklzxcvbnm","QWERTYUIOPASDFGHJKLZXCVBNM",
        "1234567890-/:;()$&@.,?!'\"_","[]{}#%^*+=\\|~<>`:_-/?!.,\"'"};
    return sets[mode%4];
}
static void draw_keyboard(unsigned mode, bool composing) {
    const char* letters = keyboard_letters(mode);
    for (unsigned i = 0; i < 26; ++i) {
        EpdRect key = catalog_key(i);
        char name[2] = {letters[i], 0};
        // Keep letters with ascenders and descenders on one baseline.
        centered(key.x + key.width / 2, key.y + 58, key.width, 38, INK, name);
        if (i && i != 10 && i != 19)
            folio_gfx_fill_rect(fb(), (EpdRect){key.x - 3, key.y + 33, 1, 26}, RULE);
    }
    rule_at(48, 738, 588, RULE);
    rule_at(80, 842, 524, RULE);
    const char* controls[] = {"空格", "退格", "清空", mode < 2 ? "123" : "ABC",
                              mode == 0 ? "大写" : mode == 1 ? "小写" : mode == 2 ? "#+=" : "123"};
    for (unsigned i = 26; i < 31; ++i) {
        EpdRect r = catalog_key(i);
        r.y += 5;
        r.height -= 10;
        if (i == 26) {
            folio_gfx_round_rect(fb(), r, 10, RULE, 2);
            centered_in(r, 26, MUTED, controls[0]);
        } else {
            folio_gfx_fill_round_rect(fb(), r, 10, 0xE0);
            centered_on(r, 25, composing && i >= 29 ? RULE : INK, 0xE0, controls[i - 26]);
        }
    }
}
static void refresh_keyboard(unsigned mode) {
    EpdRect r={24,640,636,404};folio_gfx_fill_rect(fb(), r, PAPER);draw_keyboard(mode,false);present_region(r);
}
// Show the end of an editable field without splitting a UTF-8 sequence.
static const char* input_tail(const char* text, int size, int width, int* used) {
    (void)folio_font_set_size(s_font, size);
    const char* p = text + strlen(text);
    *used = 0;
    while (p > text) {
        const char* start = p;
        do { --start; } while (start > text && ((unsigned char)*start & 0xc0) == 0x80);
        const char* next = start;
        int advance = folio_font_advance(s_font, folio_utf8_next(&next), 0);
        if (*used + advance > width) break;
        *used += advance;
        p = start;
    }
    return p;
}
static EpdRect catalog_field(void) { return (EpdRect){48, 528, 588, 88}; }
enum { CATALOG_FILTER_Y = 274, CATALOG_SORT_Y = 374, CATALOG_SORT_PITCH = 96 };
static void draw_search_input(const char* query) {
    EpdRect r = catalog_field();
    folio_gfx_fill_rect(fb(), r, PAPER);
    panel(r);
    search_field_icon(r);
    int used = 0;
    const char* tail = input_tail(query, 32, 612 - 118, &used);
    label(*query ? 118 : 128, r.y + 56, 612, 32, *query ? INK : RULE, *query ? tail : "输入关键词");
    folio_gfx_fill_rect(fb(), (EpdRect){118 + used + (*query ? 3 : 0), r.y + 27, 2, 35}, INK);
}
static void draw_catalog(void) {
    page_header("书架","查找书籍","书名、作者、无声调拼音或首字母");
    const char* filters[]={"全部","最近","未读"};
    ui_segments(48,CATALOG_FILTER_Y,588,3,filters,s_catalog_options.filter,30,UI_SEGMENT_TEXT);
    const char* sorts[]={"最近阅读","书名","作者","加入时间"};
    int sort=s_catalog_options.sort;
    for(int row=0;row<2;row++){
        int active=sort/2==row ? sort%2 : -1;
        ui_segments(48,CATALOG_SORT_Y+row*CATALOG_SORT_PITCH,588,2,sorts+2*row,active,30,UI_SEGMENT_TEXT);
    }
    draw_search_input(s_search);
    draw_keyboard(s_search_keys, false);
    action(done_rect(),"显示结果",true);
}
static EpdRect rescan_rect(void) { return (EpdRect){48,936,588,96}; }
static void draw_device(void) {
    page_header("设置","系统设置","网络、时间、存储与固件");
    folio_network_status_t state;
    folio_network_get_status(&state);
    const char* network = state.connected ? "已连接" : state.connecting ? "连接中" : "未连接";
    char space[48];
    uint64_t capacity, available;
    // A volume query is enough here. Only the storage page scans the files.
    if (s_card_ready && folio_storage_space(&capacity, &available, NULL, 0)) {
        unsigned long long tenths = (unsigned long long)(available / 100000000);
        if (tenths >= 10) snprintf(space, sizeof(space), "可用 %llu.%llu GB", tenths/10, tenths%10);
        else snprintf(space, sizeof(space), "可用 %llu MB", (unsigned long long)(available/1000000));
    } else {
        snprintf(space, sizeof(space), "%s", s_card_ready ? "暂不可用" : "无 TF 卡");
    }
    system_entry(0, FOLIO_ICON_WIFI, "Wi-Fi", network);
    system_entry(1, FOLIO_ICON_CLOCK, "日期与时间", FOLIO_CLOCK_12H(&s_settings) ? "12 小时制" : "24 小时制");
    system_entry(2, FOLIO_ICON_FOLDER, "文件管理", s_card_ready ? "TF 卡根目录" : "");
    system_entry(3, FOLIO_ICON_CARD, "存储空间", space);
    system_entry(4, FOLIO_ICON_UPGRADE, "固件升级", esp_app_get_description()->version);
    centered_in((EpdRect){48,808,588,64},24,MUTED,"传书与同步结束后，Wi-Fi 自动关闭");
    panel(rescan_rect());
    icon_label(rescan_rect(), FOLIO_ICON_REFRESH, 32, 30, INK, "重新扫描书架");
}
static void storage_size(char* output,size_t capacity,uint64_t bytes) {
    if(bytes>=UINT64_C(1000000000))snprintf(output,capacity,"%llu.%02llu GB",(unsigned long long)(bytes/1000000000),(unsigned long long)(bytes%1000000000/10000000));
    else if(bytes>=1000000)snprintf(output,capacity,"%llu.%llu MB",(unsigned long long)(bytes/1000000),(unsigned long long)(bytes%1000000/100000));
    else snprintf(output,capacity,"%llu KB",(unsigned long long)((bytes+1023)/1024));
}
static EpdRect manage_secondary(void) { return (EpdRect){48, 984, 588, 96}; }
static EpdRect file_visibility_rect(void) { return (EpdRect){448, 112, 188, 96}; }
static EpdRect file_open_rect(void) { return (EpdRect){48, 872, 588, 96}; }
static void draw_storage(void) {
    page_header("返回","存储空间","TF 卡容量与文件分类");
    char used[32],total[32],value[80];storage_size(used,sizeof(used),s_storage_summary.used_bytes);
    storage_size(total,sizeof(total),s_storage_summary.capacity_bytes);
    snprintf(value,sizeof(value),"已用 %s / %s",used,total);
    panel((EpdRect){48,240,588,172});label(72,304,612,32,INK,value);
    uint64_t amounts[]={s_storage_summary.book_bytes,s_storage_summary.font_bytes,s_storage_summary.cache_bytes,s_storage_summary.other_bytes,s_storage_summary.free_bytes};
    uint64_t logical=amounts[0]+amounts[1]+amounts[2]+amounts[3];
    if(s_storage_summary.used_bytes>logical)amounts[3]+=s_storage_summary.used_bytes-logical;
    const uint8_t colors[]={INK,MUTED,0x70,0xB0,PAPER};
    const char* names[]={"书籍","字体","缓存","其他","可用"};
    uint64_t sum=0;for(unsigned i=0;i<5;++i)sum+=amounts[i];
    uint64_t cumulative=0;int left=72;
    for(unsigned i=0;i<5;++i) {
        cumulative+=amounts[i];int right=72+(sum?(int)(540*cumulative/sum):0);
        if(right>left)folio_gfx_fill_rect(fb(), (EpdRect){left,348,right-left,24}, colors[i]);
        left=right;
        int y=444+(int)i*84;folio_gfx_fill_round_rect(fb(),(EpdRect){72,y+20,28,28},4,colors[i]);
        if(i==4)folio_gfx_round_rect(fb(),(EpdRect){72,y+20,28,28},4,RULE,1);
        label(124,baseline_for_center_y(30,names[i],y+34),360,30,INK,names[i]);
        storage_size(value,sizeof(value),amounts[i]);right_label(612,baseline_for_center_y(28,value,y+34),28,MUTED,value);
    }
    folio_gfx_outline(fb(),(EpdRect){72,348,540,24},RULE);
    label(48,912,636,22,MUTED,"书籍与字体按文件统计；其他含文件系统占用");
    action(manage_secondary(),"浏览文件",true);action(done_rect(),"格式化 TF 卡",false);
}
static void draw_files(void) {
    const char* relative=s_file_directory+strlen(FOLIO_SD_ROOT);
    page_header("上一级","文件管理",NULL);
    EpdRect visibility = file_visibility_rect();
    label(48, 200, visibility.x - 16, 26, MUTED, *relative ? relative : "TF 卡根目录");
    text_action(visibility, s_files_show_internal ? "收起内部" : "显示全部");
    for(size_t i=0;i<s_file_count;++i) {
        int y = LIST_TOP + (int)i * LIST_ROW;
        const folio_storage_entry_t* entry = &s_file_entries[i];
        int right = entry->directory ? 516 : 564;
        icon((EpdRect){72,y+32,32,32},entry->directory?FOLIO_ICON_FOLDER:FOLIO_ICON_FILE,INK);
        label(128,baseline_for_center_y(32,entry->name,y+32),right,32,INK,entry->name);
        char size[32];
        storage_size(size,sizeof(size),entry->bytes);
        const char* detail = entry->directory ? "文件夹" : size;
        label(128,baseline_for_center_y(22,detail,y+72),right,22,MUTED,detail);
        if (entry->directory) ui_list_icon_button(list_row_rect(i),FOLIO_ICON_SETTINGS);
        else icon((EpdRect){588,y+36,24,24},FOLIO_ICON_CHEVRON_RIGHT,MUTED);
        ui_list_separator(i,i+1<s_file_count);
    }
    if (!s_file_count) {
        icon((EpdRect){306,398,72,72}, FOLIO_ICON_FOLDER, INK);
        centered(342,568,588,38,INK,"这个文件夹是空的");
        centered(342,634,588,26,MUTED,*relative?"返回上一级，查看其他文件":"可通过无线传书添加文件");
    }
    ui_list_end(s_file_page,s_file_total);
}
static void draw_file_action(void) {
    page_header("文件","文件详情",s_file_selected.directory?"文件夹":"文件");
    panel((EpdRect){48,256,588,448});
    paragraph(72,320,612,36,52,3,INK,s_file_selected.name);
    paragraph(72,520,612,24,36,3,MUTED,s_file_selected.path+strlen(FOLIO_SD_ROOT));
    if(!s_file_selected.directory){char size[32];storage_size(size,sizeof(size),s_file_selected.bytes);label(72,668,612,28,MUTED,size);}
    if(s_file_selected.directory)action(file_open_rect(),"打开文件夹",true);
    text_action(manage_secondary(),"返回文件列表");
    action(done_rect(),s_file_selected.directory?"删除文件夹":"删除文件",false);
}
static void draw_delete_confirmation(void) {
    page_header("取消","确认删除",NULL);panel((EpdRect){48,256,588,608});
    paragraph(72,330,612,36,52,3,INK,s_file_selected.name);
    char size[32],info[80];storage_size(size,sizeof(size),s_delete_preview.bytes);
    snprintf(info,sizeof(info),"%u 个文件 · %s",(unsigned)s_delete_preview.file_count,size);
    label(72,552,612,28,MUTED,info);
    paragraph(72,644,612,28,44,3,INK,s_file_selected.directory?
        "删除后无法撤销。文件夹中的内容也会一起删除。":"删除后无法撤销。");
    text_action(manage_secondary(),"取消");
    action(done_rect(),s_file_selected.directory?"确认删除文件夹":"确认删除文件",true);
}
static void draw_format_confirmation(bool final) {
    page_header("取消",final?"最后确认":"格式化 TF 卡",NULL);
    panel((EpdRect){48,256,588,608});icon((EpdRect){306,316,72,72},FOLIO_ICON_WARNING,INK);
    centered(342,486,540,36,INK,final?"清空这张 TF 卡？":"卡上的内容将全部删除");
    paragraph(72,580,612,30,48,4,INK,"包括书籍、字体、书签与阅读记录。请先将需要保留的文件复制到电脑。");
    if(final)label(72,820,612,24,MUTED,"格式化过程中请保持供电，不要拔卡");
    text_action(manage_secondary(),"取消，保留数据");action(done_rect(),final?"确认清空并格式化":"我已备份，继续",true);
}
static void draw_format_ascii(bool final) {
    epd_hl_set_all_white(&s_hw.hl);
    icon((EpdRect){64,40,32,32},FOLIO_ICON_BACK,INK);
    folio_gfx_text(fb(),48,156,3,"FORMAT SD CARD",INK);
    panel((EpdRect){48,256,588,608});
    icon((EpdRect){306,316,72,72},FOLIO_ICON_WARNING,INK);
    ascii_centered_in((EpdRect){72,428,540,80},3,"ALL FILES WILL BE ERASED");
    folio_gfx_text(fb(),72,556,2,"BOOKS, FONTS AND READING RECORDS",INK);
    folio_gfx_text(fb(),72,608,2,"BACK UP YOUR FILES FIRST",INK);
    folio_gfx_text(fb(),72,732,3,final?"FINAL CONFIRMATION":"CONFIRMATION 1 OF 2",INK);
    if(final)folio_gfx_text(fb(),72,800,2,"KEEP POWER ON AND SD CARD IN",INK);
    panel(manage_secondary());ascii_centered_in(manage_secondary(),3,"CANCEL");
    selected_panel(done_rect(),true);ascii_centered_in(done_rect(),3,final?"ERASE AND FORMAT":"CONTINUE");
}
static EpdRect transfer_address_rect(void) { return (EpdRect){48,1096,288,96}; }
static EpdRect transfer_done_rect(void) {
    return s_font && s_transfer_status.sta_connected?(EpdRect){348,1096,288,96}:done_rect();
}
static void manage_progress(int x, int y, int width_px, unsigned percent) {
    EpdRect bar = {x, y, width_px, 6};
    folio_gfx_fill_round_rect(fb(), bar, 3, 0xC0);
    if (percent == 0) return;
    if (percent < 100) bar.width = (int)(width_px * percent / 100);
    folio_gfx_fill_round_rect(fb(), bar, 3, INK);
}
static void draw_transfer(void) {
    folio_transfer_get_status(&s_transfer_status);
    if(!s_transfer_status.sta_connected)s_transfer_tab=0;
    const bool lan = s_transfer_tab != 0;
    page_header("返回","无线传书",!s_transfer_status.running ? "Wi-Fi 已关闭" :
        s_transfer_status.busy ? "传输中 · 退出将停止传书" :
        lan ? "手机或电脑需连接同一局域网" : "手机或电脑连接后，扫码或输入网址");
    if (s_transfer_status.running) setting_detail(636,136,26,lan ? "局域网" : "设备热点");
    panel((EpdRect){48,235,588,325});
    setting_divider(353,260,214);
    setting_label(72,286,342,26,INK,lan ? "备用设备热点" : "1   连接热点");
    setting_label(72,348,342,40,INK,s_transfer_status.ssid);
    setting_label(72,405,331,23,MUTED,"热点密码");
    setting_label(72,447,342,32,INK,s_transfer_status.ap_password);
    centered_in((EpdRect){360,266,264,40},26,INK,lan ? "扫码打开网页" : "2   扫码打开网页");
    const char* url = lan ? s_transfer_status.sta_url : s_transfer_status.url;
    draw_transfer_qr(url,(EpdRect){388,301,210,192});
    char short_url[64];
    snprintf(short_url,sizeof(short_url),"%.*s",(int)strcspn(url,"#"),url);
    rule_at(72,494,540,RULE);
    centered_in((EpdRect){72,496,540,62},28,INK,short_url);
    char status[64];snprintf(status,sizeof(status),"已接收 %u 个文件",(unsigned)s_transfer_status.completed);
    right_label(636,608,22,MUTED,status);
    int status_right = 636 - text_width(22, status) - 16;
    unsigned progress=s_transfer_status.total?(unsigned)((uint64_t)s_transfer_status.received*100/s_transfer_status.total):0;
    if(progress>100)progress=100;
    if (!s_transfer_status.running) snprintf(status, sizeof(status), "Wi-Fi 已关闭");
    else if(s_transfer_status.busy) {
        if(progress==100)snprintf(status,sizeof(status),"正在校验，请稍候");
        else snprintf(status,sizeof(status),"正在接收  %u%%",progress);
    } else if (s_transfer_status.recent_count && s_transfer_status.recent[0].result)
        snprintf(status, sizeof(status), "上次传输未完成，可重试");
    else snprintf(status,sizeof(status),"%s",s_transfer_status.completed?"文件已保存，可继续传输":"等待手机或电脑上传");
    label(48,608,status_right,26,INK,status);
    if (s_transfer_status.busy) manage_progress(48,632,588,progress);
    else rule_at(48,632,588,RULE);
    label(48,688,340,30,INK,"最近记录");right_label(636,688,22,MUTED,"最近 5 条 · 新记录在上");
    unsigned count=s_transfer_status.recent_count;
    if(count>FOLIO_TRANSFER_RECENT_CAP)count=FOLIO_TRANSFER_RECENT_CAP;
    if(!count) {
        icon((EpdRect){308,775,68,68},FOLIO_ICON_FILE,MUTED);
        centered_in((EpdRect){48,862,588,64},30,INK,"还没有传入文件");
        centered_in((EpdRect){48,962,588,70},24,MUTED,"离开传书页面后关闭网络服务");
    } else panel((EpdRect){48,708,588,368});
    for(unsigned i=0;i<count;++i) {
        const folio_transfer_record_t* record=&s_transfer_status.recent[i];int y=720+(int)i*68;
        const char* result = record->result ? "未完成" : "已保存";
        label(72,y+26,612-text_width(22,result)-16,28,INK,record->name);
        right_label(612,y+26,22,record->result?INK:MUTED,result);
        char size[32],detail[160];storage_size(size,sizeof(size),record->size);
        snprintf(detail,sizeof(detail),"%s · %s",size,record->message);
        label(72,y+54,612,22,MUTED,detail);
        if(i+1<count)rule_at(72,y+66,540,RULE);
    }
    if(s_transfer_status.sta_connected)
        action(transfer_address_rect(),s_transfer_tab?"显示热点地址":"显示局域网地址",false);
    action(transfer_done_rect(),s_transfer_status.busy?"停止传书":"完成传书",!s_transfer_status.busy);
}
static void draw_transfer_ascii(void) {
    folio_transfer_get_status(&s_transfer_status);epd_hl_set_all_white(&s_hw.hl);
    icon((EpdRect){64,40,32,32},FOLIO_ICON_BACK,INK);
    folio_gfx_text(fb(),48,156,3,"WI-FI TRANSFER",INK);
    panel((EpdRect){48,232,588,688});
    folio_gfx_text(fb(),72,264,2,"CONNECT TO",INK);
    folio_gfx_text(fb(),72,306,3,s_transfer_status.ssid,INK);
    folio_gfx_text(fb(),72,366,2,"PASSWORD",INK);
    folio_gfx_text(fb(),72,408,3,s_transfer_status.ap_password,INK);
    draw_transfer_qr(s_transfer_status.url,(EpdRect){178,460,328,328});
    char short_url[48];snprintf(short_url,sizeof(short_url),"%.*s",(int)strcspn(s_transfer_status.url,"#"),s_transfer_status.url);
    ascii_centered_in((EpdRect){72,792,540,60},strlen(short_url)>30?2:3,short_url);
    ascii_centered_in((EpdRect){72,852,540,44},2,"OPEN AFTER CONNECTING TO WI-FI");
    char status[48];snprintf(status,sizeof(status),"RECEIVED %u FILES",(unsigned)s_transfer_status.completed);
    folio_gfx_text(fb(),48,950,3,status,INK);
    folio_gfx_text(fb(),48,1004,2,"UPLOAD A CHINESE TTF, THEN FINISH",INK);
    selected_panel(done_rect(),!s_transfer_status.busy);
    ascii_centered_in(done_rect(),3,s_transfer_status.busy?"STOP TRANSFER":"FINISH");
}
static EpdRect update_tab_rect(bool local) {
    return (EpdRect){local ? 348 : 48, 216, 288, 96};
}
static void draw_update_tabs(bool enabled) {
    rule_at(48, 306, 588, RULE);
    ui_tab_state(update_tab_rect(false), "在线更新", !s_update_local, enabled);
    ui_tab_state(update_tab_rect(true), "本地 TF 卡", s_update_local, enabled);
}
// Leave the complete identifier visible even with wide ASCII glyphs.
static int update_value_size(const char* value, int size) {
    while (size > 16 && text_width(size, value) > 540) size -= 2;
    return size;
}
static void draw_update_version(int baseline, const char* version) {
    label(72, baseline, 612, update_value_size(version, 38), INK, version);
}
static void draw_update(void) {
    if(!s_update_local){draw_online_update();return;}
    char current[80];snprintf(current,sizeof(current),"当前版本  %s",esp_app_get_description()->version);
    page_header("返回","固件升级",current);
    draw_update_tabs(true);
    panel((EpdRect){48,336,588,492});
    if(s_update_ready) {
        label(72,392,612,26,MUTED,"已校验的本地更新");
        draw_update_version(458,s_update_info.version);
        char size[32];storage_size(size,sizeof(size),s_update_info.size);label(72,516,612,28,MUTED,size);
        label(72,592,612,24,MUTED,"SHA-256");char hex[65];
        for(unsigned i=0;i<32;++i)snprintf(hex+i*2,3,"%02x",s_update_info.sha256[i]);
        char first[33];memcpy(first,hex,32);first[32]='\0';
        int digits = update_value_size(hex+32, update_value_size(first, 22));
        label(72,636,612,digits,INK,first);label(72,676,612,digits,INK,hex+32);
        paragraph(72,752,612,24,36,2,MUTED,"请核对版本并保持供电，安装后设备会重新启动。");
    } else paragraph(72,420,612,30,48,7,INK,s_update_message);
    paragraph(48,884,636,26,42,4,MUTED,"通过无线传书上传 folio.bin 和 folio.bin.sha256。也可将文件复制到卡上：\n/update/");
    action(done_rect(),s_update_ready?"安装并重新启动":"重新检查更新",true);
}
