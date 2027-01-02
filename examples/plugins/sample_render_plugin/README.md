# Sample Render Plugin

A minimal C-ABI render plugin for rookie_nle. It registers the render node
`sample.render.passthrough` (tier: Render). Build it explicitly with:

```sh
xmake build rookie_nle_sample_plugin
```

Then point `SessionOptions::plugin_dirs` at the directory containing the built
`librookie_nle_sample_plugin.so` to load it. See `docs/design/plugin-architecture.md`
for the tier model, manifest fields, and lifecycle rules.
