#include "net/folio_weread_duration.h"

// Position, time and personal notes are independent, user-initiated operations.
static unsigned s_wr_aux;
static char s_wr_upload[192];
static bool s_wr_remove_note, s_wr_private_note;

static void wr_clock_text(char out[24],uint32_t seconds) {
    snprintf(out,24,"%02lu:%02lu:%02lu",(unsigned long)(seconds/3600),
        (unsigned long)(seconds/60%60),(unsigned long)(seconds%60));
}
// Hours may have more than two digits. Always leave the label its own column.
static int wr_number_size(const char* value, int size, int available) {
    while (size > 20 && text_width(size,value) > available) size-=2;
    return size;
}

// Separate only a final, complete percentage. A chapter can contain middle dots.
static void wr_location(int y,const char* source,const char* position) {
    char chapter[sizeof(s_wr_status.local_position)];
    snprintf(chapter,sizeof(chapter),"%s",position);
    const char delimiter[]=" · ";
    char* split=NULL;
    for(char* p=chapter;(p=strstr(p,delimiter))!=NULL;p+=sizeof(delimiter)-1)split=p;
    if(split){
        const char* suffix=split+sizeof(delimiter)-1;
        const size_t prefix=sizeof("约 ")-1;
        const char* digits=!strncmp(suffix,"约 ",prefix)?suffix+prefix:suffix;
        size_t n=strspn(digits,"0123456789");
        if(n && n<=3 && !strcmp(digits+n,"%")){
            *split=0;
            right_label(636,y,wr_number_size(suffix,42,212),INK,suffix);
        }
    }
    label(48,y,408,26,MUTED,source);
    wr_paragraph(48,y+64,636,34,46,2,INK,wr_text_or(chapter,"暂无位置信息"));
}

static bool wr_has_sync_tools(void) {
    return s_wr_status.time_available || s_wr_reader_path[0];
}
static void wr_sync_entry(EpdRect r,const char* title,const char* detail,bool enabled) {
    label(r.x,r.y+36,r.x+r.width-40,30,enabled?INK:RULE,title);
    label(r.x,r.y+80,r.x+r.width,24,MUTED,detail);
    if(enabled)icon((EpdRect){r.x+r.width-24,r.y+12,24,24},FOLIO_ICON_CHEVRON_RIGHT,MUTED);
}
static void wr_sync_draw(void) {
    wr_location(302,"本机位置",s_wr_status.local_position);
    rule_at(48,458,588,RULE);
    wr_location(522,"微信读书",s_wr_status.cloud_position);
    rule_at(48,678,588,RULE);
    const char* message=s_wr_status.sync_notice==FOLIO_WR_NOTICE_POSITION?s_wr_status.message:"";
    wr_paragraph(48,731,636,25,36,2,MUTED,*message?message:"上传前可再次核对。使用云端位置会在本机打开对应章节。");
    wr_btn(wr_left(804),"上传本机进度",s_wr_status.sync_local && !s_wr_status.busy);
    wr_btn(wr_right(804),"从云端继续读",s_wr_status.sync_cloud && !s_wr_status.busy);
    if(wr_has_sync_tools()){
        char clock[24],summary[52];
        wr_clock_text(clock,s_wr_status.pending_seconds);
        snprintf(summary,sizeof(summary),"待传 %s",clock);
        const char* time_hint=!s_wr_status.time_available?"暂不可用":
            s_wr_status.time_locked?"上次提交待核对":!s_wr_status.time_enabled?"未开启记录":
            s_wr_status.pending_seconds?summary:"已开启记录";
        wr_sync_entry(wr_left(944),"阅读时长",time_hint,s_wr_status.time_available);
        wr_sync_entry(wr_right(944),"同步笔记",s_wr_upload[0]?"有一条待确认":"划线和想法",true);
        rule_at(48,1072,588,RULE);
    }
    wr_link(done_rect(),"刷新云端进度",!s_wr_status.busy);
}
static void wr_sync_tap(int x,int y) {
    if(s_wr_status.busy || s_wr_status.state!=FOLIO_WR_SYNC)return;
    if(s_wr_status.time_available && hit(wr_left(944),x,y))s_wr_aux=1;
    else if(wr_has_sync_tools() && hit(wr_right(944),x,y))s_wr_aux=2;
    else if(s_wr_status.sync_local && hit(wr_left(804),x,y))s_wr_confirm=4;
    else if(s_wr_status.sync_cloud && hit(wr_right(804),x,y)){
        folio_weread_command(FOLIO_WR_USE_CLOUD,0,NULL);return;
    }else if(hit(done_rect(),x,y)){
        folio_weread_command(FOLIO_WR_CHECK_SYNC,0,NULL);return;
    }else return;
    show_view(VIEW_WEREAD,false);
}

