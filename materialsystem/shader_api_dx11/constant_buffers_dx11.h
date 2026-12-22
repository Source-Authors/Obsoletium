// Copyright Valve Corporation, All rights reserved.
//
// Emulation of Direct3D 9 shader constant registers with constant buffers.
//
// Layout (see stdshaders/common_fxc_sm5_compat.h):
//   b0 ($Globals): float registers c0..cN, one per shader stage.
//   b1:            vertex shader int4 i0..i15 + bool b0..b15 (as uint4).
//   b2:            pixel shader alpha test parameters (common_ps_fxc.h).
//
// Constants are written to one dynamic ring buffer and bound with
// *SSetConstantBuffers1 offsets (Direct3D 11.1 constant buffer offsetting).
// When the driver doesn't support offsetting or no-overwrite maps of
// constant buffers, every block gets its own buffer updated with
// Map(WRITE_DISCARD).

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_CONSTANT_BUFFERS_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_CONSTANT_BUFFERS_DX11_H_

#define NOMINMAX
#include <d3d11_4.h>

#include "windows/com_ptr.h"

namespace s1::shaderapidx11 {

enum ConstantBlock_t : unsigned {
  kConstantBlockVSFloat = 0,
  kConstantBlockVSIntBool,
  kConstantBlockPSFloat,
  kConstantBlockPSAlphaTest,
  kConstantBlockCount,
};

// Constant buffer slots, must match the shaders.
constexpr inline UINT kFloatConstantBufferSlot{0};
constexpr inline UINT kIntBoolConstantBufferSlot{1};
constexpr inline UINT kAlphaTestConstantBufferSlot{2};

// Register counts.
constexpr inline UINT kVSFloatRegisters{256};
constexpr inline UINT kPSFloatRegisters{224};
// int4 x 16 + uint4 x 16
constexpr inline UINT kVSIntBoolRegisters{32};
constexpr inline UINT kPSAlphaTestRegisters{1};

class CConstantBuffersDx11 {
 public:
  CConstantBuffersDx11() = default;
  CConstantBuffersDx11(const CConstantBuffersDx11 &) = delete;
  CConstantBuffersDx11 &operator=(const CConstantBuffersDx11 &) = delete;

  [[nodiscard]] bool Init(ID3D11Device *device);
  void Shutdown();

  // Writes |registers| float4 registers of a block and binds it.  Data is
  // copied, the caller can change it afterwards.
  void Upload(ID3D11DeviceContext1 *context, ConstantBlock_t block,
              const void *data, UINT registers);

  // Binds all blocks again (after the device context state was cleared).
  void Rebind(ID3D11DeviceContext1 *context);

  // True when ring buffer wrapped since last call: all blocks need upload.
  [[nodiscard]] bool ConsumeWrapped() {
    const bool wrapped = m_bWrapped;
    m_bWrapped = false;
    return wrapped;
  }

  [[nodiscard]] bool UsesOffsets() const { return m_bUseOffsets; }

 private:
  void Bind(ID3D11DeviceContext1 *context, ConstantBlock_t block);

  static UINT BlockRegisters(ConstantBlock_t block);

  bool m_bUseOffsets{false};
  bool m_bWrapped{false};

  // Ring buffer (offset mode).
  win::com::com_ptr<ID3D11Buffer> m_pRing;
  UINT m_nRingSize{0};
  UINT m_nRingOffset{0};

  // Per block buffers (fallback mode).
  win::com::com_ptr<ID3D11Buffer> m_pBlocks[kConstantBlockCount];

  // Current binding offsets in float4 units (offset mode).
  UINT m_nFirstConstant[kConstantBlockCount]{};
  bool m_bHasData[kConstantBlockCount]{};
};

}  // namespace s1::shaderapidx11

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_CONSTANT_BUFFERS_DX11_H_
