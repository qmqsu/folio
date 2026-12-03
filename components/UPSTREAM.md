# 官方板级组件

此目录中的 `read_pico`、`read_pico_pmu`、`epdiy`、`e0470_epaper_waveform`、`cst836u`、`sc7a20h`、`fca9555`、`sy7636a`、`pwm_audio` 与 `continuous_du` 来自思维重置官方演示固件仓库：

- 上游：https://github.com/MindReset/read_pico_firmware
- 固定基线：`6a247cc94420b85c650b32a6b2c063a360070eee`
- 获取日期：2026-10-26
- 上游整体许可证：Apache-2.0；`epdiy` 子目录单独采用 LGPL-3.0-or-later。

源文件按上游保留，未将官方 `main/` 应用、页面、阅读器或资源复制进来。每个组件原有的许可证文件保留在该组件目录中。若修改上游组件，应在修改文件中注明变更，并在本文件记录。

2026-12-03，Folio 在 `sc7a20h/sc7a20h.c` 和 `sc7a20h/include/sc7a20h.h` 增加单次 I²C 连读三轴的接口，供竖屏摇动翻页按固定周期采样。原有带状态位的读取接口继续提供给板级诊断使用。

同日，1.0.2 在 `read_pico` 中复用开机探测流程，允许阅读时重试未就绪的加速度计。`sc7a20h_check_sampling` 读取芯片 CTRL1，与驱动保存的配置核对，供阅读器在采样意外停止后恢复。
