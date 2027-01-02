# rookie_nle

RookieCut 的非线性编辑模型、图编译与帧调度层。

## 构建与测试

```bash
git submodule update --init --recursive
xmake f -m debug -y
xmake build rookie_nle_tests
xmake run rookie_nle_tests
```

仅构建库：

```bash
xmake build rookie_nle
```

`rookie_nle` 产出动态库 `librookie_nle.so`（平台等价物）。

### ImGui 播放 Demo

仓库内置 `rookie_nle_demo`（ImGui + SDL2，播放/暂停、逐帧步进、seek/进度条、循环播放；检测到视频音轨时通过 SDL 音频队列播放并由音频时钟驱动视频同步）。默认加载：

```text
/media/sda1/downloads/videos/bilibili/minecraft/无限取出所有材料！完结 我的世界 多方块笙息空岛.mp4
```

构建并运行；也可以传入其他视频路径覆盖默认值：

```bash
xmake build rookie_nle_demo
xmake run rookie_nle_demo
xmake run rookie_nle_demo /path/to/video.mp4
```

快捷键：空格播放/暂停，左右方向键逐帧步进，Esc 退出。当前 demo 为播放版，未包含导出 UI；控制逻辑位于 `demo/demo_controller.*`，通过公开 `NleSession` 接口加载媒体、创建视频轨时间线（带音频素材由 `InsertClipCommand` 自动创建/复用链接子音频轨，不再手动创建根 `A1`）并接收预览帧与音频输出（`demo/sdl_audio_sink.*` 实现公开 `AudioSink` 接口）。底部“Pipeline Nodes”面板仅通过 `TimelineService::pipeline(frame)` 的公开只读快照实时可视化当前帧的内部节点链路：包括节点 ID/类型/所属域、输入输出端口（类型、格式、分辨率、帧率、连接关系）、资源标记、GPU work/required_caps、stateful/cache 元数据、节点连线和时钟模式；悬浮节点可查看完整端口详情（可用 `Nodes` 开关折叠）。

根项目默认只构建 `rookie_nle` 及其依赖库；`rookie_base` / `rookie_rhi` / `rookie_infer` 的 test/app 目标默认关闭，infer 的 LibTorch 与 UI 选项在根项目关闭，避免无关三方测试与重依赖进入当前构建。三方测试请在对应 submodule 内独立运行。

安装到指定前缀：

```bash
xmake install -o <prefix> rookie_nle
```

安装产物包含 `include/rookie_nle/` 下的应用级公开头、公共值类型头、插件 C ABI 头 `plugin_api.h` 与 `libs/librookie_nle.so`（及其运行时依赖库）；入口为 `include/rookie_nle/nle.h`。安装采用 allowlist：只安装 `nle.h`、`nle/{types,commands,services,session}.h`、`core/*` 公共值类型、`plugin_api.h` 和 `base/error/{status,result}.h`；内部 graph/schedule/persist/plugin 实现头/节点/操作图头文件不安装。

插件：所有新能力以 `NodeTier`（Clip/Task/Render）+ `NodeDescriptor` 注册；外部插件按 `SessionOptions::plugin_dirs` 加载，通过 `plugin_api.h` 的 C ABI 导出 manifest 与 render/task entries。示例见 `examples/plugins/sample_render_plugin/`（可选目标 `rookie_nle_sample_plugin`），完整约定见 `docs/design/plugin-architecture.md`。安装时会把项目内头文件引用改写为 `rookie_nle/...`，消费者使用 `<prefix>/include` 作为 include root。

## 公开接口

仓库内应用级入口为 `src/nle/nle.h`（源码 include root 为 `src/`）：

```cpp
#include "nle/nle.h"
```

安装后入口为 `<prefix>/include/rookie_nle/nle.h`（include root 为 `<prefix>/include`）：

```cpp
#include "rookie_nle/nle.h"
```

