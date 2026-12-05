# Third-party code

| Library | Version | Source | Files kept |
|---|---|---|---|
| Dear ImGui (MIT) | v1.93.1-docking (`144727f`) | https://github.com/ocornut/imgui | core sources + headers (no `imgui_demo.cpp`), `backends/imgui_impl_win32.*`, `backends/imgui_impl_dx11.*`, LICENSE.txt |
| Inter (font, SIL OFL 1.1) | 4.1 | https://github.com/rsms/inter/releases/tag/v4.1 | `Inter-Regular.ttf`, `Inter-Medium.ttf`, LICENSE.txt — Regular embedded in the GUI exe via `src/app/gui.rc` |
| CEF (BSD) | 158.0.7+g8900448+chromium-158.0.8127.108 (windows64 minimal; SHA-1 `2b5634cb…2601726` as published, SHA-256 `02383336…e9af`) | https://cef-builds.spotifycdn.com | not in git: downloaded + verified into `third_party/cef/` by `tools/cef_setup.ps1`; runtime files copied next to `Overseer.exe` |
| libzcomms (MIT) | submodule commit | https://github.com/0xrsp/libzcomms | git submodule `third_party/libzcomms`: shared code of the sibling Win32 / ImGui apps (DESIGN decision 48); its vendored ImGui is not used |
| ripgrep / fd / jq / CPython embeddable | 16.0.0 / 10.5.2 / 1.8.2 / 3.14.10 | official release pages | not in git: `tools/bundle_tools.ps1` (pinned SHA-256) → `third_party/bin-cache/` → `<exe>\bin`; notices in `THIRD_PARTY_NOTICES.md` |

Copied from sibling projects (same author, not vendored): `src/app/theme.*` (sane-win-term). The shared code comes
from libzcomms.

Update:

- ImGui: copy the same files from a newer `vX.Y.Z-docking` tag (built with `IMGUI_USE_WCHAR32`, `simpbuild.sb`).
- Inter: copy the `.ttf` files from a newer release.
- Bump the table, rebuild both debug and release warning-free.
