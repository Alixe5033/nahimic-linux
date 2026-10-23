# nahimic-linux

Nahimic APO4 的 Linux 移植：一个 LADSPA 插件加一个终端控制面板，挂在 PipeWire 的
filter-chain 上，用原厂 .nsx 调音数据重建笔记本扬声器的处理链。

逆向依据见 `~/Code/reverse/nahimic/REPORT.md`。本仓库只包含可运行的实现。

## 做了什么

信号顺序对齐原 DLL 的 `g_RenderGlobal_desc` 端点链：

```
输入增益 → 低音/高音/人声搁架与峰值 → 10 段 EQ → 2048 抽头设备校正 FIR
       → DRC 音量稳定 → 输出增益 → 音量相关低音增强
       → 三段扬声器保护 → 前瞻限制器 → 钳位
```

| 模块 | 实现方式 | 与原版的对应 |
|---|---|---|
| 双二阶滤波器 | RBJ Cookbook，双精度设计系数，与 `SignalPrimitives::BiQuadParameters::GenTaps` 相同的三条 alpha 路径 | 一致 |
| 设备校正 FIR | 2048 抽头，均匀分段频域卷积，块长 256，延迟 5.3 ms | 参数与抽头完全来自 .nsx，实测频响与直接 DFT 误差小于 0.02 dB |
| 10 段 EQ | 32/64/125/250/500/1k/2k/4k/8k/16k，Q=1.4 | 频点与原厂一致，Q 为估计值 |
| EQ 预设 | 17 个预设，直接取自 Nahimic3 应用包内的 JSON | 数值一致 |
| 模式 | Music/Movie/Gaming/Communication，参数取自 AudioProfiles 下的 .nsx | 数值一致 |
| DRC | 两段动态控制：在 `Limiter1FreqHz`（250 Hz）分频，低段单检波器按 profile 的攻击/释放，高段三个检波器（短/中/长时间常数）取最严的一个；曲线为阈值以上超出部分乘 `1-Rate`，末级加 profile 的输出增益 | 参数取自 profile，短中长时间常数未在 .nsx 下发，用可配置缺省值 |
| 多段压缩 | 2 到 5 段 LR4 分频，每段阈值、参考上限、速率、增益，段内快压限；默认 2 段，按 profile 只有 Movie 与 Communication 打开 | 两段分频与参数取自 profile，段数可配 |
| 低音增强 | 随音量在 `FreqHzAtMaxVolume` 与 `FreqHzWhenThresholdReached` 之间滑动，增益按 `GainMaxVolumeThreshold` 缩放 | 参数取自 profile |
| 扬声器保护 | 频域 18 段逐段衰减：帧长取块长两倍、sqrt-Hann、50% 重叠，段能量换成 dBFS 后与阈值表逐段比较，超阈值即衰减，快压慢放，声道联动可关 | 33 段阈值表与 profile 里的 18 个数值一一对应；段划分取 40 Hz 到 16 kHz 的对数分度，是估计值 |
| 限制器 | 64 采样前瞻，立体声联动，天花板 -1 dBFS | 原版另有 clipper，此处保留 |
| 立体声展宽 | 中侧处理，只提升带限的差信号（默认 200 Hz 到 8 kHz），单声道内容与低频不动 | 频带边界与原版参数同名，宽度为配置项 |
| 音量提升 | 直接加到输出增益上，由限制器与钳位兜底 | `VolumeBoostState` / `VolumeBoostGainDB` |
| 参数均衡 | 十个可配置双二阶，类型支持低通/高通/带通/陷波/全通/峰值/低架/高架 | `CorrectionParametricEqFilter1..10`，配置在文件里 |
| 虚拟环绕 | 立体声先上混成 7.1（中置、侧、后、低频按系数抽取），再用原厂 HRIR 逐方位卷积到双耳；方位 30/30/0/110/110/150/150 度，5 度网格等功率插值 | 数据与原版同一套，上混矩阵为简化实现 |
| 混响 | 未实现 | IR 由服务端下发，安装包里没有独立文件 |

已知差距：扬声器保护的段划分与增益合成仍是近似，DRC 的控制律未完全还原，
虚拟环绕与混响需要 HRTF 卷积器。

## 构建与安装

