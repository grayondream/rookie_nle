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

根项目默认只构建 `rookie_nle` 及其依赖库；`rookie_base` / `rookie_rhi` / `rookie_infer` 的 test/app 目标默认关闭，infer 的 LibTorch 与 UI 选项在根项目关闭，避免无关三方测试与重依赖进入当前构建。三方测试请在对应 submodule 内独立运行。

安装到指定前缀：

```bash
xmake install -o <prefix> rookie_nle
```

安装产物只包含单一公开头 `include/nle/nle.h` 与 `libs/librookie_nle.a`；内部模块头文件不安装，`nle.h` 在安装时由 `src/nle/nle.h` 及其依赖聚合生成。

## 公开接口

统一入口为 `src/nle/nle.h`（仓库内 include root 为 `src/`；安装后 include root 为 `<prefix>/include`）：

```cpp
#include "nle/nle.h"
```

核心链路：`EditSession` 应用命令并发布不可变 `Timeline` 快照；`PlanCompiler` 按 `(version, range, output_spec)` 裁剪编译 `ExecutionPlan`；`RenderGraph` 从计划或手动声明编译 pass 顺序、资源 barrier、pass 裁剪与瞬时资源别名；`RenderScheduler` 消费 `RenderRequest` 并经 `RenderHandle` 推进 Preview/Export。依赖 `rookie_base`、`rookie_rhi`、`rookie_infer` 均为锁定提交的 submodule。

设计说明与已知下层缺口见 `docs/design/`。
