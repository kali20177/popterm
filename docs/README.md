# popterm documentation

| document | kind | owns |
|---|---|---|
| [performance.md](performance.md) | reference | cold start, wake-up latency, PTY spawn and teardown, memory, terminal comparisons |
| [limitations.md](limitations.md) | reference | unimplemented behaviour, platform caveats, paths not verified end-to-end |
| [dependencies.md](dependencies.md) | reference and runbook | version floors, configure-time checks, upgrade checklist |
| [upgrade-strategy.md](upgrade-strategy.md) | normative | app, config, theme, IPC and dependency upgrade rules |
| [命令标记条-规格.md](命令标记条-规格.md) | spec | OSC 133 command marker rail: semantics, geometry, interaction, three-PR rollout |
| [窗口缩放与层级-规格.md](窗口缩放与层级-规格.md) | spec | resizable / movable / non-topmost window: stacking, native resize, grid snap, tab-bar drag, platform limits |
| [窗口动画-规格.md](窗口动画-规格.md) | spec | show/hide animation styles: fade, scale, slide, wipe, crt, capability probes and platform degradation |
| [architecture-refactor.md](architecture-refactor.md) | historical | the 2026 refactor record, invariants and verification |
| [跨平台弹出式终端-设计方案.md](跨平台弹出式终端-设计方案.md) | historical design | architecture baseline, trade-offs and interface sketches |

Agent instructions live in [AGENTS.md](../AGENTS.md).

Build, usage, configuration and packaging commands live in the root
[README](../README.md). Measured numbers live only in `performance.md`; the
authoritative version floors and upgrade checks live in `dependencies.md`.
