#!/usr/bin/env python3
"""Combine native test renders and the UI spec into one offline reference."""
import base64
from html import escape
import json
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[2]
WIDTH, HEIGHT = 684, 1216

# Each annotation names a reference rectangle (x, y, w, h), then explains it.
# Only explicitly named, synthetic host samples are included in the guide.
BACK = ("返回热区", (32, 8, 96, 96), "箭头只画 32 × 32，点周围留白也能返回。")
NAV = ("根导航", (48, 1120, 588, 96), "三个 180 × 96 热区，间隔 24。当前入口加 24 × 4 底标。")
COUNT = ("单页计数", (48, 1096, 588, 80), "居中显示“共 N 项”，仅供阅读。列表为空时省略，超过一页时换成分页栏。")
PAGER = ("多页翻页", (48, 1096, 588, 96), "左右箭头的热区各为 160 × 112，从 y = 1080 开始。到首页或末页时相应箭头变浅。")
LIST_RULE = ("行间细线", (64, 342, 572, 1), "行高 96，步距 108。只在相邻两行之间画一条细线，最后一行留白。")
TABS = ("阅读页签", (48, 216, 588, 96), "每列宽 188，间隔 12。当前项用黑字和 96 × 5 短线。")
SAMPLE = ("字体与预览", (48, 328, 588, 152), "点整个样张进入字体选择。上方注明字体来源，例句按当前字号排版，宽度不足时换短句。")
STEP = ("独立步进器", (336, 504, 300, 88), "标签留在框外，数值居中，两端用 36 px 减号和加号。两条竖线各高 48。")
STEP_MINUS = ("减号热区", (332, 500, 96, 96), "点击减小字号。步进器的数值区只读，点击中间不改变数值。")
STEP_PLUS = ("加号热区", (540, 500, 96, 96), "每次增加 2。字号到 72 时加号变浅，继续点击不会写入。")
HOME = [
    ("继续阅读", (48, 152, 588, 288), "整块可点。封面 168 × 240，右侧优先留出两行书名。"),
    ("阅读时长", (48, 460, 588, 252), "今日与累计并列。统计图在两列数值下方，不额外套框。"),
    ("最近阅读", (48, 732, 588, 372), "最多三条。长作者名先省略，保留右侧进度。"), NAV]
SHELF_TOOLS = ("视图工具", (348, 112, 288, 96), "同一轮廓内放三个图标，搜索、封面和列表各宽 96。")
SHELF_BAR = ("分页栏", (48, 1016, 588, 72), "左右热区高 96，从 y = 1004 开始。页码只读。")
CENTER = ("打开菜单", (228, 405, 228, 405), "只占中间一格。其余区域按偏好分成左右半屏或上下半屏。")
FOOT = ("页脚", (0, 1160, 684, 56), "时间和电量居左，章节居中，页码或百分比居右。")
TOOLS = [
    ("工具面板", (32, 488, 620, 712), "若 y = 480 穿过文字，向上清除这行，面板位置保持不变。点上方原文返回阅读。"),
    ("阅读信息", (56, 504, 572, 119), "左侧为书名、页码和进度，右侧为本书累计阅读时长。下方细线与工具网格两端对齐。"),
    ("工具单元", (56, 640, 180, 128), "竖屏三列两行，间距 16。图标 44，文字 30，上下排列。横屏六个工具排成一行。")]
LOCAL_ACTIONS = ("本地书操作", (56, 944, 572, 96), "回到书架与刷新各宽 278，间隔 16，使用白底常规描边。")
RESUME = ("继续阅读", (56, 1064, 572, 112), "竖屏独占底行，白底配 3 px 黑框。")
POWER_TABS = ("显示与电源", (48, 216, 588, 96), "外观、电源各宽 288，底标与三页签相同。")
POWER = [BACK, POWER_TABS,
         ("全刷间隔", (336, 344, 300, 88), "页数与单位居中显示。下方空闲锁屏使用相同的步进器和触区。"),
         ("开机续读", (344, 570, 292, 84), "两个选项共用外框。点左侧标签反转开关，点关闭或开启指定结果。"),
         ("自动关机", (344, 722, 292, 84), "从锁屏开始计时。开关下方解释计时起点或关闭后的行为。"),
         ("关机时长", (48, 890, 588, 84), "三段各宽 196。关闭自动关机后保留选中框，文字变浅并停止响应。"),
         ("时间线", (48, 1046, 588, 100), "只读图示跟随上方设置。关闭自动关机时，时间线到锁屏为止。")]
