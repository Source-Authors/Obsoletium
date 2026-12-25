// Copyright Valve Corporation, All rights reserved.

#include "shader_manager_dx11.h"
#include "com_ptr_release_dx11.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <string>

#include "tier0/dbg.h"
#include "tier0/scope_guard.h"
#include "tier1/convar.h"
#include "tier1/lzmaDecoder.h"
#include "tier2/tier2.h"
#include "filesystem.h"

#include "input_layout_dx11.h"
#include "shader_device_dx11.h"

#include <d3dcompiler.h>
#include "bzip2/bzlib.h"
#include "windows/com_error_category.h"

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

using s1::shaderapidx11::SafeRelease;

namespace {

s1::shaderapidx11::CShaderManagerDx11 s_shader_manager_dx11;

ConVar mat_dx11_ps_link_spew("mat_dx11_ps_link_spew", "0", FCVAR_NONE,
                             "Spew pixel shaders rewritten to link to vertex "
                             "shader output registers.");

// "TEXCOORD0 v1.yz, COLOR0 v2" for link diagnostics.
[[nodiscard]] std::string DescribeSignature(
    const s1::shaderapidx11::dxbc::Signature &signature, char register_prefix) {
  std::string out;
  for (const auto &e : signature.m_Elements) {
    if (!out.empty()) out += ", ";
    out += e.m_SemanticName;
    out += std::to_string(e.m_SemanticIndex);
    out += ' ';
    out += register_prefix;
    out += std::to_string(e.m_Register);
    if (e.m_Mask != 0xf) {
      out += '.';
      for (int c{0}; c < 4; ++c) {
        if (e.m_Mask & (1u << c)) out += "xyzw"[c];
      }
    }
  }
  return out;
}

// dimhotepus: Why a dynamic combo has no shader.
enum class ShaderComboProblem { kFailedLoad, kIndexOutOfRange, kMissing, kCount };

using ShaderComboWarned =
    std::atomic_bool[static_cast<size_t>(ShaderComboProblem::kCount)];

// dimhotepus: Asserts every time and warns once per shader type and problem:
// in release a stdshader dll not matching its .vcs files (or a skipped combo)
// only showed as missing draws.
void ReportShaderComboProblem(ShaderComboWarned &warned,
                              ShaderComboProblem problem, const char *type,
                              const char *result, const char *name,
                              int static_index, int dynamic_index,
                              size_t count) {
  // As size_t, a value outside the enum can't index warned.
  if (static_cast<size_t>(problem) <
      static_cast<size_t>(ShaderComboProblem::kCount)) {
    const bool first_report{
        !warned[static_cast<size_t>(problem)].exchange(true)};

#ifndef DBGFLAG_ASSERT
    // No asserts, only the first report is shown: don't format the message
    // again on every draw.
    if (!first_report) return;
#endif

    char message[512];
    switch (problem) {
      case ShaderComboProblem::kFailedLoad:
        V_sprintf_safe(message,
                       "%s shader '%s' (static combo %d) failed to load, %s.\n",
                       type, name, static_index, result);
        break;
      case ShaderComboProblem::kIndexOutOfRange:
        V_sprintf_safe(message,
                       "%s shader '%s' (static combo %d): dynamic combo %d is "
                       "out of range [0, %zu) (stdshader dll and .vcs files "
                       "don't match?), %s.\n",
                       type, name, static_index, dynamic_index, count, result);
        break;
      case ShaderComboProblem::kMissing:
      case ShaderComboProblem::kCount:
      default:
        V_sprintf_safe(message,
                       "%s shader '%s' (static combo %d): dynamic combo %d was "
                       "skipped at compile time or failed to create, %s.\n",
                       type, name, static_index, dynamic_index, result);
        break;
    }

    AssertMsg(false, "%s", message);
    if (first_report) Warning("%s", message);
  } else {
    AssertMsg(false, "%s: unexpected problem %d.\n", __FUNCTION__,
              static_cast<int>(problem));
  }
}

constexpr char kShaderDirectory[]{"shaders\\fxc\\"};
constexpr char kShaderExtension[]{".vcs"};

// DXBC container magic, "DXBC".  D3D9 bytecode starts with a version token
// (0xFFFE.... for vs, 0xFFFF.... for ps) instead.
constexpr uint32 kDxbcFourCC{0x43425844U};

// Binary search in records sorted by static combo id.  Same as DX9.
template <typename T>
[[nodiscard]] intp BinarySearchCombos(uint32 static_combo_id, intp count,
                                      const T *records) {
  intp lower{1}, upper{count};
  for (;;) {
    if (upper < lower) return -1;

    const intp middle{(lower + upper) / 2};
    const uint32 probe{records[middle - 1].m_nStaticComboID};
    if (static_combo_id < probe) {
      upper = middle - 1;
    } else if (static_combo_id > probe) {
      lower = middle + 1;
    } else {
      return middle - 1;
    }
  }
}

[[nodiscard]] uint32 NextULONG(const uint8 *&data) {
  // Handle unaligned read.
  uint32 value;
  memcpy(&value, data, sizeof(value));
  data += sizeof(value);
  return value;
}

[[nodiscard]] bool IsDxbc(const uint8 *byte_code, size_t size) {
  if (size < sizeof(uint32)) return false;

  uint32 magic;
  memcpy(&magic, byte_code, sizeof(magic));
  return magic == kDxbcFourCC;
}

}  // namespace

