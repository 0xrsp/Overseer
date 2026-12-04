# Third-party code

| Library | Version | Source | Files kept |
|---|---|---|---|
| Dear ImGui (MIT) | v1.93.1-docking (`144727f`) | https://github.com/ocornut/imgui | core sources + headers (no `imgui_demo.cpp`), `backends/imgui_impl_win32.*`, `backends/imgui_impl_dx11.*`, LICENSE.txt |
| Inter (font, SIL OFL 1.1) | 4.1 | https://github.com/rsms/inter/releases/tag/v4.1 | `Inter-Regular.ttf`, `Inter-Medium.ttf`, LICENSE.txt — Regular embedded in the GUI exe via `src/app/gui.rc` |
| CEF (BSD) | pinned in `cmake/cef.cmake` | https://cef-builds.spotifycdn.com | not in git: the minimal binary distribution is downloaded (SHA-256 checked) into `third_party/cef/` at configure time |

Copied from sibling projects (same author, not vendored): `src/core` (`str`, `timer`, `vec`, `types` from sane-win-term;
`json`, `arena` from peregrine-decomp `97e3f59`), `src/app/theme.*` (sane-win-term).

Update:

- ImGui: copy the same files from a newer `vX.Y.Z-docking` tag (built with `IMGUI_USE_WCHAR32`, CMakeLists.txt).
- Inter: copy the `.ttf` files from a newer release.
- Bump the table, rebuild both presets warning-free.