WR_TOOLS = ("书架工具", (352, 92, 296, 96), "左侧图文按钮切换封面与列表，右侧进入账号页。")
WR_SEARCH = ("搜索入口", (48, 194, 588, 96), "全站搜书与搜书架共用一个外框。左右热区各宽 280，中间 28 px 留给分隔线，点这里不触发搜索。")
WR_LIST = ("书目行", (48, 302, 588, 112), "每页六行，缩图 66 × 90。分隔线从文字左侧开始。")
WR_JUMP = ("跳页热区", (208, 1080, 268, 112), "仅多页可跳转，点击页码区域输入目标页。")
TRANSFER_CARD = ("连接信息", (48, 235, 588, 325), "左侧列出设备热点和密码，右侧放二维码，底部提供当前网址。这里只展示模拟数据。")
TRANSFER_LOG = ("最近记录", (48, 708, 588, 368), "最近五条按时间倒序排列。文件名和结果在首行，大小和说明在下一行。")
TIME_FORMAT = ("时间格式", (344, 754, 292, 84), "24 小时与 12 小时共用外框，内框标出当前时制。")
TIME_ZONE = ("时区步进", (336, 864, 300, 88), "每步 30 分钟，支持 UTC−12 到 UTC+14。到边界时仅禁用越界方向。")
FILES = [BACK,
         ("可见范围", (448, 112, 188, 96), "按钮名说明点击后的状态。显示全部或收起内部文件时回到第一页。"),
         ("进入文件夹", (48, 240, 476, 96), "点图标或名称进入文件夹。与右侧详情按钮之间留 16 px 无响应区。"),
         ("文件夹详情", (540, 240, 96, 96), "设置图标配 68 × 64 白底小按钮，点击后进入管理页。"),
         LIST_RULE, COUNT]
CANCEL = ("取消", (48, 984, 588, 96), "取消和返回均不执行操作。")
CONFIRM = ("明确操作", (48, 1096, 588, 96), "写出对象或结果。主按钮只在提交条件满足时可用。")
CONFIRM_BODY = ("确认内容", (48, 280, 588, 512), "图标、问题、影响范围按顺序排列，后果写在可见区域内。")


def example(label, image, areas):
    return {"label": label, "image": image, "areas": areas}


def page(group, title, description, source, *examples):
    return dict(group=group, title=title, description=description, source=source, examples=examples)


