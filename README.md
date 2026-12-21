# bl2-bridge

**Out-of-process Direct3D 9 rendering for Borderlands 2.**

It also works in Borderlands: The Pre-Sequel with the same files.

This is a fork of [b-bridge](https://github.com/gutbash/b-bridge) by gutbash (version 0.1.2), which is
itself a fork of NVIDIA's [bridge-remix](https://github.com/NVIDIAGameWorks/bridge-remix). The bridge
code is b-bridge's; this fork adds Borderlands 2 settings, a build workflow for them, and a few fixes
for this game (listed under "How it works").

**AI disclosure:** this fork's changes to b-bridge (code, settings, build workflow and documentation)
were written with Claude, an AI model made by Anthropic, and tested in the game by the author.

## What it does

Borderlands 2 is a 32-bit process. Every resource the graphics driver allocates on the game's behalf
(textures, render targets, staging buffers) is mapped into the same 4 GB address space as the game's
own data. With the HD texture pack, high settings or mods, that space can run out long before RAM or VRAM
does, and the game closes with "Ran out of video memory" or a similar crash.

bl2-bridge moves the entire Direct3D 9 device into a separate 64-bit process. The game keeps a thin
32-bit `d3d9.dll` that forwards every call over a shared-memory channel to a 64-bit server
(`.trex\NvRemixBridge.exe`), which renders through DXVK 3.2.1 on Vulkan. The driver's and DXVK's
allocations then live in the 64-bit process and no longer count against the game's 4 GB. The bridge's
own shared-memory channels (168 MB with the shipped `bridge.conf`) do stay in the game's address space.

## Results

One system: NVIDIA GeForce RTX 5080, 3840x2160. One route of eleven stops was fast-travelled once
with plain DXVK (3.2.1, 32-bit, in the game) and once with bl2-bridge: Sanctuary, Claptrap's Place,
Southern Shelf, Three Horns Divide, Three Horns Valley, Southpaw Steam & Power, Frostburn Canyon, The
Dust, Caustic Caverns, Oasis and back to Sanctuary, firing a weapon with heavy PhysX effects at each
stop. "Typical" is the median from the first level load to the end of the session. The bridged run
used the current build with the channel sizes that `bridge.conf` ships and Steam's overlay running
in the game process.

| | Plain DXVK in the game | bl2-bridge |
|---|---|---|
| Smallest largest-free region | 261 MB | 920 MB |
| Typical largest-free region | 663 MB | 1,047 MB |
| Typical committed memory | 2,834 MB | 2,441 MB |
| Peak committed memory | 3,283 MB | 2,679 MB |

Both runs reached their lowest point at the stop before the last, which by the route order is Oasis.
With plain DXVK the largest free region fell to 663 MB within the first minute and never rose above
it again, committed memory climbed over the route, and that stop took the region to 261 MB. With
bl2-bridge the region settled at 1,047 MB, committed memory dropped back after every load, and the
same stop took the region to 920 MB.

The largest free region is the number that matters: a texture or buffer needs one contiguous block, so
the game can fail with hundreds of MB free in total if no single region is big enough. These are two
sessions on one system, not a benchmark.

## How it works

The IPC layer of NVIDIA RTX Remix already marshals D3D9 across processes; its purpose there is to feed
a path tracer. b-bridge, and so bl2-bridge, keeps the transport and discards the renderer: the
server loads an unmodified DXVK instead of the Remix runtime.

Changes against NVIDIA's bridge, all in `src/`:

| Area | From | Change | Config key |
|---|---|---|---|
| Client | b-bridge | Frame pacer: waitable timer plus spin, so pacing happens in the game process rather than the server | `clientFrameCap` |
| Client | b-bridge | State-block transfer plans: precomputed dirty index lists for `D3DSBT_ALL` state blocks | - |
| Client | b-bridge | StateBatch: render, sampler and stage state, textures, shaders, streams and shader constants packed into one record per flush | `clientStateBatch` |
| Client | b-bridge | Batched command index publish | `clientCmdPublishBatch` |
| Client | b-bridge | Merged device/channel lock; import-free spinlock, so ASI loaders that hook `kernel32` cannot re-enter it | - |
| Client | b-bridge | Per-window wait statistics in the client log; assert logger no longer dereferences a dead channel | - |
| Client | bl2-bridge | Log falls back to `bridge32_<exe>.log` when `bridge32.log` is held by another process (Borderlands 2's `Launcher.exe` loads the bridge briefly and keeps the file open) | - |
| Client | bl2-bridge | Cached viewport and scissor rect reset to the whole surface when render target 0 changes, as D3D9 does; without it the next `SetViewport` was dropped as redundant and shop and menu list entries drew empty | `eliminateRedundantSetterCalls` |
| Client | bl2-bridge | Steam overlay kept in the game process: the game's `Direct3DCreate9` goes through Steam's hook on the Windows `d3d9.dll`, which the client no longer overwrites, so Steam hooks the bridge's device and reads Shift+Tab from the game window; the server is started without Steam's overlay | `client.steamOverlayInGame` |
| Server | b-bridge | StateBatch replay with the same resource lookups as the individual commands | - |
| Server | b-bridge | Vanilla-DXVK mode as the supported configuration | `server.useVanillaDxvk` |
| Both | b-bridge | Server responses only for calls that return data | `sendAllServerResponses` |
| Both | bl2-bridge | Surfaces read back from the GPU (`GetRenderTargetData`, `GetFrontBufferData`; Steam's F12 screenshot is one) reach the client in pieces of at most 4 MB instead of one blob, and are not uploaded back afterwards. A blob larger than half the server channel overwrote the start of its own reply, so a 3840x2160 screenshot closed the game unless that channel was 64 MB | - |

## Limitations

- **Memory the game uses for itself stays in the game.** PhysX (including the GPU PhysX context),
  Unreal Engine 3's own data and any leaks still count against the 4 GB. The bridge frees the
  driver's and DXVK's share, not the game's.
- **One system measured.** The figures above come from one RTX 5080 at one resolution.
- **Fullscreen is a borderless window underneath.** The game's fullscreen setting works, but the
  client forces windowed mode and the shipped `dxvk.conf` disables exclusive fullscreen, because a
  real mode switch loses the device across the process boundary. G-Sync works once the
  nvremixbridge profile has the NVIDIA Profile Inspector settings in INSTALL-BL2.md, since
  `NvRemixBridge.exe` presents the frames.
- **CPU-bound scenes do not improve.** Every D3D9 call still crosses the process boundary. The gain
  is address space, not frame rate.
- **Startup desync, inherited from b-bridge.** b-bridge reports that about one launch in ten the
  server process never comes up, its log is not written, and the client exits after 12 seconds;
  relaunching succeeds. It has not been seen in the Borderlands 2 sessions so far.
- **Overlays on the server side get no input.** A ReShade Vulkan layer in the server renders
  correctly but its overlay and hotkeys are dead, because the window belongs to the game process.
  Such tools must be configured by file. Steam's overlay is the exception: bl2-bridge keeps it in
  the game process (`client.steamOverlayInGame`), where Shift+Tab works as it does without the mod.
- **DXVK's per-game fixes are set by hand.** DXVK picks them by executable name, and under the bridge
  that name is `NvRemixBridge.exe`. The shipped `dxvk.conf` restates DXVK's Borderlands 2 profile.
- **Raster only.** The Remix path tracer is not shipped.

## Installation

See [INSTALL-BL2.md](INSTALL-BL2.md). Changes are listed in [CHANGELOG.md](CHANGELOG.md).

## Building

The "Borderlands 2 package" GitHub Actions workflow builds everything and assembles the folder for
`Binaries\Win32`. To build locally: Visual Studio 2022 with the C++ tools, Python,
`pip install meson==0.64.1 ninja`, then `ci\build_bl2.cmd x64` (server) and `ci\build_bl2.cmd x86`
(client). `b_ndebug=true` is required and set by the script: without it `bridge_cast` falls back to
`dynamic_cast` with live asserts and the client is several milliseconds slower per frame.

## License

MIT, as upstream. See `LICENSE-MIT` and `ThirdPartyLicenses.txt`. DXVK is zlib-licensed; the
package the workflow builds includes it unmodified, with its license. The upstream README is preserved as `README.upstream.md`.
