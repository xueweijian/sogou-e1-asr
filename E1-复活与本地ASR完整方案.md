# 搜狗 E1 录音笔 · 复活与本地实时 ASR 完整方案

> 调研日期：2026-12-05 ｜ 基于社区 10+ 开源仓库 + 拆解报告 + 真机实测数据交叉验证
> 核心结论：**这台设备不需要"刷机"，需要的是"接管"。**

---

## 0. 一句话结论

E1 是 **RK3308（4×Cortex-A35 / ARM64 / 512MB RAM / 32GB eMMC）跑 Linux 4.4 的 A/B 双槽设备**，原厂藏了 ADB 开关且 **shell 直接是 root**。你想要的"本地 sherpa 边录边出字"，**软件上完全可行，但算力上卡在临界线**——所以最优解不是豪赌刷机，而是：

**先零风险接管（不刷机）→ 实测 RTF 决定架构 → 本机流式跑得动就上，跑不动就切"USB 麦克风 / WiFi 推流"混合架构（体验反而更好）。**

---

## 1. 硬件真相（社区真机实锤，非猜测）

| 项目 | 规格 | 可信度 |
|---|---|---|
| **SoC** | Rockchip **RK3308**，4×Cortex-A35 @1.2–1.3GHz，ARMv8，**无 GPU / 无 NPU** | 真机 `/proc/device-tree/model` 多源一致 |
| 批次 | 部分机器为 **RK3308B Rev-B**（codec 需内核补丁） | 单源，待自测 |
| **RAM** | **512MB DDR3**（系统可见 492–510MB，CMA 8MB） | 真机实测 |
| **Flash** | **32GB eMMC**（HS200 8-bit） | 一致 |
| 原厂系统 | Linux **4.4.143** + Buildroot 2018.02 + **glibc 2.26** + Qt 5.9.4 | 真机实测 |
| 屏幕 | **1.54" 320×320 触控**，DRM/KMS（`/dev/fb0` 是假帧缓冲，LVGL 可直写） | 分辨率一致；驱动 IC 两说（ST7796S vs RGB DPI），待实测 |
| 触摸 | ST1633i（`st1232` 驱动，i2c2@0x55）或 st16xx（@0x36）——**待实测** | 冲突 |
| **麦克风** | **8 麦 PDM 阵列**：2×哈曼 10mm 指向麦（顶部，**ch6/ch7**）+ 6×全向硅麦；ALSA `hw:2,0`，PCM `8c48kmic`，8ch/48k/S32_LE | 真机实测 |
| WiFi/BT | Realtek **RTL8723DS**（SDIO + UART4）；部分机器 eFuse 空白导致 BT 极差 | 多源一致 |
| PMIC/电池 | RK816（含电量计）；**2100mAh**，原厂录音 10h | 一致 |
| USB | Type-C，**OTG 仅外设模式**；ADB 关=`2207:0001`(MTP)，ADB 开=`2207:0011` | 真机 lsusb |
| 实体键 | REC / MARK / STOP + 5 个 SARADC 按键 + 电源键；**FN+VOLUP = 恢复出厂（别乱按）** | DTS 可溯源 |

**分区布局**（`/dev/block/by-name/`）：`uboot` 2MB ｜ `trust` 2MB ｜ `misc` 1MB ｜ `boot_a/b` 各 20MB ｜ `system_a/b` 各 400MB squashfs ｜ `oem` 63MB ｜ `userdata` 1GB ｜ `sdcard` ~28GB（**是 eMMC 内部分区，不是物理卡**）。

---

## 2. 官方与社区现状

**官方已彻底退出**：2024-03-30 宣布停服，**2024-05-30 23:59 关闭全部服务器**（云转写/同传/App 全废）。E1 本地录音仍可用，但云能力永远回不来。2025 年搜狗曾提供有偿回购（E1 365 元），被消费者吐槽过低。

**社区在 2026-11 集中爆发**，GitHub 上已有 10+ 个直接适用 E1 的仓库：

