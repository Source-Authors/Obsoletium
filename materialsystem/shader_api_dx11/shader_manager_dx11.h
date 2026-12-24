// Copyright Valve Corporation, All rights reserved.
//
// Loads precompiled Shader Model 5 shaders from .vcs files (format v5/v6, as
// written by ShaderCompile) and owns their D3D11 objects.  The D3D11
// counterpart of CShaderManager from shaderapidx9/vertexshaderdx8.cpp.
//
// Shader names are the real compiled names, e.g. "lightmappedgeneric_ps50",
// stdshader_dx11 asks for *_vs50 / *_ps50 shaders directly.

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_SHADER_MANAGER_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_SHADER_MANAGER_DX11_H_

#include <array>
#include <cstdint>
#include <map>
#include <tuple>
#include <memory>
#include <utility>
#include <vector>

#include "tier1/checksum_crc.h"
#include "tier1/utlsymbol.h"
#include "tier1/utlstring.h"
#include "tier1/utllinkedlist.h"
#include "tier1/utlvector.h"

#include "locald3dtypes.h"
#include "materialsystem/shader_vcs_version.h"

#define NOMINMAX
#include <d3d11_4.h>
#include <d3d11shader.h>
#include "windows/com_ptr.h"

#include "dxbc_linker_dx11.h"

using VertexFormat_t = uint64_t;

namespace s1::shaderapidx11 {

// Index of a unique vertex shader input signature.
using InputSignatureIndex_t = int;
constexpr inline InputSignatureIndex_t kInvalidInputSignature{-1};

// Index of a unique vertex shader output signature.
using OutputSignatureIndex_t = int;
constexpr inline OutputSignatureIndex_t kInvalidOutputSignature{-1};

class CShaderManagerDx11 {
 public:
  CShaderManagerDx11();
  ~CShaderManagerDx11();

  CShaderManagerDx11(const CShaderManagerDx11 &) = delete;
  CShaderManagerDx11 &operator=(const CShaderManagerDx11 &) = delete;

  void Init(ID3D11Device *device);
  void Shutdown();

  // Loads all dynamic combos of a static combo.  |static_index| is the full
  // static combo index (static combo * dynamic combo count), the same value
  // DX9 shaders pass.  Reference counted per (name, static index).
  [[nodiscard]] VertexShader_t CreateVertexShader(const char *name,
                                                  int static_index,
                                                  const char *debug_label = nullptr);
  [[nodiscard]] PixelShader_t CreatePixelShader(const char *name,
                                                int static_index,
                                                const char *debug_label = nullptr);

  // Dynamic combo selection, set by IShaderDynamicAPI::Set*ShaderIndex.
  void SetVertexShaderIndex(int index) { m_vertex_shader_index = index; }
  void SetPixelShaderIndex(int index) { m_pixel_shader_index = index; }
  [[nodiscard]] int GetVertexShaderIndex() const { return m_vertex_shader_index; }
  [[nodiscard]] int GetPixelShaderIndex() const { return m_pixel_shader_index; }

  // Resolve a shader for drawing with the current (or given) dynamic index.
  // Return nullptr for INVALID_SHADER or a skipped/failed combo.
  [[nodiscard]] ID3D11VertexShader *GetVertexShader(
      VertexShader_t shader, int dynamic_index,
      InputSignatureIndex_t *signature,
      OutputSignatureIndex_t *output_signature = nullptr) const;
  // |vs_outputs| is the output signature of the vertex shader drawn with.
  // D3D11 links stages by register, not by semantic as D3D9: returns the
  // pixel shader rewritten to read the vertex shader output registers when
  // they differ (see dxbc_linker_dx11.h).  Rewritten shaders are cached per
  // vertex shader output signature.
  [[nodiscard]] ID3D11PixelShader *GetPixelShader(
      PixelShader_t shader, int dynamic_index,
      OutputSignatureIndex_t vs_outputs = kInvalidOutputSignature);

  // Textures, samplers and constant buffers a shader combo declares, or
  // nullptr if unknown.
  [[nodiscard]] const dxbc::ShaderBindings *GetVertexShaderBindings(
      VertexShader_t shader, int dynamic_index) const;
  [[nodiscard]] const dxbc::ShaderBindings *GetPixelShaderBindings(
      PixelShader_t shader, int dynamic_index) const;

  // Finds or creates the input layout matching a vertex shader input
  // signature and a vertex format.  Input layouts are shared by all shaders
  // with the same input signature.
  // |flags| are InputLayoutFlags_t.
  [[nodiscard]] ID3D11InputLayout *GetInputLayout(InputSignatureIndex_t signature,
                                                  VertexFormat_t format,
                                                  unsigned flags);

  // Reference counting / purging, see IShaderAPI.
  void ClearVertexAndPixelShaderRefCounts();
  void PurgeUnusedVertexAndPixelShaders();

  void DestroyAllShaders();
  void SpewVertexAndPixelShaders() const;

