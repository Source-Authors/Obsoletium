// Copyright Valve Corporation, All rights reserved.
//
// Direct3D 9 links vertex shader outputs to pixel shader inputs by semantic,
// Direct3D 10+ by register: a pixel shader input must sit in the same
// register (and components) as the vertex shader output with its semantic.
// FXC assigns registers in declaration order, and the DX9 era shaders declare
// VS_OUTPUT and PS_INPUT differently (VS_OUTPUT starts with POSITION and FOG,
// members differ per combo), so most compat compiled pairs do not link.
//
// LinkPixelShader rewrites a copy of the pixel shader bytecode so its inputs
// use the vertex shader output registers:
//   * input signature (ISGN / ISG1) registers and masks,
//   * input declarations (dcl_input_ps*), merged per new register,
//   * every v# operand: register index and component swizzle / mask,
//   * inputs the vertex shader does not write become immediate constants
//     (D3D9 leaves them undefined), system generated ones (SV_IsFrontFace,
//     SV_SampleIndex, SV_PrimitiveID) move behind the vertex shader outputs,
// then recomputes the container checksum.
//
// Platform independent on purpose: no D3D headers, unit testable anywhere.

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_DXBC_LINKER_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_DXBC_LINKER_DX11_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace s1::shaderapidx11::dxbc {

// One input or output signature element.
struct SignatureElement {
  std::string m_SemanticName;
  uint32_t m_SemanticIndex{0};
  // D3D_NAME.
  uint32_t m_SystemValue{0};
  // D3D_REGISTER_COMPONENT_TYPE.
  uint32_t m_ComponentType{0};
  uint32_t m_Register{0};
  uint8_t m_Mask{0};
  // Inputs: components read.  Outputs: components never written.
  uint8_t m_ReadWriteMask{0};
  // ISG1 / OSG1 only.
  uint32_t m_Stream{0};
  uint32_t m_MinPrecision{0};
};

[[nodiscard]] inline bool operator==(const SignatureElement &a,
                                     const SignatureElement &b) {
  return a.m_SemanticName == b.m_SemanticName &&
         a.m_SemanticIndex == b.m_SemanticIndex &&
         a.m_SystemValue == b.m_SystemValue &&
         a.m_ComponentType == b.m_ComponentType &&
         a.m_Register == b.m_Register && a.m_Mask == b.m_Mask &&
         a.m_ReadWriteMask == b.m_ReadWriteMask && a.m_Stream == b.m_Stream &&
         a.m_MinPrecision == b.m_MinPrecision;
}

struct Signature {
  std::vector<SignatureElement> m_Elements;

  [[nodiscard]] const SignatureElement *Find(const char *semantic_name,
                                             uint32_t semantic_index) const;
};

// Reads the input (|output| false) or output signature of a DXBC container.
[[nodiscard]] bool ReadSignature(const void *byte_code, size_t byte_code_size,
                                 bool output, Signature &signature);

// Same as D3D11: does the pixel shader input signature link to the vertex
// shader output signature as is?
[[nodiscard]] bool SignaturesLink(const Signature &vs_outputs,
                                  const Signature &ps_inputs);

enum class LinkResult {
  // Links as is, use the original bytecode.
  kAlreadyLinked,
  // |linked| holds the rewritten bytecode.
  kRewritten,
  // Can't rewrite, |error| says why.  Use the original bytecode.
  kFailed
};

[[nodiscard]] LinkResult LinkPixelShader(const void *ps_byte_code,
                                         size_t ps_byte_code_size,
                                         const Signature &vs_outputs,
                                         std::vector<uint8_t> &linked,
                                         std::string &error);

// FXC backwards compatibility mode (/Gec) keeps D3D9 output semantics as
// user semantics: a vertex shader POSITION output does not reach the
// rasterizer and pixel shader COLORn outputs do not reach render targets.
// Renames them to SV_Position / SV_Target (and declares the position output
// as a system value).  kAlreadyLinked: nothing to fix.
[[nodiscard]] LinkResult FixLegacySystemValues(const void *byte_code,
                                               size_t byte_code_size,
                                               bool vertex_shader,
                                               std::vector<uint8_t> &fixed,
                                               std::string &error);

// Shader resource (t#) dimensions a shader declares, D3D10_SB_RESOURCE_DIMENSION
// values (0 unused, 3 TEXTURE2D, 5 TEXTURE3D, 6 TEXTURECUBE, ...), for
// registers t0 .. t(count - 1).
constexpr uint32_t kResourceDimensionTexture2D{3};
constexpr uint32_t kResourceDimensionTexture2DMS{4};
constexpr uint32_t kResourceDimensionTexture3D{5};
constexpr uint32_t kResourceDimensionTextureCube{6};

[[nodiscard]] bool ReadResourceDimensions(const void *byte_code,
                                          size_t byte_code_size,
                                          uint8_t *dimensions, size_t count);

// What a shader declares to bind, from its declarations.
constexpr size_t kMaxBindingResources{16};
constexpr size_t kMaxBindingConstantBuffers{4};

struct ShaderBindings {
  // Declared t# dimensions, kResourceDimension* (0 unused).
  uint8_t m_ResourceDimensions[kMaxBindingResources]{};
  // s# declared, and s# declared with mode_comparison (SampleCmp), one bit
  // per register.
  uint16_t m_Samplers{0};
  uint16_t m_ComparisonSamplers{0};
  // t# sampled with s# (sample* / gather* / lod instructions), per s#;
  // kNoTexture when s# samples nothing.  Shaders compiled for SM4+ from D3D9
  // style "sampler X : register( sN )" get texture registers the compiler
  // assigns on its own: they need not be tN.
  static constexpr uint8_t kNoTexture{0xff};
  uint8_t m_SamplerTextures[16]{kNoTexture, kNoTexture, kNoTexture, kNoTexture,
                                kNoTexture, kNoTexture, kNoTexture, kNoTexture,
                                kNoTexture, kNoTexture, kNoTexture, kNoTexture,
                                kNoTexture, kNoTexture, kNoTexture, kNoTexture};
  // float4 registers read from cb#: the dcl_constantbuffer size (highest
  // register read + 1, or the whole buffer when indexed dynamically).  0 when
  // cb# isn't declared.
  uint32_t m_ConstantBufferRegisters[kMaxBindingConstantBuffers]{};
};

[[nodiscard]] bool ReadShaderBindings(const void *byte_code,
                                      size_t byte_code_size,
                                      ShaderBindings &bindings);

// DXBC container checksum (MD5 variant) of |size| container bytes.
void ComputeChecksum(const void *container, size_t size, uint32_t checksum[4]);

}  // namespace s1::shaderapidx11::dxbc

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_DXBC_LINKER_DX11_H_