应用层通过 `NleSession::open` 打开工程，经 `ProjectService`、`MediaService`、`TimelineService`、`EditService`、`PlaybackService`、`ExportService`、`EventService` 使用只读快照、强类型命令、事务/预览事务、素材库、预览帧、音频输出、导出任务和版本化事件。公开类型均为值对象，不暴露节点、调度器、RenderGraph、FFmpeg/RHI/infer 或 SQLite 类型。`PlaybackService::set_audio_sink(AudioSink)` 接入音频输出后，带音频轨的播放由 `AudioPlaybackNode` 在统一操作图中流式解码/混音并向 sink 写 PCM，视频预览改用 `AudioPlaybackClock` 按实际已播放采样数推进，实现音频主时钟的 A/V 同步；无音频 sink 或无音频内容时回退系统时钟。`TimelineService::pipeline(frame)` 返回 `PipelineSnapshot` 值对象（`PipelineNodeSnapshot`/`PipelinePortSnapshot`/`PipelineEdgeSnapshot`），完整描述当前帧 render 节点与 `audio_playback` 操作节点（含端口、资源、GPU work、stateful/cache 元数据和边），上层无需也不直接接触内部 `INode`/`OperationNode`/图类型即可可视化内部节点结构。

层级轨道模型与编辑：`Track` 支持 `parent_id`、`link_state`、`linked_track_id` 与轨道级 `effects`，`TrackKind` 增加仅作为视频轨子轨的 `Effect`/`Algorithm` 类型；`TimelineSnapshot::tracks` 保持扁平 DFS 先序列表并通过 `TrackSnapshot.children` 提供嵌套树（另含父子/链接字段），`TimelineService::hierarchy(HierarchyQuery)` 返回 `TimelineHierarchySnapshot` 的树形 `roots` 与扁平先序 `rows`（含 `depth/parent_id/expandable/has_children/link_state/linked_origin_id`，支持 `visible_range`/`include_hidden` 过滤及嵌套时间线叶子节点）。公开命令支持 `AddTrackCommand{parent}` 子轨、`InsertClipCommand{link_audio=true}` 在视频轨插入带音频素材时自动创建/复用链接子音频轨、`DetachAudioTrackCommand`/`AttachAudioTrackCommand`、轨道级 effect 参数/关键帧/范围操作与级联 `RemoveTrackCommand`，均纳入统一事务与撤销重做；`SplitClipCommand`/`MoveClipCommand` 对匹配的链接子音频片段做视频→子音频单向同步（拆分生成稳定右片段 ID，移动平移相同帧偏移，音频冲突时整条命令原子回滚），`CopyClipCommand` 支持默认/指定目标轨道与起始帧、同轨道类型校验、重叠校验、新片段/EffectId/TransitionId 深拷贝、按 `copy_effects`/`copy_transitions` 开关平移 effect `active_range` 与关键帧时间、保持转场时长，并在 `link_audio` 下复用或创建目标视频轨的链接子音频轨并同步复制音频片段及其效果/转场；父轨道属性/重排/删除及音频链接变更会将父节点与所有后代轨道 ID 写入 `CommandResult.affected` 与 `TimelineChanged`/`PreviewTimelineChanged` 事件（轨道禁用/静音/solo 与链接规则在渲染与音频播放中按子树继承生效），事务与撤销重做完整恢复整棵子树与链接。时间线持久化 schema v3 写入层级字段并兼容读取旧 v1/v2 扁平数据，渲染与音频播放按根视频轨、启用的 Effect/Algorithm 子轨和链接子音频规则执行（父轨禁用/静音与 solo 级联生效）。

内部执行链路：编辑命令是同步领域事务（版本递增、撤销重做、不可变快照）；媒体探测/导入、工程保存、预览与导出等耗时操作构造统一操作节点图/渲染图，提交同一 `RenderScheduler` 执行，进度与完成结果通过事件返回 UI 线程。底层 `EditSession`、`PlanCompiler`、`EditGraph`、`RenderGraph`、`RenderScheduler` 等仍留在源码树内部作为引擎实现。依赖 `rookie_base`、`rookie_rhi`、`rookie_infer` 均为锁定提交的 submodule；UUID 生成/格式化/解析由 `rookie_base` 的 `Uuid` 模块提供，不再链接系统 `libuuid`。

