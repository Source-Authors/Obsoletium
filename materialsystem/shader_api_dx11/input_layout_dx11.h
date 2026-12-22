// Copyright Valve Corporation, All rights reserved.
//
// D3D11 input layouts for Source vertex formats.  Same streams, semantics and
// element types as the D3D9 vertex declarations (shaderapidx9/vertexdecl.cpp):
//
//   stream 0   mesh vertex data
//   stream 1   static lighting color (COLOR1) when a color mesh is bound
//   stream 2   flex deltas (POSITION1 + wrinkle, NORMAL1), a zero buffer
//              when there is no flex data
//   stream 3   vertex id (POSITION2) for hardware morphing
//   stream 15  zero buffer for shader inputs the vertex format doesn't have

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_INPUT_LAYOUT_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_INPUT_LAYOUT_DX11_H_

#include <cstddef>  // std::size_t
#include <cstdint>

#define NOMINMAX
#include "windows/com_ptr.h"

#include <d3d11_4.h>
#include <d3d11shader.h>

using VertexFormat_t = uint64_t;

namespace s1::shaderapidx11 {

// Input slots used by the mesh code.
enum InputSlot_t : unsigned {
  kInputSlotVertex = 0,
  kInputSlotColorMesh = 1,
  kInputSlotFlex = 2,
  kInputSlotVertexId = 3,
  kInputSlotZero = 15,
};

// Extra input layout inputs, besides the vertex format.
enum InputLayoutFlags_t : unsigned {
  kInputLayoutStaticLit = 0x1,
  kInputLayoutUsingFlex = 0x2,
  kInputLayoutUsingMorph = 0x4,
};

// Size of the all-zero vertex buffer bound to streams without data.
constexpr inline unsigned kZeroVertexBufferSize{4096};

// Creates the input layout for a vertex format and a vertex shader input
// signature.
win::com::com_ptr<ID3D11InputLayout> CreateInputLayout(
    VertexFormat_t format, unsigned flags, ID3D11Device *device,
    ID3D11ShaderReflection *shader_reflection, const void *byte_code,
    std::size_t byte_code_size);

}  // namespace s1::shaderapidx11

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_INPUT_LAYOUT_DX11_H_
