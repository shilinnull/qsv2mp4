# 轻转 QSV 1.1.1 回归测试

`job_test.cpp` 直接编译应用使用的 `Job`、磁盘暂存和 QSV 解析代码。测试在系统临时目录生成短片，退出后自动清理。它不会打开图形界面、写入任务数据库、移动源文件或触发关机。下文还列出独立的分段、音轨、写回与队列测试。测试项目不含视频素材。

## 发布前的自动检查

[时间戳单元测试](timestamp_test.cpp) 验证了包与画面的映射、时间戳重复和倒退、可变帧率、尾帧缺少边界及混杂其他错误的情形。绿色版测试还会生成含 B 帧和 AAC 的短片，故意将中间一帧的显示时间调回 40 毫秒。修复后应恢复原片时间轴，250 个视频包和 432 个音频包内容逐包相同。另一个样本将末帧时间改成重复值，无法确认右边界，必须拒绝提交。

运行 `.\build.cmd` 会自动编译、运行 [音轨布局检查](audio_layout.cpp) 和 [时间戳检查](flv_release.cpp)。后者使用临时目录下的合成短片，调用发行版自带的 FFmpeg、FFprobe 和程序，核对输出时间戳、完整解码帧数、原件不变以及截断文件拒绝提交。任一检查失败均会阻止更新发行包。仅使用 `-BuildOnly` 时跳过发布检查。开发时可以单独运行下方的 Python 测试。

## 在 Windows 上编译单文件转换测试

本机验证环境为 Windows 11 x64、Qt 6.7.3 MinGW、GCC 11.2 和 Gyan FFmpeg / FFprobe 8.1.1。编译使用 MinGW 自带的 zlib。请从项目根目录运行 PowerShell，并确保 Qt 的 `bin`、配套 MinGW 的 `bin` 以及 FFmpeg 的 `bin` 已加入当前终端的 PATH。FFmpeg 需要包含 `libx264` 和 `libx265`。

```powershell
$base = Join-Path $env:TEMP ("LightQSV-test-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $base | Out-Null
$qt = qmake6 -query QT_INSTALL_PREFIX
& "$qt\bin\moc.exe" src\job.h -f "job.h" -o "$base\jobmoc.cpp"
if ($LASTEXITCODE -ne 0) { throw "moc failed" }
g++.exe -std=c++17 -O0 -DNOMINMAX -DWIN32_LEAN_AND_MEAN -I"$qt/include" -I"$qt/include/QtCore" -Iengine -Isrc -L"$qt/lib" tests\job_test.cpp "$base\jobmoc.cpp" src\job.cpp src\staging.cpp engine\qsv.cpp -lQt6Core -lz -luser32 -o "$base\job_test.exe"
if ($LASTEXITCODE -ne 0) { throw "Build failed" }
& "$base\job_test.exe"
```

程序返回 0 并打印 `All tests passed.` 即为通过。编译产物留在 `$base`，可重复运行。

## 测试真实 QSV

在上述 PowerShell 窗口中传入一个可读取的、含视频轨道的完整样本路径。测试程序会读取预览、解包、转封装并校验，另行检查时间戳，最后核对源文件转换前后的 SHA-256。临时卷需容纳解包数据和一份 MP4。单次任务超过 15 分钟会被测试程序取消。

```powershell
& "$base\job_test.exe" "D:\视频\示例.qsv"
```

## 单文件测试的检查项

默认测试用 FFmpeg 生成 4 秒、640×360、30 帧/秒的 H.264 与 AAC 短片，使用 `.qsv` 扩展名走可直接读取的媒体分支。真实 QSV 的分段解析由可选样本测试覆盖。

| 项目 | 检查内容 |
| --- | --- |
| 预览与原画质转封装 | 生成 JPEG，完整解码 120 帧，120 个时间戳均唯一 |
| 快速校验 | 4 秒短片仍完整解码。另生成 15 秒短片，核对 375 个视频包、复用缩略图并确认源文件摘要不变 |
| 成品信息 | 合并多次返回的媒体信息，核对成功任务的成品大小和修改时间，确认失败任务没有出具校验记录 |
| 暂停、恢复、取消 | 校验阶段暂停后可恢复，暂停中取消后无输出和临时目录残留 |
| 重名保护 | 已有文件和校验期间新建的同名文件均保留原内容 |
| 音轨和损坏文件 | 无音轨、双音轨均按原数量保留，截断文件未提交 MP4 |
| 兼容模式和压缩模式 | H.264 CPU、自动选卡以及故意指定不存在的编码器后回退 CPU 的 HEVC 均通过，输出高度 480，24 帧/秒，共 96 帧 |
| 真实样本 | 输入 455,351,986 字节，预览 JPEG 6,866 字节。使用独立 AAC 音轨，输出 411,197,897 字节，1920×1080，25 帧/秒，1,486.68 秒，共 37,167 帧。源文件 SHA-256 不变 |

