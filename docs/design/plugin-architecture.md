# Rookie NLE Tiered Plugin Architecture

All capabilities are nodes registered through `NodeRegistry` with a
`NodeDescriptor` (string type ID, version, tier, ports, parameter schema).
Built-in capabilities register through the same path as external plugins.

## Tiers

- **Clip** (`ClipCompiler`, `src/plugin/clip_plugin.h`): runs only when the
  timeline structure or edit state changes. Lowers a clip into graph node
  specs; never called per frame.
- **Task** (`TaskNode`, `src/plugin/task_node.h`): range-based asynchronous
  work (probe, thumbnails, waveforms, analysis, export encode) returning
  artifacts/stream handles.
- **Render** (`RenderNode`, `src/plugin/render_node.h`): the per-frame hot
  path. `prepare` runs once per compiled node; frames are processed in ranges
  through `render_batch`. Compatible consecutive render nodes are grouped into
  `RenderStage`s in the execution plan.
- **Action** (future plan): optional actions that produce a validated timeline
  patch.

## C ABI and loading

`include/rookie_nle/plugin_api.h` is the public C ABI header. A plugin shared
library exports:

- `rookie_plugin_abi_version`
- `rookie_plugin_manifest`
- render/task entries described in the manifest (`RookieRenderOpsC`,
  `RookieTaskOpsC`)

Host plugins are discovered from `SessionOptions::plugin_dirs`. Manifest
loading validates the ABI version, struct sizes, duplicate type IDs and port
descriptions. Plugin types are namespaced strings such as
`com.example.ai_matting@2` (the version is stored separately in
`NodeDescriptor`). Node groups compile through `GraphBuilder` and
`NodeGroupCompiler`, so a registered plugin render node can be used inside a
group without changing the graph builder.

Unknown plugin node types are preserved verbatim during timeline
deserialization. Opening a project whose plugin is missing succeeds; missing
types are reported through `EditService::plugin_diagnostics()`, and rendering
a frame that depends on a missing node returns an error naming the node type ID.

## Boundaries and current limitations

Timeline structure, undo/commit, scheduling, storage and plugin lifecycle stay in
the kernel. The Action tier and a dynamic Field evaluation runtime are planned
separately. See
`docs/superpowers/specs/2027-01-02-tiered-plugin-architecture-design.md` for the
full design.