namespace s1::shaderapidx11 {

CShaderManagerDx11 *g_pShaderManagerDx11{&s_shader_manager_dx11};

intp CShaderManagerDx11::ShaderFileCache_t::FindCombo(
    uint32 static_combo_id) const {
  const intp alias{BinarySearchCombos(static_combo_id,
                                      m_StaticComboDupRecords.Count(),
                                      m_StaticComboDupRecords.Base())};
  if (alias != -1) {
    static_combo_id = m_StaticComboDupRecords[alias].m_nSourceStaticCombo;
  }

  // NOTE: Last record is a sentinel which marks the end of the last combo.
  return BinarySearchCombos(static_combo_id, m_Header.m_nNumStaticCombos,
                            m_StaticComboRecords.Base());
}

CShaderManagerDx11::CShaderManagerDx11()
    : m_SymbolTable(0, 32, true /* caseInsensitive */),
      m_VertexShaders(32),
      m_PixelShaders(32) {}

CShaderManagerDx11::~CShaderManagerDx11() = default;

void CShaderManagerDx11::Init(ID3D11Device *device) {
  Assert(device);
  m_device.Attach(device, true);
  m_vertex_shader_index = 0;
  m_pixel_shader_index = 0;
}

void CShaderManagerDx11::Shutdown() {
  DestroyAllShaders();
  SafeRelease(m_device);
}

VertexShader_t CShaderManagerDx11::CreateVertexShader(const char *name,
                                                      int static_index,
                                                      const char *debug_label) {
  return static_cast<VertexShader_t>(
      FindOrCreate(m_VertexShaders, name, static_index, true, debug_label));
}

PixelShader_t CShaderManagerDx11::CreatePixelShader(const char *name,
                                                    int static_index,
                                                    const char *debug_label) {
  return static_cast<PixelShader_t>(
      FindOrCreate(m_PixelShaders, name, static_index, false, debug_label));
}

CShaderManagerDx11::LookupIndex_t CShaderManagerDx11::FindOrCreate(
    CUtlFixedLinkedList<ShaderLookup_t> &dict, const char *name,
    int static_index, bool is_vertex, const char *debug_label) {
  MEM_ALLOC_CREDIT();

  if (!name || !name[0]) return static_cast<LookupIndex_t>(INVALID_SHADER);

  Assert(m_device);
  if (!m_device) return static_cast<LookupIndex_t>(INVALID_SHADER);

  const CUtlSymbol symbol{m_SymbolTable.AddString(name)};

  for (auto i = dict.Head(); i != dict.InvalidIndex(); i = dict.Next(i)) {
    ShaderLookup_t &lookup{dict[i]};
    if (lookup.m_Name == symbol && lookup.m_nStaticIndex == static_index) {
      if (lookup.m_bFailed) return static_cast<LookupIndex_t>(INVALID_SHADER);

      ++lookup.m_nRefCount;
      return i;
    }
  }

  const LookupIndex_t index{dict.AddToTail()};
  ShaderLookup_t &lookup{dict[index]};
  lookup.m_Name = symbol;
  lookup.m_nStaticIndex = static_index;
  lookup.m_bVertexShader = is_vertex;

  if (!LoadShaders(lookup, debug_label)) {
    // Keep failed entry to not hit disk again for the same combo.
    lookup.m_bFailed = true;
    lookup.m_Combos.clear();
    return static_cast<LookupIndex_t>(INVALID_SHADER);
  }

  ++lookup.m_nRefCount;
  return index;
}

const CShaderManagerDx11::ShaderFileCache_t *CShaderManagerDx11::LoadFileCache(
    CUtlSymbol name, bool is_vertex) {
  for (const auto &cache : m_FileCache) {
    if (cache->m_Name == name && cache->m_bVertexShader == is_vertex) {
      return cache.get();
    }
  }

  const char *shader_name{m_SymbolTable.String(name)};

  char file_name[MAX_PATH];
  V_sprintf_safe(file_name, "%s%s%s", kShaderDirectory, shader_name,
                 kShaderExtension);

  FileHandle_t file{g_pFullFileSystem->Open(file_name, "rb", "GAME")};
  if (file == FILESYSTEM_INVALID_HANDLE) {
    Warning("Couldn't load %s shader %s.\n", is_vertex ? "vertex" : "pixel",
            file_name);
    return nullptr;
  }
  RunCodeAtScopeExit(g_pFullFileSystem->Close(file));

  auto cache = std::make_unique<ShaderFileCache_t>();
  cache->m_Name = name;
  cache->m_FileName = file_name;
  cache->m_bVertexShader = is_vertex;

  ShaderHeader_t &header{cache->m_Header};
  if (g_pFullFileSystem->Read(&header, static_cast<int>(sizeof(header)),
                              file) != static_cast<int>(sizeof(header))) {
    Warning("Shader %s is truncated.\n", file_name);
    return nullptr;
  }

  // v4 is diff-based assembly shaders, Direct3D 9 only.
  if (header.m_nVersion != 5 && header.m_nVersion != 6) {
    Warning("Shader %s is the wrong version %d, expecting %d.\n", file_name,
            header.m_nVersion, SHADER_VCS_VERSION_NUMBER);
    return nullptr;
  }

  if (header.m_nDynamicCombos <= 0 || header.m_nNumStaticCombos == 0) {
    Warning("Shader %s has no combos.\n", file_name);
    return nullptr;
  }

  cache->m_StaticComboRecords.SetCount(header.m_nNumStaticCombos);
  const int records_size{static_cast<int>(header.m_nNumStaticCombos *
                                          sizeof(StaticComboRecord_t))};
  if (g_pFullFileSystem->Read(cache->m_StaticComboRecords.Base(), records_size,
                              file) != records_size) {
    Warning("Shader %s static combos dictionary is truncated.\n", file_name);
    return nullptr;
  }

  if (header.m_nVersion == 6) {
    int duplicates_count{0};
    if (g_pFullFileSystem->Read(&duplicates_count,
                                static_cast<int>(sizeof(duplicates_count)),
                                file) !=
            static_cast<int>(sizeof(duplicates_count)) ||
        duplicates_count < 0) {
      Warning("Shader %s static combo aliases are corrupt.\n", file_name);
      return nullptr;
    }

    if (duplicates_count) {
      cache->m_StaticComboDupRecords.SetCount(duplicates_count);
      const int duplicates_size{static_cast<int>(
          duplicates_count * sizeof(StaticComboAliasRecord_t))};
      if (g_pFullFileSystem->Read(cache->m_StaticComboDupRecords.Base(),
                                  duplicates_size, file) != duplicates_size) {
        Warning("Shader %s static combo aliases are truncated.\n", file_name);
        return nullptr;
      }
    }
  }

  m_FileCache.emplace_back(std::move(cache));
  return m_FileCache.back().get();
}

bool CShaderManagerDx11::LoadShaders(ShaderLookup_t &lookup,
                                     const char *debug_label) {
  const ShaderFileCache_t *file_cache{
      LoadFileCache(lookup.m_Name, lookup.m_bVertexShader)};
  if (!file_cache) return false;

  const ShaderHeader_t &header{file_cache->m_Header};
  const char *file_name{file_cache->m_FileName.Get()};

  const uint32 static_combo{
      static_cast<uint32>(lookup.m_nStaticIndex / header.m_nDynamicCombos)};
  const intp record{file_cache->FindCombo(static_combo)};
  // Last record is a sentinel, so the combo needs record + 1 too.
  if (record < 0 || record + 1 >= file_cache->m_StaticComboRecords.Count()) {
    Warning("Shader %s - Couldn't load combo %d of shader (dyn=%d).\n",
            file_name, lookup.m_nStaticIndex, header.m_nDynamicCombos);
    return false;
  }

  const uint32 start{file_cache->m_StaticComboRecords[record].m_nFileOffset};
  const uint32 end{file_cache->m_StaticComboRecords[record + 1].m_nFileOffset};
  if (end <= start) {
    Warning("Shader %s - Static combo %u has invalid data range [%u, %u).\n",
            file_name, static_combo, start, end);
    return false;
  }

  FileHandle_t file{g_pFullFileSystem->Open(file_name, "rb", "GAME")};
  if (file == FILESYSTEM_INVALID_HANDLE) {
    AssertMsg(false, "Couldn't reopen shader '%s'.\n", file_name);
    return false;
  }
  RunCodeAtScopeExit(g_pFullFileSystem->Close(file));

  std::vector<uint8> data(end - start);
  g_pFullFileSystem->Seek(file, static_cast<int>(start), FILESYSTEM_SEEK_HEAD);
  if (g_pFullFileSystem->Read(data.data(), static_cast<int>(data.size()),
                              file) != static_cast<int>(data.size())) {
    Warning("Shader %s - Static combo %u data is truncated.\n", file_name,
            static_combo);
    return false;
  }

  lookup.m_Combos.clear();
  lookup.m_Combos.resize(header.m_nDynamicCombos);

  return CreateCombos(lookup, *file_cache, data.data(), data.size(),
                      debug_label);
}

bool CShaderManagerDx11::CreateCombos(ShaderLookup_t &lookup,
                                      const ShaderFileCache_t &file,
                                      const uint8 *data, size_t data_size,
                                      const char *debug_label) {
  const char *file_name{file.m_FileName.Get()};
  const uint8 *compressed{data};
  const uint8 *const compressed_end{data + data_size};

  auto unpacked = std::make_unique<uint8[]>(MAX_SHADER_UNPACKED_BLOCK_SIZE);
  int created_count{0};

  while (compressed + sizeof(uint32) <= compressed_end) {
    uint32 block_size{NextULONG(compressed)};
    // End of blocks marker.
    if (block_size == std::numeric_limits<uint32>::max()) break;

    switch (block_size & 0xC0000000U) {
      case 0: {
        // bzip2
        if (compressed + block_size > compressed_end) {
          Warning("Shader %s - bzip2 block is truncated.\n", file_name);
          return false;
        }

        unsigned out_size{MAX_SHADER_UNPACKED_BLOCK_SIZE};
        const int rc{BZ2_bzBuffToBuffDecompress(
            reinterpret_cast<char *>(unpacked.get()), &out_size,
            const_cast<char *>(reinterpret_cast<const char *>(compressed)),
            block_size, 1, 0)};
        if (rc < 0) {
          Warning("Shader %s - bzip2 error %d decompressing combos.\n",
                  file_name, rc);
          return false;
        }

        compressed += block_size;
        block_size = out_size;
      } break;

      case 0x80000000U: {
        // Uncompressed.
        block_size &= 0x3FFFFFFFU;
        if (block_size > MAX_SHADER_UNPACKED_BLOCK_SIZE ||
            compressed + block_size > compressed_end) {
          Warning("Shader %s - uncompressed block is corrupt.\n", file_name);
          return false;
        }

        memcpy(unpacked.get(), compressed, block_size);
        compressed += block_size;
      } break;

      case 0x40000000U: {
        // LZMA
        block_size &= 0x3FFFFFFFU;
        if (compressed + block_size > compressed_end) {
          Warning("Shader %s - LZMA block is truncated.\n", file_name);
          return false;
        }

        const size_t out_size{CLZMA::Uncompress(
            const_cast<uint8 *>(compressed), unpacked.get(),
            MAX_SHADER_UNPACKED_BLOCK_SIZE)};
        if (!out_size) {
          Warning("Shader %s - LZMA error decompressing combos.\n", file_name);
          return false;
        }

        compressed += block_size;
        block_size = static_cast<uint32>(out_size);
      } break;

      default:
        Warning("Shader %s - Unrecognized compression type %u, corrupt?\n",
                file_name, block_size & 0xC0000000U);
        return false;
    }

    const uint8 *read{unpacked.get()};
    const uint8 *const read_end{unpacked.get() + block_size};
    while (read + 2 * sizeof(uint32) <= read_end) {
      const uint32 combo_id{NextULONG(read)};
      const uint32 shader_size{NextULONG(read)};
      if (read + shader_size > read_end) {
        Warning("Shader %s - Combo %u is truncated.\n", file_name, combo_id);
        return false;
      }

      // v5 stores full combo id, v6 dynamic combo id only.
      int dynamic_index{static_cast<int>(combo_id)};
      if (dynamic_index >= lookup.m_nStaticIndex)
        dynamic_index -= lookup.m_nStaticIndex;

      if (dynamic_index < 0 ||
          dynamic_index >= static_cast<int>(lookup.m_Combos.size())) {
        Warning("Shader %s - Combo %u is out of range [0, %zu).\n", file_name,
                combo_id, lookup.m_Combos.size());
        return false;
      }

      if (!CreateCombo(lookup, dynamic_index, read, shader_size, debug_label))
        return false;

      ++created_count;
      read += shader_size;
    }
  }

  if (!created_count) {
    Warning("Shader %s - All dynamic combos of static combo %d skipped.\n",
            file_name, lookup.m_nStaticIndex);
    return false;
  }

  return true;
}

bool CShaderManagerDx11::CreateCombo(ShaderLookup_t &lookup, int dynamic_index,
                                     const uint8 *byte_code,
                                     size_t byte_code_size,
                                     const char *debug_label) {
  const char *name{m_SymbolTable.String(lookup.m_Name)};

  if (!IsDxbc(byte_code, byte_code_size)) {
    Warning(
        "Shader %s combo %d/%d is not Shader Model 4+ bytecode.  Rebuild it "
        "with stdshader_dx11.txt (-ver 50).\n",
        name, lookup.m_nStaticIndex, dynamic_index);
    return false;
  }

  ShaderCombo_t &combo{lookup.m_Combos[dynamic_index]};

  // FXC /Gec keeps D3D9 POSITION / COLOR outputs as user semantics.
  std::vector<uint8_t> fixed;
  {
    std::string error;
    const dxbc::LinkResult result{dxbc::FixLegacySystemValues(
        byte_code, byte_code_size, lookup.m_bVertexShader, fixed, error)};
    if (result == dxbc::LinkResult::kRewritten) {
      byte_code = fixed.data();
      byte_code_size = fixed.size();
    } else if (result == dxbc::LinkResult::kFailed) {
      Warning("Shader %s combo %d/%d: can't fix D3D9 output semantics: %s\n",
              name, lookup.m_nStaticIndex, dynamic_index, error.c_str());
    }
  }

  HRESULT hr;
  if (lookup.m_bVertexShader) {
    win::com::com_ptr<ID3D11VertexShader> shader;
    hr = m_device->CreateVertexShader(byte_code, byte_code_size, nullptr,
                                      &shader);
    if (SUCCEEDED(hr)) {
      combo.m_Signature = FindOrAddInputSignature(byte_code, byte_code_size);
      if (combo.m_Signature == kInvalidInputSignature) return false;

      combo.m_OutputSignature = FindOrAddOutputSignature(byte_code, byte_code_size);
      combo.m_VertexShader = std::move(shader);
    }
  } else {
    win::com::com_ptr<ID3D11PixelShader> shader;
    hr = m_device->CreatePixelShader(byte_code, byte_code_size, nullptr,
                                     &shader);
    if (SUCCEEDED(hr)) {
      combo.m_PixelShader = std::move(shader);
      // Kept to link to vertex shaders with other output registers.
      combo.m_ByteCode.assign(byte_code, byte_code + byte_code_size);
    }
  }

  if (SUCCEEDED(hr) &&
      !dxbc::ReadShaderBindings(byte_code, byte_code_size, combo.m_Bindings)) {
    // Treated as binding everything: full constant uploads, no texture type
    // checks, comparison samplers for depth textures.
    Warning("Shader %s combo %d/%d: can't read resource declarations.\n",
            name, lookup.m_nStaticIndex, dynamic_index);
    combo.m_bBindingsKnown = false;
  }

  if (FAILED(hr)) {
    Warning("Shader %s combo %d/%d creation failed w/e %s.\n", name,
            lookup.m_nStaticIndex, dynamic_index,
            win::com::com_error_category().message(hr).c_str());
    return false;
  }

#ifndef NDEBUG
  char debug_name[256];
  V_sprintf_safe(debug_name, "%s [%d:%d]%s%s", name, lookup.m_nStaticIndex,
                 dynamic_index, debug_label ? " " : "",
                 debug_label ? debug_label : "");
  ID3D11DeviceChild *child{lookup.m_bVertexShader
                                ? static_cast<ID3D11DeviceChild *>(
                                      combo.m_VertexShader.GetInterfacePtr())
                                : combo.m_PixelShader.GetInterfacePtr()};
  SetDebugName(child, std::string_view{debug_name});
#else
  (void)debug_label;
#endif

  return true;
}

InputSignatureIndex_t CShaderManagerDx11::FindOrAddInputSignature(
    const void *byte_code, size_t byte_code_size) {
  win::com::com_ptr<ID3DBlob> signature;
  HRESULT hr{D3DGetBlobPart(byte_code, byte_code_size,
                            D3D_BLOB_INPUT_SIGNATURE_BLOB, 0, &signature)};
  if (FAILED(hr)) {
    Warning("Unable to get vertex shader input signature w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return kInvalidInputSignature;
  }

  const CRC32_t crc{CRC32_ProcessSingleBuffer(signature->GetBufferPointer(),
                                              signature->GetBufferSize())};

  for (size_t i{0}; i < m_InputSignatures.size(); ++i) {
    const InputSignature_t &existing{m_InputSignatures[i]};
    if (existing.m_Crc == crc &&
        existing.m_Blob->GetBufferSize() == signature->GetBufferSize() &&
        !memcmp(existing.m_Blob->GetBufferPointer(),
                signature->GetBufferPointer(), signature->GetBufferSize())) {
      return static_cast<InputSignatureIndex_t>(i);
    }
  }

  InputSignature_t entry;
  entry.m_Crc = crc;
  entry.m_Blob = signature;

  hr = D3DReflect(byte_code, byte_code_size, IID_PPV_ARGS(&entry.m_Reflection));
  if (FAILED(hr)) {
    Warning("Unable to reflect vertex shader w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return kInvalidInputSignature;
  }

  m_InputSignatures.emplace_back(std::move(entry));
  return static_cast<InputSignatureIndex_t>(m_InputSignatures.size() - 1);
}

OutputSignatureIndex_t CShaderManagerDx11::FindOrAddOutputSignature(
    const void *byte_code, size_t byte_code_size) {
  dxbc::Signature signature;
  if (!dxbc::ReadSignature(byte_code, byte_code_size, true, signature)) {
    Warning("Unable to read vertex shader output signature.\n");
    return kInvalidOutputSignature;
  }

  for (size_t i{0}; i < m_OutputSignatures.size(); ++i) {
    if (m_OutputSignatures[i].m_Elements == signature.m_Elements)
      return static_cast<OutputSignatureIndex_t>(i);
  }

  m_OutputSignatures.emplace_back(std::move(signature));
  return static_cast<OutputSignatureIndex_t>(m_OutputSignatures.size() - 1);
}

ID3D11PixelShader *CShaderManagerDx11::LinkPixelShader(
    const ShaderLookup_t &lookup, int dynamic_index, ShaderCombo_t &combo,
    OutputSignatureIndex_t vs_outputs) {
  for (const LinkedPixelShader_t &linked : combo.m_Linked) {
    if (linked.m_VertexOutputs == vs_outputs)
      return linked.m_Shader.GetInterfacePtr();
  }

  LinkedPixelShader_t entry;
  entry.m_VertexOutputs = vs_outputs;
  entry.m_Shader = combo.m_PixelShader;

  const char *name{m_SymbolTable.String(lookup.m_Name)};

  std::vector<uint8_t> linked;
  std::string error;
  const dxbc::LinkResult result{dxbc::LinkPixelShader(
      combo.m_ByteCode.data(), combo.m_ByteCode.size(),
      m_OutputSignatures[vs_outputs], linked, error)};

  if (result == dxbc::LinkResult::kRewritten) {
    win::com::com_ptr<ID3D11PixelShader> shader;
    const HRESULT hr{
        m_device->CreatePixelShader(linked.data(), linked.size(), nullptr, &shader)};
    if (SUCCEEDED(hr)) {
      entry.m_Shader = std::move(shader);

      if (mat_dx11_ps_link_spew.GetBool()) {
        Msg("Pixel shader %s [%d:%d] relinked to vertex shader outputs #%d.\n",
            name, lookup.m_nStaticIndex, dynamic_index, vs_outputs);
      }

#ifndef NDEBUG
      char debug_name[256];
      V_sprintf_safe(debug_name, "%s [%d:%d] linked #%d", name,
                     lookup.m_nStaticIndex, dynamic_index, vs_outputs);
      SetDebugName(entry.m_Shader.GetInterfacePtr(), std::string_view{debug_name});
#endif
    } else {
      Warning("Pixel shader %s [%d:%d] relinked to vertex shader outputs #%d "
              "creation failed w/e %s.\n",
              name, lookup.m_nStaticIndex, dynamic_index, vs_outputs,
              win::com::com_error_category().message(hr).c_str());
    }
  } else if (result == dxbc::LinkResult::kFailed) {
    dxbc::Signature ps_inputs;
    if (!dxbc::ReadSignature(combo.m_ByteCode.data(), combo.m_ByteCode.size(),
                             false, ps_inputs))
      ps_inputs.m_Elements.clear();

    Warning("Pixel shader %s [%d:%d] can't be relinked to vertex shader "
            "outputs #%d: %s\n  VS outputs: %s\n  PS inputs: %s\n",
            name, lookup.m_nStaticIndex, dynamic_index, vs_outputs,
            error.c_str(),
            DescribeSignature(m_OutputSignatures[vs_outputs], 'o').c_str(),
            DescribeSignature(ps_inputs, 'v').c_str());
  }

  combo.m_Linked.emplace_back(std::move(entry));
  return combo.m_Linked.back().m_Shader.GetInterfacePtr();
}

ID3D11VertexShader *CShaderManagerDx11::GetVertexShader(
    VertexShader_t shader, int dynamic_index,
    InputSignatureIndex_t *signature,
    OutputSignatureIndex_t *output_signature) const {
  if (signature) *signature = kInvalidInputSignature;
  if (output_signature) *output_signature = kInvalidOutputSignature;
  if (shader == INVALID_SHADER) return nullptr;

  // dimhotepus: Draws are skipped without a vertex shader, warn in release too.
  static ShaderComboWarned s_warned{};

  const ShaderLookup_t &lookup{m_VertexShaders[static_cast<LookupIndex_t>(shader)]};
  if (dynamic_index < 0 ||
      dynamic_index >= static_cast<int>(lookup.m_Combos.size())) {
    ReportShaderComboProblem(
        s_warned,
        lookup.m_bFailed ? ShaderComboProblem::kFailedLoad
                         : ShaderComboProblem::kIndexOutOfRange,
        "Vertex", "draw skipped", m_SymbolTable.String(lookup.m_Name),
        lookup.m_nStaticIndex, dynamic_index, lookup.m_Combos.size());
    return nullptr;
  }

  const ShaderCombo_t &combo{lookup.m_Combos[dynamic_index]};
  if (!combo.m_VertexShader) {
    ReportShaderComboProblem(s_warned, ShaderComboProblem::kMissing, "Vertex",
                             "draw skipped", m_SymbolTable.String(lookup.m_Name),
                             lookup.m_nStaticIndex, dynamic_index,
                             lookup.m_Combos.size());
  }

  if (signature) *signature = combo.m_Signature;
  if (output_signature) *output_signature = combo.m_OutputSignature;
  return combo.m_VertexShader.GetInterfacePtr();
}

ID3D11PixelShader *CShaderManagerDx11::GetPixelShader(
    PixelShader_t shader, int dynamic_index, OutputSignatureIndex_t vs_outputs) {
  if (shader == INVALID_SHADER) return nullptr;

  // dimhotepus: Drawn without a pixel shader then, warn in release too.
  static ShaderComboWarned s_warned{};

  ShaderLookup_t &lookup{m_PixelShaders[static_cast<LookupIndex_t>(shader)]};
  if (dynamic_index < 0 ||
      dynamic_index >= static_cast<int>(lookup.m_Combos.size())) {
    ReportShaderComboProblem(
        s_warned,
        lookup.m_bFailed ? ShaderComboProblem::kFailedLoad
                         : ShaderComboProblem::kIndexOutOfRange,
        "Pixel", "drawing with no pixel shader",
        m_SymbolTable.String(lookup.m_Name), lookup.m_nStaticIndex,
        dynamic_index, lookup.m_Combos.size());
    return nullptr;
  }

  ShaderCombo_t &combo{lookup.m_Combos[dynamic_index]};
  if (!combo.m_PixelShader) {
    ReportShaderComboProblem(s_warned, ShaderComboProblem::kMissing, "Pixel",
                             "drawing with no pixel shader",
                             m_SymbolTable.String(lookup.m_Name),
                             lookup.m_nStaticIndex, dynamic_index,
                             lookup.m_Combos.size());
  }

  if (!combo.m_PixelShader || vs_outputs < 0 ||
      vs_outputs >= static_cast<OutputSignatureIndex_t>(m_OutputSignatures.size()))
    return combo.m_PixelShader.GetInterfacePtr();

  return LinkPixelShader(lookup, dynamic_index, combo, vs_outputs);
}

const dxbc::ShaderBindings *CShaderManagerDx11::GetVertexShaderBindings(
    VertexShader_t shader, int dynamic_index) const {
  if (shader == INVALID_SHADER) return nullptr;

  const ShaderLookup_t &lookup{m_VertexShaders[static_cast<LookupIndex_t>(shader)]};
  if (dynamic_index < 0 ||
      dynamic_index >= static_cast<int>(lookup.m_Combos.size()))
    return nullptr;

  const ShaderCombo_t &combo{lookup.m_Combos[dynamic_index]};
  return combo.m_VertexShader && combo.m_bBindingsKnown ? &combo.m_Bindings
                                                        : nullptr;
}

const dxbc::ShaderBindings *CShaderManagerDx11::GetPixelShaderBindings(
    PixelShader_t shader, int dynamic_index) const {
  if (shader == INVALID_SHADER) return nullptr;

  const ShaderLookup_t &lookup{m_PixelShaders[static_cast<LookupIndex_t>(shader)]};
  if (dynamic_index < 0 ||
      dynamic_index >= static_cast<int>(lookup.m_Combos.size()))
    return nullptr;

  const ShaderCombo_t &combo{lookup.m_Combos[dynamic_index]};
  return combo.m_PixelShader && combo.m_bBindingsKnown ? &combo.m_Bindings
                                                       : nullptr;
}

ID3D11InputLayout *CShaderManagerDx11::GetInputLayout(
    InputSignatureIndex_t signature, VertexFormat_t format, unsigned flags) {
  if (signature < 0 ||
      signature >= static_cast<InputSignatureIndex_t>(m_InputSignatures.size()))
    return nullptr;

  const auto key = std::make_tuple(signature, format, flags);
  if (auto it = m_InputLayouts.find(key); it != m_InputLayouts.end())
    return it->second;

  InputSignature_t &entry{m_InputSignatures[signature]};

  win::com::com_ptr<ID3D11InputLayout> layout{CreateInputLayout(
      format, flags, m_device, entry.m_Reflection, entry.m_Blob->GetBufferPointer(),
      entry.m_Blob->GetBufferSize())};

  // Cache failures too, to not spam CreateInputLayout every draw.
  return m_InputLayouts.emplace(key, std::move(layout)).first->second;
}

void CShaderManagerDx11::ClearVertexAndPixelShaderRefCounts() {
  for (auto i = m_VertexShaders.Head(); i != m_VertexShaders.InvalidIndex();
       i = m_VertexShaders.Next(i)) {
    m_VertexShaders[i].m_nRefCount = 0;
  }

  for (auto i = m_PixelShaders.Head(); i != m_PixelShaders.InvalidIndex();
       i = m_PixelShaders.Next(i)) {
    m_PixelShaders[i].m_nRefCount = 0;
  }
}

void CShaderManagerDx11::PurgeUnusedVertexAndPixelShaders() {
  for (auto i = m_VertexShaders.Head(); i != m_VertexShaders.InvalidIndex();) {
    const auto next = m_VertexShaders.Next(i);
    if (m_VertexShaders[i].m_nRefCount <= 0) m_VertexShaders.Remove(i);
    i = next;
  }

  for (auto i = m_PixelShaders.Head(); i != m_PixelShaders.InvalidIndex();) {
    const auto next = m_PixelShaders.Next(i);
    if (m_PixelShaders[i].m_nRefCount <= 0) m_PixelShaders.Remove(i);
    i = next;
  }
}

void CShaderManagerDx11::DestroyAllShaders() {
  m_VertexShaders.Purge();
  m_PixelShaders.Purge();
  m_InputLayouts.clear();
  m_InputSignatures.clear();
  m_OutputSignatures.clear();
  m_FileCache.clear();
}

void CShaderManagerDx11::ReleaseDeviceObjects() {
  const auto release = [](CUtlFixedLinkedList<ShaderLookup_t> &dict) {
    for (auto i = dict.Head(); i != dict.InvalidIndex(); i = dict.Next(i)) {
      for (auto &combo : dict[i].m_Combos) {
        SafeRelease(combo.m_VertexShader);
        SafeRelease(combo.m_PixelShader);
        combo.m_Linked.clear();
      }
    }
  };

  release(m_VertexShaders);
  release(m_PixelShaders);
  // Input signatures (reflection) don't depend on the device, layouts do.
  m_InputLayouts.clear();
  SafeRelease(m_device);
}

int CShaderManagerDx11::RestoreDeviceObjects(int &restored) {
  restored = 0;
  Assert(m_device);
  if (!m_device) return 0;

  int failed{0};
  const auto restore = [&](CUtlFixedLinkedList<ShaderLookup_t> &dict) {
    for (auto i = dict.Head(); i != dict.InvalidIndex(); i = dict.Next(i)) {
      ShaderLookup_t &lookup{dict[i]};
      // Failed lookups stay failed, like on first load.
      if (lookup.m_bFailed) continue;

      if (LoadShaders(lookup, nullptr)) {
        ++restored;
      } else {
        lookup.m_bFailed = true;
        lookup.m_Combos.clear();
        ++failed;
      }
    }
  };

  restore(m_VertexShaders);
  restore(m_PixelShaders);
  return failed;
}

void CShaderManagerDx11::SpewVertexAndPixelShaders() const {
  const auto spew = [this](const char *kind,
                           const CUtlFixedLinkedList<ShaderLookup_t> &dict) {
    int total_combos{0};
    for (auto i = dict.Head(); i != dict.InvalidIndex(); i = dict.Next(i)) {
      const ShaderLookup_t &lookup{dict[i]};

      int combos{0}, linked{0};
      for (const auto &combo : lookup.m_Combos) {
        combos += combo.IsValid();
        for (const auto &l : combo.m_Linked)
          linked += l.m_Shader.GetInterfacePtr() != combo.m_PixelShader.GetInterfacePtr();
      }
      total_combos += combos;

      Msg("  %s %s static %d: %d combos, %d relinked, refcount %d%s\n", kind,
          m_SymbolTable.String(lookup.m_Name), lookup.m_nStaticIndex, combos,
          linked, lookup.m_nRefCount, lookup.m_bFailed ? " (FAILED)" : "");
    }
    Msg("%s shaders: %d static combos, %d dynamic combos.\n", kind,
        dict.Count(), total_combos);
  };

  spew("Vertex", m_VertexShaders);
  spew("Pixel", m_PixelShaders);
  Msg("Input signatures: %zu, input layouts: %zu, vertex output signatures: "
      "%zu.\n",
      m_InputSignatures.size(), m_InputLayouts.size(), m_OutputSignatures.size());
}

}  // namespace s1::shaderapidx11

CON_COMMAND(mat_dx11_spewshaders, "Spew DirectX 11 vertex and pixel shaders.") {
  s1::shaderapidx11::g_pShaderManagerDx11->SpewVertexAndPixelShaders();
}