媒体编解码：`xmake` 自动引入 FFmpeg 7.1（静态链入 `rookie_nle`，公开头不暴露 FFmpeg 类型）。编解码分为两层：能力层 `VideoDecoder` / `VideoEncoder` 通过 `VideoDecodeOptions::backend` / `VideoEncodeOptions::backend`（默认 `Auto`，当前解析为 `FFmpeg`）选择并调用后端；后端层由 `VideoDecoderBackend` / `VideoEncoderBackend` 定义接口，`FFmpegVideoDecoder` / `FFmpegVideoEncoder` 直接封装 FFmpeg 会话。FFmpeg 解码默认自动检测可用的硬件解码设备（VAAPI/QSV/VDPAU/CUDA/DXVA2/D3D11VA/VideoToolbox/MediaCodec 等，具体取决于 FFmpeg 构建启用的硬件加速后端与系统驱动），硬件打开或运行失败时自动回退软件解码；`VideoDecodeOptions::prefer_hardware=false` 可强制软件解码，`VideoStreamInfo` 记录实际是否硬件解码及设备名，`Capabilities::video_decoders` 会以 `backend=FFmpeg, hardware=true` 列出检测到的设备。编码继续使用 FFmpeg 软件路径；RHI 不参与编解码，后续 `VideoToolbox` 或其他编解码后端仍可通过注册接口扩展。当前支持 RGBA8 视频解码（顺序 / seek）与编码（默认 `mpeg4` / MP4）；`VideoDecoder` 内置按帧号索引的有界 LRU 帧缓存（`decode_frame(FrameNumber)` 取帧，缓存命中直接复用；首次请求非零帧直接 seek 到目标，当前位置前向请求顺序解码填充中间帧，后退未命中或显式 seek 时清空缓存）；音频解码通过 `AudioDecoder` 能力层/后端注册表与 `FFmpegAudioDecoder`（libswresample 重采样为交错 float32 PCM，支持按采样 seek），媒体探测会记录音轨采样率并支持纯音频媒体导入；渲染图通过独立节点执行编解码：`DecoderNode` 由 `GraphBuilder` 接在 `ClipSourceNode` 后读取真实媒体帧，离线或不可解码占位路径回退到源节点的确定性合成帧；`EncoderNode` 作为输出前编码节点接入导出链路。

算法能力/后端分层与强制 GPU：节点只做调度与图语义适配；`ImageEffect`、`Compositor`、`TransitionRenderer`、`MotionTracker`、`StickerRenderer` 等能力接口通过注册表选择独立后端实现，`EffectNode`、`CompositeNode`、`StickerNode` 与 `MotionTrackNode` 只调用能力接口；现有 `VideoDecoder`/`VideoEncoder` 与后端注册表采用同一模式。效果目录新增 `EffectType::Scale`/`Rotate`/`Grayscale`/`Starlight`（参数 schema/范围/关键帧与 `TrackKind::Effect` 类型矩阵同步，序列化兼容旧 v3 数据）；其中 `Scale`/`Rotate`/`Grayscale`/`Starlight`/`ColorConvert` 为 GPU-only，显式 `CPU` 后端返回 `kNotSupported`，既有 `Brightness`/`Contrast`/`Saturation`/`Invert`/`Blur` 仍可显式选择 CPU 后端。渲染域（`ImageEffect`/`Compositor`/`TransitionRenderer`/`StickerRenderer`）的 `Auto` 后端强制解析为 `rookie_rhi` GPU compute 路径且不回退 CPU：共享线程安全 `RhiGpuRuntime` 负责设备/队列/管线缓存与 host-visible buffer 上传回读，输入效果统一 compute shader（10 类效果，含双线性 Scale/Rotate、灰度亮度公式、确定性 Starlight 星点/闪烁/seed 与 alpha 语义），合成/转场/贴纸各有 compute shader（`src/algorithm/gpu/shaders/*.hlsl`，运行时按 `ROOKIE_NLE_SHADER_DIR` → 库同目录 `shaders/` → 编译期目录定位，安装复制到 `libs/shaders/`）。GPU 运行时不可用或 `ROOKIE_NLE_DISABLE_GPU=1` 时渲染算法返回 `kNotSupported` 且不回落 CPU；`Capabilities::gpu_preview`、`has_*_backend(Auto/GPU)` 与 `effect_catalog().available` 反映实际 GPU 可用性（缓存检测结果）。`MotionTracker`、编解码、音频与推理仍保持各自非 GPU 渲染路径。

设计说明与已知下层缺口见 `docs/design/`。