static bool wr_time_sendable(void) {
    return s_wr_status.time_available && s_wr_status.time_enabled && s_wr_status.time_ready &&
        !s_wr_status.time_locked && s_wr_status.pending_seconds && !s_wr_status.busy;
}
static void wr_time_draw(void) {
    char clock[24];
    label(48,294,358,28,MUTED,"本机待上传");
    right_label(636,294,26,INK,!s_wr_status.time_available?"暂不可用":
        s_wr_status.time_enabled?"记录已开启":"记录已关闭");
    wr_clock_text(clock,s_wr_status.pending_seconds);
    label(48,410,636,wr_number_size(clock,92,588),INK,clock);
    rule_at(48,459,588,RULE);
    label(48,534,300,28,MUTED,"云端本书累计");
    wr_clock_text(clock,s_wr_status.cloud_total_seconds);
    if(s_wr_status.cloud_time_available)right_label(636,534,wr_number_size(clock,42,320),INK,clock);
    else right_label(636,534,29,MUTED,"未返回");
    label(48,627,300,28,MUTED,"待核对");
    wr_clock_text(clock,s_wr_status.uncertain_seconds);
    right_label(636,627,wr_number_size(clock,42,320),s_wr_status.uncertain_seconds?INK:MUTED,clock);
    rule_at(48,678,588,RULE);
    const char* message=s_wr_status.time_recheck?"已收到回执，云端累计还没增加。提交后两分钟内可再次核对。":
        s_wr_status.time_locked?"上次提交未核实，本次登录已暂停上传本书时长。请在手机上核对。":
        s_wr_status.sync_notice==FOLIO_WR_NOTICE_TIME && s_wr_status.message[0]?s_wr_status.message:
        !s_wr_status.time_available?"本机记录暂不可用，请检查账号和存储卡。":
        !s_wr_status.time_enabled?"开启后，本机会记录这本书的有效阅读时间，离线阅读也会计入。":
        wr_time_sendable()?"两端位置一致。每段最多 30 秒，可一次确认最多 5 分钟。":
        !s_wr_status.pending_seconds?"还没有新的阅读时长。回到书中继续阅读即可累计。":
        !s_wr_status.cloud_time_available?"云端没有返回本书累计时长，请稍后再核对。":
        "暂时无法上传。请先核对两端阅读位置，确认进度一致。";
    wr_paragraph(48,744,636,28,43,3,INK,message);
    label(48,902,636,24,MUTED,s_wr_status.uncertain_seconds?"重新核对只查询云端，不会重传待核对时长。":
        "时长按时、分、秒显示。只有确认后才会上传。");
    wr_btn(wr_left(964),s_wr_status.time_enabled?"关闭记录":"开启记录",s_wr_status.time_available);
    wr_btn(wr_right(964),"上传时长",wr_time_sendable());
    if(s_wr_status.time_recheck)wr_btn(done_rect(),"重新核对",true);
    else wr_link(done_rect(),"重新核对",true);
}

static EpdRect wr_note_review_rect(void) {return (EpdRect){48,956,588,96};}
static void wr_notes_draw(void) {
    const bool pending=s_wr_upload[0]!=0;
    label(48,297,636,27,MUTED,"微信读书到本机");
    label(48,374,636,42,INK,"我的划线和想法");
    const bool result=s_wr_status.sync_notice==FOLIO_WR_NOTICE_NOTES && s_wr_status.message[0];
    wr_paragraph(48,447,636,28,44,3,result?INK:MUTED,result?s_wr_status.message:
        "下载当前账号在这本书里的笔记。本机尚未提交的内容会保留。");
    rule_at(48,592,588,RULE);
    label(48,661,636,27,MUTED,"本机到微信读书");
    label(48,735,636,36,INK,!pending?"逐条选择笔记":s_wr_remove_note?"待删除的云端笔记":
        s_wr_private_note?"待上传的私密想法":"待上传的划线");
    wr_paragraph(48,802,636,27,42,3,MUTED,pending?
        "只处理刚才选择的这一条。请在下一步核对操作，再决定是否继续。":
        "回到阅读菜单，打开「我的笔记」，选中要同步的划线或想法。每条都需单独确认。");
    if(pending)wr_btn(wr_note_review_rect(),s_wr_remove_note?"核对删除操作":"核对上传内容",true);
    wr_btn(done_rect(),"下载我的笔记",true);
}
static void wr_aux_draw(void) {
    if(s_wr_aux==1)wr_time_draw();
    else wr_notes_draw();
}
static void wr_aux_tap(int x,int y) {
    if(s_wr_status.busy || s_wr_status.state!=FOLIO_WR_SYNC)return;
    if(s_wr_aux==1){
        if(hit(wr_left(964),x,y) && s_wr_status.time_available)s_wr_confirm=s_wr_status.time_enabled?8:7;
        else if(hit(wr_right(964),x,y) && wr_time_sendable())s_wr_confirm=9;
        else if(hit(done_rect(),x,y))folio_weread_command(FOLIO_WR_CHECK_SYNC,0,NULL);
        else return;
    }else{
        if(s_wr_upload[0] && hit(wr_note_review_rect(),x,y))s_wr_confirm=10;
        else if(hit(done_rect(),x,y))folio_weread_command(FOLIO_WR_PULL_NOTES,0,NULL);
        else return;
    }
    show_view(VIEW_WEREAD,false);
}