  // Device recreation.  Release drops the D3D shaders and input layouts but
  // keeps the lookups: shader handles held by snapshots and shader DLLs stay
  // valid.  Restore (after Init with the new device) loads every combo again
  // and returns the number of static combos that failed.
  void ReleaseDeviceObjects();
  [[nodiscard]] int RestoreDeviceObjects(int &restored);

 private:
  // Cached parts of a .vcs file shared by all static combos.
  struct ShaderFileCache_t {
    CUtlSymbol m_Name;
    CUtlString m_FileName;
    ShaderHeader_t m_Header{};
    bool m_bVertexShader{false};
    CUtlVector<StaticComboRecord_t> m_StaticComboRecords;
    CUtlVector<StaticComboAliasRecord_t> m_StaticComboDupRecords;

    [[nodiscard]] intp FindCombo(uint32 static_combo_id) const;
  };

  struct LinkedPixelShader_t {
    OutputSignatureIndex_t m_VertexOutputs{kInvalidOutputSignature};
    // The original shader when it links as is or can't be rewritten.
    win::com::com_ptr<ID3D11PixelShader> m_Shader;
  };

  struct ShaderCombo_t {
    // One of them is set, depending on shader type.
    win::com::com_ptr<ID3D11VertexShader> m_VertexShader;
    win::com::com_ptr<ID3D11PixelShader> m_PixelShader;
    InputSignatureIndex_t m_Signature{kInvalidInputSignature};
    // Vertex shaders.
    OutputSignatureIndex_t m_OutputSignature{kInvalidOutputSignature};
    // Pixel shaders: bytecode to link and shaders linked so far.
    std::vector<uint8_t> m_ByteCode;
    // Declared textures, samplers and constant buffers.
    dxbc::ShaderBindings m_Bindings;
    bool m_bBindingsKnown{true};
    std::vector<LinkedPixelShader_t> m_Linked;

    [[nodiscard]] bool IsValid() const {
      return !!m_VertexShader || !!m_PixelShader;
    }
  };

  struct ShaderLookup_t {
    CUtlSymbol m_Name;
    int m_nStaticIndex{0};
    int m_nRefCount{0};
    bool m_bVertexShader{false};
    bool m_bFailed{false};
    // Indexed by dynamic combo.  Empty entries are skipped combos.
    std::vector<ShaderCombo_t> m_Combos;
  };

  struct InputSignature_t {
    CRC32_t m_Crc{0};
    win::com::com_ptr<ID3DBlob> m_Blob;
    win::com::com_ptr<ID3D11ShaderReflection> m_Reflection;
  };

  using LookupIndex_t = CUtlFixedLinkedList<ShaderLookup_t>::IndexType_t;

  [[nodiscard]] LookupIndex_t FindOrCreate(CUtlFixedLinkedList<ShaderLookup_t> &dict,
                                           const char *name, int static_index,
                                           bool is_vertex,
                                           const char *debug_label);

  [[nodiscard]] const ShaderFileCache_t *LoadFileCache(CUtlSymbol name,
                                                       bool is_vertex);
  [[nodiscard]] bool LoadShaders(ShaderLookup_t &lookup, const char *debug_label);
  [[nodiscard]] bool CreateCombos(ShaderLookup_t &lookup,
                                  const ShaderFileCache_t &file,
                                  const uint8 *data, size_t data_size,
                                  const char *debug_label);
  [[nodiscard]] bool CreateCombo(ShaderLookup_t &lookup, int dynamic_index,
                                 const uint8 *byte_code, size_t byte_code_size,
                                 const char *debug_label);

  [[nodiscard]] InputSignatureIndex_t FindOrAddInputSignature(
      const void *byte_code, size_t byte_code_size);
  [[nodiscard]] OutputSignatureIndex_t FindOrAddOutputSignature(
      const void *byte_code, size_t byte_code_size);
  [[nodiscard]] ID3D11PixelShader *LinkPixelShader(
      const ShaderLookup_t &lookup, int dynamic_index, ShaderCombo_t &combo,
      OutputSignatureIndex_t vs_outputs);

  win::com::com_ptr<ID3D11Device> m_device;

  CUtlSymbolTable m_SymbolTable;
  CUtlFixedLinkedList<ShaderLookup_t> m_VertexShaders;
  CUtlFixedLinkedList<ShaderLookup_t> m_PixelShaders;
  std::vector<std::unique_ptr<ShaderFileCache_t>> m_FileCache;

  std::vector<InputSignature_t> m_InputSignatures;
  std::vector<dxbc::Signature> m_OutputSignatures;
  std::map<std::tuple<InputSignatureIndex_t, VertexFormat_t, unsigned>,
           win::com::com_ptr<ID3D11InputLayout>>
      m_InputLayouts;

  int m_vertex_shader_index{0};
  int m_pixel_shader_index{0};
};

extern CShaderManagerDx11 *g_pShaderManagerDx11;

}  // namespace s1::shaderapidx11

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_SHADER_MANAGER_DX11_H_
