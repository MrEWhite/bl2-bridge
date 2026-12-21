/*
 * Copyright (c) 2022-2023, NVIDIA CORPORATION. All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#include <stdio.h>
#include <stdint.h>

#include "d3d9_lss.h"
#include "client_options.h"
#include "log/log.h"

#include "detours.cpp"
#include "creatwth.cpp"
#include "disasm.cpp"
#include "image.cpp"
#include "modules.cpp"

#define API_HOOK_DECL(x) decltype(x)* orig_##x = x
#define API_HOOK_DECL2(x) decltype(x)* orig_##x = nullptr
#define API_ATTACH(x) DetourAttach(&(PVOID&)orig_##x, Hooked##x)
#define API_DETACH(x) DetourDetach(&(PVOID&)orig_##x, Hooked##x)
#define GETPROC_ORIG(h, x) \
  orig_##x = reinterpret_cast<decltype(x)*>(::GetProcAddress(h, #x))

API_HOOK_DECL2(Direct3DCreate9);
API_HOOK_DECL2(Direct3DCreate9Ex);

#ifdef WITH_FULL_D3D9_HOOK
API_HOOK_DECL(D3DPERF_BeginEvent);
API_HOOK_DECL(D3DPERF_EndEvent);
API_HOOK_DECL(D3DPERF_SetMarker);
API_HOOK_DECL(D3DPERF_SetRegion);
API_HOOK_DECL(D3DPERF_QueryRepeatFrame);
API_HOOK_DECL(D3DPERF_SetOptions);
API_HOOK_DECL(D3DPERF_GetStatus);
#endif

extern bool RemixAttach(HMODULE);
extern void RemixDetach();
extern std::chrono::steady_clock::time_point gTimeStart;

static HMODULE ghSystemD3D9;
static bool gRemixAttached = false;

// Steam's overlay (gameoverlayrenderer.dll) hooks only the Windows d3d9.dll's Direct3DCreate9 and
// Direct3DCreate9Ex, found by their System32/SysWOW64 path, wraps the IDirect3D9 they return and
// hooks the device it creates. The game calls this DLL's exports instead, so Steam never sees the
// game's device, never attaches to the game, and attaches to the server instead, where Shift+Tab
// does not arrive. When Steam has hooked those two functions, the exports below go through them
// and the call is chained back here: Steam then wraps this bridge's IDirect3D9, hooks its device,
// draws through it and takes input from the game window, as it does without the bridge.
static bool gSteamOverlayAtAttach = false;
static bool gSteamOverlayHooked = false;   // one of the exports goes through Steam's hook
static decltype(Direct3DCreate9)* gSystemDirect3DCreate9 = nullptr;
static decltype(Direct3DCreate9Ex)* gSystemDirect3DCreate9Ex = nullptr;


static HRESULT WINAPI HookedDirect3DCreate9Ex(UINT SDKVersion, IDirect3D9Ex** ppDeviceEx) {
  return LssDirect3DCreate9Ex(SDKVersion, ppDeviceEx);
}

static IDirect3D9* WINAPI HookedDirect3DCreate9(UINT SDKVersion) {
  return LssDirect3DCreate9(SDKVersion);
}

#ifdef WITH_FULL_D3D9_HOOK
static int WINAPI HookedD3DPERF_BeginEvent(D3DCOLOR col, LPCWSTR wszName) {
  return 0;
}

static int WINAPI HookedD3DPERF_EndEvent(void) {
  return 0;
}

static void WINAPI HookedD3DPERF_SetMarker(D3DCOLOR col, LPCWSTR wszName) {
}

static void WINAPI HookedD3DPERF_SetRegion(D3DCOLOR col, LPCWSTR wszName) {
}

static BOOL WINAPI HookedD3DPERF_QueryRepeatFrame(void) {
  return FALSE;
}

static void WINAPI HookedD3DPERF_SetOptions(DWORD dwOptions) {
}

static DWORD WINAPI HookedD3DPERF_GetStatus(void) {
  return 0;
}
#endif

#if defined(_M_IX86)
static IDirect3D9* WINAPI ChainedDirect3DCreate9(UINT SDKVersion) {
  return LssDirect3DCreate9(SDKVersion);
}

static HRESULT WINAPI ChainedDirect3DCreate9Ex(UINT SDKVersion, IDirect3D9Ex** ppDeviceEx) {
  return LssDirect3DCreate9Ex(SDKVersion, ppDeviceEx);
}

// Steam's trampoline runs the function's original 5-byte prologue (mov edi,edi / push ebp /
// mov ebp,esp) and then jumps to function+5, where a jump to these stubs is placed. Popping ebp
// undoes the prologue, so the chained function sees Steam's return address and arguments.
__declspec(naked) static void SteamChainStub9() {
  __asm pop ebp
  __asm jmp ChainedDirect3DCreate9
}

__declspec(naked) static void SteamChainStub9Ex() {
  __asm pop ebp
  __asm jmp ChainedDirect3DCreate9Ex
}

// Reads the first bytes of a function in the system d3d9.dll from the file on disk, so the check
// below sees the original code even though Steam has patched the copy in memory.
static bool readOriginalBytes(const void* fn, uint8_t* out, size_t count) {
  const auto* base = reinterpret_cast<const uint8_t*>(ghSystemD3D9);
  const auto rva = static_cast<DWORD>(reinterpret_cast<const uint8_t*>(fn) - base);
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
  DWORD fileOffset = 0;
  for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
    if (rva >= section->VirtualAddress && rva + count <= section->VirtualAddress + section->SizeOfRawData) {
      fileOffset = rva - section->VirtualAddress + section->PointerToRawData;
      break;
    }
  }
  if (fileOffset == 0) {
    return false;
  }
  char path[MAX_PATH] = {};
  if (GetModuleFileNameA(ghSystemD3D9, path, MAX_PATH) == 0) {
    return false;
  }
  const HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD read = 0;
  const bool ok = SetFilePointer(file, (LONG) fileOffset, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
                  ReadFile(file, out, (DWORD) count, &read, nullptr) && read == count;
  CloseHandle(file);
  return ok;
}

struct SteamChainPatch {
  uint8_t* at = nullptr;   // system function + 5
  uint8_t jump[5];         // what chainSteamHook wrote there
  uint8_t original[5];     // what was there before
};
static SteamChainPatch gSteamChainPatches[2];

// Chains a Steam-hooked system function back to this bridge: writes a jump to the stub at
// function + 5, where Steam's trampoline continues. Returns false, and changes nothing, unless
// the function's original code starts with the 5-byte prologue and the code after the prologue
// is still the original.
static bool chainSteamHook(void* fn, void* stub) {
  auto* code = reinterpret_cast<uint8_t*>(fn);
  uint8_t original[10] = {};
  static const uint8_t kHotpatchPrologue[5] = { 0x8B, 0xFF, 0x55, 0x8B, 0xEC };
  if (!readOriginalBytes(fn, original, sizeof(original)) ||
      memcmp(original, kHotpatchPrologue, sizeof(kHotpatchPrologue)) != 0 ||
      memcmp(original + 5, code + 5, 5) != 0) {
    return false;
  }
  SteamChainPatch* patch = nullptr;
  for (auto& slot : gSteamChainPatches) {
    if (slot.at == nullptr) {
      patch = &slot;
      break;
    }
  }
  DWORD oldProtect = 0;
  if (patch == nullptr || !VirtualProtect(code + 5, 5, PAGE_EXECUTE_READWRITE, &oldProtect)) {
    return false;
  }
  patch->jump[0] = 0xE9;
  *reinterpret_cast<int32_t*>(patch->jump + 1) = static_cast<int32_t>(reinterpret_cast<uint8_t*>(stub) - (code + 10));
  memcpy(patch->original, code + 5, 5);
  memcpy(code + 5, patch->jump, 5);
  patch->at = code + 5;
  VirtualProtect(code + 5, 5, oldProtect, &oldProtect);
  FlushInstructionCache(GetCurrentProcess(), code + 5, 5);
  return true;
}

// The jumps chainSteamHook wrote point into this DLL: take them out again when it unloads.
static void unchainSteamHooks() {
  for (auto& patch : gSteamChainPatches) {
    DWORD oldProtect = 0;
    if (patch.at != nullptr && VirtualProtect(patch.at, 5, PAGE_EXECUTE_READWRITE, &oldProtect)) {
      if (memcmp(patch.at, patch.jump, 5) == 0) {
        memcpy(patch.at, patch.original, 5);
      }
      VirtualProtect(patch.at, 5, oldProtect, &oldProtect);
      FlushInstructionCache(GetCurrentProcess(), patch.at, 5);
    }
    patch.at = nullptr;
  }
}
#endif

#if defined(_M_IX86)
static std::string moduleNameOf(const void* address) {
  HMODULE module = nullptr;
  char path[MAX_PATH] = {};
  if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCSTR>(address), &module) ||
      GetModuleFileNameA(module, path, MAX_PATH) == 0) {
    return "no module";
  }
  const char* name = strrchr(path, '\\');
  return name ? name + 1 : path;
}

// Decodes one jump at fn: jmp rel32, jmp rel8, jmp [abs32], push imm32 / ret, mov eax,imm32 / jmp eax.
// Returns its destination, or nullptr if fn does not start with one.
static const void* jumpTarget(const void* fn) {
  const auto* code = reinterpret_cast<const uint8_t*>(fn);
  MEMORY_BASIC_INFORMATION mbi = {};
  if (VirtualQuery(code, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT ||
      (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) == 0) {
    return nullptr;
  }
  if (code[0] == 0xE9) {
    return code + 5 + *reinterpret_cast<const int32_t*>(code + 1);
  }
  if (code[0] == 0xEB) {
    return code + 2 + *reinterpret_cast<const int8_t*>(code + 1);
  }
  if (code[0] == 0xFF && code[1] == 0x25) {
    return **reinterpret_cast<const void* const* const*>(code + 2);
  }
  if (code[0] == 0x68 && code[5] == 0xC3) {
    return *reinterpret_cast<const void* const*>(code + 1);
  }
  if (code[0] == 0xB8 && code[5] == 0xFF && code[6] == 0xE0) {
    return *reinterpret_cast<const void* const*>(code + 1);
  }
  return nullptr;
}

static std::string bytesAt(const void* address, size_t count) {
  std::string out;
  const auto* code = reinterpret_cast<const uint8_t*>(address);
  char hex[4];
  for (size_t i = 0; i < count; ++i) {
    snprintf(hex, sizeof(hex), "%02X ", code[i]);
    out += hex;
  }
  return out;
}

// Follows up to four jumps from fn and reports whether one of them lands in the given module.
// Every hop is logged, so a hook layout this does not expect can be read from the client log.
static bool jumpsInto(const void* fn, HMODULE module, const char* name) {
  const void* at = fn;
  for (int hop = 0; hop < 4 && at != nullptr; ++hop) {
    Logger::info(format_string("Steam overlay: %s hop %d at %p (%s): %s", name, hop, at,
                               moduleNameOf(at).c_str(), bytesAt(at, 12).c_str()));
    const void* next = jumpTarget(at);
    if (next == nullptr) {
      return false;
    }
    HMODULE nextModule = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(next), &nextModule);
    if (nextModule == module) {
      Logger::info(format_string("Steam overlay: %s hop %d jumps to %p in %s", name, hop, next, moduleNameOf(next).c_str()));
      return true;
    }
    at = next;
  }
  return false;
}
#endif

// Called by the Direct3DCreate9/Ex exports. Returns the system function to call (Steam's hook,
// which leads back to this bridge), or nullptr to create the bridge's IDirect3D9 directly.
//
// Two orders are possible. If Steam's overlay was loaded before this DLL, the system functions
// were left alone, Steam hooked their original code, and chainSteamHook() routes Steam's
// trampoline back here. If this DLL was loaded first (Borderlands 2 imports d3d9.dll, so it loads
// before Steam injects its overlay), the system functions were detoured here first and Steam
// hooked on top of that detour: its trampoline already leads back here, and the export only has to
// call the system function.
static void* steamChainedCreate(void* systemFn, void* stub, const char* name, int& state) {
  if (state == 0) {
    state = 2;
#if defined(_M_IX86)
    const HMODULE overlay = GetModuleHandleA("gameoverlayrenderer.dll");
    if (ClientOptions::getSteamOverlayInGame() && overlay != nullptr && systemFn != nullptr) {
      if (!jumpsInto(systemFn, overlay, name)) {
        Logger::warn(format_string("Steam overlay: %s does not lead into gameoverlayrenderer.dll; Shift+Tab will not work", name));
      } else if (!gSteamOverlayAtAttach) {
        state = 1;
        Logger::info(format_string("Steam overlay: %s goes through Steam's hook (hooked over the bridge's detour)", name));
      } else if (chainSteamHook(systemFn, stub)) {
        state = 1;
        Logger::info(format_string("Steam overlay: %s goes through Steam's hook (chained after its trampoline)", name));
      } else {
        Logger::warn(format_string("Steam overlay: %s is hooked by Steam but could not be chained; Shift+Tab will not work", name));
      }
    } else if (ClientOptions::getSteamOverlayInGame()) {
      Logger::info("Steam overlay: gameoverlayrenderer.dll is not loaded in the game");
    }
#endif
  }
  if (state == 1) {
    gSteamOverlayHooked = true;
  }
  return state == 1 ? systemFn : nullptr;
}

// True once Steam's overlay hooks the game's device through one of the exports. InitServer() uses it
// to decide whether the server has to be kept out of Steam's reach.
bool SteamOverlayHookedInGame() {
  return gSteamOverlayHooked;
}

decltype(Direct3DCreate9)* SteamOverlayDirect3DCreate9() {
  static int state = 0;
#if defined(_M_IX86)
  return (decltype(Direct3DCreate9)*) steamChainedCreate((void*) gSystemDirect3DCreate9, (void*) &SteamChainStub9, "Direct3DCreate9", state);
#else
  return nullptr;
#endif
}

decltype(Direct3DCreate9Ex)* SteamOverlayDirect3DCreate9Ex() {
  static int state = 0;
#if defined(_M_IX86)
  return (decltype(Direct3DCreate9Ex)*) steamChainedCreate((void*) gSystemDirect3DCreate9Ex, (void*) &SteamChainStub9Ex, "Direct3DCreate9Ex", state);
#else
  return nullptr;
#endif
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD dwReason, LPVOID reserved) {
  (void) hinst;
  (void) reserved;

  bool InitRemixFolder(HMODULE hModule);

  if (DetourIsHelperProcess()) {
    return TRUE;
  }

  if (dwReason == DLL_PROCESS_ATTACH) {
    OutputDebugStringA("Attaching Remix...\n");

    if (!InitRemixFolder(hinst)) {
      OutputDebugStringA("Fatal: Unable to initialize Remix folder...\n");
      return FALSE;
    }

    // Attempt to pull in system imports first.
    char szSystemD3D9[1024];
    GetSystemDirectoryA(szSystemD3D9, sizeof(szSystemD3D9));
    StringCchCatA(szSystemD3D9, sizeof(szSystemD3D9), "\\d3d9.dll");

    if (ghSystemD3D9 = LoadLibrary(szSystemD3D9)) {
      GETPROC_ORIG(ghSystemD3D9, Direct3DCreate9);
      GETPROC_ORIG(ghSystemD3D9, Direct3DCreate9Ex);
      gSystemDirect3DCreate9 = orig_Direct3DCreate9;
      gSystemDirect3DCreate9Ex = orig_Direct3DCreate9Ex;
      // Detouring these two would follow Steam's jump and overwrite Steam's own hook, which keeps
      // its overlay from ever seeing the game's device. Leave them to Steam; see above.
      gSteamOverlayAtAttach = GetModuleHandleA("gameoverlayrenderer.dll") != nullptr;
    } else {
      OutputDebugStringA("Fatal: system d3d9.dll cannot be loaded. Unable to attach Remix...\n");
      return FALSE;
    }

    DetourRestoreAfterWith();

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());

    if (!gSteamOverlayAtAttach) {
      API_ATTACH(Direct3DCreate9Ex);
      API_ATTACH(Direct3DCreate9);
    }
#ifdef WITH_FULL_D3D9_HOOK
    API_ATTACH(D3DPERF_BeginEvent);
    API_ATTACH(D3DPERF_EndEvent);
    API_ATTACH(D3DPERF_SetMarker);
    API_ATTACH(D3DPERF_SetRegion);
    API_ATTACH(D3DPERF_QueryRepeatFrame);
    API_ATTACH(D3DPERF_SetOptions);
    API_ATTACH(D3DPERF_GetStatus);
#endif
    const LONG error = DetourTransactionCommit();

    if (error != NO_ERROR) {
      OutputDebugStringA("Error detouring d3d9...\n");
    } else if (RemixAttach(hinst)) {
      gTimeStart = std::chrono::high_resolution_clock::now();
      gRemixAttached = true;
      return TRUE;
    }
    return FALSE;
  } else if (dwReason == DLL_PROCESS_DETACH) {
    if (gRemixAttached) {
      RemixDetach();

      const auto timeEnd = std::chrono::high_resolution_clock::now();
      std::stringstream uptimeSS;
      uptimeSS << "[Uptime]: ";
      uptimeSS <<
        std::chrono::duration_cast<std::chrono::seconds>(timeEnd - gTimeStart).count();
      uptimeSS << "s";
      Logger::info(uptimeSS.str());
    }

#if defined(_M_IX86)
    unchainSteamHooks();
#endif

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());

    if (!gSteamOverlayAtAttach) {
      API_DETACH(Direct3DCreate9Ex);
      API_DETACH(Direct3DCreate9);
    }
#ifdef WITH_FULL_D3D9_HOOK
    API_DETACH(D3DPERF_BeginEvent);
    API_DETACH(D3DPERF_EndEvent);
    API_DETACH(D3DPERF_SetMarker);
    API_DETACH(D3DPERF_SetRegion);
    API_DETACH(D3DPERF_QueryRepeatFrame);
    API_DETACH(D3DPERF_SetOptions);
    API_DETACH(D3DPERF_GetStatus);
#endif
    DetourTransactionCommit();
  }

  return TRUE;
}