def catalog():
    header = (ROOT / "main/folio_gfx.h").read_text(encoding="utf-8")
    icons = re.findall(r"^\s*(FOLIO_ICON_[A-Z_]+),", header.split("FOLIO_ICON_COUNT")[0], re.M)
    if not icons:
        raise ValueError("Missing folio_icon_t samples")
    labels = dict(BACK="返回", CHEVRON_LEFT="上一页", CHEVRON_RIGHT="进入 / 下一页",
                  GRID="网格", LIST="目录 / 列表", BOOK="阅读", BOOKMARK="书签", TYPE="字体",
                  SETTINGS="设置", REFRESH="刷新", POWER="电源", LOCK="锁屏", CHECK="已选",
                  PLUS="增加", MINUS="减少", CLOSE="关闭", HOME="首页", WIFI="无线网络",
                  SYNC="同步", BOOKMARK_ADD="添加书签", BOOKMARK_REMOVE="移除书签",
                  SEARCH="搜索", FOLDER="文件夹", FILE="文件", TRASH="删除", WARNING="警告",
                  IMAGE="图片", ACCOUNT="账号", DISPLAY="显示", LAYOUT="排版",
                  SHELF="书架", HOURGLASS="等待", CLOCK="时钟", CARD="存储卡", UPGRADE="固件升级",
                  COVER="书籍封面", TEXT_PAGE="阅读正文", OVERLAY="透明书封",
                  SPLIT_LR="左右半屏", SPLIT_TB="上下半屏")

    def icon_sheet(label, suffix, size):
        areas = [(labels[name.removeprefix("FOLIO_ICON_")],
                  (86 + i % 5 * 128 - size // 2, 104 + i // 5 * 144 - size // 2, size, size), name)
                 for i, name in enumerate(icons)]
        return example(label, "ui-icons" + suffix, areas)
    return [
        page("根页面", "首页", "让读者先找到上次读到的地方。三个模块共用一条左边线，模块之间留 20 px。",
             "folio_home.inc · draw_home",
             example("热力图", "28-home-heatmap", HOME),
             example("柱状图", "30-home-bars", HOME),
             example("长书名", "34-home-long-title", HOME),
             example("无记录", "27-home-empty", [
                 ("首次引导", HOME[0][1], "把继续阅读替换成前往书架，保持入口位置。"), *HOME[1:]])),
        page("根页面", "本地书架", "封面和列表使用不同的密度。书目之间用空白或细线分组，整项都能打开。",
             "folio_ui.inc · draw_library",
             example("封面", "01-library-grid", [SHELF_TOOLS,
                 ("书目热区", (48, 248, 172, 340), "每页六本，列步距 208，行步距 376。"),
                 ("封面", (54, 248, 160, 240), "等比适配，保留书封四角。"), SHELF_BAR, NAV]),
             example("列表", "02-library-list", [SHELF_TOOLS,
                 ("书目行", (48, 232, 588, 96), "每页七本，步距 110，缩图 48 × 72。"), SHELF_BAR, NAV]),
             example("空书架", "24-library-empty", [
                 ("重新扫描", (174, 704, 336, 96), "说明支持的格式和目录，再提供恢复操作。"), NAV])),
        page("根页面", "设置", "行首图标和标题说明去向，右侧保留当前值。锁屏和关机独立成组。",
             "folio_ui.inc · draw_system",
             example("入口列表", "13-system", [
                 ("设置行", (48, 232, 588, 96), "五行每行下移 112，整行可点。"),
                 ("行首图标", (72, 264, 32, 32), "标题从 x = 128 开始，行尾箭头为 24 × 24。"),
                 ("锁屏", (48, 936, 282, 96), "与关机等宽，之间留 24。关机需单独确认。"), NAV])),
        page("阅读", "正文", "正文使用用户的阅读偏好。轻点注释、选文的处理优先于菜单和翻页。",
             "folio_ui.inc · draw_reader",
             example("页码", "03-reading", [CENTER, FOOT]),
             example("百分比", "86-reading-chapter-percent-underlined", [CENTER, FOOT]),
             example("隐藏页脚", "89-reading-text-only", [CENTER,
                 ("底部留白", (0, 1192, 684, 24), "关闭状态栏后，正文重排，底部留 24。")]),
             example("插图", "weread-illustration", [CENTER])),
        page("阅读", "阅读菜单", "菜单上方保留正文。六个常用工具排列在阅读信息下方，文字操作与继续阅读分开。所有按钮保持白底。",
             "folio_ui.inc · draw_tools",
             example("本地书", "04-reading-menu", [*TOOLS, LOCAL_ACTIONS, RESUME]),
             example("已加书签", "reading-menu-marked", [*TOOLS,
                 ("移除书签", (448, 640, 180, 128), "已加书签时，原位置加粗描边，图标和文字切换为移除。"),
                 LOCAL_ACTIONS, RESUME]),
             example("微信读书", "wr-menu", [*TOOLS,
                 ("三列操作", (56, 944, 572, 96), "回到书架、刷新、我的笔记三列等宽，与上方工具列对齐。"),
                 ("我的笔记", (448, 944, 180, 96), "进入本书笔记。横屏时与继续阅读并排。"), RESUME])),
        page("阅读", "目录与书签", "目录和书签共用无框列表，每页七行。单页显示项数，多页显示分页栏，空列表只给出引导。",
             "folio_ui.inc · draw_contents",
             example("目录", "07-contents", [BACK,
                 ("当前章节", (48, 240, 588, 96), "序号居中于 x = 84，标题从 x = 128 开始。当前章节在标题下方加“正在阅读”。"),
                 LIST_RULE, COUNT]),
             example("数字小节", "105-numbered-sections-toc", [BACK,
                 ("小节标题", (48, 348, 588, 96), "纯数字小节保留所属章节名，用间隔号连接，让小节号与左列序号易于区分。"), COUNT]),
             example("书签", "05-bookmarks", [BACK,
                 ("定位", (48, 240, 476, 96), "点击序号或文字回到书签位置。右侧预留 16 px 无响应区。"),
                 ("删除热区", (540, 240, 96, 96), "点击进入删除确认页，取消后保留书签。"),
                 ("删除按钮", (568, 256, 68, 64), "32 px 图标居中，2 px 描边，圆角 8。按钮右边缘与列表右边缘对齐。"), COUNT]),
             example("无书签", "25-bookmarks-empty", [BACK,
                 ("空状态", (48, 404, 588, 252), "图标宽 80，标题字号 38，说明字号 26。引导读者在阅读菜单添加书签。")]),
             example("进度样张", "08-progress", [BACK,
                 ("定位刻度", (40, 432, 604, 96), "主机直接调用现有渲染页。当前菜单没有独立跳转入口。"),
                 ("进度步进", (48, 600, 588, 104), "每项宽 138。到两端时，对应方向的步进禁用。"), CONFIRM])),
        page("偏好", "阅读与排版", "三个页签共用标题栏。调整数值后及时更新样张，保存失败时给出提示。",
             "folio_ui.inc · draw_settings",
             example("排版", "09-typography", [BACK, TABS, SAMPLE, STEP,
                 ("字重", (48, 948, 588, 96), "字体支持调节时显示步进器，字重固定时给出只读提示。"),
                 ("首行缩进", (344, 1078, 292, 84), "两个选项等宽，内框标记当前值，点击左侧标签可反转开关。")]),
             example("最大字号", "typography-max", [SAMPLE, STEP, STEP_MINUS, STEP_PLUS]),
             example("左右翻页", "reading-turn-horizontal", [TABS,
                 ("翻页区域", (48, 388, 588, 96), "两个图文选项各宽 294，示意图标 50。先选轴向，再选择翻到下一页的半屏。"),
                 ("下一页", (344, 513, 292, 84), "左右半屏对应左侧或右侧，点击选项指定下一页的位置。"),
                 ("晃动翻页", (344, 710, 292, 84), "下方说明操作方向或传感器状态。"),
                 ("翻页动画", (48, 958, 588, 184), "两行各三段，每段宽 196。六个选项共用一个选中状态。")]),
             example("上下翻页", "reading-turn-vertical", [TABS,
                 ("上下半屏", (342, 388, 294, 96), "示意图跟随轴向改变，中央仍保留菜单区域。"),
                 ("下一页", (344, 513, 292, 84), "切换为上下半屏后，下一页位置改为上半屏或下半屏。")]),
             example("阅读显示", "85-reader-display-settings", [TABS,
                 ("底部状态", (344, 339, 292, 84), "点开关标签可反转状态。显示方式和计算范围只响应右侧选项。"),
                 ("文字下划线", (48, 744, 588, 84), "直线与虚线直接展示线型。"),
                 ("下划线深浅", (48, 905, 588, 84), "线样沿用正文灰阶，浅、中、深均配文字。"),
                 ("阅读方向", (48, 1066, 588, 84), "四个方向各宽 147，触区高度统一为 96。")]),
             example("隐藏状态栏", "88-reader-status-hidden-setting", [TABS,
                 ("已关闭", (344, 339, 146, 84), "关闭底部状态后正文重新排版。"),
                 ("显示偏好", (344, 451, 292, 196), "显示方式和计算范围的选择仍保留。")])),
        page("偏好", "字体", "字体名和状态分两行，当前字体在右侧打勾。下载或修复用独立小按钮，操作与选择分开。",
             "folio_ui.inc · resource_row",
             example("含 TF 卡字体", "11-fonts", [BACK,
                 ("字体名称", (48, 240, 588, 96), "名称与状态都从 x = 64 起排，字号分别为 32 和 22。"), LIST_RULE,
                 ("下载热区", (470, 348, 166, 96), "使用整行高度，热区左侧留 16 px 无响应区。"),
                 ("下载按钮", (492, 368, 144, 56), "白底、2 px 描边、圆角 8。修复按钮与下载按钮同尺寸。"),
                 ("TF 卡字体", (48, 672, 588, 96), "直接显示文件名，第二行标明来源。"), COUNT]),
             example("设备字体", "26-fonts-native", [BACK,
                 ("可下载字体", (48, 348, 588, 96), "未安装的字体在名称下方注明状态，右侧放下载按钮。"), LIST_RULE, COUNT]),
             example("临时回退", "173-native-resource-fallback", [BACK,
                 ("当前字体", (48, 240, 588, 96), "实际使用的字体标明临时回退，保留用户原来的选择。"),
                 ("勾选", (588, 272, 32, 32), "当前字体与选中图片共用勾选位置。"),
                 ("原选择", (48, 456, 588, 96), "已记住的字体暂未加载时，允许从右侧重新下载。"), COUNT])),
        page("偏好", "壁纸与透明书封", "关机壁纸与透明书封共用图片列表。选择图片后查看预览，返回列表时可以直接看到当前选项。",
             "folio_ui.inc · draw_wallpapers",
             example("壁纸", "113-wallpapers-list", [BACK,
                 ("已选图片", (48, 240, 588, 96), "选中项保留文件名、来源与大小。右侧勾选标记与字体页对齐。"), LIST_RULE, COUNT]),
             example("无壁纸", "111-wallpapers-empty", [BACK,
                 ("图片要求", (48, 404, 588, 476), "列出上传目录、图片格式、尺寸上限和未选图时使用的默认画面。")]),
             example("透明书封", "overlay-selected", [BACK,
                 ("当前书封", (48, 348, 588, 96), "选择透明 PNG 后叠加在锁屏正文上。"),
                 ("取消书封", (48, 996, 588, 76), "仅在已有选择时出现。取消后保留正文，按钮与底部分页热区分开。"), COUNT]),
             example("无书封", "overlay-empty", [BACK,
                 ("上传提示", (48, 404, 588, 418), "给出透明 PNG 上传目录、推荐尺寸和大小上限。没有图片时保留阅读正文。")]),
             example("时钟预览", "103-clock-lock-preview", [
                 ("时间与日期", (48, 144, 588, 280), "沿用当前时制。轻点预览返回外观设置。"),
                 ("底部提示", (48, 1104, 588, 80), "图标、状态与操作提示沿中心线对齐。")])),
        page("偏好", "显示与电源", "普通操作和持久选择分别用不同的标记。关闭开关时解释下方选项为何变浅。",
             "folio_home.inc · draw_home_settings / folio_ui.inc · draw_power_settings",
             example("外观", "29-home-chart-setting", [POWER_TABS,
                 ("图表选择", (48, 388, 588, 96), "热力图和条形图各宽 294。缩略示意与名称水平排列。"),
                 ("预览锁屏", (448, 512, 188, 96), "标题右侧直接预览当前锁屏画面。"),
                 ("锁屏样式", (48, 608, 588, 140), "三段各宽 196，图标 56，名称置于图标下方。"),
                 ("预览关机", (448, 844, 188, 96), "预览入口与锁屏组对齐。"),
                 ("关机样式", (48, 940, 588, 140), "书籍封面、阅读正文、图片壁纸三选一。")]),
             example("选图入口", "overlay-settings", [POWER_TABS,
                 ("选择透明书封", (48, 748, 588, 96), "整行进入选图页。使用透明书封时提示未选图会保留正文。"),
                 ("选择关机壁纸", (48, 1080, 588, 96), "整行进入壁纸列表，右侧标明支持 PNG 和 JPG。")]),
             example("电源", "10-preferences", POWER),
             example("自动关机开启", "123-auto-shutdown-enabled", POWER),
             example("自动关机关闭", "124-auto-shutdown-disabled", POWER)),
        page("联网与反馈", "微信读书登录", "登录提示紧邻二维码，验证码输入与提交状态同步。所有登录样张来自主机模拟，实机隐私页面禁止抓屏。",
             "folio_weread_ui.inc · draw_weread",
             example("扫码登录", "57-weread-qr-login", [BACK,
                 ("扫码区域", (122, 290, 440, 440), "让二维码独占中间区域，周围留出白边。"),
                 ("登录须知", (48, 786, 588, 244), "细线分隔二维码和风险说明，警示图标与标题并排。"),
                 ("重新获取", (48, 1096, 588, 96), "刷新图标和文字在白底描边按钮中居中，请求进行中禁用。")]),
             example("验证码输入中", "126-weread-otp-three", [BACK,
                 ("验证码", (48, 328, 588, 88), "四位数字按格显示，未填满时提交按钮保持浅色。"),
                 ("数字键盘", (48, 440, 588, 432), "数字、清空和退格与跳页输入共用键盘。"), CONFIRM]),
             example("验证码已填满", "58-weread-otp", [BACK,
                 ("验证码", (48, 328, 588, 88), "四位填满后禁用数字键，保留清空和退格。"),
                 ("提交验证码", (48, 1096, 588, 96), "填写完整后恢复常规描边，点击提交。")]),
             example("账号管理", "extra-account", [BACK,
                 ("重新登录", (48, 286, 588, 152), "标题和说明分两行，整行进入确认页。"),
                 ("退出登录", (48, 446, 588, 152), "说明将清除本机登录信息，并在下方注明会保留的内容。")])),
        page("联网与反馈", "云书架", "优先显示书名和作者，封面缺失时保留位置。搜索结果和书架各自记住本次开机的视图。",
             "folio_weread_ui.inc · wr_draw_shelf",
             example("封面", "extra-grid", [WR_TOOLS, WR_SEARCH,
                 ("首个书目", (48, 320, 176, 320), "封面 164 × 212，底部书名最多两行。"), PAGER, WR_JUMP]),
             example("列表", "59-weread-cloud-shelf", [WR_TOOLS, WR_SEARCH, WR_LIST,
                 ("刷新书架", (416, 984, 220, 96), "刷新图标与文字并排，左侧留给藏书数量和同步提示。"), PAGER, WR_JUMP]),
             example("搜索结果", "extra-store", [
                 ("修改搜索", (48, 194, 588, 96), "保留上次输入的书名或作者。"), WR_LIST,
                 ("加载更多", (416, 984, 220, 96), "仅在还有结果时提供。")]),
             example("跳页", "extra-jump", [
                 ("页码输入", (48, 260, 588, 148), "页头显示当前页和总页数，横线上方显示输入值。越界时提示重新输入。"),
                 ("数字键", (48, 440, 188, 96), "横向三列，最后一行是清空、0、退格。"),
                 ("跳转", (48, 1096, 588, 96), "空值与越界页不可提交。")])),
        page("联网与反馈", "搜索输入", "切换搜索范围时保留关键词。选字期间不发请求，输入完成后才能提交。",
             "folio_wr_search_ui.inc · wr_search_draw",
             *[example(label, image, [
                 ("搜索范围", (48, 232, 138, 84), "四个范围各宽 138，间距 12。"),
                 ("输入框", (48, 338, 588, 90), "内容区从 x = 118 开始，左侧预留搜索图标。"),
                 ("输入模式", (48, 440, 164, 76), "候选词和标点在键盘上方，就地刷新。"),
                 ("提交", (48, 1096, 588, 96), "按钮名称体现是否需要联网。")])
               for label, image in [("拼音", "wr-catalog-ime"), ("已选字", "wr-catalog-ready")]]),
        page("联网与反馈", "输入与笔记", "共用键盘和光标。隐私页面只展示主机生成的测试样张。",
             "folio_manage_ui.inc · draw_keyboard",
             example("本地查找", "44-catalog-search", [BACK,
                 ("筛选", (48, 232, 588, 84), "三个选项共用外框，内框标出当前筛选条件。"),
                 ("排序", (48, 332, 588, 180), "两行各两段，四个排序方式中只选一个。"),
                 ("输入框", (48, 528, 588, 88), "长输入保留完整字符与末尾光标。"),
                 ("字母键盘", (24, 640, 636, 404), "分隔线与字母共用基线，切换模式不移动功能键。")]),
             example("网络密码", "73-wifi-password", [BACK,
                 ("输入区", (48, 264, 588, 144), "加密网络密码不足 8 字节时不可连接。开放网络可留空。"), CONFIRM]),
             example("已保存网络", "83-wifi-saved-password", [BACK,
                 ("忘记网络", (48, 1096, 282, 96), "已保存密码时左侧提供独立操作。"),
                 ("连接", (354, 1096, 282, 96), "连接按钮保留在右侧，两个按钮间隔 24。")]),
             example("我的笔记", "wr-notebook", [BACK,
                 ("笔记行", (48, 238, 588, 136), "首行标明类型与同步状态，下方显示摘要。")]),
             example("空白想法", "extra-validation", [BACK,
                 ("想法输入", (48, 244, 588, 184), "未完成拼音选字或只含空格时，保留草稿并禁用保存。"), CONFIRM])),
        page("联网与反馈", "同步进度", "先对照本机和云端位置，再明确选择同步方向。阅读时长和笔记分别操作。",
             "folio_wr_sync_ui.inc · wr_sync_draw",
             example("位置对照", "63-weread-sync", [
                 ("上传本机进度", (48, 804, 280, 96), "先进入确认流程，返回不提交。"),
                 ("从云端继续读", (356, 804, 280, 96), "明确位置来自云端。"),
                 ("阅读时长", (48, 944, 280, 96), "次级入口用标题、摘要和箭头。"),
                 ("刷新云端进度", (48, 1096, 588, 96), "无框文字动作，保留完整触区。")])),
        page("联网与反馈", "确认与错误", "确认页把对象、后果和取消路径放在同一屏。失败时说明数据是否保留。",
             "folio_ui.inc · draw_confirmation",
             example("删除书签", "06-bookmark-confirm", [BACK, CONFIRM_BODY, CANCEL, CONFIRM]),
             example("关机", "14-shutdown-confirm", [BACK, CONFIRM_BODY, CANCEL, CONFIRM]),
             example("失败提示", "15-error", [BACK,
                 ("错误说明", (48, 280, 588, 624), "最多六行解释原因、恢复方式和数据状态。"),
                 ("知道了", (48, 1096, 588, 96), "回到调用方指定的页面。")])),
        page("系统管理", "系统设置", "沿用设置首页的五个独立入口，右侧展示当前状态。重新扫描书架单独放在下方，与首页锁屏、关机按钮对齐。",
             "folio_manage_ui.inc · draw_device",
             example("系统设置", "43-device-tools", [BACK,
                 ("Wi-Fi", (48, 232, 588, 96), "入口左侧放 32 px 图标，右侧显示未连接、连接中或已连接。每行步距 112。"),
                 ("日期与时间", (48, 344, 588, 96), "右侧摘要反映当前使用的 12 或 24 小时制。"),
                 ("文件管理", (48, 456, 588, 96), "有卡时注明起始位置为 TF 卡根目录。"),
                 ("存储空间", (48, 568, 588, 96), "显示可用容量。无卡或查询失败时显示对应状态。"),
                 ("固件升级", (48, 680, 588, 96), "版本号与其他摘要共用右边线 x = 564，箭头独立对齐。"),
                 ("网络提示", (48, 808, 588, 64), "居中说明传书与同步结束后会关闭 Wi-Fi。"),
                 ("重新扫描书架", (48, 936, 588, 96), "图标与文字间隔 16，组合居中，保留独立白底描边。")])),
        page("系统管理", "网络与时间", "网络条目用细线分隔。时间格式使用分段选项，时区和手动时间复用排版页的独立步进器。",
             "folio_setup.inc · draw_time",
             example("Wi-Fi", "72-wifi-networks", [BACK,
                 ("连接提示", (48, 232, 588, 88), "固定显示连接状态、操作引导或失败原因。"),
                 ("网络条目", (48, 336, 588, 96), "每页六项，名称下方显示加密状态与信号强度。相邻行使用细线分隔。"),
                 ("重新扫描", (48, 984, 282, 96), "扫描或连接期间禁用网络选择、扫描和手动输入。"),
                 ("手动输入", (354, 984, 282, 96), "先输入网络名称，再进入密码页。"), COUNT]),
             example("24 小时制", "74-time", [BACK,
                 ("当前时间", (48, 240, 588, 208), "时分和日期上下排列。"),
                 ("手动设置", (48, 472, 588, 96), "进入五个独立步进器组成的编辑页。"),
                 ("联网校时", (48, 592, 588, 96), "同步期间两项设置操作变浅。"), TIME_FORMAT, TIME_ZONE]),
             example("12 小时制", "75-time-12h", [BACK,
                 ("时段与日期", (72, 364, 540, 56), "12 小时制将时段与日期放在同一行。"), TIME_FORMAT, TIME_ZONE]),
             example("手动设置", "76-time-manual", [BACK,
                 ("年份", (336, 256, 300, 88), "年、月、日、时、分五行步距 112。点击各自的减号或加号直接调整，数值循环切换。"),
                 ("日期", (336, 480, 300, 88), "改变年份或月份后，若当前日期超出当月天数，自动调整到月末。"),
                 ("小时", (336, 592, 300, 88), "手动设置一律使用 24 小时制。"),
                 ("保存时间", (48, 1096, 588, 96), "点击后写入设备时钟，返回则放弃本次修改。")])),
        page("系统管理", "文件与存储", "把进入文件夹和管理文件夹分开。删除与格式化都需确认，取消后保留数据。",
             "folio_manage_ui.inc · draw_files",
             example("文件列表", "49-files", [*FILES,
                 ("文件详情", (48, 456, 588, 96), "普通文件整行进入详情，右端仅放箭头。")]),
             example("显示全部", "91-files-all", FILES),
             example("详情", "50-file-details", [BACK,
                 ("文件信息", (48, 256, 588, 448), "名称、路径与大小分别排版。")]),
             example("删除确认", "51-delete-confirm", [BACK, CANCEL, CONFIRM]),
             example("存储空间", "46-storage", [BACK,
                 ("分类", (48, 444, 588, 404), "灰阶图例配合名称和数值，仍能直接读出各类大小。"),
                 ("浏览文件", (48, 984, 588, 96), "常用入口使用 3 px 黑框。"),
                 ("格式化", (48, 1096, 588, 96), "常规描边进入两次确认流程。")]),
             example("格式化提醒", "47-format-warning", [BACK, CANCEL, CONFIRM]),
             example("最后确认", "48-format-confirm", [BACK, CANCEL, CONFIRM])),
        page("系统管理", "无线传书", "连接步骤、接收进度和最近记录从上到下排列。样张使用模拟热点与地址，实机传书页面禁止抓屏。",
             "folio_manage_ui.inc · draw_transfer",
             example("设备热点", "45-transfer", [BACK, TRANSFER_CARD,
                 ("网页二维码", (388, 301, 210, 192), "连接热点后扫码打开传书页面，也可以输入下方网址。"),
                 ("无传输记录", (48, 775, 588, 257), "给出空状态和离开传书页后的网络提示。"),
                 ("完成传书", (48, 1096, 588, 96), "仅有设备热点时，底部按钮占整行。")]),
             example("接收中", "163-transfer-progress", [BACK, TRANSFER_CARD,
                 ("接收进度", (48, 632, 588, 6), "百分比与细进度条同步，右侧保留累计文件数。"), TRANSFER_LOG,
                 ("停止传书", (48, 1096, 588, 96), "传输期间改用常规描边，页头标明退出将停止传书。")]),
             example("校验中", "164-transfer-validating", [BACK,
                 ("校验状态", (48, 574, 588, 64), "接收完成后提示正在校验，保存结果在最近记录中显示。"), TRANSFER_LOG]),
             example("局域网", "165-transfer-lan-history", [BACK, TRANSFER_CARD,
                 ("局域网地址", (72, 496, 540, 62), "网址和二维码随所选网络切换，左侧保留备用热点信息。"), TRANSFER_LOG,
                 ("切换地址", (48, 1096, 288, 96), "设备已接入局域网时可切换地址，按钮名标明点击后的网络。"),
                 ("完成传书", (348, 1096, 288, 96), "与地址切换等宽，间隔 12。")])),
        page("系统管理", "固件升级", "区分检查、下载与安装。按钮状态反映当前可执行的操作，以下均为模拟界面。",
             "folio_online_ui.inc · draw_online_update",
             example("手动检查", "190-online-idle-ui-mock", [BACK,
                 ("更新来源", (48, 216, 588, 96), "两列页签间隔 12，在线检查仅手动触发。"), CONFIRM]),
             example("可下载", "198-online-available-ui-mock", [BACK,
                 ("重新检查", (354, 984, 282, 96), "有下载或安装操作时再显示单独的检查入口。"), CONFIRM]),
             example("下载中", "199-online-downloading-ui-mock", [
                 ("传输进度", (72, 884, 540, 6), "显示百分比，取消过程中不重复提交。")])),
        page("组件库", "控件状态", "主机组合样张，仅用于比较控件。实际页面须区分根导航与子页返回。",
             "test_ui_preview.c · preview_ui_components",
             example("原生样张", "ui-components", [
                 TABS, SAMPLE, STEP, STEP_MINUS, STEP_PLUS,
                 ("开关", (344, 622, 292, 84), "ui_toggle · 每段热区 146 × 96，白底细外框，两段之间留一条短竖线。"),
                 ("已选项", (350, 740, 135, 72), "ui_segment_cell · 当前项使用 3 px 黑色内框，距外沿 6 px，圆角 6。"),
                 ("图文操作", (48, 840, 282, 96), "icon_label · 图文相隔 16，组合居中。"),
                 ("普通操作", (48, 952, 188, 96), "action · 2 px 常规描边，32 px 黑字。"),
                 ("禁用操作", (248, 952, 188, 96), "action_state · 字和边框同时变浅，提交也要拦截。"),
                 ("主操作", (448, 952, 188, 96), "action · 3 px 黑框，内部保持白色。"), NAV])),
        page("组件库", "线性图标", "选择图标查看枚举名。可切换尺寸和墨色，打开原图检查实际笔画。各档均由固件独立绘制。",
             "folio_gfx.c · folio_gfx_icon",
             icon_sheet("64 px", "", 64), icon_sheet("24 px", "-24", 24),
             icon_sheet("32 px", "-32", 32), icon_sheet("44 px", "-44", 44),
             icon_sheet("次级", "-muted", 32), icon_sheet("禁用", "-disabled", 32)),
    ]

def inline(text):
    """The spec uses plain paragraphs, inline code and six-digit gray swatches."""
    parts = escape(text).split("`")
    rendered = []
    for i, part in enumerate(parts):
        if i % 2:
            if re.fullmatch(r"#[0-9A-Fa-f]{6}", part):
                rendered.append(f'<i class="swatch" style="background:{part}"></i>')
            part = f"<code>{part}</code>"
        rendered.append(part)
    return "".join(rendered)


def manual(markdown):
    """Render the project's small Markdown subset without extra CI packages."""
    lines = iter(markdown.splitlines())
    toc, body = [], []
    for line in lines:
        if not line:
            continue
        if line.startswith("## "):
            section = f"section-{len(toc) + 1}"
            toc.append(f'<a href="#{section}">{escape(line[3:])}</a>')
            body.append(f'<h2 id="{section}">{escape(line[3:])}</h2>')
        elif line.startswith("# "):
            body.append(f"<h1>{escape(line[2:])}</h1>")
        elif line.startswith("### "):
            body.append(f"<h3>{escape(line[4:])}</h3>")
        elif line.startswith("```"):
            block = []
            for row in lines:
                if row == "```":
                    break
                block.append(row)
            body.append('<pre><code>' + escape("\n".join(block)) + '</code></pre>')
        elif line.startswith("|"):
            def cells(row, tag):
                return "<tr>" + "".join(f"<{tag}>{inline(c.strip())}</{tag}>"
                                       for c in row.strip("|").split("|")) + "</tr>"
            body.append('<div class="table"><table><thead>' + cells(line, "th") + "</thead><tbody>")
            if not re.fullmatch(r"[ |:-]+", next(lines)):
                raise ValueError(f"Missing table header below {line}")
            for row in lines:
                if not row:
                    break
                body.append(cells(row, "td"))
            body.append("</tbody></table></div>")
        elif line.startswith("- [ ] "):
            body.append(f'<label class="check"><input type="checkbox"><span>{inline(line[6:])}</span></label>')
        elif line.startswith("- "):
            body.append(f'<p class="bullet">{inline(line[2:])}</p>')
        else:
            body.append(f"<p>{inline(line)}</p>")
    return "\n".join(toc), "\n".join(body)


def design_values(spec):
    """Export the native numeric definitions and check the documented palette."""
    source = (ROOT / "main/folio_ui.inc").read_text(encoding="utf-8")
    values = dict(re.findall(r"^#define\s+(\w+)\s+(0x[\da-fA-F]+|\d+)\s*$", source, re.M))
    layout = {key: int(values[key], 0) for key in ("GUTTER", "UI_RADIUS", "LIST_TOP", "LIST_ROW")}
    palette = {}
    for key in ("INK", "MUTED", "UI_BORDER", "RULE", "PAPER"):
        value = int(values[key], 0)
        gray = value >> 4
        color = f"0x{value:02X}"
        preview = "#" + f"{gray * 17:02X}" * 3
        row = rf"`{key}`\s*\|\s*`{color}`\s*\|\s*`{preview}`"
        if not re.search(row, spec):
            raise ValueError(f"Update docs/UI设计规范.md: {key} = {color} ({preview})")
        palette[key] = dict(firmware=color, gray4=gray, preview=preview)
    return dict(canvas_px=[WIDTH, HEIGHT], layout_px=layout, palette=palette)


def build(directory, version):
    pages = catalog()
    images = {}
    for item in pages:
        for state in item["examples"]:
            key = state["image"]
            data = (directory / f"{key}.png").read_bytes()
            if data[:8] != b"\x89PNG\r\n\x1a\n" or struct.unpack_from(">II", data, 16) != (WIDTH, HEIGHT):
                raise ValueError(f"Expected a native portrait PNG for {key}")
            for name, (x, y, w, h), _ in state["areas"]:
                if not (0 <= x < x + w <= WIDTH and 0 <= y < y + h <= HEIGHT):
                    raise ValueError(f"Out-of-bounds annotation in {key}: {name}")
            images[key] = "data:image/png;base64," + base64.b64encode(data).decode("ascii")

    spec = (ROOT / "docs/UI设计规范.md").read_text(encoding="utf-8")
    reference = dict(version=version, **design_values(spec), annotated_pages=pages)
    (directory / "ui-reference.json").write_text(
        json.dumps(reference, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    toc, body = manual(spec)
    template = Path(__file__).with_suffix(".html").read_text(encoding="utf-8")
    content = json.dumps(dict(pages=pages, images=images), ensure_ascii=False).replace("<", "\\u003c")
    html = template.replace("{{VERSION}}", escape(version)).replace("{{CONTENTS}}", toc)
    html = html.replace("{{MANUAL}}", body).replace("{{CATALOG}}", content)
    output = directory / "ui-guide.html"
    output.write_text(html, encoding="utf-8")
    print(f"UI design guide: {len(pages)} groups, {len(images)} samples, {output}")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("Usage: preview_design_guide.py preview_directory version")
    build(Path(sys.argv[1]), sys.argv[2])
