/*
 * Copyright (c) 2023, NVIDIA CORPORATION. All rights reserved.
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
#pragma once
#include "d3d9_surface.h"
#include "util_bridge_assert.h" 
#include "util_devicecommand.h"
#include "util_texture_and_volume.h"

#include <assert.h>

using namespace bridge_util;

// Lock flags for the client-side copy of a surface the server has just filled (GetRenderTargetData,
// GetFrontBufferData). The rows came from the server, so nothing has to go back to it: with READONLY
// the unlock does not upload them again. The shared heap still needs that unlock to hand over its
// buffer, so it keeps the old flags.
static inline DWORD surfaceReadbackLockFlags() {
  return GlobalOptions::getUseSharedHeapForTextures() ? D3DLOCK_DISCARD : (D3DLOCK_DISCARD | D3DLOCK_READONLY);
}

// Copies a surface from the server into pLssSurface. The server sends it in pieces of whole rows
// (see ReturnSurfaceDataToClient in the server): the response to the command with the given uid
// carries the first rows, and the rest are asked for one piece at a time, so the size of a surface
// does not depend on the size of the server channel.
static HRESULT copyServerSurfaceRawData(Direct3DSurface9_LSS* const pLssSurface, UID uid, const DWORD lockFlags) {
  HRESULT res = D3DERR_INVALIDCALL;
  const uint32_t timeoutMs = GlobalOptions::getAckTimeout();
  D3DLOCKED_RECT lockedRect = {};
  bool locked = false;
  uint32_t rowsDone = 0;
  uint32_t numRows = 0;

  for (;;) {
    // Obtaining raw surface data buffer from server
    if (Result::Success != DeviceBridge::waitForCommand(Commands::Bridge_Response, timeoutMs, nullptr, true, uid)) {
      Logger::err("getServerSurfaceBufferData() failed with: no response from server.");
      res = D3DERR_INVALIDCALL;
      break;
    }
    res = (HRESULT) DeviceBridge::get_data();

    if (SUCCEEDED(res)) {
      const uint32_t width = (uint32_t) DeviceBridge::get_data();
      const uint32_t height = (uint32_t) DeviceBridge::get_data();
      const D3DFORMAT format = (D3DFORMAT) DeviceBridge::get_data();
      const uint32_t firstRow = (uint32_t) DeviceBridge::get_data();
      const uint32_t rowCount = (uint32_t) DeviceBridge::get_data();
      void* pData = NULL;
      const size_t pulledSize = DeviceBridge::get_data(&pData);
      numRows = bridge_util::calcStride(height, format);

      // Copying server side render target buffer to client surface
      if (!locked) {
        res = pLssSurface->LockRect(&lockedRect, NULL, lockFlags);
        locked = (S_OK == res);
      }
      if (locked) {
        if (pData != nullptr && rowCount > 0 && firstRow == rowsDone && rowCount <= numRows - rowsDone) {
          // The server's rows can be wider than ours (its minimum row size is sizeof(size_t) of a
          // 64-bit process), so step through its data with its row size and copy what fits in ours.
          const D3DSURFACE_DESC desc = pLssSurface->getDesc();
          const uint32_t clientRows = bridge_util::calcStride(desc.Height, desc.Format);
          const size_t srcRowSize = pulledSize / rowCount;
          const size_t copySize = (std::min)(srcRowSize, (size_t) lockedRect.Pitch);
          for (uint32_t y = 0; y < rowCount && firstRow + y < clientRows; y++) {
            memcpy((PBYTE) lockedRect.pBits + (size_t) (firstRow + y) * lockedRect.Pitch, (PBYTE) pData + y * srcRowSize, copySize);
          }
          rowsDone += rowCount;
        } else {
          Logger::err(format_string("getServerSurfaceBufferData() failed with: unexpected rows from server (%ux%u, first row %u, %u rows, have %u of %u).",
                                    width, height, firstRow, rowCount, rowsDone, numRows));
          res = D3DERR_INVALIDCALL;
        }
      }
    }
    DeviceBridge::pop_front();

    if (FAILED(res) || rowsDone >= numRows) {
      break;
    }
    // Ask for the rows after the ones we have
    {
      ClientMessage c(Commands::IDirect3DSurface9_LockRect, pLssSurface->getId());
      uid = c.get_uid();
      c.send_data(rowsDone);
    }
  }

  if (locked) {
    const HRESULT unlockRes = pLssSurface->UnlockRect();
    if (SUCCEEDED(res)) {
      res = unlockRes;
    }
  }
  return res;
}