应用在提交 MP4 前使用 FFprobe 核对视频格式、时长和音轨。默认使用 FFmpeg 的 `-xerror -err_detect explode` 解码全部视频和音轨，并通过 `-fps_mode:v passthrough -enc_time_base:v demux` 保留时间戳精度。只有校验成功才将临时文件改为目标名称。

可选快速校验只用于保留原始 QSV 的原画质转封装。成品大于 12 秒且封装和探测均有帧数时，程序核对所有视频包数量，完整解码音频，并在开头、中段和结束前 3 秒处各解码 2 秒画面。检查条件不满足或抽查无法确认时，改用完整解码。快速校验可能漏掉抽查区间外的画面错误。

对于 QSV 中的 TS 片段，转封装会补齐缺失的显示时间戳。集成测试另外用 FFprobe 读取所有视频包的 PTS，按显示顺序排序后检查重复。实测真实样本的 37,167 个 PTS 均唯一，37,166 个相邻间隔均为 3,600 个时基单位，即 40 毫秒。可变帧率文件允许不同的间隔。

## 其他回归测试

在项目根目录执行 `.\build.cmd -BuildOnly` 生成主程序、对象文件及 `build` 目录，继续使用上文的工具链与 PowerShell 窗口。

### FLV 分段与时间戳

```powershell
python tests/flv_test.py build/LightQSV.exe
if ($LASTEXITCODE -ne 0) { throw "FLV tests failed" }
```

[flv_test.py](flv_test.py) 使用 Python 3.10 或更新版本，无第三方包依赖。脚本生成 AMF 结束标记异常、元数据时长过时的 H.264/AAC 分段，复现相差 13 毫秒的两帧在 25 fps 校验时钟下被舍入到同一刻度的问题。脚本检查连续时间轴、时间戳重新从零开始和保留原有帧间隔三种结果，要求每份成品的 250 个视频 PTS 唯一、DTS 严格递增并能完整解码。故意截断的样本必须失败且不能生成 MP4，因此被测批次返回 5，测试脚本自身成功返回 0。

### 音轨与索引

[audio_layout.cpp](audio_layout.cpp) 检查允许尝试内嵌音轨的 v2 文件结构，并排除分段长度不符、音轨标识冲突及异常索引等情况。编译命令、`--embedded` 真实样本用法和 `--inspect-list` 只读检查入口见[格式说明](../engine/格式说明.md)。片头可解码出非静音音频仍需进一步检查整份成品。

### 磁盘暂存与写回

```powershell
g++.exe -std=c++17 -DLIGHTQSV_STAGING_TEST -DNOMINMAX -DWIN32_LEAN_AND_MEAN -I"$qt/include" -I"$qt/include/QtCore" -Isrc -L"$qt/lib" tests/staging_test.cpp src/staging.cpp -lQt6Core -o "$base\staging_test.exe"
if ($LASTEXITCODE -ne 0) { throw "Build failed" }
& "$base\staging_test.exe"
if ($LASTEXITCODE -ne 0) { throw "Staging tests failed" }
```

[staging_test.cpp](staging_test.cpp) 在 `build` 下创建独立临时目录，用测试专用开关在单卷上模拟外接硬盘。检查同卷改名、跨卷复制、读取核对时发现内容损坏、同名冲突、暂停释放设备、等待中取消、空间不足和临时文件清理。该开关不编入发行版。

### 队列恢复与重试

按 [queue_test.cpp](queue_test.cpp) 文件开头的 PowerShell 命令链接主程序对象。测试使用独立 SQLite 数据库与离屏窗口，检查 1,000 项导入去重、重启恢复、可见行预览限制和历史记录匹配。模拟 370 项失败时，预期 368 项重新等待，缺失和已变化的两项继续列为失败，已完成项不变且不会自动开始。另检查快速校验历史不能替代完整解码记录。