static bool wr_time_multiple(void) {
    return s_wr_status.pending_seconds>FOLIO_WR_TIME_CHUNK;
}
static bool wr_can_confirm_sync(unsigned op) {
    if (s_wr_status.state!=FOLIO_WR_SYNC || s_wr_status.busy) return false;
    if (op==4) return s_wr_status.sync_local;
    if (op==10) return s_wr_aux==2 && s_wr_upload[0];
    if (s_wr_aux!=1 || !s_wr_status.time_available) return false;
    if (op==7) return !s_wr_status.time_enabled;
    if (op==8) return s_wr_status.time_enabled;
    return op==9 && wr_time_sendable();
}
static void wr_confirm_extra(void) {
    const unsigned op=s_wr_confirm;
    const bool enabled=wr_can_confirm_sync(op);
    const char* title=op==4?"用本机位置更新云端？":op==7?"开启本书时长记录？":
        op==8?"关闭本书时长记录？":op==9?"上传本次阅读时长？":
        s_wr_remove_note?"删除云端笔记？":s_wr_private_note?"上传这条想法？":"上传这条划线？";
    const char* submit=op==4?"确认上传进度":op==7?"确认开启":op==8?"确认关闭":
        op==9?"确认上传时长":s_wr_remove_note?"确认删除云端笔记":"确认上传笔记";
    label(48,330,636,43,INK,title);
    if(op==4){
        wr_location(442,"当前云端位置",s_wr_status.cloud_position);
        rule_at(48,598,588,RULE);
        wr_location(664,"将使用的本机位置",s_wr_status.local_position);
        label(48,900,636,25,MUTED,"上传后会重新读取微信读书进度进行核对。");
    }else if(op==9){
        char clock[24],detail[160];
        uint32_t seconds=folio_weread_duration_batch(s_wr_status.pending_seconds);
        wr_clock_text(clock,seconds);
        label(48,480,636,wr_number_size(clock,90,588),INK,clock);
        wr_clock_text(clock,s_wr_status.pending_seconds-seconds);
        if(seconds<s_wr_status.pending_seconds)
            snprintf(detail,sizeof(detail),"分段上传 %lu 秒，剩余 %s 留在本机。",(unsigned long)seconds,clock);
        else if(wr_time_multiple())
            snprintf(detail,sizeof(detail),"分段上传全部 %lu 秒，或只传前 30 秒。",(unsigned long)seconds);
        else snprintf(detail,sizeof(detail),"本次将上传全部待传时长，共 %lu 秒。",(unsigned long)seconds);
        wr_paragraph(48,568,636,29,46,2,INK,detail);
        rule_at(48,672,588,RULE);
        wr_paragraph(48,746,636,27,43,4,MUTED,wr_time_multiple()?
            "分段上传时，每段最多 30 秒。核对成功后等 30 秒再传下一段。可随时取消，未核实的时长不会重发。":
            "上传后会核对本书云端累计。若无法确认这笔时长，设备将单独保留，不会自动重发。");
    }else{
        const char* detail=op==7?"从现在起，只记录本书的有效阅读时间。离线阅读也会计入。":
            op==8?"本机将停止累计这本书的阅读时间。已保存的待上传时长会保留。":
            s_wr_remove_note?"将从微信读书删除刚才选中的笔记。手机和其他设备也会受到影响。":
            s_wr_private_note?"将所选想法和引文提交给微信读书，并请求仅自己可见。":
            "将选中的原文和对应位置提交给微信读书，随后读回核对。";
        const char* note=op==7?"记录保存在本机。只有你手动确认后，设备才会上传时长。":
            op==8?"此操作不会更改微信读书已有的累计时长。":
            s_wr_remove_note?"取消可保留云端笔记，本机待处理的操作不会提交。":
            s_wr_private_note?"无法保证实际可见范围，请勿上传敏感内容。":
            "只上传这一条划线，不会同时上传其他笔记。";
        wr_paragraph(48,445,636,33,55,4,INK,detail);
        rule_at(48,676,588,RULE);
        wr_paragraph(48,754,636,28,46,4,MUTED,note);
    }
    wr_link(wr_secondary(),"取消",true);
    if(op==9 && wr_time_multiple()){
        wr_btn(wr_left(1096),"只传 30 秒",enabled);
        wr_btn(wr_right(1096),"分段上传",enabled);
    }else wr_btn(done_rect(),submit,enabled);
}
static void wr_submit_extra(unsigned confirmation,bool multiple) {
    if(!wr_can_confirm_sync(confirmation))return;
    if(confirmation==10){
        if(folio_weread_command(FOLIO_WR_PUSH_NOTE,0,s_wr_upload))s_wr_upload[0]=0;
    }else if(confirmation==7)folio_weread_command(FOLIO_WR_ENABLE_TIME,0,NULL);
    else if(confirmation==8)folio_weread_command(FOLIO_WR_DISABLE_TIME,0,NULL);
    else if(confirmation==9)
        folio_weread_command(FOLIO_WR_UPLOAD_TIME,multiple?folio_weread_duration_batch(s_wr_status.pending_seconds):0,NULL);
    show_view(VIEW_WEREAD,false);
}