| 仓库 | ★ | 定位 | 对你的价值 |
|---|---|---|---|
| [dkworld123/Sogou-E1-Open](https://github.com/dkworld123/Sogou-E1-Open) | 7 | **最完整工具集 + 生态索引**：L0 导出 → L1 Ubuntu chroot → L2 双 App 分槽 → L3 改 system_b | ⭐ 首选入口 |
| [chopinshown/sogouE1](https://github.com/chopinshown/sogouE1) | 0 | Qt Quick + ALSA，**WiFi RTP 8ch 实时音频桥到 PC**（Mac/Win Python 桥），Wiener 降噪 ~6.3dB | ⭐ 实时 ASR 最有用 |
| [rossihwang/freE1](https://github.com/rossihwang/freE1) | 3 | LVGL 9.2.2 替换 App：48k/24bit、1h 分段、断电恢复、HTTP 导出、WiFi 配置；10h 连录 0 xrun | ⭐ 录音底座 |
| [Hermes-Language/E1_Research](https://github.com/Hermes-Language/E1_Research) | 6 | 硬件研究报告（Display/Audio/Connect/Denoise + `extracted.dts`） | ⭐ 资料库 |
| [taweili/e1ctl](https://github.com/taweili/e1ctl) | 2 | Go 单文件：adb 控制 + HTTP API + Win/Linux GUI + 同步 + 校时 | ⭐ PC 端配套 |
| [seabird000/yinloo](https://github.com/seabird000/yinloo) | 18 | macOS 菜单栏：USB/WiFi 同步 → 本机 sherpa-onnx（Paraformer/X-ASR）→ 纪要 | 仅 macOS |
| [gitee Auto_Action/sougou_e1](https://gitee.com/Auto_Action/sougou_e1) | — | Debian 12 chroot 外挂：Vosk 离线识别（**E1 唯一端侧 ASR 实测：加载 3.7s、解码 11.2s/句**）、Argos 翻译、QML 注入原厂菜单 | ⭐ 唯一性能数据 |
| [zjm54321/sougo-e1-system](https://github.com/zjm54321/sougo-e1-system)（SogouOS） | 0 | Debian 13 + 内核 6.12 + UAC2 麦 + RAUC OTA，**今天刚建仓**，重写 GPT | ⚠️ 现阶段别碰 |
| Hermes-Language/Armbian_E1、build_e1、u-boot | 5/0/0 | 整机换 Armbian（WIP，仅打通 ALSA） | 参考 |
| B站 @大弦嘈嘈 固件 | — | Buildroot 底包 + 小智 AI + **SenseVoice 本地转写（闭源，无性能数据）** | 情报 |
| B站 2026-11-27 | — | RK3308 无 GPU 点亮 **Android 8.1 / LineageOS 15.1** | 猎奇向 |

---

## 3. 认知纠偏：你要的不是"刷机"

这是本次调研最重要的发现，直接决定方案风险等级：

| 你的设想 | 现实 |
|---|---|
| "找第三方固件刷进去" | ❌ 社区固件要么不成熟（SogouOS 今日建仓、重写 GPT），要么闭源（B站固件）。**刷整机 = 最高风险、最低收益** |
| "需要 root" | ✅ **已经有了**。设置 → 关于本机 → 连点「MAC 地址」→ 开发者模式 → 打开 adb，`adb shell id` 返回 `uid=0(root)` |
| "要替换系统" | ❌ 原厂 Buildroot 内核已驱动好屏/触摸/8麦/WiFi/BT/电源管理，**自己换内核要重移植全部驱动，收益极低** |
| "改造" | ✅ 正解是：**chroot 一个 Debian/Ubuntu 到 `/mnt/sdcard`，用原厂内核跑你的用户态程序**。删目录即完全复原 |

**原厂留了三个"合法后门"**，社区方案全部基于它们：

1. **ADB root shell**（`/etc/init.d/S50usbdevice` 启动 adbd）
2. **App 覆盖槽位**：`inittab` → `SogouLunchProbe.sh` → `SogouLunch.sh` → **若存在 `/userdata/system/SogouE1` 就 exec 它**，否则跑原厂。删掉该文件立刻回原厂。
3. **A/B 双槽**：`updateEngine --misc=other --reboot` 切槽，失败自动回滚（uboot `libavb_ab` 递减 tries_remaining 兜底）。

> 换句话说：**这台设备天生就是为"被改造"设计的，只是搜狗没告诉你。**

---

## 4. 动手前铁律：备份（不可跳过）

设备贵重，且社区已有人「自己写分区表 → 卡 logo」变砖。**以下操作 100% 可逆，但必须先备份。**

```bash
# ① 开 adb 后，全分区 dd 到 PC（约 1.1GB，几分钟）
for p in uboot trust misc boot_a boot_b system_a system_b oem userdata; do
  adb shell "dd if=/dev/block/by-name/$p of=/mnt/sdcard/$p.img bs=1M"
  adb pull /mnt/sdcard/$p.img ./backups/
done
# ② GPT 表头（LBA0-33，含 IDB，绝不外传）
adb shell "dd if=/dev/mmcblk0 of=/mnt/sdcard/gpt.img bs=1M count=1"
adb pull /mnt/sdcard/gpt.img ./backups/
# ③ 校验 + 双份存放（PC + 独立 U 盘）
md5sum ./backups/*.img > ./backups/md5.txt
```

**同时记录**：`cat /proc/cmdline`、`/proc/version`、`adb devices -l`、`sha256sum /usr/bin/SogouE1`、`cat /proc/device-tree/model`、`ls -la /oem`。

**五条绝对禁忌**（全部来自真实翻车）：
- ❌ **不动 GPT / parameter / IDB**（LBA 34..0x1FFF）→ 卡 logo
- ❌ **不手改 `misc`**（3 份 AvbABData + CRC32）→ 只走 `updateEngine`
- ❌ **不动 `boot_b` 的 PARTUUID** → uboot 按槽自动替换
- ❌ **不用新工具链动态链接** → glibc 2.26 `symbol not found`，一律全静态
- ❌ **不用 WiFi adb 做切槽等关键操作** → 省电掉线，「以为发了其实没发」

**救砖四层**（稳妥度递减）：删文件回原厂 → `updateEngine` 切槽 → `adb reboot loader` + rkdeveloptool 写回 → 拆机短接 eMMC CLK↔GND 进 MaskROM（**后两层社区仅推导，未实跑**）。

---

## 5. 三条改造路线对比

| | L0 零侵入 | **L1 chroot（推荐）** | L3 换系统 |
|---|---|---|---|---|
| 做法 | 只用 adb 导录音 | Debian/Ubuntu arm64 解压到 `/mnt/sdcard`，bind mount dev/proc/sys 后 chroot | 重打包 system_b / 整机 Armbian / SogouOS |
| 改动 | 无 | 只写 userdata | 改只读分区 / 重写 GPT |
| 可逆性 | 完全 | `rm -rf` 即复原 | 需 dd 回写，有窗口期 |
| 能否跑 sherpa | ❌ | ✅ | ✅ |
| 变砖风险 | 零 | **极低** | 中～高 |
| 适合 | 只想抢救录音 | **你** | 玩家 / 等社区成熟 |

**结论：走 L1。** 400MB 的 `system_b` 塞不下完整发行版（Ubuntu 22.04 就 1.45GB），所以社区主流也是 chroot 到 28GB 的 `sdcard` 分区。

---

## 6. 推荐总体架构（分层）

```
┌─────────────────────────────────────────────────────┐
│ 第 5 层  字幕 UI（320×320）                          │
│   LVGL 直写 fb0（freE1 已验证）或 Qt5 QML 注入原厂    │
├─────────────────────────────────────────────────────┤
│ 第 4 层  ASR 引擎（决策分水岭）                       │
│   ① 本机 sherpa-onnx 流式（RTF 达标才启用）           │
│   ② 混合：UAC/WiFi 推流 → 主机转写 → 字幕回传         │
├─────────────────────────────────────────────────────┤
│ 第 3 层  音频管线                                    │
│   ALSA hw:2,0 8ch/48k → 取 ch6/ch7 → 重采样 16k mono │
│   → Silero VAD 门控 → ASR                           │
│   ⚠ 原始 WAV 始终独立落盘，ASR 永不进入关键路径       │
├─────────────────────────────────────────────────────┤
│ 第 2 层  运行环境                                    │
│   chroot Debian 12 arm64（/mnt/sdcard/e1linux）       │
│   原厂 4.4.143 内核继续驱动一切外设                   │
├─────────────────────────────────────────────────────┤
│ 第 1 层  接管与回滚                                  │
│   adb root → 备份 → /userdata/system/SogouE1 覆盖槽  │
├─────────────────────────────────────────────────────┤
│ 第 0 层  数据抢救（最先做）                           │
│   导出 /userdata/databases/E1-DATA.db + /mnt/sdcard WAV│
└─────────────────────────────────────────────────────┘
```

**核心设计原则（专业录音设备的标准做法）**：
> **录音与识别彻底解耦。** 原始 48k/8ch WAV 永远优先写盘，ASR 只是音频流的一个"旁路消费者"。识别崩了、模型错了、过热降频了——录音一个字节都不能少。这是录音笔的第一性原理。

---

## 7. 阶段 0：数据抢救（30 分钟）

在做任何改造前，先把已有录音弄出来——**这是设备上唯一不可再生的东西**。

```bash
# 录音索引
adb pull /userdata/databases/E1-DATA.db ./rescue/
# 音频本体（WAV 原始 + *_denoise.mp3 降噪副本）
adb pull /mnt/sdcard/ ./rescue/sdcard/
```

数据库表 `record_table` 记录了时间戳、文件名、时长。注意 **RTC 出厂从未校准，所有时间都是 2019-10-02 起**，别信文件名时间。

---

## 8. 阶段 1：开 ADB + 全盘备份（30 分钟）

1. 录音笔：设置 → 通用 → 关于本机 → **连续点击「MAC 地址」7 次** → 开发者模式打开
2. 基本设置 → **adb 打开**
3. USB 连电脑，笔上解锁并接受主机 RSA key
4. `adb devices -l` 应显示 `2207:0011`；`adb shell id` 应返回 `uid=0(root)`
5. 执行第 4 节的完整备份
6. **验证可回连**：`adb reboot` 后再 `adb devices` 确认 adbd 仍在

> Git Bash 下记得 `export MSYS_NO_PATHCONV=1`，否则 `/mnt/sdcard` 会被转成 Windows 路径。

---

## 9. 阶段 2：chroot 环境（1 小时）

```bash
# 在 PC 上准备 Debian 12 arm64 rootfs（或直接用 Sogou-E1-Open 的脚本）
adb push debian12-arm64-rootfs.tar.gz /mnt/sdcard/
adb shell
mkdir -p /mnt/sdcard/e1linux && cd /mnt/sdcard/e1linux
tar xf ../debian12-arm64-rootfs.tar.gz
mount --bind /dev dev && mount --bind /proc proc && mount --bind /sys sys
mount --bind /mnt/sdcard mnt/sdcard        # 让 chroot 内能访问音频备份
chroot . /bin/bash
```

**注意事项**：
- 原厂 glibc 2.26，chroot 内是 Debian 12 的 glibc 2.36，**没问题**（chroot 内自带全套库）
- 但如果要在**原厂环境**直接跑二进制，必须 `--static` 或用 Bootlin `aarch64--glibc--stable-2018.02` 工具链
- Qt 首启若报 `Failed to create dumb buffer` → 先 `echo 3 > /proc/sys/vm/drop_caches`（CMA 只有 8MB）
- 需要开机自启：把挂载脚本放进 `/userdata/system/SogouE1`（一个 shell 包装器），或走 L3 注入 `/etc/init.d/S98_e1linux`

---

## 10. 阶段 3：ASR 基准测试（**整个方案的分水岭**）

**这是你必须亲自做的一步。** 社区目前**没有任何 RK3308 端侧 sherpa 的公开 RTF 数据**，所有"能不能跑"都是推算。花 30 分钟实测，胜过看十篇分析。

### 10.1 装 sherpa-onnx（用官方预编译静态包，别自己编）

```bash
# chroot 内
cd /opt && mkdir sherpa && cd sherpa
# 从 https://github.com/k2-fsa/sherpa-onnx/releases 下最新
#   sherpa-onnx-<version>-linux-aarch64-static.tar.bz2
tar xf sherpa-onnx-*-linux-aarch64-static.tar.bz2
# 预编译 onnxruntime 是 glibc 2.17 基线，Debian 12 直接能用
```

### 10.2 候选模型（按优先级）

| 优先级 | 模型 | int8 体积 | 说明 |
|---|---|---|---|
| **①** | [`streaming-zipformer-small-ctc-zh-int8-2025-04-01`](https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-streaming-zipformer-small-ctc-zh-int8-2025-04-01.tar.bz2) | **单文件 25MB** | CTC 单模型无 joiner，内存最省，官方文档 RTF 0.038（桌面），**首选实测** |
| **②** | [`streaming-zipformer-zh-14M-2023-02-23`](https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-streaming-zipformer-zh-14M-2023-02-23.tar.bz2) | enc 21MB + dec 1.8MB + join 1.7MB | README 明确标注 **"Suitable for Cortex A7"**，树莓派 4B 实测 RTF 0.7–0.9 |
| ③ | `streaming-zipformer-multi-zh-hans-2023-12-12` | enc 67MB | 多方言，中等档，前两个跑不动再试 |
| ❌ | `streaming-paraformer-bilingual-zh-en` | 包 999MB | 解码器 68MB，512MB 内存**不可行** |
| ❌ | `zipformer-bilingual-zh-en-2023-02-20` | enc 174MB | 不可行 |

### 10.3 测试脚本（记 RTF + RSS + 温度）

```bash
#!/bin/sh
# bench.sh —— 30 分钟浸泡测试
MODEL=/opt/sherpa/models/small-ctc-zh-int8
BIN=/opt/sherpa/sherpa-onnx/bin

for T in 1 2 4; do
  echo "=== threads=$T ==="
  /usr/bin/time -v $BIN/sherpa-onnx \
    --tokens=$MODEL/tokens.txt \
    --encoder=$MODEL/encoder.int8.onnx \
    --decoder=$MORL/decoder.int8.onnx \
    --joiner=$MODEL/joiner.int8.onnx \
    --num-threads=$T \
    /opt/sherpa/test.wav 2>&1 | grep -E 'Elapsed|Maximum resident'
done

# 温度与频率
cat /sys/class/thermal/thermal_zone0/temp
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq
```

### 10.4 判定标准

| 指标 | 通过线 | 说明 |
|---|---|---|
| **RTF** | **< 0.7** | >0.7 意味着说 10 秒话要等 7 秒以上，体验崩塌 |
| **RSS** | < 300MB | 系统总可用 492MB，必须给 UI 和录音留余量 |
| **30min 温度** | < 80°C | 超过必降频，RTF 再恶化 20–40% |
| **稳定性** | 30min 无 xrun / OOM | — |

**四条全过 → 走 11 节本机方案。任一条不过 → 走 12 节混合方案（不丢人，体验反而更好）。**

> 预判：按树莓派 4B（4×A72@1.5G）RTF 0.7–0.9 反推，A35 单核约为 A72 的 1/3，**E1 大概率落在 RTF 0.6–1.5 区间**，即"勉强能跑但不稳"。所以请务必做混合方案的预案。

### 10.5 更精确的参照：helix-agent 端侧横评（2026-10）

目前唯一一份测量严谨的公开端侧 ASR 横评来自 [`dollarser/helix-agent`](https://github.com/dollarser/helix-agent)：OnePlus 6T（骁龙 845，**A75 @ 2.8GHz**）上 sherpa-onnx 双线程 greedy，10 模型 × 31 段 363 秒，按真实音频时间喂入。A35@1.3GHz 相对 A75@2.8GHz：频率差 2.15×，顺序双发射 vs 乱序三发射，综合单核差距约 **5–7 倍**，取 6× 折算：

| 模型 | 权重 | 6T 实测 RTF | **E1 折算 RTF** | 中文 CER | 判定 |
|---|---|---|---|---|---|
| Zipformer 中文 14M | 29.5 MB | 0.080 | **≈ 0.48** | 22.6% | ✅ 最安全 |
| **Zipformer Small CTC 中文** | 25.1 MB | 0.094 | **≈ 0.56** | **16.6%** | ✅ **首选** |
| Zipformer 小型中英双语 | 57.4 MB | 0.110 | ≈ 0.66 | 16.6% | ✅ 需中英混说时选 |
| Moonshine 中文 Tiny | 30.8 MB | 0.200 | ≈ 1.20 | — | ⚠ 临界 |
| SenseVoice INT8 | 228.5 MB | 0.250 | ≈ 1.50 | 11.4% | ❌ 离线模型无增量输出 + 内存爆 |
| Whisper Tiny ONNX INT8 | 98.8 MB | 0.233 | ≈ 1.40 | **44%** | ❌ 中文幻觉严重 |
| Vosk Small 中文 | 65.1 MB | 0.515 | ≈ 3.10 | — | ❌ |
| Streaming Paraformer 中英 | 226.2 MB | 0.357 | ≈ 2.14 | — | ❌ |

> ⚠ **E1 折算值是推算非实测**，仅用于排除明显不可行的选项。真正确定必须上机 benchmark。

**内存预算**（502MB 可用）：内核+Buildroot+WiFi 栈 ~150MB ｜ LVGL UI ~15MB ｜ 8ch PDM DMA ~10MB ｜ **可用于 ASR 的余量 ~320MB** → **模型权重必须 < 60MB**。

**关键洞察**：Small CTC 中文 CER 16.6% 与双语小模型持平，但体积只有一半——这是实时层的最佳平衡点。最终稿质量靠「第二遍精修」（PC 端 SenseVoice CER 11.4%）拉上去。

**前端处理比换模型更划算**：原厂音频链路是 16kHz 语音目标 + 0.9–4.5kHz 提 3–7dB + 7.5kHz 硬切（−19.7dBFS RMS），freE1 是平直的 −31.7dBFS。**补语音预设 + Wiener 降噪的收益可能超过换大模型**。另外 **热词注入（hotwords）零额外内存**，是被低估的准确率杠杆。

---

## 11. 阶段 4A：本机 sherpa-onnx 落地（基准达标时）

### 11.1 最小可用链路

```bash
# 官方自带 ALSA 采集 + 流式识别，零代码
$BIN/sherpa-onnx-alsa \
  --encoder=... --decoder=... --joiner=... --tokens=... \
  --num-threads=2 \
  --device-name="hw:2,0"          # PDM 8ch
```

但 `hw:2,0` 是 8ch/48k，直接喂模型不行。需要**音频预处理**：

```bash
# 取 ch6/ch7（顶部指向麦主对）→ 混单声道 → 重采样 16k
arecord -D hw:2,0 -f S32_LE -r 48000 -c 8 -t raw | \
  ffmpeg -f s32le -ar 48000 -ac 8 -i - \
    -af "pan=mono|c0=0.5*c6+0.5*c7" -ar 16000 -f s16le - | \
  $BIN/sherpa-onnx-microphone --stdin ...
```

> **坑**：44.1kHz 下 ch6/ch7 恒为 0，必须 48k 采集。ch6/ch7 对方向不敏感，暂不能做 DOA。

### 11.2 参数调优（针对 512MB / 4×A35）

| 参数 | 建议值 | 理由 |
|---|---|---|
| `num-threads` | **2** | 留 2 核给录音/UI，避免全核满载发热 |
| 解码 | `greedy_search` | 比 modified_beam_search 省 30–50% CPU |
| VAD | Silero（2MB，~5ms/帧） | 静音段跳过 ASR，**省 60–80% 平均算力** |
| 模型 | int8 优先 | 比 fp32 小 4 倍、快 2–3 倍 |
| Python | **关闭** | `SHERPA_ONNX_ENABLE_PYTHON=OFF`，省 20MB 且避免冷启动 |

### 11.3 降级预案（按顺序试）

1. `num-threads=1` + 换更小模型
2. CPU 热插拔：`echo 0 > /sys/devices/system/cpu/cpu2/online`（锁 2 核）
3. 限频：`echo 1000000 > scaling_max_freq`（1.0GHz 封顶）
4. 增大 VAD 静音判定，拉长 chunk
5. **放弃本机，转混合方案**

---

## 12. 阶段 4B：混合方案（基准不达标 / 追求更好体验时）

### 方案 A：E1 变身 USB 麦克风（UAC）→ 主机转写 ⭐**体验最佳**

```
MIC → Codec hw:2,0 → arecord → 重采样16k mono
    → UAC2 gadget playback → Type-C → 主机（Win/Mac/手机）
    → 主机 sherpa-onnx online-websocket-server / 任意语音输入法
    → 字幕经 adb forward TCP 或 BT SPP 回传 → E1 屏滚动显示
```

- **延迟**：首字 0.3–0.7s，上屏 0.5–1.0s
- **最大优势**：**USB 供电，不耗电池、不发热、不限算力**，可连续工作一整天
- **前提**：原厂内核需编入 `CONFIG_USB_CONFIGFS_F_UAC2`，先验证：
  ```bash
  zcat /proc/config.gz | grep -E 'CONFIG_USB_CONFIGFS_F_UAC'
  ls /sys/kernel/config/usb_gadget/
  ```
- **坑**：Rockchip 默认 UAC 与 ADB 互斥，同用需 UAC 排前并改 `S50usbdevice`；改 USB 配置有失联风险，**务必先备份**
- 主机侧现成方案：sherpa-onnx `online-websocket-server`、WhisperLiveKit、**yinloo**（macOS 菜单栏，已支持 E1 同步 + sherpa-onnx）

### 方案 B：WiFi 推流 → 局域网设备转写（零改动，最快见效）

```
MIC → arecord → WebSocket 二进制帧（16k s16le 或 Opus 24kbps）
    → 服务端（sherpa-onnx websocket / 小智 server）
    → partial JSON 回传 → E1 滚动字幕
```

- **社区已验证**：`chopinshown/sogouE1` 的 **WiFi RTP/UDP 8ch 实时音频桥**（Mac/Win Python 桥），实测 8ch 同步采集 0 overrun
- **延迟**：首字 0.4–0.8s；功耗 +0.3–0.5W
- **优点**：不改内核、零变砖风险、服务端算力无上限
- **缺点**：需常开第二设备，无网即失效

### 方案 C：旁路盒子（完全离线一体形态）

| 盒子 | 可行性 | 说明 |
|---|---|---|
| ESP32-S3 | ❌ | 双核 240MHz，Whisper-tiny 单帧 642ms，RTF≫1，**只能当采集上行节点** |
| Orange Pi Zero 3（RK3566，4×A55） | ✅ | whisper-tiny 4 线程 RTF 0.22；流式 zipformer 估 0.35–0.6；≈¥150–200 |
| 树莓派 Zero 2W | △ | 仅略强于 E1，不推荐 |

**架构**：E1 只当麦克风 + 屏幕，Orange Pi 跑 sherpa-onnx，USB/WiFi 回传字幕。失去一体形态，但完全离线、可独立升级模型。

---

## 13. 阶段 5：字幕 UI（320×320）

**三条路径**，按推荐度：

| 路径 | 做法 | 优劣 |
|---|---|---|
| **LVGL 直写 fb0** ⭐ | `LV_USE_LINUX_FBDEV` + partial render，`lv_label` 自带滚动换行 | freE1 已验证可上屏；轻量；无 GPU 软渲 |
| Qt5 QML 注入 | 复用原厂 Qt 5.9.4，注入原厂菜单（Auto_Action 做法，SHA-256 校验防刷错） | 体验最接近原厂；但 Qt 必须走 DRM/KMS，直写 fb0 不行 |
| 直接 write `/dev/fb0` | 200KB/帧，10fps 仅 2MB/s，CPU<5% | 最简单；需自带 TrueType 中文字体；可能撕裂 |

**UI 规范**：20–24px 字号，每行 13–16 字，保留 8–10 行，增量追加向上滚动，**partial 灰色 / 定稿黑色**（业界字幕机标准做法）。

**屏幕探测**（驱动 IC 社区两说，必须自测）：
```bash
cat /proc/fb; fbset -i -fb /dev/fb0
cat /sys/class/graphics/fb0/{virtual_size,bits_per_pixel,stride}
ls /sys/class/drm/; cat /sys/class/drm/card0-*/modes
dmesg | grep -iE 'vop|drm|panel'
modetest -M rockchip -c
```

---

## 14. 阶段 6：功耗与散热

| 场景 | 整机功率 | 2100mAh 续航 |
|---|---|---|
| 原厂录音（基线） | ≈0.78W | **10h** |
| 录音 + WiFi 推流（方案 B） | 1.1–1.3W | 6–7h |
| 录音 + 本机 ASR（方案 4A） | **1.8–2.2W** | **3.5–4.3h** |
| USB UAC（方案 A） | **主机供电** | ∞ |

**散热**：93.5g 全塑料无风扇，热阻估 35–50°C/W。四核满载 1.1W → 温升 40–50°C，**预计 10–20 分钟内触发降频**（参照树莓派 Zero 2W 单线程 0.68W 15 分钟到 75°C 即节流，E1 更封闭）。

**对策**：限 2 核 + 封顶 1.0GHz + 硬件 VAD 门控 + RTF 监控自适应降级（自动切小模型/单线程）。

---

## 15. 世界顶级专家的 16 条补充建议

这些是你没提到、但决定成败的细节：

### 架构层

**1. 录音与识别彻底解耦（最重要）**
原始 48k/8ch WAV 永远优先落盘，ASR 只是旁路消费者。识别崩了、模型错了、过热降频了——录音一个字节都不能少。**任何让 ASR 进入录音关键路径的设计都是错的。**

**2. 永远在 system_b 上做实验，A 槽保持原厂**
A/B 双槽是这台设备最贵的保险。`updateEngine --misc=other --reboot` 切槽失败会自动回滚（uboot `libavb_ab` 递减 tries_remaining）。**不要为了省 20 秒跳过这个机制。**

**3. 加 watchdog 与自动回退**
自定义 App 崩溃时，`SogouLunchProbe.sh` 的 `::respawn:` 会自动重拉。但如果你把 `/userdata/system/SogouE1` 写坏了导致无限重启，**拔电后长按电源 + 连 USB 进 adb 删文件**是最后手段——所以 adb 必须保持可用。

**4. 不要在生产设备上做实验**
先用 `chroot` 验证一切，确认稳定后再考虑写 `/userdata/system/SogouE1`。社区已有人刷完白屏、按键无效。

### 音频层

**5. 先搞清麦克风拓扑**
社区对"顶部 2 麦走 PDM 还是 AC107 桥接"存在**两份相反的报告**。逐通道录一遍看波形，确认 ch6/ch7 确实是主麦对。这直接影响降噪和波束成形效果。

**6. 降噪可以借力**
`chopinshown/sogouE1` 已实现 6 辅助麦 Wiener 降噪，**实测 ~6.3dB SNR 提升**。先复用，别重造轮子。E1 原厂算法是 MVDR/CGMM + LSTM NNSE，E1_Research 有逆向分析。

**7. 44.1kHz 是陷阱**
该采样率下 ch6/ch7 恒为 0。**一律 48k 采集**，再重采样到 16k 给 ASR。

**8. ASR 用单声道，归档用多声道**
给模型的是 16k mono（省算力），落盘的是 48k 8ch（保后期处理余地）。两者独立。

### 模型层

**9. 模型放 `/mnt/sdcard/models/`，配置文件切换**
不要把模型打进 rootfs。32GB 空间够放 5–10 个候选模型，**换模型不用重刷任何东西**。留一个 `config.json` 指定当前模型路径。

**10. 建立 CER 评测集，别只看 RTF**
准备 3 分钟测试语料（新闻朗读 / 会议对话 / 安静环境 / 嘈杂环境各一段），每次换模型跑一遍算字错率。**RTF 好看但 CER 20% 的模型毫无用处。**

**11. 2-pass 方案在 E1 上不现实**
流式 zipformer + 非流式 SenseVoice 双模型常驻（25MB + 160–230MB）会超 512MB。**可行替代**：1-pass 实时出字幕 + 停止录音后 PC 端 faster-whisper 二次精修（社区已实现）。

**12. 别指望 whisper.cpp 中文**
whisper tiny 中文幻觉严重、口碑差，且非流式（伪流式 4s 步长）。**中文场景 sherpa zipformer 完胜。**

### 系统层

**13. RTC 出厂从未校准**
所有录音时间戳都是 2019-10-02 起。用 `e1ctl` 的校时脚本或 freE1 的校时功能修正，否则文件名和数据库全乱。

**14. eFuse 空白导致 BT 极差**
部分机器 RTL8723DS eFuse 未编程，BT RSSI −90dBm、MAC 无效。需内核补丁回退 `rf_board_option=0x20`。**如果你不用 BT 可以忽略。**

**15. 安全：root ADB 是双刃剑**
开着 adb = 任何能物理接触设备的人拿到 root shell。**改造完成后在设置里关掉 adb**；不要在公共 WiFi 上开 adbd 网络转发。

**16. 不要试图复活搜狗云**
社区有 dnsmasq 劫持 `*.sogou.com` + 逆向私有协议（RSA-1024 + AES-256-CBC）的玩法，但**法律灰区且维护成本高**。既然走本地/自建，就没必要碰它。

### 长期

**17. 关注但别现在上 SogouOS**
`zjm54321/sougo-e1-system`（Debian 13 + 内核 6.12 + UAC2 + RAUC OTA）是终极形态，但**今天刚建仓、0 star、重写 GPT**。等它出 3 个以上稳定 release 再考虑。

**18. 把你的 RTF 数据回馈社区**
目前**全网没有任何 RK3308 端侧 sherpa 的公开 benchmark**。你测出来的数据对整个社区都有价值——发 issue 或写博客，这是开源生态的良性循环。

---

## 16. 30 天执行路线图

| 阶段 | 天数 | 任务 | 交付物 |
|---|---|---|---|
| **W1** | D1–D2 | 开 adb、全盘备份、数据抢救 | `backups/*.img` + md5 + 录音导出 |
| | D3–D4 | chroot Debian 12、验证 ALSA/屏幕/网络 | 可用的 chroot 环境 |
| | D5 | **ASR 基准测试**（small-ctc-zh-int8 + zh-14M，threads=1/2/4，30min 浸泡） | RTF / RSS / 温度报告 → **架构决策** |
| **W2** | D6–D8 | 按决策走 4A（本机）或 4B（混合） | 音频管线跑通 |
| | D9–D10 | 字幕 UI（LVGL fb0 或 QML） | 屏上滚动字幕 |
| **W3** | D11–D14 | VAD 门控、功耗优化、thermal 策略、CER 评测 | 稳定可日用版本 |
| | D15–D16 | 开机自启（`/userdata/system/SogouE1`）、崩溃回退 | 免维护 |
| **W4** | D17–D21 | 压力测试（8h 连续录音+识别）、修 bug | 发布候选 |
| | D22–D30 | 可选：8 麦波束成形 / 降噪增强 / 回馈社区 | v1.0 |

**里程碑判定**：D5 结束时你必须知道走 A 还是 B。**不要跳过这一天。**

---

## 17. 风险登记表

| 风险 | 概率 | 影响 | 缓解 |
|---|---|---|---|
| 本机 RTF 不达标 | **高（70%）** | 中 | 早已准备混合方案 A/B/C |
| 30min 内热节流 | **高** | 中 | 锁 2 核 + 限频 1.0GHz + VAD 门控 |
| 改 USB 配置后 adb 失联 | 中 | **高** | 先备份；保留 `S50usbdevice`；改前记录原配置 |
| chroot 环境把 userdata 写满 | 低 | 低 | 28GB 空间，模型只放 2–3 个 |
| 刷错版本导致白屏 | 中 | 中 | 只用 chroot；不碰 system 分区 |
| eMMC 写入寿命 | 低 | 低 | 不在 eMMC 上开 swap |
| 原厂 App 被覆盖后无法回退 | 低 | 中 | 保留原厂 `/usr/bin/SogouE1` 不动，只在 `/userdata` 覆盖 |

---

## 18. 关键未知项（需你实测）

| # | 未知 | 验证命令 |
|---|---|---|
| 1 | RK3308 还是 RK3308B Rev-B | `cat /proc/device-tree/model` |
| 2 | 屏幕 IC：ST7796S vs RGB DPI | `cat /sys/class/drm/card0-*/modes`；`modetest -M rockchip -c` |
| 3 | 触摸 IC 地址 | `i2cdetect -y 2` / `-y 1`；`cat /proc/bus/input/devices` |
| 4 | 麦克风拓扑 | 逐通道 `arecord -D hw:2,0` 看波形 |
| 5 | 内核是否有 UAC2 | `zcat /proc/config.gz \| grep CONFIG_USB_CONFIGFS_F_UAC` |
| 6 | 原厂固件版本 / SogouE1 哈希 | `sha256sum /usr/bin/SogouE1`（社区基准 `d21daad7…`） |
| 7 | `/oem` 分区内容 | `adb shell ls -la /oem` |
| 8 | **RK3308 端侧 ASR 真实 RTF** | 第 10 节基准测试 |
| 9 | MaskROM 短接点位 | 需拆机实拍，社区无图 |

---

## 19. 信息源

**一手（真机实测）**
- [dkworld123/Sogou-E1-Open](https://github.com/dkworld123/Sogou-E1-Open) — INSTALL/NOTICE/E1_SLOT_SWITCH 文档
- [Hermes-Language/E1_Research](https://github.com/Hermes-Language/E1_Research) — Display/Audio/Connect/Denoise 报告 + `extracted.dts`
- [whycan.com/t_12087](https://whycan.com/t_12087.html) — 逆向源头帖（2025-06）
- [taweili/e1ctl](https://github.com/taweili/e1ctl) — lsusb VID/PID 实测
- [zjm54321/sougo-e1-system](https://github.com/zjm54321/sougo-e1-system) — HARDWARE.md 引脚级文档

**二手（报道/分析）**
- 我爱音频网 S1 拆解 ｜ 中国消费者报 3·15 报道 ｜ EET-China 改造文 ｜ 什么值得买
- B站 @大弦嘈嘈 固件视频（2026-11）

**模型与工具**
- [k2-fsa/sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) — releases / asr-models
- [csukuangfj/sherpa-onnx-libs](https://huggingface.co/csukuangfj/sherpa-onnx-libs) — aarch64 预编译（国内镜像 hf-mirror.com）

---

## 附录：一句话行动清单

> **今天**：开 adb → 备份 10 个分区 + GPT → 导出录音。
> **本周**：chroot Debian 12 → 跑 sherpa-onnx 基准测试（30 分钟）→ 拿到 RTF 数字。
> **然后**：达标就本机流式 + LVGL 字幕；不达标就 USB UAC 麦克风 + 主机转写。
> **永远**：录音优先，ASR 靠边；A 槽不动，实验在 B 槽。
