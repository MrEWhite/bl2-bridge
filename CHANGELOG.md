# Changelog

## 0.1.0

First release of bl2-bridge, based on b-bridge 0.1.2.

Measured on one system (RTX 5080, 3840x2160, one route of eleven stops): smallest largest-free
region 261 MB with plain DXVK, 920 MB bridged. See README.md.

### Added
- `dist/Borderlands2`: dxvk.conf (DXVK's built-in Borderlands2.exe profile restated, because DXVK
  matches profiles by executable name and the server is NvRemixBridge.exe; V-Sync follows the game's
  setting, where b-bridge forced it off) and bridge.conf (shared
  channels cut from 368 MB to 168 MB of game address space, client frame cap off).
- `.github/workflows/borderlands2.yml` and `ci/build_bl2.cmd`: release build with `b_ndebug=true`,
  DXVK 3.2.1 x64 fetched and checked against its sha256, package assembled as an artifact, and published as a release when a `v*` tag is pushed.

### Changed
- Client log falls back to `bridge32_<exe>.log` when `bridge32.log` is held by another process
  (Borderlands 2's `Launcher.exe` loads the bridge briefly and keeps the file open for the session).

### Fixed
- Vending machine lists and Item of the Day drew empty: the client kept its old viewport when render
  target 0 changed, so with `eliminateRedundantSetterCalls` the game's next `SetViewport` was dropped as
  redundant. The cached viewport and scissor rect now reset to the whole surface, as D3D9 does.
- Steam overlay (Shift+Tab) did not open; only its FPS counter drew. Steam hooks only the Windows
  d3d9.dll's `Direct3DCreate9`, which the game never calls under the bridge, so Steam attached to the
  server, where the game window's input never arrives. The game's `Direct3DCreate9` now goes through
  Steam's hook to the bridge, Steam hooks the bridge's device in the game process, and the server is
  started without Steam's overlay (`client.steamOverlayInGame`, on by default).
- Steam's F12 screenshot closed the game with "tried to write data larger than one of the RTX Remix
  Bridge's buffers". The server sent the frame back as one blob (32 MB at 3840x2160), and a blob
  larger than half the server channel overwrote the start of its own reply in the data ring. Surfaces
  read back from the GPU now reach the client in pieces of at most 4 MB, so a screenshot of any size
  goes through the 32 MB channel, and the client no longer uploads the copy back to the server.

### Noted
- Borderlands: The Pre-Sequel runs with the same files (one short session; Steam overlay and F12
  screenshots worked).
- `d3d9.textureMemory` has no effect in the server: DXVK only compiles texture unmapping into its
  32-bit DLL, so setting it in the server's dxvk.conf is a no-op.

## Earlier versions

This fork is based on b-bridge 0.1.2 by gutbash. Its history is in the
[original repository](https://github.com/gutbash/b-bridge/blob/main/CHANGELOG.md).
