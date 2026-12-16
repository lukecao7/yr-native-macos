# YR Native for macOS

> **项目归档说明（2026-12-17）：** 自研 macOS 原生版本已迭代至 `R46 RC62`（累计关闭 1,258 项问题，达成 1,200 单位多核 60 帧稳定运行）并正式归档停止独立维护。经实机对比评估，开源 Rust 重写引擎 [VERA20K](https://github.com/YuriPlanet/vera20k) 已较好地覆盖了原版操作还原、Apple 芯片原生运行与大兵团性能目标。后续精力将转向与 VERA20K 社区生态合作（自适应 AI、3D 渲染等方向）。本仓库已公开的通用网格导航、多核剖析、macOS 宿主组件及完整开发记录保留开源供参考。

EA has not endorsed and does not support this product.

我们想让玩家在 Mac 上按熟悉的 Windows 操作和规则玩《命令与征服：红色警戒 2 — 尤里的复仇》，也想让上千个单位同时作战时依然流畅。欢迎做过即时战略游戏、熟悉 macOS，或愿意写下第一个回归用例的朋友一起参与。

当前路线保持**优先完善遭遇战体验**，暂缓推进剩余单人战役关卡。本机正式版仍为 R44（保留 R43 回退），最新试玩增量已更新至 **R46 M2（RC07）**，随包提供 8 份多阵营双矿厂陆海遭遇战存档和 43 份已有战役存档。在「单人游戏」→「载入游戏」中，可直接接手雪谷三档单挑与四人三阵营混战、猪湾盟苏尤三阵营海空对抗（含现役造船厂与航母、无畏舰、雷鸣潜艇舰队），也可继续体验已有战役进度与历史 R44 / R45 旧存档。 [遭遇战与战役任务 #302](https://github.com/lukecao7/yr-native-macos/issues/302) · [前端与交互 #299](https://github.com/lukecao7/yr-native-macos/issues/299)

在对局中点击侧栏「选项」→「游戏控制」→「音效」，可从完整的 21 首原版点唱机曲库（含 `MM:SS` 时长与滚动条）中点播曲目，并支持随机播放、重复播放与自动切歌；局内同时提供全套 EVA 语音字幕、老兵与精英实战晋升及三阵营侧边栏与离线雷达皮肤，大厅支持关闭超级武器、快速游戏、基地车重新部署、多工程师与随机木箱等遭遇战规则开关。

想了解当前卡在哪里、下一步怎样验收，或挑一个适合自己的贡献，请看[开发路线图与共创任务](ROADMAP.md)。每天收工时更新的合并记录、验证结果和接手点见[每日开发记录](PROGRESS.md)。

## 历史移植目标

| 目标 | 我们想做到什么 | 当前优先级 |
| --- | --- | --- |
| 1. 原版操作与规则 | 在 Mac 原生 App 中完成对局。单位选择、下令、移动、交战和存读档的行为对齐 Windows 原版。 | **一期** |
| 2. 多核千单位 | 利用多核让上千个作战单位持续流畅运行，同时保持与串行计算一致的游戏结果。 | **一期** |
| 3. 自适应 AI | 让电脑对手依据游戏规则和战况调整策略，让进攻、防守和兵力调度更灵活。 | 后续 |
| 4. 3D | 为游戏加入三维画面。 | 后续 |

2026 年 11 月 19 日起，维护者先推进 CoastalHost 通用即时战略引擎。它使用 C++、AppKit 和 Metal，自制测试数据随模块提供。各阶段的目标和实际验收范围见[开发路线图](ROADMAP.md#coastalhost-通用即时战略引擎)。

## 这次开放了什么

通用模拟内核支持最多 16 个阵营，各自持有资金、视野和胜败状态。通过 `World` 建立的多阵营对局可以保存和恢复。公开 `COASTAL_MAP` v1 文本地图仍支持最多 8 个出生点。

当前公开项目自有的 C++ 网格导航、模拟耗时统计，以及配套的独立测试。代码来自 CoastalCommand 工程，保留原有命名空间及 GPL-3.0-only 许可。它可以单独构建，无需游戏安装、游戏素材或图形引擎。

- `native/navigation/flow_cache.*` 按目标格缓存距离场。多个单位要去同一个地点时，可以共用一次计算。地图变化后的局部修复和以多线程准备距离场也在这个模块里。
- `native/navigation/reachability.*` 判断两个格子是否连通，可以检查摆放障碍会不会切断已有通路。调用方可为每格传入允许通行的方向。相邻两格都开放对应方向时才能通过。`nearest_walkable.*` 寻找最近的可通行格。
- `native/profiling/` 分阶段记录模拟耗时。每个工作线程分别写入计数，全部结束后再汇总。macOS 上还可以读取本进程的线程 CPU 时间。障碍网格探针可以记录网格何时改变。
- `tests/` 有六组回归测试，覆盖距离场缓存、局部修复、网格连通、最近可通行格、线程统计和障碍采样。原版寻路对齐和整场游戏性能另行验收。

## 从源码开始

需要支持 C++20 的编译器和 Make。在 macOS 上可以使用已安装的 Xcode Command Line Tools。在仓库根目录执行以下命令可生成静态库 `build/libnavigation.a`。

```sh
make
```

要运行六组独立测试，可以执行 `make test`。只检查所有源码和测试能否编译，可执行 `make check`。

导航库默认启用 `-O2`，保留严格浮点计算选项；诊断时可用 `make navigation_flags=-O0` 覆盖。切换选项后删除 `build/*.o` 与 `build/libnavigation.a` 再重建。距离场准备按请求最多使用 8 个计算线程，各线程依次领取尚未构建的目标，完成后仍按稳定目标顺序发布；并发度由调用方传入的线程数决定。测试逐项比较 1、4、8 线程的完整距离数组。

每个拓扑版本还缓存合法的八邻边，避免各个冷目标重复检查边界、斜向转角与互相允许的连接。可执行 `make navigation-bench`，用固定种子的自制 160×168 网格构建 32 个冷目标；基准分别报告配置、距离场准备和合计耗时，并独立比较全部 860,160 个距离值及 256 条完整路线。同一台 Apple M2 的一次三轮对照中，同为 `-O2` 的合计中位耗时从 19.15 ms 降至 15.32 ms，约少 20%，已计入邻边缓存初始化。此结果仅覆盖该合成场景；目标少而拓扑频繁变化时，全图预计算也有成本。修改后的 C++ 对象布局需要将库和使用者一起完整重编。

11 月 5 日另归档了 Hy 第一至第五批中可独立公开的资源解码器、原生显示适配和诊断组件，
附自制数据测试与收尾修复，见 [Hy 原型批次](experiments/hy-batches/README.md)。第五批按部分交付关闭，
第六批未启动；这些组件尚未集成为可玩的游戏，也不证明原版规则对齐或多核加速。

## macOS 独立宿主测试

公开源码构建的 macOS 宿主支持 **Command-H** 隐藏应用。从 macOS 切回应用可回到原窗口，**Command-Q** 退出应用。

在 Mac 上运行 `make macos-host-test` 可构建本机签名的宿主，检查启动参数、目录设置、只读 MIX 档案、帧调度、像素呈现及输入回放。目录测试使用自制资料和独立偏好验证首次选择、错误重选和无参数重启。宿主支持 `--data-dir`、`--skirmish-map` 和 `--strict-audit`。省略 `--data-dir` 时，宿主优先打开上次成功载入的资料目录。首次启动或资料读入失败时，可以在系统选择器中选目录，游戏读入成功后保存选择，取消则退出。显式参数只对当次运行生效。当前宿主的通用运行时读取下文的自制规则和地图。

要将窗口的 Metal 呈现间隔与同一块屏幕的刷新周期比较，可以独立采样 CoreVideo 显示时钟。下列命令默认测主屏。窗口在其他屏幕时，将宿主日志中 `MAC_HOST_SCHEDULER` 的十进制 `displayId` 传给采样程序。输出中的 `actualPeriodNs` 是当次测得的周期，`modeHz` 是系统报告的显示模式频率。固定刷新屏可以用 `1e9 / actualPeriodNs` 估算满刷帧率，可变刷新屏的结果只代表本次采样时段。

```sh
xcrun clang -Wno-deprecated-declarations tests/macos_host_display_period.c -framework CoreGraphics -framework CoreVideo -o /tmp/yr-display-period
/tmp/yr-display-period
```

需要为固定刷新屏排定下一次呈现时，可以调用 `fixed_presentation_cutoff(output, period, scheduled)`。三个参数都以秒为单位，`output` 和 `scheduled` 分别取同一主机时钟下的 CoreVideo 刷新时间与 GPU 调度时间，`period` 取有效的正刷新周期。函数按显示器的刷新节奏向前寻找截止时刻，给提交至少留一个完整周期。实际画面何时上屏仍由 Metal 的 `presentedTime` 回读。 [计算接口](native/macos_host/fixed_presentation_clock.h) · [边界测试](tests/macos_host_display_clock_test.cpp)

交互画面可用 `low_latency_presentation_cutoff(output, period, scheduled)` 计算更早的候选截止时刻。它沿用相同的刷新相位，给提交留出至少四分之一个刷新周期。在 60 Hz 屏上约为 4.17 毫秒。两种接口都只计算时间，实际输入响应和漏帧仍需在真实窗口中测量。

窗口使用绝对呈现截止时，连续两张画面有可能算出相同的截止。每个窗口可持有一份 `OrderedPresentationRequests`，从 0 开始按提交顺序分配编号。GPU 调度回调在 `resolve` 中调用 `PresentationSlots::reserve` 取得独立的刷新时段。失败的提交用空请求结束。切换屏幕时传入新的时钟编号。实际显示时刻仍取 Metal 回调。 [按序预约](native/macos_host/presentation_slots.h) · [合成测试](tests/macos_host_presentation_slots_test.cpp)

检查一次操作实际显示了哪些 2D 帧时，在启动前把 `COASTAL_FRAME_BURST_DIR` 设为当前用户专用空目录的绝对路径，预先创建权限为 `0600`、长度为 16 字节的 `burst-gate.bin`，初始内容全为零。测试程序用本机字节序的两个 64 位无符号整数写入采样起止时刻，采用 `mach_absolute_time()` 的时钟单位，先写结束再写开始。宿主退出后，可从新建的 `presented-frames/native-bursts.jsonl` 查到每帧的提交序号、Metal 实际显示时刻和像素偏移。`native-bursts.rgba` 按表中偏移保存分别收到显示回调的 RGBA8 源帧。每条提交的 `callbackReceived` 表明导出前是否收到回调。显示时刻为零或回调尚未返回时，相应条目的像素字节数为零。采样内存上限为 896 MiB，表头的 `missedSamples` 记录超过上限等原因导致的漏采数。每次运行使用新目录。

以下命令用自制档案启动测试窗口。左键拖动绘制选框，Shift、Ctrl、Cmd 会改变边框颜色。右键清除选框并移动色块，空格切换色块颜色，滚轮平移，Ctrl 加滚轮缩放，指针靠近窗口边缘时平移。按 Cmd+Q 退出。

通过 Finder 双击或点击 Dock 图标激活宿主后，macOS 确认它位于前台才会显示目录选择器或主窗口。以后台方式打开时，宿主等到主动激活后再检查已保存的目录。

首次从 Finder 打开主窗口时默认进入 macOS 原生全屏。用 Option+Return、Cmd+F 或系统菜单栏的 View 切换，下一次无参数启动会沿用成功切换后的显示模式。命令行可以为当次测试指定 `--fullscreen` 或 `--windowed`，用 `--window-size 960x600` 指定窗口内容大小（单位为 macOS 点），窗口渲染会跟随实际显示像素。可用 `--viewport 1920x1080` 设置渲染分辨率上限（可指定 640×480 至 3840×2160，参数宽度取 16 的倍数），并用 `--mouse-mode modern|classic` 指定鼠标操作模式。

在现代右键模式下，宿主层对 Mac 触控板进行了专门适配：支持双指点按（右键）与纯 `Control + 左键` 作为辅助右键下令（同时保留 `Ctrl + 右键` 强攻与 `Ctrl + Shift + 右键` 攻击移动，且经典左键模式不受影响）；禁用系统右键上下文菜单拦截；双指点击后 160 毫秒内对无修饰键微小触控板滚动自动防抖；全屏与动态视口切换后自动同步第一响应者并清理残留按键状态。

本机已配置原版数据的玩家可从 `delivery/r44` 打开 App，也可以解压同目录 ZIP 后双击启动。在遭遇战大厅点选随机国家和颜色，实际抽到的名单会随对局存档。覆写已有存档时，选「是」保存，选「否」返回。

本机玩家版的 2D 战场支持双指横向、纵向和斜向平移，方向跟随 macOS 的自然滚动设置。指令在松开鼠标右键或完成触控板辅助点按时发出。游戏选项里的目标线开关控制线条显示，关闭后单位仍会执行指令。

支持动态视口的运行时会按显示器物理像素与缩放比例自动适配宽屏画布（宽高比匹配时满屏铺开无黑边，按整数倍率自动切换最近邻/线性过滤），固定 4:3 画面则居中留黑边。游戏窗口在前台时，系统指针越过画面边缘会被拉回。Cmd+Tab、退出和切屏过程会释放指针。

在 2 倍缩放的 Mac 上，RC09 用 `--viewport=960x720` 启动时，可先在主菜单把窗口内容区调为 600 × 450 点，再读存档。实测随后缩小窗口、再放大到 624 × 468 点，内部画面能绘制到设定的 960 × 720 像素。[读档窗口对照](PROGRESS.md#2026-12-11)

设置环境变量 `COASTAL_PRESENTED_TRACE` 为新文件的绝对路径后，Metal 窗口退出时会保存 JSON。它按系统回调到达顺序保留至多 32,769 个正且有限的 drawable 呈现时间。文件也记录有效与无效回调总数。超出上限时，`truncated` 为真，`firstRetainedCallbackIndex` 给出省略的有效回调数量。已有文件会保留。

同一文件的 `drawables` 按提交顺序记录游戏帧序号和 Metal drawable ID，以及应用请求呈现、提交命令、GPU 执行和实际呈现的时间。时刻统一使用 Mach 主机秒。窗口当前用 Metal 的即时呈现请求，实际呈现时刻由 Metal 回调提供。值为 0 表示该时刻未收到有效读数。每次提交写一行，保留最近 32,769 次提交。同一游戏帧多次提交时，可以按帧序号查到各次使用的 drawable。

长时测试可设置 `COASTAL_PRESENTED_TRACE_TIMES_ONLY=1`，只记录 Metal 的实际呈现时间。默认保留最近 131,072 个有效回调，占用 1 MiB 的运行缓冲，可覆盖 60 Hz 下 20 分钟的观测及启动、退出余量。

纯时间模式可用 `COASTAL_PRESENTED_TRACE_CAPACITY` 指定要保留的有效回调数。填写 1 到 524288 之间的十进制数字，不含空格或符号。未设置或数值无效时使用默认容量。60 Hz 下连续观测一小时可填 `262144`，缓冲占 2 MiB。每条记录占 8 字节，最大缓冲为 4 MiB。

JSON 在正常退出时一次写出，生成时间戳数组和 JSON 文本还需要与保留条数成正比的临时内存。输出沿用原有计数、截断标记和回调顺序，另有提交数 `submittedDrawables` 和截至快照仍未收到回调的提交数 `unreceivedCallbacksAtSnapshot`。默认的 `COASTAL_PRESENTED_TRACE` 继续输出逐次提交明细。

支持共享帧缓冲的运行时可直接向 Metal 共享内存绘制。宿主在 Metal 无法初始化时回退到 Core Graphics。退出时终端会记录显示帧数、提交帧数、帧间隔分位数和峰值内存。共享像素槽先完成 CPU 绘图，再获取显示缓冲。显示缓冲暂时不可用时，宿主保留同一帧重试，对局不会因重试多走一步。`drawableAcquire` 和 `encodeAndSubmit` 分别记录获取缓冲、编码和提交的耗时。

Metal 的 `submittedFrames` 在每次提交绘制一帧的命令缓冲时计一次，重投同一帧也计一次。`presentedFrames` 和显示帧间隔来自系统的 drawable 呈现回调。`submittedFullOriginalFrames` 统计由运行时标记为完整原版画面的提交次数，`fullOriginalFrames` 统计这类画面的实际显示次数。菜单和暂停画面不计入这两个原版画面计数，换局后继续累计。Core Graphics 按宿主成功绘制的帧计数。`activeObjects` 是当前画面的对象数，`lastOriginalActiveObjects` 保留最后一帧原版画面的对象数。

```sh
make macos-host-fixture
fixture_dir=$(mktemp -d)
python3 tests/macos_host_fixture_data.py "$fixture_dir"
./build/CoastalHostFixture.app/Contents/MacOS/CoastalMacHost \
  --data-dir "$fixture_dir" --skirmish-map Fixture.map --windowed --window-size 640x480
```

要复测长时上屏记录，在启动上面的测试程序前设置以下两个变量，保持窗口在前台约 20 分钟，然后用 Command-Q 退出。输出路径应使用新文件名。可在 JSON 中核对 `retainedCallbacks`、`positiveCallbacks` 和 `truncated`，另查 `invalidCallbacks` 与 `unreceivedCallbacksAtSnapshot` 了解退出时的记录边界。

```sh
export COASTAL_PRESENTED_TRACE="$fixture_dir/long-times.json"
export COASTAL_PRESENTED_TRACE_TIMES_ONLY=1
```

复测一小时可另设 `COASTAL_PRESENTED_TRACE_CAPACITY=262144` 并导出该变量，给本次 JSON 选一个新文件名。保持窗口在前台，正常退出后核对 `capacity` 为 262144、`firstRetainedCallbackIndex` 为 0、`truncated` 为 false，且 `retainedCallbacks` 等于 `positiveCallbacks` 并超过 131072。

### 测量自制窗口的单次应用内输入

在已登录桌面的 Mac 上，从仓库根目录运行以下命令。运行脚本核对刚启动的夹具进程身份后，向 AppKit 请求将该窗口切到前台。窗口稳定后，夹具向自己的 AppKit 队列投递一对空格按下和抬起，约一秒后自行退出。请保持同一窗口和显示器。

```sh
make -j1 macos-host-fixture
/usr/bin/codesign --verify --strict build/CoastalHostFixture.app
probe_parent=$(mktemp -d)
python3 -B tests/macos_host_input_probe.py run "$probe_parent/sample"
python3 -B tests/macos_host_input_probe.py verify "$probe_parent/sample"
```

`run` 生成自制资料，保留进程退出状态、应用日志和逐个 drawable 的 Metal 时间。每次运行用新目录。启动失败时，`host.log` 保留前台请求结果和夹具最后到达的阶段。`verify` 可离线重跑，核对进程正常退出、进程编号一致，以及日志和 Metal 记录是否与退出时保存的 SHA-256 一致。同一随机事件标记依次出现在入队、本地监视、输入视图和换色回调，随后用帧号将源帧中采样到的换色像素与对应 drawable 的 Metal 呈现时间关联起来。夹具每 25 毫秒采样一次窗口焦点、位置和显示器。若更早提交的换色帧缺少有效呈现时间，校验以错误退出。

`enqueueToPresentationMs` 的两个值分别从入队返回和开始计时，到首次有效呈现换色帧为止。结果只覆盖本夹具的一次应用内合成输入，系统键盘路径和玩家端到端延迟需要各自测量。诊断默认关闭，由 `run` 只对这次夹具进程开启，无需辅助功能权限。

可选的 `--hide-and-restore` 让夹具用 AppKit 隐藏并恢复原窗口，回读隐藏和恢复通知，并在隐藏状态下采样至少 150 毫秒。运行脚本收到恢复通知后，检查刚启动的夹具进程是否已回到前台，必要时向 AppKit 请求激活同一个进程。原窗口在同一显示器恢复焦点并在采样点稳定至少 800 毫秒后，夹具还需收到一帧恢复后新提交的原色画面的实际 Metal 呈现记录，才投递空格。

```sh
python3 -B tests/macos_host_input_probe.py run "$probe_parent/restored" --hide-and-restore
python3 -B tests/macos_host_input_probe.py verify "$probe_parent/restored" --hide-and-restore
```

离线校验用源帧号核对颜色，用 Metal 提交序号核对呈现记录。若同一前台窗口和显示器在恢复过程中短暂出现不可见或输入暂停，夹具从下一次满足全部条件的采样点重新计满 800 毫秒。原始日志保留每次重新计时及其 AppKit 状态，校验报告给出最终恢复基线和首次换色呈现。焦点与可见性结论限于已记录的采样点。输入耗时沿用上文的应用内入队口径，隐藏与恢复发生在计时开始前。

### 对照同一自制窗口的 Metal 显示缓冲上限

沿用上文编译和验签得到的同一个夹具。`--maximum-drawables` 接受 `2` 或 `3`，只设置自制夹具的 Metal 图层上限。CPU 像素缓冲和命令队列容量均为三个。保持同一台 Mac、同一显示器及显示模式，每次独立启动用新目录。

```sh
comparison_parent=$(mktemp -d)
python3 -B tests/macos_host_input_probe.py run "$comparison_parent/run01" --maximum-drawables 2
python3 -B tests/macos_host_input_probe.py verify "$comparison_parent/run01" --maximum-drawables 2
python3 -B tests/macos_host_input_probe.py run "$comparison_parent/run02" --maximum-drawables 3
python3 -B tests/macos_host_input_probe.py verify "$comparison_parent/run02" --maximum-drawables 3
```

预先列好顺序，交替用 `2 → 3` 和 `3 → 2` 组成配对。保留每次启动的目录和失败原始日志，继续使用下一个预定编号。每对核对程序及自制数据指纹、窗口位置与尺寸、显示器、分辨率、缩放、显示时钟及 Metal 设备。`drawableComparison` 给出启动时和退出时实际采用的图层上限，以及同一首次换色帧从 GPU 结束到实际呈现的 `gpuEndToPresentedMs`。入队区间仍从 `enqueueToPresentationMs` 读取。比较恢复后输入时，两组均在启动和校验命令中加 `--hide-and-restore`，校验会同时检查恢复路径和图层记录。

### 无窗口回放自制测试会话

`make macos-host-script-replay-test` 使用同一套自制测试数据，核对脚本文件和标准输入得到的帧序号与 PNG。回放只在 `CoastalHostFixture.app` 可用。宿主直接向测试会话传递输入，在指定帧写出光栅图，整个过程无需打开窗口或移动桌面指针。保留上文生成的 `fixture_dir`，为每次回放指定一个尚未创建的输出子目录。

```sh
./build/CoastalHostFixture.app/Contents/MacOS/CoastalMacHost \
  --data-dir "$fixture_dir" --skirmish-map Fixture.map \
  --script-file - --script-output "$fixture_dir/replay" <<'JSONL'
{"id":1,"op":"frame","count":1,"capture":"before.png"}
{"id":2,"op":"pointer","phase":"down","x":420,"y":280}
{"id":3,"op":"pointer","phase":"up","x":420,"y":280}
{"id":4,"op":"scroll","x":420,"y":280,"deltaY":-4.5,"modifiers":262144,"precise":true}
{"id":5,"op":"frame","count":1,"capture":"after.png"}
{"id":6,"op":"quit"}
JSONL
```

也可以将命令写到文件，并把 `--script-file -` 换成 `--script-file commands.jsonl`。每条命令返回一行 `COASTAL_SCRIPT` 和对应的 JSON。`frame` 每次推进 1 至 600 帧，`capture` 写出最近一帧，`state` 返回视口大小与当前帧号。PNG 路径相对于新输出目录，已有文件会保留。

`scroll` 需要视口坐标 `x` 和 `y`。`deltaX`、`deltaY` 默认为零，`scrollingDeltaX`、`scrollingDeltaY` 默认沿用对应的原始增量。可选字段 `modifiers`、`phase`、`momentumPhase` 默认为零，`precise`、`inverted` 默认为 `false`。上例用 Ctrl 加滚轮缩小测试色块。滚动命令直接传给当前会话，帧号在下一条 `frame` 命令执行时推进。

## 运行自制等距对局

宿主按屏幕的 `CVDisplayLink` 刷新脉冲呈现，异步会话在新帧就绪时发通知。每个脉冲最多提交一帧，空帧最多补试一次；缺帧仍反映在真实 drawable 呈现间隔中。组件保留两个就绪帧、最多四份不可变快照，并通过背压等待，不跳过模拟帧。Mac 上的生产线程使用标准 `USER_INITIATED` 优先级。

普通自制对局会标记首张完成的二维图。Metal 收到这张图的实际显示时间后才提交后续帧。若系统跳过该 drawable，宿主会在 GPU 释放缓冲后重投同一帧，沿用原有刷新节拍。会话可通过 `FrameCommit::requires_display_confirmation` 标记需要相同处理的二维帧。

普通 Metal 窗口关闭后，`MAC_HOST_METRICS.physicalDisplayClock` 报告实际呈现的首尾时刻、间隔数和平均 FPS。`firstHostFrameNs` 是从启动到宿主接受首帧的耗时，标记帧在宿主查到显示确认后才计入。重复的屏幕时间只计一次。如果回调乱序且早期记录已从采样缓冲区移出，平均 FPS 显示为 `null`。

C++ 宿主可将 `LaunchOptions::producer_pacing` 设为 `ProducerPacing::WallClockBackpressure`。队列最多保存两帧。生产线程在队列有空位时推进，每次将实际经过的时间传给模拟。默认模式使用会话指定的帧间隔。

线程安全的 C++ 会话可显式调用 `make_presented_session()` 使用独立生产线程。初始化时仍在宿主线程读取视口、帧间隔和不可变地形；帧推进及输入随后由单一工作线程执行，不能同步等待 AppKit 主线程。就绪回调必须短小、不阻塞，宿主通过弱状态撤销关闭后的通知。复制到宿主外部缓冲的 2D 帧不声明自己拥有该缓冲，独立像素与 3D 场景则保留快照所有权。`make macos-host-test` 包含通知、关闭、异常、缓冲生命周期和刷新节拍回归。

`make rts-test` 会验证地图、绘制、采集、交火、存档和回放，并用脚本完整跑完一局 1v1。用同一份地图和规则可打开 Mac 窗口。

```sh
make macos-host
match_dir=$(mktemp -d)
python3 tests/rts_fixture_data.py "$match_dir"
./build/CoastalHost.app/Contents/MacOS/CoastalMacHost \
  --data-dir "$match_dir" --skirmish-map Basin.map --strict-audit
```

你操控蓝方，地图中的其他各方按固定脚本生产并进攻。二维对局可按住右键拖动地图卷屏，也可用窗口边缘、方向键或滚轮移动镜头。Ctrl 加滚轮缩放。

F5 和 F9 默认使用数据目录中的 `CoastalHost.snapshot`。资料在只读目录时，可在启动参数末尾加 `--save-dir "$save_dir"`，指向一个已有的可写目录。此时 F5 和 F9 都使用所选目录里的同名存档。原数据目录里的旧档保留在原处，再次省略该参数即可按原路径读取。显式指定的目录不可用时，宿主会报错并退出。

从 Finder 启动普通对局后，可在 **File → Save a Copy…** 把当前进度另存为 `.snapshot`，例如存到「文稿」。**File → Load Saved Progress…** 从选中的存档继续。数据目录可保留为只读，F5 和 F9 仍使用原先的快档位置。打开文件面板时对局暂停，点「取消」会继续当前对局。

保存或读取完成后，普通窗口标题会显示 `Saved`、`Loaded`、`Save failed` 或 `Load failed`，约 3 秒后恢复。期间有新的存读档结果时，窗口会显示最新结果并重新计时。失败原因可在启动宿主的终端查看。

| 操作 | 键鼠 |
| --- | --- |
| 部署基地、选择建造位置 | 左击选中 Pioneer，再单击它可原地部署，D 键也可部署。G 发电站、M 矿场、W 工坊，按键后左击地格放置。 |
| 生产与集结 | C 采集车、Q 轻型机动单位、E 重甲单位、R 远程单位。P 暂停或继续，U 取消队尾并退款。选中工坊后左击地面设集结点，也可按 T 后左击。 |
| 选择与编队 | 左击本方单位切换选择，Shift 加左击切换单个单位的选中状态。左键拖框选中范围内的单位，Shift 拖框追加。Ctrl+1–9 保存编队，1–9 调用。 |
| 下令 | 选中部队后左击可通行地面移动，左击敌方实体指派武装单位攻击。Option 加左击按目标所在地格移动。右键单击清空选择，建造或集结模式中优先取消当前模式。H 驻守，空格定位所选单位或基地。 |
| 存读档 | F5 快速保存，F9 读取快档。File 菜单可另存或选择存档。 |

运行 `make build/macos_host/classic_pointer_test && ./build/macos_host/classic_pointer_test`，可在无窗口的自制对局中复验鼠标操作、实际移动、F5 保存与 F9 恢复。给测试程序传入一个新的输出目录可保留每次操作对应的存档。

### 在 Apple Silicon 上复验双架构存档

可选回归要求已有 Rosetta、macOS 命令行开发工具和 Python 3.9 或以上版本。从干净的仓库源码目录运行以下命令。脚本会创建新的输出子目录。

```sh
python3 tests/macos_host_save_interop_test.py "$(mktemp -d)/save-interop"
```

脚本使用仓库生成的自制地图和规则，分别编译并验证 arm64 和 x86_64 的宿主会话助手。六个独立进程通过普通 F5 和 F9 路径验证连续运行、同架构冷读和双向跨架构冷读。每次在第 36 步保存或恢复，再推进到第 72 步。测试检查玩家生产暂停状态和两步的完整存档字节。每个进程的实际架构、Rosetta 状态、保存结果和失败日志都可从输出目录核对。环境不支持时输出跳过原因并返回 77。

复验使用同一台 Apple Silicon Mac 的无窗口宿主会话。实体 Intel Mac、显卡和窗口交互需要单独验证。

自制 `COASTAL_MAP` 文本地图使用 `.` 平地、`/` 坡道、`=` 高地、`~` 水面、`#` 障碍、`o` 矿点、`a` 至 `h` 是按顺序启用的 2 至 8 个出生格。`coastal_rules.tsv` 保存造价、生命、速度、视野、伤害和生产参数。

公开的 `tests/fixtures/EightHarbors.map` 提供八方自制地图。以 `tests/fixtures` 为数据目录，并传入 `--skirmish-map EightHarbors.map` 即可开局。各方独立结算，最后一方存活时获胜。三方以上使用 v5 存档，两方场景按原记录内容继续使用 v1 至 v4。

### 单格内的步兵站位

通用模拟的 `World::spawn` 接受可选的站位索引。索引 0 是中心，1 至 4 是四角。同方每格最多容纳三人。默认生成的单位占用整格。移动提交按实体 ID 处理同时抵达的单位，出发格的移动尾迹也会占用站位。包含子格的存档使用 v4，可保存当前和上一步的站位。`make build/rts_core/infantry_subcell_test && ./build/rts_core/infantry_subcell_test` 可复现 150 步移动及 1、4、8 线程快照比较。

## 多核与千单位验证

一般对局可用 `--threads=1`、`--threads=4` 或 `--threads=8` 选择计算线程数。默认用单线程。模拟先根据同一时点并行计算，再按单位 ID 顺序处理移动冲突、攻击和随机数。等距画面按 64×64 像素分块，同一地图和相机在各线程配置下得到一致的像素。

```sh
make -j4 CXXFLAGS='-std=c++20 -pthread -O2' rts-stress-bench macos-host
./build/rts_core/stress_bench --threads=1,4,8 --steps=3600
./build/CoastalHost.app/Contents/MacOS/CoastalMacHost --stress --threads=8 --strict-audit
```

压力场景使用 512×512 自制岛屿和 1,200 个单位。每步有 600 个单位移动、另外 600 个单位实际开火。基准逐组计时，每 60 步比较完整存档和两方视野。压力窗口位于屏幕角落并保持可见，便于换到其他应用时继续记录实际显示帧间隔与进程峰值内存。距离数组默认共享 256 MiB 总预算，包含驻留、并行构建和修复所需的距离数组。满额后目标引用仍然有效，冷路径可以按需查询准确距离。

### 工作线程派发基准

线程池为每个持久工作线程保存独立的待办任务与条件变量，只唤醒本轮参与的线程。调用线程仍执行 lane0，并等待所有参与线程完成后返回；异常继续在全部任务汇合后按 lane 顺序报告。`rts_worker_pool_test` 增加了参与数反复变化、多线程同时抛错及随后复用的回归。

```sh
make -j4 build/rts_core/worker_pool_test rts-worker-dispatch-bench
./build/rts_core/worker_pool_test
./build/rts_core/worker_pool_dispatch_bench --rounds=2000 --label=mailbox
```

独立基准不读取游戏文件。它在1、4、8个配置线程下，分别派发2、8、1,200、12,000项固定整数工作；每组先预热100轮，再记录指定轮数。2项工作会让较大的线程池只启用部分线程。每种工作量的校验和必须与单线程一致，否则程序失败退出。JSON 行报告实际参与线程数、调用到汇合返回的总耗时、回调进入时间差，以及最后一个回调结束到返回的耗时；计时包含回调自身的两次时钟读取，关闭了线程池逐任务用量采样。

比较改动前后时，在两个隔离构建中使用同一份基准源码、相同编译器、优化选项、轮数和硬件，并交替执行多轮。输出保留系统版本、架构、编译器及计时前后各线程的身份与 QoS 读取结果。基准不设置调度策略；QoS 是端点观测，不证明整段运行的策略或核心放置，平台不支持时会明确报告。请保留完整输出和退出码，再用上面的完整压力场景检查整体影响；此微基准不代表整场模拟或显示帧率的提升。性能对照应按上述条件在目标设备复测。

## 导入地图的相邻通路

导入器可在 `Map.travel_edges` 提供每格一个字节，按 NW、N、NE、W、E、SW、S、SE 表示允许通过的相邻边。两端都允许才能通行；对角移动还要求两侧地格与四条直边可通行，避免从边角穿过障碍。数组为空时沿用原有平地通路。

导航距离场与单位实际移动使用同一组约束。只修改边也会使旧距离场失效。带边约束的地图使用 V3 存档保存这些数据，原有 V1、V2 存档仍可读取，未使用边约束时的写出格式保持不变。`make rts-test` 会验证单端关闭、绕行、边变更、读档续跑，以及 1／4／8 个实际参与线程的逐帧一致性。

## 外部动态障碍层

接入方可在导航 owner 线程调用 `Navigator::set_obstacle_mask`，传入与地图地格数量相同的字节数组；非零值表示额外阻挡。导航器会复制数组，调用方随后可以修改或释放原数组。传入空数组会清除这一层，地图自身的水面、岩石、建筑锚点和相邻通路约束仍然生效。

setter 先保存数据；下一次 `World::tick` 会更新距离场。手动调用 `next` 前须先调用 `prepare(world)`，尺寸错误也在 `prepare` 时报告。掩码由接入方保存，读档后应重新传入。若移动目标仅被这一层阻挡，单位会接近并等待；解除阻挡后才能进入目标格并结束移动命令。

## 动态移动段与外部已准备步

接入方可在导航 owner 线程调用 `Navigator::set_transient_segments`，传入仍在插值的单格移动段及其 owner，并配合 `set_transient_occupancy` 提供实际车体、起点尾部与下一格占用。每轮替换完整快照，移动结束后传入空数组或剩余段；在 `next()` 或工作线程读取前调用 `prepare(world)`。段端点须在地图内且相邻。相反对角线的内部交点会阻挡其他 owner；动态侧格本身保留绕行语义，地形、建筑、障碍层和导入边的静态转角约束继续生效。

外部朝向控制器若已选定本轮实际准备的下一步，可调用 `set_prepared_move_steps` 传入 `PreparedMoveStep{owner, next}`，再调用 `prepare(world)`。该 owner 只能提交这一步；`next=std::nullopt` 表示本轮等待，未列出的 actor 保留正常候选。每轮重新提供或清空该快照，所有 setter 和 `prepare` 都须避开工作线程读取。导航查询、worker 规划和稳定提交共享这些约束，提交阶段还会阻止同一轮新接受的对角线相交。上述信息均由接入方从当前运动状态推导，不写入对局存档。新增成员改变 `Navigator` 对象布局，库与调用方须一起完整重编。

载具目标在八格以内时，如果多名友方步兵挤在同一格挡住正常前进方向，导航器会尝试按地面移动代价绕行。步兵保留原位，载具继续执行原移动命令。绕行逐步遵守建筑、转角、活动段交叉及已准备步约束。

`make rts-test` 包含自制的 `mobile_segments_test`，覆盖活动段等待与释放、owner／无效输入、外部已准备步、反向 ID、存读档续跑，以及 1／4／8 线程的逐步完整快照比较。这些用例验证通用单格移动机制；真实载具的插值、朝向和画面表现需由接入方另行验证，任意交通的活性也需单独验证。

## 闭合移动目标环与 prepare 快照

当同一方多个仍在执行普通 Move 的单位，分别把相邻另一单位的实际车体格作为目标，可能形成闭合依赖环。导航器在正常下降方向全部不可用时，只允许这个真实环中 ID 最小的成员尝试安全的等距离侧步；原目标格保留，空出原格后其他成员继续各自命令。实际车体索引由 `prepare(world)` 构建，`prepared_body_owner(cell)` 只返回唯一的实际 owner。开放链、共享的已停稳目标、仅有来源尾格、敌方成员、仍有 `move_wait` 或活动段的节点，都不触发这条路径。静态转角、已准备步、占格和段交叉约束仍参与候选过滤；没有安全出口时保留原命令等待。

接入方仍在 owner 线程逐轮调用 `set_transient_occupancy`、`set_transient_segments` 和 `prepare(world)`。`transient_owner_moving(owner)` 表示最后一次成功 prepare 中显式归属于该 owner 的活动段，包括直向和斜向段；未知 owner 不归给无关单位。setter 暂存新列表或清空请求，prepare 才发布 owner 快照，非法段被拒绝时原 owner 快照保留。所有更新须避开工作线程读取。上述索引和侧步选择都是派生结果，不增加存档字段；读档后应从恢复的状态重新准备，库和调用方也须完整重编以更新对象布局。

`make rts-test` 增加自制的 `goal_cycle_test`，覆盖 2／4 节点、反向 ID、精确到达原目标、300 步稳定性、存读档与 1／4／8 线程完整快照，以及活动段、转向等待、重复／未知 owner、暂存／发布／拒绝边界。这项修复只覆盖上述可解的闭合依赖环，不承诺任意交通都能自行解开；真实载具和画面表现仍由接入方验证。

## 视野受限的自适应对手

在自制对局命令中加 `--adaptive-ai`，各电脑方会依据各自的资源、已探索地形和侦察到的敌情调整生产、扩张、侧翼与集火。加 `--strict-audit` 可在终端查看已观察兵种、效用分值和生产偏好的变化。存档一并保存侦察记忆和当前集火目标。

```sh
make rts-ai-bench
./build/rts_core/ai_bench tests/fixtures/coastal_rules.tsv
```

基准用同样的起始资金与数值表，在三张自制地图上各跑十局，轮换自适应方的出生侧。每局输出种子、策略日志、结算和胜负。

## 在同一局切换 Metal 3D 视图

支持 Metal 的 Mac 窗口内按 **V** 切换等距视图和 3D 视图。3D 中用中键拖动或方向键调整角度，滚轮缩放，空格定位所选单位或基地。左键点选、拖框与右键下令仍使用对局的逻辑地格。地形、单位和水面由自制地图与几何数据生成。

可在 1,200 单位压力场景自动切换两次并记录实际显示间隔。窗口开始使用等距图，第 151 帧进入 3D，第 931 帧切回等距图。

```sh
make macos-host
./build/CoastalHost.app/Contents/MacOS/CoastalMacHost --stress --threads=8 --strict-audit --cycle-views
```

## 一起开发

动手前先查已有 Issue 和进行中的 PR，在原讨论里说明谁负责哪一部分。一个 PR 解决一个能独立验证的问题，相关测试随改动一起提交。性能改动请附地图大小、线程数、硬件及串行对照。[认领任务和拆分 PR 的方法](CONTRIBUTING.md)

可以先写一个有两条通路的例子，封住其中一条，比较局部修复与完整重算的距离场，再检查不同线程数的结果是否相同。这样的贡献不需要游戏文件，一份能稳定复现差异的用例就有价值。

本仓库提供兼容性研究中的独立代码。游戏本体、原版资源和第三方商标归各自权利人所有。请使用自制网格和有权公开的文件贡献代码与测试。代码许可见 [LICENSE](LICENSE)。
