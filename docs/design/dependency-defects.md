# 下层能力缺口记录

按根 `../Agents.md` 5.5，发现 `rookie_base` / `rookie_rhi` / `rookie_infer` 缺少本仓库所需能力时登记如下；未修改任何 submodule 源码。

## base：缺少 UUID v7 平台抽象

- 设计约定由 `rookie_base::generate_uuid_v7()` 统一提供平台抽象。
- 当前 base submodule（`9e8c517`）没有 UUID 模块。
- 临时落位：`src/core/uuid.cpp` 在 Linux 使用 `libuuid` 的 `uuid_generate_time_v7`，并以互斥锁保护生成入口；非 Linux 分支保留平台占位。
- 建议：base 增加跨平台 UUID 生成与字符串转换，nle 改为只调用 base。

## rhi：缺少 GPU pass 提交绑定与编解码会话句柄

- 按根 `../Agents.md`，渲染图与调度归 `rookie_nle`；`src/graph/render_graph.*` 已实现 pass 依赖、barrier 状态推导、pass 裁剪、资源生命周期与瞬时资源别名规划。
- 当前 RHI submodule（`621187c`）提供设备/资源/命令/同步/HLSL compute 管线 C ABI，但没有解码会话/编码会话句柄，也没有把 `GpuWorkDesc`/pass 映射到具体 shader/pipeline 的通用执行绑定。
- 当前处理：`RenderGraph` 只产出抽象 pass/barrier/allocation 计划，`gpu_work_batch` 保留 pass 声明聚合，并通过公开 C ABI 查询 `CapabilitySnapshot`；调度器仍执行 CPU 参考节点；CPU 视频解码/编码已通过 FFmpeg 接入并以渲染图节点承载（`DecoderNode` / `EncoderNode` 分别持有 `VideoDecoder` / `VideoEncoder` 会话，能力层经 `VideoDecoderBackend` / `VideoEncoderBackend` 接口调用默认 `FFmpegVideoDecoder` / `FFmpegVideoEncoder` 后端）；不触碰图形 API、不复制 RHI 资源管理。
- 影响：真实 GPU 硬件解码/编码、barrier 提交与整帧 GPU 执行需待 RHI 提供公开接口后接入；当前媒体路径为 CPU FFmpeg 参考实现。编解码后端接口已预留扩展点，后续 RHI 硬件会话可作为 `VideoDecoderBackend` / `VideoEncoderBackend` 实现注册接入，无需改动 `VideoDecoder` / `VideoEncoder` 上层。

## infer：C ABI v2 已接入，仍无视频帧效果接口

- `rookie_infer` submodule 已更新至官方远端最新 `0bae640`（C ABI v2，含 CPU/OpenCL/CUDA/RHI compute 后端探测）；`rookie_rhi` 远端最新仍为 `621187c`。
- `src/graph/infer_bridge.cpp` 通过公开 C ABI 调用 `rookie_infer_abi_version()` 验证链接；没有绕过 C ABI 包含推理内部实现。
- 模型类 `EffectType::Model*` 目前返回 `kNotSupported` 错误并由调度报告，不静默跳过或输出黑帧；C ABI v2 仍是文件/请求级推理，尚无视频帧/张量零拷贝效果契约，待推理库公开后再接 `EffectNode`。

## rhi/infer：xmake 子模块路径

- `rookie_rhi` 的 xmake 使用相对 `build_tools/xmake_repo`，`rookie_infer` 使用相对 `xmake/repo`；嵌入 nle 根项目时通过根级符号链接 `build_tools`、`xmake/repo` 解析，未修改子模块。
- 新版 `rookie_infer` 的 xmake 额外 `includes("thirdparty/rookie_rhi")`；未初始化其嵌套 submodule 时根构建会输出该路径无文件的 warning，但根项目已提前加载同一 `rookie_rhi` target，不影响构建与测试。
- 子模块 xmake 会无条件定义其 test/app/UI 目标；根项目通过重新进入目标作用域将这些目标设为默认不构建，并关闭 infer 的 `with_libtorch` / `with_ui`（仅其测试与 UI 使用），避免三方测试和 LibTorch/UI 重依赖进入 `rookie_nle` 默认构建；未修改子模块源码。
