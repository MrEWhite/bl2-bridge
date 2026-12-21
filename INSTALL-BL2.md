# bl2-bridge

Out-of-process Direct3D 9 for Borderlands 2. bl2-bridge is b-bridge 0.1.2 with Borderlands 2
settings and four changes to the bridge code: a second name for the client log (step 5), a viewport
fix for vending machines, Steam overlay support, and screenshots sent back in pieces. It has been
measured on one system (RTX 5080, 3840x2160, one route of eleven stops): the game's smallest
largest-free region of address space was 261 MB with plain DXVK and 920 MB bridged. Nothing else
has been measured.

The same files also work in Borderlands: The Pre-Sequel (`BorderlandsPreSequel\Binaries\Win32`).

## What it does, and what it can't do

Borderlands 2 is a 32-bit DirectX 9 game. The graphics driver (or DXVK) maps textures, render targets
and its own bookkeeping into the game's 4 GB address space, next to the game's own data. With the HD
texture pack, heavy settings or mods, that space runs out and the game closes with "Ran out of video
memory" or a similar crash, even with plenty of RAM and VRAM free.

The bridge moves the whole Direct3D 9 device into a separate 64-bit process
(`.trex\NvRemixBridge.exe`), which renders through DXVK 3.2.1 on Vulkan. The game keeps a small
`d3d9.dll` that forwards every call over shared memory.

It can't help with memory the game uses for itself, which stays in the 32-bit process:

- PhysX: CPU PhysX, and on NVIDIA cards the GPU PhysX (CUDA) context too.
- Unreal Engine 3's own data: loaded packages, streaming buffers, the mod SDK.
- Leaks. If a crash comes from memory the game never frees, the bridge only pushes it later.

## 1. Get the files

**From a release:** download `bl2-bridge-<version>.zip` from the repository's Releases page. It holds
the same folder as the CI artifact below.

**From CI:** run the "Borderlands 2 package" workflow (Actions tab of your fork, or push to `main` or a
`bl2/...` branch) and download the `bl2-bridge-N` artifact. It contains:

```
Win32\d3d9.dll                    bridge client (32-bit), built with b_ndebug=true
Win32\dxvk.conf                   settings for the server's DXVK
Win32\.trex\NvRemixBridge.exe     bridge server (64-bit)
Win32\.trex\d3d9vk_x64.dll        DXVK 3.2.1, 64-bit, official release, unmodified
Win32\.trex\DXVK-LICENSE.txt
Win32\.trex\bridge.conf           bridge settings
```

**Building yourself:** Visual Studio 2022 with the C++ tools, Python, `pip install meson==0.64.1 ninja`,
then from the repository root `ci\build_bl2.cmd x64` and `ci\build_bl2.cmd x86`. The binaries land in
`_output\` and `_output\.trex\`; take DXVK's `x64\d3d9.dll` from the
[3.2.1 release](https://github.com/doitsujin/dxvk/releases/tag/v3.2.1) and rename it `d3d9vk_x64.dll`.

The bridge server needs the **64-bit** DXVK DLL. The 32-bit `d3d9.dll` from DXVK's `x32` folder (the one
you would drop next to the game for plain DXVK) does not work in its place.

## 2. Check what owns `d3d9.dll` today

All paths are relative to `Borderlands 2\Binaries\Win32` (the folder with `Borderlands2.exe`).

- **DXVK** (about 8 MB): move it out, together with any `dxgi.dll` from DXVK. The server runs DXVK now.
  Keep your `dxvk.conf` if you changed it, and merge your changes into the new one (step 4).
- **ReShade** installed as `d3d9.dll`: move it out. ReShade can run in the server as a Vulkan layer,
  but its overlay and hotkeys get no input there, so it has to be configured through its ini file.
- **Nothing**: nothing to do.

Other mod loaders (the Python SDK, plugin loaders using other DLL names) are not affected, as long as
none of them is called `d3d9.dll`.

## 3. Copy the files

Copy the contents of the package's `Win32` folder into `Binaries\Win32`, `.trex` folder included.

## 4. Settings that must stay as shipped

In `dxvk.conf`:

- `d3d9.lenientClear`, `d3d9.supportDFFormats`, `d3d9.floatEmulation`: these are DXVK's own
  Borderlands 2 fixes. DXVK picks them by executable name, and under the bridge that name is
  `NvRemixBridge.exe`, so they have to be set by hand. Strict float emulation is what keeps the lava
  in Vault of the Warrior.
- No `dxvk.maxFrameRate` or `dxvk.latencySleep`. A frame-rate limit in the server stalls every reply
  the game is waiting for. Use the game's own frame-rate limit, or `clientFrameCap` in
  `.trex\bridge.conf` with the game set to unlimited.
- `dxvk.allowFse = False`: an exclusive fullscreen mode switch loses the device across the process
  boundary. The game's fullscreen setting still works: the bridge forces windowed mode, so it becomes
  a borderless window.

### V-Sync and G-Sync

V-Sync follows the game's own setting. If it costs more frame rate than it should under the bridge,
`d3d9.presentInterval = 0` in `dxvk.conf` forces it off, as b-bridge 0.1.2 did.

The game's frames are shown by `NvRemixBridge.exe` through Vulkan. A driver profile for
`Borderlands2.exe` does not reach it, because that process no longer presents. For G-Sync, open
**NVIDIA Profile Inspector**, navigate to the **nvremixbridge** profile and set:

- **Vulkan/OpenGL Present Method** to **Prefer layered on DXGI swapchain**
- **Vulkan/OpenGL Present Method - Flags** to **0x000802A5 - Treat DXVK as Native**

Then click **Apply changes**.

## 5. Launch

Start the game normally through Steam. There is no server window. Logs:

```
Borderlands 2\rtx-remix\logs\bridge32_Borderlands2.log         client (game side)
Borderlands 2\Binaries\Win32\rtx-remix\logs\bridge64.log      server
```

Steam starts `Launcher.exe` first, even with `-NoLauncher`. It loads the bridge for a moment to look at
the graphics card and keeps `bridge32.log` open while the game runs, so the game's client log is
`bridge32_Borderlands2.log`. `bridge32.log`, in the same folder, is then the launcher's half-second log.

A healthy start shows `Loading standard Non-RTX DXVK d3d9 dll` in `bridge64.log`. Inherited from
b-bridge: about one launch in ten the server never starts and the game exits after about 12 seconds;
launch again.

## Uninstall

Delete `Binaries\Win32\d3d9.dll`, `Binaries\Win32\dxvk.conf` and `Binaries\Win32\.trex`, then put back
whatever `d3d9.dll` (and `dxvk.conf`) you had before. The two `rtx-remix` folders (in `Borderlands 2` and in
`Binaries\Win32`) hold only logs and can be deleted too.
