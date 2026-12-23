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

根项目默认只构建 `rookie_nle` 及其依赖库；`rookie_base` / `rookie_rhi` / `rookie_infer` 的 test/app 目标默认关闭，infer 的 LibTorch 与 UI 选项在根项目关闭，避免无关三方测试与重依赖进入当前构建。三方测试请在对应 submodule 内独立运行。

安装到指定前缀：

```bash
xmake install -o <prefix> rookie_nle
```

安装产物包含 `include/rookie_nle/` 下的应用级公开头、公共值类型头与 `libs/librookie_nle.so`（及其运行时依赖库）；入口为 `include/rookie_nle/nle.h`。安装采用 allowlist：只安装 `nle.h`、`nle/{types,commands,services,session}.h`、`core/*` 公共值类型和 `base/error/{status,result}.h`；内部 graph/schedule/persist/编解码后端/节点/操作图头文件不安装。安装时会把项目内头文件引用改写为 `rookie_nle/...`，消费者使用 `<prefix>/include` 作为 include root。

## 公开接口

仓库内应用级入口为 `src/nle/nle.h`（源码 include root 为 `src/`）：

```cpp
#include "nle/nle.h"
```

安装后入口为 `<prefix>/include/rookie_nle/nle.h`（include root 为 `<prefix>/include`）：

```cpp
#include "rookie_nle/nle.h"
```

应用层通过 `NleSession::open` 打开工程，经 `ProjectService`、`MediaService`、`TimelineService`、`EditService`、`PlaybackService`、`ExportService`、`EventService` 使用只读快照、强类型命令、事务/预览事务、素材库、预览帧、导出任务和版本化事件。公开类型均为值对象，不暴露节点、调度器、RenderGraph、FFmpeg/RHI/infer 或 SQLite 类型。

内部执行链路：编辑命令是同步领域事务（版本递增、撤销重做、不可变快照）；媒体探测/导入、工程保存、预览与导出等耗时操作构造统一操作节点图/渲染图，提交同一 `RenderScheduler` 执行，进度与完成结果通过事件返回 UI 线程。底层 `EditSession`、`PlanCompiler`、`EditGraph`、`RenderGraph`、`RenderScheduler` 等仍留在源码树内部作为引擎实现。依赖 `rookie_base`、`rookie_rhi`、`rookie_infer` 均为锁定提交的 submodule。

媒体编解码：`xmake` 自动引入 FFmpeg 7.1（静态链入 `rookie_nle`，公开头不暴露 FFmpeg 类型）。编解码分为两层：能力层 `VideoDecoder` / `VideoEncoder` 通过 `VideoDecodeOptions::backend` / `VideoEncodeOptions::backend`（默认 `Auto`，当前解析为 `FFmpeg`）选择并调用后端；后端层由 `VideoDecoderBackend` / `VideoEncoderBackend` 定义接口，`FFmpegVideoDecoder` / `FFmpegVideoEncoder` 直接封装 FFmpeg 会话。后续 `VideoToolbox` 或其他硬件/RHI 能力可通过注册接口实现。当前支持 RGBA8 视频解码（顺序 / seek）与编码（默认 `mpeg4` / MP4）；渲染图通过独立节点执行编解码：`DecoderNode` 由 `GraphBuilder` 接在 `ClipSourceNode` 后读取真实媒体帧，离线或不可解码占位路径回退到源节点的确定性合成帧；`EncoderNode` 作为输出前编码节点接入导出链路。

算法能力/后端分层：节点只做调度与图语义适配；`ImageEffect`、`Compositor`、`TransitionRenderer`、`MotionTracker`、`StickerRenderer` 等能力接口通过注册表选择独立后端实现（当前提供 CPU 后端，支持注册 GPU/推理/第三方后端）。`EffectNode`、`CompositeNode`、`StickerNode` 与 `MotionTrackNode` 只调用能力接口；现有 `VideoDecoder`/`VideoEncoder` 与后端注册表采用同一模式。

设计说明与已知下层缺口见 `docs/design/`。
