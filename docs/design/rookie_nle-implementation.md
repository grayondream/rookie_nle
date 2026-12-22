# rookie_nle 实现记录

## 已落地模块

| 模块 | 路径 | 内容 |
|---|---|---|
| 基础类型 | `src/core/` | `FrameNumber` / `FrameRange` / `Rational`、UUID v7 与确定性派生、`ContentSignature` / `ContentHasher` |
| 时间线模型 | `src/timeline/` | `Timeline` / `Track` / `Clip` / `Effect` / `Transition`、媒体引用、关键帧插值、嵌套时间线标识、音频采样换算、`FrameMapping` / `FrameMapper` |
| 编辑事务 | `src/command/` | `EditCommand`、`EditSession` 事务/回滚/撤销重做、拆分片段 UUID 稳定、`TimelineRegistry` 版本快照发布 |
| 编译图 | `src/graph/` | `EditGraph`、`GraphBuilder`、按区间裁剪、效果链、边界转场、多层合成、隐式 `ConvertNode`、嵌套内联展开与循环/阈值检查、`ExecutionPlan`、`PlanCompiler` 与计划缓存 |
| 节点 | `src/graph/*_node.*`、`src/graph/node_utils.*`（`nodes.h` 为聚合入口） | `ClipSourceNode`、`DecoderNode`、`EncoderNode`、`EffectNode`、`CompositeNode`、`ConvertNode`、`OutputNode` 各自独立头/源文件，声明 `GpuWorkDesc` 并在 CPU 参考路径执行；`DecoderNode` 持有 `VideoDecoder` 能力会话并接在源节点后，`EncoderNode` 持有 `VideoEncoder` 能力会话并透传帧给输出节点 |
| Pass 级渲染图 | `src/graph/render_graph.*` | `RenderGraph` 资源/pass 声明与编译：输出与 side-effect 根裁剪、确定性拓扑排序、资源状态 barrier 推导、生命周期分析与瞬时资源内存别名、`from_plan` 从 `ExecutionPlan` 构建 |
| 调度 | `src/schedule/` | `AudioPlaybackClock` / `SystemPlaybackClock`、`RenderScheduler` 优先级队列/去重/帧边界抢占/暂停恢复/取消、Preview 跳帧、Export 顺序执行、`RenderHandle::retarget`、会话池与帧缓存、资源准入 |
| 媒体 | `src/media/` | 媒体指纹、相对路径与校验、关键帧索引、120 帧 seek 上限与 `SeekTooExpensive`；编解码两层：能力层 `VideoDecoder`（顺序解码 / seek / RGBA8 转换）与 `VideoEncoder`（RGBA8 输入、flush/trailer）通过 `VideoDecoderBackend` / `VideoEncoderBackend` 接口和后端注册表调度；FFmpeg 实现层 `FFmpegVideoDecoder` / `FFmpegVideoEncoder` 直接封装 FFmpeg 解码、编码与容器会话，并预留 `VideoToolbox` 等后端选择与注册扩展点 |
| 持久化 | `src/persist/` | 时间线确定性二进制序列化、schema 迁移链、SQLite WAL 快照/恢复点/关键帧表、备份、版本拒绝 |
| 缓存 | `src/cache/` | `NodeCache` 按 `ContentSignature + frame` LRU 缓存 |
| 公开入口 | `src/nle/nle.h` | 仓库内聚合公开头；`xmake install` 将模块化公开头安装到 `include/rookie_nle/`，经 `tools/namespace_headers.lua` 改写为 `rookie_nle/...` 引用，产出动态库 `libs/librookie_nle.so` |

## 依赖集成

- `thirdparty/rookie_base`：submodule `9e8c517`，复用 `Status` / `Result` / 日志与文件工具，不复制基础设施。
- `thirdparty/rookie_rhi`：submodule `621187c`（远端最新），`src/graph/rhi_bridge.*` 通过公开 C ABI 查询一次能力快照；`GpuWorkDesc` 为 nle 向 RHI 声明 GPU 工作的契约；pass 级 `RenderGraph` 编译与调度归 nle，不包含 RHI 内部类型。
- `thirdparty/rookie_infer`：submodule `0bae640`（远端最新），`src/graph/infer_bridge.*` 通过公开 C ABI v2 校验推理库 ABI；仅 `graph` 模块包含下层公开头。
- FFmpeg：`xmake` 引入 `ffmpeg 7.1`（`shared=false`、关闭 `ffmpeg` / `ffprobe` / `ffplay` 工具、GPL 组件与 `libdrm`），静态链接进 `librookie_nle.so`；编解码头仅在 `src/media/ffmpeg_video_decoder.cpp` 与 `ffmpeg_video_encoder.cpp` 内使用，`video_decoder.cpp` / `video_encoder.cpp` 只经过 `VideoDecoderBackend` / `VideoEncoderBackend` 接口调度，公开头不暴露 FFmpeg 类型。
- 根 `xmake.lua` 只加载一份 `rookie_base` target，`rookie_rhi` 复用同一份 base；`rookie_infer` 目标默认不参与无关构建，仅作为 `rookie_nle` 依赖按需构建。
- 根 `xmake.lua` 通过目标作用域将三方 `*_tests` / fuzz / app / UI 目标设为 `set_default(false)`，并关闭 infer 的 `with_libtorch` / `with_ui`（根项目不运行三方测试与 UI），默认构建只包含 `rookie_nle`、其依赖库及根项目 `rookie_nle_tests`；未修改任何 submodule 源码。

## 已知边界

- `RenderGraph` 已提供 pass 级编排、barrier 推导、裁剪与资源别名规划；真实 GPU 资源创建、barrier 提交与硬件解码/编码会话仍等待 `rookie_rhi` 公开接口，细节见 `dependency-defects.md`。
- CPU 视频编解码已由 FFmpeg 接入并拆分为 `DecoderNode` / `EncoderNode` 图节点；编解码能力层与 FFmpeg 后端层解耦，`VideoToolbox` 后端当前已保留枚举和注册入口但尚未实现，其他硬件/RHI 后端可复用同一接口；`ClipSourceNode` 只负责源数据、资源租约与确定性 fallback，`GraphBuilder` 为媒体片段自动插入 `DecoderNode`，配置 `encode_output_path` 时在输出前插入 `EncoderNode`；硬件解码会话与帧缓存热路径仍待接入。
- `EncoderNode` 默认使用 FFmpeg 内置 `mpeg4` 编码器与 MP4 封装，当前要求偶数分辨率与 RGBA8 输入；`DecoderNode` 当前输出统一为 RGBA8，后续可扩展 NV12 零拷贝与硬件帧路径。
- 嵌套时间线超过内联阈值或深度限制时返回明确 `kNotSupported` 错误，尚未接入预渲染代理烘焙实现。
- 模型效果在 `EffectNode` 中返回显式 `kNotSupported`（不静默吞掉）；需要推理库提供视频帧效果接口后再接入。
- 预览预取窗口、2 秒 A/V 漂移校正、音频实时设备回调、硬件融合与节点融合优化仍为后续阶段。
