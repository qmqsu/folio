// Native Wi-Fi and clock settings. All PMU/UI work stays on the main task.
static folio_network_ap_t s_wifi_items[16];
static size_t s_wifi_count,s_wifi_page;
static bool s_wifi_scanning,s_wifi_connecting,s_wifi_connected,s_wifi_manual,s_wifi_saved,s_wifi_secured;
static unsigned s_wifi_keys;
static char s_wifi_name[33],s_wifi_password[64],s_setup_message[160];
static int64_t s_setup_deadline;
static bool s_clock_waiting,s_clock_ntp_started;
static struct tm s_clock_edit;
enum { CLOCK_FORMAT_Y = 796, CLOCK_TIMEZONE_Y = 908, CLOCK_FIELDS = 5 };
static uint32_t s_time_clock_minute;
static view_t s_wifi_return=VIEW_SYSTEM;
static EpdRect wifi_row(unsigned i){return (EpdRect){48,336+(int)i*108,588,96};}
static EpdRect setup_pair(int y, bool right) { return (EpdRect){right ? 354 : 48, y, 282, 96}; }
static EpdRect wifi_input_rect(void) { return (EpdRect){48,264,588,144}; }
static EpdRect wifi_submit_rect(void) {
    return !s_wifi_manual && s_wifi_saved ? setup_pair(1096,true) : done_rect();
}
static bool wifi_list_enabled(void) { return !s_wifi_scanning && !s_wifi_connecting; }
static bool wifi_submit_enabled(void) {
    if (s_wifi_manual) return s_wifi_name[0] != '\0';
    // Match credentials_valid: the keyboard and buffer already cap input at 63 ASCII bytes.
    return *s_wifi_password ? strlen(s_wifi_password) >= 8 : !s_wifi_secured;
}
static int clock_field_y(unsigned i){return 300+112*(int)i;}
static void setup_save(view_t view) {
    if(!folio_settings_save(&s_settings))show_error("设置未能保存，请重试。",view);else show_view(view,false);
}
static void draw_wifi(void) {
    page_header("返回","Wi-Fi","2.4 GHz · 记满 8 个后忘记最久未用的网络");
    panel((EpdRect){48,232,588,88});
    if (!strchr(s_setup_message,'\n') && text_width(24,s_setup_message) <= 540)
        label(72,baseline_for_center_y(24,s_setup_message,276),612,24,INK,s_setup_message);
    else paragraph(72,266,612,24,32,2,INK,s_setup_message);
    bool enabled = wifi_list_enabled();
    size_t first = s_wifi_page * 6;
    size_t visible = s_wifi_count > first ? s_wifi_count - first : 0;
    uint32_t saved = visible ? folio_network_saved_mask(s_wifi_items + first, visible > 6 ? 6 : visible) : 0;
    for(unsigned i=0;i<6;++i){size_t index=s_wifi_page*6+i;if(index>=s_wifi_count)break;
        EpdRect row=wifi_row(i);
        const char* name=s_wifi_items[index].ssid;
        label(72,baseline_for_center_y(32,name,row.y+32),564,32,enabled?INK:MUTED,name);
        const char* hint=!s_wifi_items[index].secured?"开放网络":
            (saved & (1u << i)) ? "已保存密码" : "需要密码";
        int baseline=baseline_for_center_y(22,hint,row.y+72);
        label(72,baseline,300,22,MUTED,hint);
        int signal=s_wifi_items[index].signal;
        if(signal>-127 && signal<0){
            char value[40];
            snprintf(value,sizeof(value),"%s%d dBm",folio_network_weak_signal(signal)?"信号弱 · ":"",signal);
            right_label(564,baseline,22,MUTED,value);
        }
        icon((EpdRect){588,row.y+36,24,24},FOLIO_ICON_CHEVRON_RIGHT,enabled?MUTED:RULE);
        if(i+1<visible && i<5)rule_at(64,row.y+102,572,RULE);
    }
    if(!s_wifi_count && !s_wifi_connected && enabled)
        centered(342,576,588,30,MUTED,"暂未发现网络，请重新扫描");
    action_state(setup_pair(984,false),"重新扫描",false,enabled);
    action_state(setup_pair(984,true),"手动输入",false,enabled);
    if(s_wifi_count>6)draw_page_bar_state(s_wifi_page,1+(s_wifi_count-1)/6,false,false,enabled);
    else ui_list_end(s_wifi_page,s_wifi_count);
}
static void draw_wifi_input(void) {
    EpdRect r=wifi_input_rect();
    folio_gfx_fill_rect(fb(),r,PAPER);
    panel(r);
    const char* text=s_wifi_manual ? s_wifi_name : s_wifi_password;
    int size=s_wifi_manual ? 30 : 24;
    if (!*text) label(82,304,612,size,RULE,s_wifi_manual ? "输入网络名称" : "输入密码");
    // Wrap credentials literally. Paragraph wrapping drops leading spaces and groups ASCII words.
    while (size>18 && text_width(size,text)>3*(534-2*size)) size-=2;
    (void)folio_font_set_size(s_font,size);
    int x=72, baseline=304;
    while (*text) {
        const char* start=text;
        uint32_t cp=folio_utf8_next(&text);
        int advance=folio_font_advance(s_font,cp,0);
        if (advance>534) break;
        if (x+advance>606) {
            x=72; baseline+=36;
            if (baseline==376) {
                // Keep the caret visible even with an unusually wide external font.
                int used;
                const char* tail=input_tail(start,size,534,&used);
                label(72,baseline,606,size,INK,tail);
                x+=used;
                break;
            }
        }
        (void)folio_font_draw_glyph_color(s_font,fb(),x,baseline,cp,INK,PAPER);
        x+=advance;
    }
    folio_gfx_fill_rect(fb(),(EpdRect){x+(x>72 ? 3 : 0),baseline-size+2,2,size+3},INK);
}
static void draw_wifi_submit(void) {
    EpdRect r=wifi_submit_rect();
    folio_gfx_fill_rect(fb(),r,PAPER);
    action_state(r,s_wifi_manual?"下一步":"连接",true,wifi_submit_enabled());
}
static void draw_wifi_edit(void) {
    page_header("返回",s_wifi_manual?"网络名称":"网络密码",s_wifi_manual?"输入名称后继续设置密码":s_wifi_name);
    draw_wifi_input();
    paragraph(48,468,636,26,40,3,MUTED,s_setup_message);
    draw_keyboard(s_wifi_keys,false);
    if(!s_wifi_manual && s_wifi_saved)action(setup_pair(1096,false),"忘记网络",false);
    draw_wifi_submit();
}
static void start_wifi_scan(void) {
    s_wifi_count=s_wifi_page=0;s_wifi_connecting=s_wifi_connected=false;
    s_wifi_scanning=folio_network_scan_start(s_setup_message,sizeof(s_setup_message));
    if(s_wifi_scanning){snprintf(s_setup_message,sizeof(s_setup_message),"正在扫描附近网络");s_setup_deadline=esp_timer_get_time()+20000000;}
    show_view(VIEW_WIFI,true);
}
static const char* wifi_connected_message(void) {
    return s_wifi_return==VIEW_WEREAD?"已连接，返回后继续微信读书。":"已连接。返回首页或本地书架后会关闭 Wi-Fi，需要时自动连接。";
}
static void enter_wifi_for(view_t target) {
    s_wifi_return=target;
    folio_network_status_t state;folio_network_get_status(&state);
    s_wifi_connected=state.connected;
    if(state.connected){s_wifi_scanning=s_wifi_connecting=false;snprintf(s_setup_message,sizeof(s_setup_message),"%s",wifi_connected_message());show_view(VIEW_WIFI,true);return;}
    if(!stop_transfer()){snprintf(s_setup_message,sizeof(s_setup_message),"网络正在停止，请稍后重新扫描。");show_view(VIEW_WIFI,true);return;}
    s_view=VIEW_WIFI;start_wifi_scan();
}
static void enter_wifi(void) {enter_wifi_for(VIEW_DEVICE);}
static void enter_wifi_from_weread(void) {enter_wifi_for(VIEW_WEREAD);}
static void enter_time(void) {
    snprintf(s_setup_message,sizeof(s_setup_message),"连接 Wi-Fi 后会自动校时，也可手动设置。");show_view(VIEW_TIME,true);
}
static void draw_time_card(void) {
    EpdRect card={48,240,588,208};folio_gfx_fill_rect(fb(), card, PAPER);panel(card);
    char clock[24],date[72];struct tm t;ui_clock(clock,sizeof(clock));const char* period=ui_period();
    if(folio_power_datetime(&t,s_settings.timezone_minutes))snprintf(date,sizeof(date),"%s%s%04d 年 %02d 月 %02d 日",period,*period?" · ":"",t.tm_year+1900,t.tm_mon+1,t.tm_mday);else snprintf(date,sizeof(date),"日期尚未设置");
    centered_in((EpdRect){72,264,540,88},48,INK,clock);centered_in((EpdRect){72,364,540,56},28,MUTED,date);
    s_time_clock_minute=folio_power_unix_time()/60;
}
static EpdRect timezone_step(int direction) {
    return ui_step_rect(CLOCK_TIMEZONE_Y,direction);
}
static bool timezone_step_enabled(int direction) {
    int next=s_settings.timezone_minutes+direction*30;
    return next>=-720 && next<=840;
}
static void draw_time(void) {
    page_header("返回","日期与时间","时间保存至设备时钟");
    draw_time_card();
    action_state((EpdRect){48,472,588,96},"手动设置日期与时间",false,!s_clock_waiting);
    action_state((EpdRect){48,592,588,96},s_clock_waiting?"正在通过 Wi-Fi 同步":"通过 Wi-Fi 同步时间",false,!s_clock_waiting);
    ui_toggle(CLOCK_FORMAT_Y,"时间格式",FOLIO_CLOCK_12H(&s_settings),"24 小时","12 小时");
    rule_at(48,852,588,RULE);
    char zone[16];
    int tz=s_settings.timezone_minutes;
    snprintf(zone,sizeof(zone),"%c%02d:%02d",tz<0?'-':'+',abs(tz)/60,abs(tz)%60);
    ui_stepper(CLOCK_TIMEZONE_Y,"时区 UTC",zone,timezone_step_enabled(-1),timezone_step_enabled(1));
    paragraph(48,1052,636,24,36,3,MUTED,s_setup_message);
}
static void draw_clock_field(unsigned i) {
    static const char* const labels[]={"年","月","日","时","分"};
    const int values[]={s_clock_edit.tm_year+1900,s_clock_edit.tm_mon+1,s_clock_edit.tm_mday,
                        s_clock_edit.tm_hour,s_clock_edit.tm_min};
    char text[16];
    snprintf(text,sizeof(text),i?"%02d":"%04d",values[i]);
    ui_stepper(clock_field_y(i),labels[i],text,true,true);
}
static void draw_time_edit(void) {
    page_header("返回","手动设置时间","用减号和加号调整时间（24 小时）");
    for(unsigned i=0;i<CLOCK_FIELDS;++i){
        draw_clock_field(i);
        if(i+1<CLOCK_FIELDS)rule_at(48,clock_field_y(i)+56,588,RULE);
    }
    paragraph(48,924,636,26,40,3,MUTED,s_setup_message);action(done_rect(),"保存时间",true);
}
static void change_clock(unsigned field,int delta) {
    int* fields[]={&s_clock_edit.tm_year,&s_clock_edit.tm_mon,&s_clock_edit.tm_mday,&s_clock_edit.tm_hour,&s_clock_edit.tm_min};
    const int min[]={124,0,1,0,0},max[]={199,11,folio_clock_days(s_clock_edit.tm_year+1900,s_clock_edit.tm_mon+1),23,59};
    int previous_day=s_clock_edit.tm_mday;
    int n=*fields[field]+delta;
    if(n<min[field])n=max[field];
    if(n>max[field])n=min[field];
    *fields[field]=n;
    int days=folio_clock_days(s_clock_edit.tm_year+1900,s_clock_edit.tm_mon+1);if(s_clock_edit.tm_mday>days)s_clock_edit.tm_mday=days;
    // Changing the year or month can also shorten the current month.
    unsigned last=field<2 && previous_day!=s_clock_edit.tm_mday ? 2 : field;
    for(unsigned i=field;i<=last;++i){
        if(i!=field && i!=last)continue;
        folio_gfx_fill_rect(fb(),(EpdRect){48,clock_field_y(i)-48,588,96},PAPER);
        draw_clock_field(i);
    }
    present_region((EpdRect){48,clock_field_y(field)-48,588,clock_field_y(last)-clock_field_y(field)+96});
}
static bool setup_back(void) {
    if(s_view==VIEW_WIFI_EDIT){
        memset(s_wifi_password,0,sizeof(s_wifi_password));
        snprintf(s_setup_message,sizeof(s_setup_message),"%s",s_wifi_connected ? wifi_connected_message() :
                 s_wifi_count ? "选择网络后输入密码" : "重新扫描或手动输入网络名称");
        show_view(VIEW_WIFI,true);return true;
    }
    if(s_view==VIEW_TIME_EDIT){enter_time();return true;}
    if(s_view!=VIEW_WIFI && s_view!=VIEW_TIME)return false;
    folio_network_status_t state;folio_network_get_status(&state);
    bool keep_connection=s_view==VIEW_WIFI && state.connected;
    if(!keep_connection && !folio_network_stop()){snprintf(s_setup_message,sizeof(s_setup_message),"正在关闭网络，请稍后再返回。");show_view(s_view,false);return true;}
    s_clock_waiting=s_clock_ntp_started=s_wifi_scanning=s_wifi_connecting=false;memset(s_wifi_password,0,sizeof(s_wifi_password));
    if(s_view==VIEW_WIFI && s_wifi_return==VIEW_WEREAD)enter_weread();else show_view(VIEW_DEVICE,true);return true;
}
static bool wifi_scan_requires_password(bool* scanned) {
    if(scanned)*scanned=false;
    for(size_t i=0;i<s_wifi_count;++i)if(!strcmp(s_wifi_items[i].ssid,s_wifi_name)){
        if(scanned)*scanned=true;
        return s_wifi_items[i].secured;
    }
    return false;
}
static const char* wifi_password_hint(void) {
    if (*s_wifi_password)
        return wifi_submit_enabled() ? "密码直接显示，点「连接」自动保存。\n用大小写、123 和 #+= 切换键盘。" :
            "密码需 8–63 个英文字符。\n用大小写、123 和 #+= 切换键盘。";
    if (s_wifi_secured) return "请输入密码（8–63 个英文字符）。\n密码直接显示，点「连接」自动保存。";
    bool scanned;
    wifi_scan_requires_password(&scanned);
    return scanned ? "开放网络可留空密码直接连接。" : "加密网络请输入密码，开放网络可留空。";
}
static void edit_wifi_password(void) {
    s_wifi_manual=false;
    s_wifi_keys=0;
    s_wifi_saved=folio_network_saved_password(s_wifi_name,s_wifi_password,sizeof(s_wifi_password));
    s_wifi_secured=wifi_scan_requires_password(NULL) || (s_wifi_saved && s_wifi_password[0]);
    snprintf(s_setup_message,sizeof(s_setup_message),"%s",wifi_password_hint());
    show_view(VIEW_WIFI_EDIT,true);
}
static void refresh_wifi_input(bool previously_enabled) {
    EpdRect area=wifi_input_rect();
    draw_wifi_input();
    const char* hint=s_wifi_manual ? "" : wifi_password_hint();
    if (strcmp(hint,s_setup_message)) {
        snprintf(s_setup_message,sizeof(s_setup_message),"%s",hint);
        folio_gfx_fill_rect(fb(),(EpdRect){48,416,588,168},PAPER);
        paragraph(48,468,636,26,40,3,MUTED,s_setup_message);
        area.height=584-area.y;
    }
    if (wifi_submit_enabled()!=previously_enabled) {
        draw_wifi_submit();
        area.height=1192-area.y;
    }
    present_region(area);
}
static bool setup_tap(int x,int y) {
    if(s_view==VIEW_WIFI) {
        if(!wifi_list_enabled())return true;
        if(hit(setup_pair(984,false),x,y)){start_wifi_scan();return true;}
        if(hit(setup_pair(984,true),x,y)){s_wifi_manual=true;s_wifi_secured=false;s_wifi_name[0]=s_wifi_password[0]=0;s_wifi_keys=0;s_setup_message[0]=0;show_view(VIEW_WIFI_EDIT,true);return true;}
        int page=footer_hit(x,y);
        if(page==0&&s_wifi_page){--s_wifi_page;show_view(VIEW_WIFI,false);return true;}
        if(page==2&&(s_wifi_page+1)*6<s_wifi_count){++s_wifi_page;show_view(VIEW_WIFI,false);return true;}
        for(unsigned i=0;i<6;++i){size_t n=s_wifi_page*6+i;if(n<s_wifi_count && hit(wifi_row(i),x,y)) {
            snprintf(s_wifi_name,sizeof(s_wifi_name),"%s",s_wifi_items[n].ssid);
            edit_wifi_password();return true;}}
        return true;
    }
    if(s_view==VIEW_WIFI_EDIT) {
        char* field=s_wifi_manual?s_wifi_name:s_wifi_password;size_t cap=s_wifi_manual?sizeof(s_wifi_name):sizeof(s_wifi_password);
        if(!s_wifi_manual && s_wifi_saved && hit(setup_pair(1096,false),x,y)){
            if(folio_network_forget(s_wifi_name,s_setup_message,sizeof(s_setup_message))){
                s_wifi_saved=s_wifi_connected=false;
                s_wifi_secured=wifi_scan_requires_password(NULL);
                memset(s_wifi_password,0,sizeof(s_wifi_password));
                snprintf(s_setup_message,sizeof(s_setup_message),"已忘记此网络，其他网络不受影响。");
            }
            show_view(VIEW_WIFI_EDIT,false);return true;
        }
        if(hit(wifi_submit_rect(),x,y)) {
            if(!wifi_submit_enabled())return true;
            if(s_wifi_manual){edit_wifi_password();return true;}
            if(!folio_network_configure(s_wifi_name,s_wifi_password,s_setup_message,sizeof(s_setup_message)) || !folio_network_connect(s_setup_message,sizeof(s_setup_message))){show_view(VIEW_WIFI_EDIT,true);return true;}
            memset(s_wifi_password,0,sizeof(s_wifi_password));s_wifi_connected=false;s_wifi_connecting=true;s_setup_deadline=esp_timer_get_time()+35000000;
            snprintf(s_setup_message,sizeof(s_setup_message),"正在连接所选网络");show_view(VIEW_WIFI,true);return true;
        }
        for(unsigned i=0;i<31;++i)if(hit(catalog_key(i),x,y)) {
            bool enabled=wifi_submit_enabled();
            if (keyboard_edit(i,field,cap,&s_wifi_keys)) refresh_wifi_input(enabled);
            break;
        }
        return true;
    }
    if(s_view==VIEW_TIME) {
        int format=ui_segment_hit(TOGGLE_LEFT,CLOCK_FORMAT_Y,TOGGLE_WIDTH,2,x,y);
        if(hit((EpdRect){48,472,588,96},x,y)&&!s_clock_waiting){if(!folio_power_datetime(&s_clock_edit,s_settings.timezone_minutes))s_clock_edit=(struct tm){.tm_year=126,.tm_mon=0,.tm_mday=1};s_setup_message[0]=0;show_view(VIEW_TIME_EDIT,true);}
        else if(hit((EpdRect){48,592,588,96},x,y)&&!s_clock_waiting){
            if(folio_network_connect(s_setup_message,sizeof(s_setup_message))){s_clock_waiting=true;s_clock_ntp_started=false;s_setup_deadline=esp_timer_get_time()+35000000;snprintf(s_setup_message,sizeof(s_setup_message),"正在连接校时网络，请稍候。");}show_view(VIEW_TIME,false);
        } else if(format>=0){
            if (FOLIO_CLOCK_12H(&s_settings) == format) return true;
            if(!format)s_settings.reserved[0]&=(uint8_t)~0x10u;else s_settings.reserved[0]|=0x10u;
            setup_save(VIEW_TIME);
        }
        else {
            int direction=hit(timezone_step(-1),x,y) ? -1 : hit(timezone_step(1),x,y) ? 1 : 0;
            if(direction && timezone_step_enabled(direction)) {
                s_settings.timezone_minutes+=direction*30;
                setup_save(VIEW_TIME);
            }
        }
        return true;
    }
    if(s_view==VIEW_TIME_EDIT) {
        for(unsigned i=0;i<CLOCK_FIELDS;++i){
            int cy=clock_field_y(i);
            if(hit(ui_step_rect(cy,-1),x,y)){change_clock(i,-1);return true;}
            if(hit(ui_step_rect(cy,1),x,y)){change_clock(i,1);return true;}
        }
        if(hit(done_rect(),x,y)){uint32_t utc;
            if(!folio_clock_to_utc(&s_clock_edit,s_settings.timezone_minutes,&utc)||!folio_power_set_time(utc)){snprintf(s_setup_message,sizeof(s_setup_message),"时钟保存失败，请检查日期后重试。");show_view(VIEW_TIME_EDIT,true);}
            else {snprintf(s_setup_message,sizeof(s_setup_message),"时间已保存至设备。");show_view(VIEW_TIME,true);}}
        return true;
    }
    return false;
}
static void setup_time_received(bool saved) {
    if(!s_clock_waiting)return;
    ESP_LOGI(TAG,"Network clock saved to PMU: %d",saved);
    s_clock_waiting=s_clock_ntp_started=false;folio_network_cancel_time();
    snprintf(s_setup_message,sizeof(s_setup_message),saved?"已通过 Wi-Fi 同步并保存时间。":"已获取网络时间，但设备时钟保存失败，请重试。");
    (void)folio_network_stop();if(s_view==VIEW_TIME)show_view(VIEW_TIME,false);
}
static void refresh_setup(void) {
    // A visible clock is live, but a draft in TIME_EDIT belongs to the user.
    if(s_view==VIEW_TIME && s_font && folio_power_unix_time()/60!=s_time_clock_minute){
        int64_t idle=s_last_activity;
        folio_gfx_fill_rect(fb(), (EpdRect){328,8,324,96}, PAPER);
        draw_rail_clock();
        draw_time_card();
        present_region((EpdRect){48,8,604,440});
        s_last_activity=idle;
    }
    if(s_view==VIEW_WIFI && s_wifi_scanning) {
        if(folio_network_scan_result(s_wifi_items,16,&s_wifi_count)){s_wifi_scanning=false;snprintf(s_setup_message,sizeof(s_setup_message),"选择网络后输入密码");show_view(VIEW_WIFI,false);}
        else if(esp_timer_get_time()>s_setup_deadline){s_wifi_scanning=false;snprintf(s_setup_message,sizeof(s_setup_message),"扫描超时，请重新扫描。");show_view(VIEW_WIFI,false);}
    }
    // Continue watching after the first IP. Only transitions refresh the panel.
    if(s_view==VIEW_WIFI && (s_wifi_connecting || s_wifi_connected)) {
        folio_network_status_t state;folio_network_get_status(&state);
        if(state.connecting && !s_wifi_connecting)s_setup_deadline=esp_timer_get_time()+35000000;
        bool joining=!state.connected && state.connecting && esp_timer_get_time()<=s_setup_deadline;
        const char* joining_message=state.weak_signal?"信号弱，正在重试。请靠近路由器。":"正在连接所选网络";
        if(s_wifi_connected!=state.connected || s_wifi_connecting!=joining ||
           (joining && strcmp(s_setup_message,joining_message))) {
            s_wifi_connected=state.connected;s_wifi_connecting=joining;
            const char* message=state.connected?wifi_connected_message():joining?joining_message:
                !state.connecting && state.message[0]?state.message:"连接超时，请检查网络后重试。";
            snprintf(s_setup_message,sizeof(s_setup_message),"%s",message);
            int64_t idle=s_last_activity;show_view(VIEW_WIFI,false);s_last_activity=idle;
        }
    }
    if(!s_clock_waiting){s_clock_ntp_started=false;return;}
    folio_network_status_t state;folio_network_get_status(&state);
    if(!state.connected && !state.connecting){
        s_clock_waiting=s_clock_ntp_started=false;folio_network_cancel_time();
        snprintf(s_setup_message,sizeof(s_setup_message),"%s",state.message[0]?state.message:"Wi-Fi 连接中断，请重新连接后校时。");
        (void)folio_network_stop();if(s_view==VIEW_TIME)show_view(VIEW_TIME,false);return;
    }
    if(esp_timer_get_time()>s_setup_deadline){
        snprintf(s_setup_message,sizeof(s_setup_message),"%s",s_clock_ntp_started?"时间服务器未响应，请检查网络能否访问互联网。":"Wi-Fi 连接超时，尚未开始校时。");
        s_clock_waiting=s_clock_ntp_started=false;folio_network_cancel_time();(void)folio_network_stop();if(s_view==VIEW_TIME)show_view(VIEW_TIME,false);return;
    }
    if(!s_clock_ntp_started && state.connected){
        s_clock_ntp_started=folio_network_sync_time(s_setup_message,sizeof(s_setup_message));
        if(s_clock_ntp_started){s_setup_deadline=esp_timer_get_time()+65000000;snprintf(s_setup_message,sizeof(s_setup_message),"Wi-Fi 已连接，正在获取网络时间。");}
        else{s_clock_waiting=false;(void)folio_network_stop();}
        if(s_view==VIEW_TIME)show_view(VIEW_TIME,false);
    }
}
