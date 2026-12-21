# 下层能力缺口记录

按根 `../Agents.md` 5.5，发现 `rookie_base` / `rookie_rhi` / `rookie_infer` 缺少本仓库所需能力时登记如下；未修改任何 submodule 源码。

## base：缺少 UUID v7 平台抽象

- 设计约定由 `rookie_base::generate_uuid_v7()` 统一提供平台抽象。
- 当前 base submodule（`9e8c517`）没有 UUID 模块。
- 临时落位：`src/core/uuid.cpp` 在 Linux 使用 `libuuid` 的 `uuid_generate_time_v7`，并以互斥锁保护生成入口；非 Linux 分支保留平台占位。
- 建议：base 增加跨平台 UUID 生成与字符串转换，nle 改为只调用 base。

## rhi：缺少 RenderGraph 与编解码会话句柄

- 设计把 pass 级 `RenderGraph`（barrier 推导、资源别名、pass 裁剪）与硬件解码/编码会话句柄归 `rookie_rhi`。
- 当前 RHI submodule（`621187c`）提供设备/资源/命令/同步/HLSL compute 管线 C ABI，但没有 RenderGraph 构建器、解码会话或编码会话 API。
- 当前处理：`rookie_nle` 只声明 `GpuWorkDesc`、`gpu_work_batch` 聚合 pass 声明，并通过公开 C ABI 查询 `CapabilitySnapshot`；不触碰图形 API、不复制 RHI 资源管理。
- 影响：真实 GPU 解码/编码、跨节点 GPU 资源别名与整帧 RenderGraph 编译需待 RHI 提供接口后接入。

## infer：当前锁定 ABI v1，无视频帧效果接口

- `rookie_infer` submodule 锁定在官方远端可用提交 `b310bca`（C ABI v1）；本地设计包含 v2 多后端但未推送到该锁定提交。
- `src/graph/infer_bridge.cpp` 通过公开 C ABI 调用 `rookie_infer_abi_version()` 验证链接；没有绕过 C ABI 包含推理内部实现。
- 模型类 `EffectType::Model*` 目前返回 `kNotSupported` 错误并由调度报告，不静默跳过或输出黑帧；需要推理库公开视频帧效果调用契约后再接 `EffectNode`。

## rhi/infer：xmake 子模块路径

- `rookie_rhi` 的 xmake 使用相对 `build_tools/xmake_repo`，`rookie_infer` 使用相对 `xmake/repo`；嵌入 nle 根项目时通过根级符号链接 `build_tools`、`xmake/repo` 解析，未修改子模块。
