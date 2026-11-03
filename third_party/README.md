# Vendored third-party code

## libvterm

- upstream: <https://github.com/neovim/libvterm> (branch `nvim`)
- revision: `934bc2f` — "ci: bump actions/checkout from 5 to 6 (#13)"
- the upstream `.git` directory is not committed; the sources are vendored as
  plain files so a clone builds without submodules
- built through `third_party/libvterm/CMakeLists.txt` (the target is `vterm`)

ImGui is *not* vendored: `CMakeLists.txt` fetches it with `FetchContent` from
the Gitee mirror (tag `v1.93.0`); offline builds can point
`-DFETCHCONTENT_SOURCE_DIR_IMGUI=<dir>` at a local checkout.
