# 中文 MP3 播放器 for M5Stack Cardputer ADV (Winamp Style)

一个支持**完整中文歌名 / 歌手 / 文件名显示**的 Winamp 复古风格 MP3 播放器，专为 **M5Stack Cardputer ADV（ES8311 音频编解码器）** 打造。

![M5Stack Cardputer ADV 实拍效果](assets/cover.jpg)

> **项目来源 / Based On**
>
> 本项目基于以下开源项目二次开发改造，沿用原项目 **MIT License**：
> - 原始项目：[VolosR/M5Mp3](https://github.com/VolosR/M5Mp3)（Winamp 经典界面与 ESP8266Audio 播放框架）
> - Cardputer ADV 适配版：[AndyAiCardputer/mp3-player-winamp-cardputer-adv](https://github.com/AndyAiCardputer/mp3-player-winamp-cardputer-adv)（ES8311 音频输出与 Cardputer-Adv 硬件适配）

---

## ✨ 相对上游的新增与改进 (What's New)

- **完整中文点阵字库**：内置文泉驿微米黑光栅化 16px（跑马灯 / 启动提示）与 12px（播放列表）1bpp 点阵字库，覆盖 GB2312 全部 7,540 个常用字形。
- **多编码标签解析**：支持 **ID3v2（v2.2/2.3/2.4）、APEv2、ID3v1** 标签读取（按 `ID3v2 → APEv2 → ID3v1` 优先级合并），内置完整 GBK → Unicode 映射表，自动兼容 GBK、UTF-16LE/BE、UTF-8；无标签时自动回退显示中文长文件名。
- **高速 SD 卡扫描**：使用 `getNextFileName` 无 `open()` 目录遍历 + 20MHz SPI（4MHz 自动回退）+ 单句柄递归，自动跳过 `.` / `$` 隐藏文件及系统目录，并在启动画面实时显示已找到曲目数与当前目录。
- **流畅音频管线**：修复三缓冲通道队列逻辑（`isPlaying(ch) >= 2` 等待），消除块间卡顿与爆音；坏文件自动跳过并防无限刷写 Flash。
- **交互与状态优化**：
  - 播放列表浏览游标（`;` / `.`）与正在播放曲目分离，浏览不干扰自动连播，按 `Enter` 立即切换播放；
  - 统一播放/暂停状态机与暂停定格计时；
  - 修复 M5Unified 电池电量（mV）读取，准确显示百分比；
  - 双核共享状态与 NVS（上次曲目 / 音量 / 亮度）全互斥锁保护。

---

## 📦 预编译固件 (`release/`)

| 文件 | 刷写地址 | 用途 |
|---|---|---|
| `release/ChineseMp3_full_flash.bin` | `0x0` | **完整刷机包**（含 bootloader / partitions / boot_app0），适用于 **M5Burner** 与 `esptool` 一步刷入（推荐） |
| `release/ChineseMp3_CardputerADV.bin` | `0x10000` | **仅应用固件**，适用于 **M5Launcher**（放入 SD 卡直接启动）或 OTA 分区刷入 |

---

## 🔧 刷机方法 (Flashing)

### 方法一：M5Burner（最简单）
在 M5Burner 中搜索本项目固件，或选择「自定义固件」导入 `release/ChineseMp3_full_flash.bin`（地址 `0x0`）直接烧录。

### 方法二：esptool 命令行
将 Cardputer ADV 通过 USB-C 连电脑（若无法自动进入下载模式，按住侧键 **G0** 再插线）：

```bash
pip install esptool
esptool.py --chip esp32s3 --port COM口 --baud 921600 --before default_reset --after hard_reset write_flash -z --flash_mode dio --flash_freq 80m --flash_size 8MB 0x0 release/ChineseMp3_full_flash.bin
```

### 方法三：M5Launcher（不覆盖启动器）
将 `release/ChineseMp3_CardputerADV.bin` 复制到 FAT32 格式 SD 卡根目录（可改名为 `CN_MP3.bin`），在 M5Launcher 界面选择启动即可。

---

## 🎮 按键说明 (Controls)

| 按键 | 功能 |
|---|---|
| `A` | 播放 / 暂停 |
| `N` | 下一首 |
| `P` | 上一首 |
| `B` | 随机切歌 |
| `;` / `.` | 向上 / 向下浏览列表（不中断当前播放） |
| `Enter` | 播放当前高亮选中的曲目 |
| `V` | 音量循环（5 → 10 → 15 → 20 → 5） |
| `L` | 屏幕亮度循环（5 档） |
| `R` | 重新扫描 SD 卡并刷新索引缓存（开机按住 `R` 可跳过缓存强制重扫） |

---

## 🛠️ 从源码构建与测试 (Build & Test)

```bash
# 编译固件
pio run

# 编译并烧录到设备
pio run -t upload

# 运行 PC 端标签解码与字体渲染单元测试（需安装 ziglang）
python hosttest/run_tests.py
```

关键依赖版本：
- PlatformIO `espressif32@6.9.0`（arduino-esp32 2.0.17）
- `m5stack/M5Cardputer@^1.1.1`
- `earlephilhower/ESP8266Audio@1.9.7`（请勿升级到 2.x）

---

## 📄 License

本项目沿用上游项目相同的 **MIT License**，详见 [LICENSE](LICENSE)。
字库源文件基于文泉驿微米黑（Apache 2.0 / GPLv3 with font exception）。