```
make                 # 需要 gcc、make、python3
./tests/run.sh       # 验证：FIR 频响、满幅噪声稳定性、配置检查
./install.sh         # 装到 ~/.local，并写入 pipewire 配置
```

安装后重启音频栈并选中新的输出设备：

```
systemctl --user restart pipewire pipewire-pulse wireplumber
wpctl status                  # 找到 "Nahimic Linux" 的 id
wpctl set-default <id>
```

卸载：`./install.sh --uninstall`。

安装脚本在写配置前会先 dlopen 一次插件做自检，插件加载失败就中止，
避免一个坏配置让 pipewire 起不来。

## 麦克风链

第二个插件 `nahimic_capture_chain`（独立 `nahimic_capture.so`，因为 filter-chain 只认
一个库里的第一个描述符）挂在麦克风侧，只创建可选的输入源 `Nahimic Linux Microphone`，
不改系统默认输入，链本身默认关闭，在面板里按 tab 切到麦克风页再打开。

包含三块，默认值取自原版 profile：

| 模块 | 说明 |
|---|---|
| 降噪 | 统计式谱减，帧 512 / 跳 256 / sqrt-Hann，判决引导的先验 SNR，噪声底按语音存在与否分别快跟或慢漏；增益下限取原厂 Global.nsx 的 0.0316 即 -30 dB，强度系数默认 1.5 |
| 噪声门 | 向下扩展器，深度可调而不是硬切；阈值支持手动或自动跟踪噪声底（约 1 到 2 秒收敛），3 dB 迟滞防抖 |
| 采集 EQ | 31、62、125、250、500、1k、2k、4k、8k、16k 十段，Q 1.4 |
| 采集压缩 | 两段，200 Hz 分频，阈值 -36 dB，参考 -12 dB，速率 0.5，快慢释放 0.15 / 0.05 秒 |

降噪对应原版的 AmbientNR，参数名一一对应（Floor、Rate、OverFactor、SNR 与功率平均时间、
WonderWallFactor、CompensationGainDB）。AEC 与 Beamforming 不在这条链里，属于另外的算法工作。

## 均衡器与参数均衡

十段均衡有一条调音台式页面，两次 tab 进入，十个推子对应 32 Hz 到 16 kHz：

```
 Equalizer   on   Heavy Bass
  +12
   +9
   +6         #     #
   +3   #     |     |                                   #
   +0                     #     #     #     #     #           #
   -3
  0dB     32    64   125   250   500     1k     2k     4k     8k    16k
        +2.0  +7.0  +5.0  +0.0  -1.0  +0.0  +0.0  +0.0  +2.0  +1.0
```

左右选频段，上下每次调 0.5 dB（范围 ±12），`p` 切原厂预设，空格开关整段 EQ。
任何一次调整都会从预设切到自定义，保存后写入配置文件的 `eq_band0` 到 `eq_band9`。

再按一次 tab 是 `Parametric EQ` 页，那里是十个可配置的滤波器。

```
 Parametric EQ   on   editing: gain
 > 1 [x] peak     1000 Hz  +6.0 dB Q 1.00
   2 [ ] peak     1000 Hz  +0.0 dB Q 1.00
```

上下选滤波器，`t` 在类型、频率、增益、Q、开关之间切换编辑对象，左右调值，
空格开关这一条。保存后写回配置文件。

配置文件里同样可写，`peq1` 到 `peq10`，格式是 `类型,频率,增益dB,Q`：

```
peq = 1
peq1 = peak,3000,3,1.2
peq2 = highshelf,8000,-2,0.7
peq3 = hpf,40,0,0.707
```

类型可取 `lpf`、`hpf`、`bpfs`、`bpf`、`notch`、`apf`、`peak`、`lowshelf`、`highshelf`。
注意它与十段 EQ 是串联的，两者都会作用。

## 虚拟环绕

打开后立体声先上混成 7.1，再把每个声道按方位卷积成双耳信号：

```
左前 ±spatial_angle（默认 30 度）、中置 0、侧环绕 ±110、后环绕 ±150、低频 0 度
```

HRIR 就是驱动包里那套水平面 5 度网格（72 个方向、261 抽头），相邻方向等功率插值。
开启时会跳过设备校正 FIR，因为那条曲线是修喇叭的，用耳机时不该叠加。面板里
"Virtual surround" 一行开关，左右键改虚拟扬声器的张角（10 到 60 度）。

