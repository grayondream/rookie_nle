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

安装产物包含 `include/rookie_nle/` 下的模块化公开头与 `libs/librookie_nle.so`（及其运行时依赖库）；入口为 `include/rookie_nle/nle.h`，内部 `sqlite_api.h` 不安装。安装时会把项目内头文件引用改写为 `rookie_nle/...`，消费者使用 `<prefix>/include` 作为 include root。

## 公开接口

仓库内入口为 `src/nle/nle.h`（源码 include root 为 `src/`）：

```cpp
#include "nle/nle.h"
```

安装后入口为 `<prefix>/include/rookie_nle/nle.h`（include root 为 `<prefix>/include`）：

```cpp
#include "rookie_nle/nle.h"
```

核心链路：`EditSession` 应用命令并发布不可变 `Timeline` 快照；`PlanCompiler` 按 `(version, range, output_spec)` 裁剪编译 `ExecutionPlan`；`RenderGraph` 从计划或手动声明编译 pass 顺序、资源 barrier、pass 裁剪与瞬时资源别名；`RenderScheduler` 消费 `RenderRequest` 并经 `RenderHandle` 推进 Preview/Export。依赖 `rookie_base`、`rookie_rhi`、`rookie_infer` 均为锁定提交的 submodule。

媒体编解码：`xmake` 自动引入 FFmpeg 7.1（静态链入 `rookie_nle`，公开头不暴露 FFmpeg 类型）。`VideoEncoder` 支持 RGBA8 帧写入编码容器（默认 `mpeg4` / MP4，可指定 FFmpeg 内置编码器名），`VideoDecoder` 支持顺序解码、按帧号 seek 与 RGBA8 输出；`ClipSourceNode` 会优先解码真实媒体帧，离线或不可解码的占位路径继续回退到确定性合成帧。

设计说明与已知下层缺口见 `docs/design/`。