代价：十六条 261 抽头卷积，整条链全开时约 10% 单核实时；只听音乐时一般不需要开，
看电影或游戏时打开才有意义。设备 profile 建议配耳机那条
（驱动包里的 `Generic_Headphones.nsx`）。

## 控制面板

```
nahimic-tui
```

```
 Mode    1 Music   2 Movie   3 Gaming   4 Communication
  Bass boost            +0.0 dB
  Treble boost          +0.0 dB
  Voice boost           +0.0 dB
  Equalizer            Heavy Bass  [on]
  Volume stabilizer    on
  Speaker protection   on
  Limiter              on
  Input gain            +0.0 dB
  Output gain           +0.0 dB
  Mute                 not muted
 L [############........]  -12.3 dB   R [##########..........]  -15.1 dB
 gain reduction   -3.2 dB    protection   -1.4 dB    sink volume  80%
```

多段压缩那一行用左右键改段数（2 到 5），开关用空格。两段分频是精确平直的，
段数往上会在分频点出现最多 1.4 dB 的凹陷，测试里量化过。

按键：`1-4` 切模式，上下选行，空格开关，左右调增益或切预设，
`p` 切预设，`m` 静音，`tab` 在渲染、麦克风、均衡器、参数均衡四页之间循环，
`s` 存到 `~/.config/nahimic-linux/config.ini`，`q` 退出。

模式会带出该模式的低音、高音、人声增益和 EQ 预设；行内左右键是相对偏移，
叠加在模式基准值上。

音量来自 `wpctl get-volume @DEFAULT_AUDIO_SINK@`，供低音增强使用；
不想让它轮询就设 `NAHIMIC_NO_VOLUME=1`。

## 状态交换

插件只有 5 个 LADSPA 端口（左右入、左右出、Bypass），其余参数走
`/dev/shm/nahimic-linux-ctl` 的共享内存块，定义在 `src/ctl.h`。
插件启动时读 `~/.config/nahimic-linux/config.ini` 作为缺省，
TUI 存在时以 TUI 为准。没有 TUI 也能正常工作。

`ctl-dump` 打印这个块的当前内容，方便无 UI 调试。

## 设备识别

插件启动时按下面的顺序挑调音数据：

1. 环境变量 `NAHIMIC_DEVICE=<hwid>`，按子系统号强制指定编译进来的机型，例如 `1D053005`。
2. 环境变量 `NAHIMIC_DEVICE=/path/to/xxx.nsx`，从调音文件直接加载。这条路径的接口
   已经定好（`nh_device_load_nsx()`），解析器尚未实现，目前返回 `-ENOSYS` 并回退。
3. 自动识别：读 `/proc/asound/card*/codec#*` 的 `Subsystem Id`，取前八位与机型表匹配。
4. 都不匹配时用编译进来的默认机型。

想确认命中了哪一套数据：

```
./offline-test --device
```

更换机型仍是 `make profiles` 那一步，加上在 `src/device.c` 的 `profiles[]` 里加一行，
把生成的表挂上去；插件本身不需要改。

## 换机型

`src/profiles.h` 由 `tools/gen_profiles.py` 从原厂 .nsx 生成。换机型时：

```
make profiles \
  DEVICE=~/Code/reverse/nahimic/oemext/cabcnxt/Devices/1D053005_1D053005C5500100_Speakers.nsx \
  PROFILES=~/Code/reverse/nahimic/oemext/cab/AudioProfiles \
  PRESETS=~/Code/reverse/nahimic/appx/Settings/v1/EQPresets
```

同一份数据也可以从 `NH3ProductSettings.cab` 里按本机 Subsystem ID 找到对应文件。

## 目录

```
src/nahimic_ladspa.c   LADSPA 描述符、链、控制块
src/dsp.c/.h           biquad、FFT、分段卷积、分频、包络
src/ctl.h              共享控制块布局
src/ini.c/.h           配置文件
src/profiles.h         生成的调音数据
tui/nahimic-tui.c      终端控制面板
host/offline.c         不依赖 PipeWire 的驱动与测试工具
tools/gen_profiles.py  .nsx 到 C 头文件的生成器
tools/check_fir.py     频响回归检查
data/50-nahimic.conf   filter-chain 片段
tests/run.sh           测试入口
```
