// Copyright Valve Corporation, All rights reserved.

#include "input_layout_dx11.h"

#include "shader_device_dx11.h"

#include "winlite.h"
#include <d3d11.h>
#include <d3d11shader.h>
#include <dxgiformat.h>

#include <iterator>

#include "tier0/dbg.h"
#include "tier1/strtools.h"
#include "materialsystem/imaterial.h"
#include "materialsystem/imesh.h"
#include "materialsystem/imaterialsystemhardwareconfig.h"
#include "windows/com_error_category.h"

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

namespace {

// D3DDECLTYPE of VertexElementToDeclType in shaderapidx9/vertexdecl.cpp.
DXGI_FORMAT VertexElementToDxgiFormat(
    VertexElement_t element, VertexCompressionType_t compression_type) {
  Detect_VertexElement_t_Changes(element);

  if (compression_type == VERTEX_COMPRESSION_ON) {
    // Compressed-vertex element sizes.  D3D11 has no format which reads
    // UBYTE4 / SHORT2 as unnormalized floats, values reach the shader as
    // integer bits.  Vertex compression is disabled in the caps, this only
    // keeps the element offsets right.
    switch (element) {
#if (COMPRESSED_NORMALS_TYPE == COMPRESSED_NORMALS_SEPARATETANGENTS_SHORT2)
      case VERTEX_ELEMENT_NORMAL:
        return DXGI_FORMAT_R16G16_SINT;
      case VERTEX_ELEMENT_USERDATA4:
        return DXGI_FORMAT_R16G16_SINT;
#else
      case VERTEX_ELEMENT_NORMAL:
        return DXGI_FORMAT_R8G8B8A8_UINT;
      case VERTEX_ELEMENT_USERDATA4:
        return DXGI_FORMAT_R8G8B8A8_UINT;
#endif
      case VERTEX_ELEMENT_BONEWEIGHTS1:
      case VERTEX_ELEMENT_BONEWEIGHTS2:
        return DXGI_FORMAT_R16G16_SINT;
      default:
        break;
    }
  }

  switch (element) {
    case VERTEX_ELEMENT_POSITION:
    case VERTEX_ELEMENT_NORMAL:
    case VERTEX_ELEMENT_TANGENT_S:
    case VERTEX_ELEMENT_TANGENT_T:
      return DXGI_FORMAT_R32G32B32_FLOAT;

    // D3DCOLOR: BGRA in memory, .x is red in the shader.
    case VERTEX_ELEMENT_COLOR:
    case VERTEX_ELEMENT_SPECULAR:
    case VERTEX_ELEMENT_BONEINDEX:
      return DXGI_FORMAT_B8G8R8A8_UNORM;

    case VERTEX_ELEMENT_BONEWEIGHTS1:
    case VERTEX_ELEMENT_USERDATA1:
    case VERTEX_ELEMENT_TEXCOORD1D_0:
    case VERTEX_ELEMENT_TEXCOORD1D_1:
    case VERTEX_ELEMENT_TEXCOORD1D_2:
    case VERTEX_ELEMENT_TEXCOORD1D_3:
    case VERTEX_ELEMENT_TEXCOORD1D_4:
    case VERTEX_ELEMENT_TEXCOORD1D_5:
    case VERTEX_ELEMENT_TEXCOORD1D_6:
    case VERTEX_ELEMENT_TEXCOORD1D_7:
      return DXGI_FORMAT_R32_FLOAT;

    case VERTEX_ELEMENT_BONEWEIGHTS2:
    case VERTEX_ELEMENT_USERDATA2:
    case VERTEX_ELEMENT_TEXCOORD2D_0:
    case VERTEX_ELEMENT_TEXCOORD2D_1:
    case VERTEX_ELEMENT_TEXCOORD2D_2:
    case VERTEX_ELEMENT_TEXCOORD2D_3:
    case VERTEX_ELEMENT_TEXCOORD2D_4:
    case VERTEX_ELEMENT_TEXCOORD2D_5:
    case VERTEX_ELEMENT_TEXCOORD2D_6:
    case VERTEX_ELEMENT_TEXCOORD2D_7:
      return DXGI_FORMAT_R32G32_FLOAT;

    case VERTEX_ELEMENT_BONEWEIGHTS3:
    case VERTEX_ELEMENT_USERDATA3:
    case VERTEX_ELEMENT_TEXCOORD3D_0:
    case VERTEX_ELEMENT_TEXCOORD3D_1:
    case VERTEX_ELEMENT_TEXCOORD3D_2:
    case VERTEX_ELEMENT_TEXCOORD3D_3:
    case VERTEX_ELEMENT_TEXCOORD3D_4:
    case VERTEX_ELEMENT_TEXCOORD3D_5:
    case VERTEX_ELEMENT_TEXCOORD3D_6:
    case VERTEX_ELEMENT_TEXCOORD3D_7:
      return DXGI_FORMAT_R32G32B32_FLOAT;

    case VERTEX_ELEMENT_BONEWEIGHTS4:
    case VERTEX_ELEMENT_USERDATA4:
    case VERTEX_ELEMENT_TEXCOORD4D_0:
    case VERTEX_ELEMENT_TEXCOORD4D_1:
    case VERTEX_ELEMENT_TEXCOORD4D_2:
    case VERTEX_ELEMENT_TEXCOORD4D_3:
    case VERTEX_ELEMENT_TEXCOORD4D_4:
    case VERTEX_ELEMENT_TEXCOORD4D_5:
    case VERTEX_ELEMENT_TEXCOORD4D_6:
    case VERTEX_ELEMENT_TEXCOORD4D_7:
      return DXGI_FORMAT_R32G32B32A32_FLOAT;

    default:
      // Wrinkle is packed into Position.W.
      Assert(0);
      return DXGI_FORMAT_UNKNOWN;
  }
}

class CInputDesc {
 public:
  bool Has(const char *semantic, unsigned index) const {
    for (unsigned i = 0; i < m_count; ++i) {
      if (m_descs[i].SemanticIndex == index &&
          V_strieq(m_descs[i].SemanticName, semantic))
        return true;
    }
    return false;
  }

  void Add(const char *semantic, unsigned index, DXGI_FORMAT format,
           unsigned slot, unsigned offset) {
    // D3D11 doesn't allow the same semantic twice.
    if (Has(semantic, index)) return;
    if (m_count >= std::size(m_descs)) {
      AssertMsg(false, "Too many input elements.");
      return;
    }

    D3D11_INPUT_ELEMENT_DESC &desc = m_descs[m_count++];
    desc.SemanticName = semantic;
    desc.SemanticIndex = index;
    desc.Format = format;
    desc.InputSlot = slot;
    desc.AlignedByteOffset = offset;
    desc.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
    desc.InstanceDataStepRate = 0;
  }

  const D3D11_INPUT_ELEMENT_DESC *Data() const { return m_descs; }
  unsigned Count() const { return m_count; }

 private:
  D3D11_INPUT_ELEMENT_DESC m_descs[D3D11_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT];
  unsigned m_count{0};
};

// ComputeVertexSpec in shaderapidx9/vertexdecl.cpp.
void ComputeVertexSpec(VertexFormat_t fmt, unsigned flags, CInputDesc &desc) {
  using namespace s1::shaderapidx11;

  unsigned offset = 0;
  const VertexCompressionType_t compression = CompressionType(fmt);

  auto add = [&](const char *semantic, unsigned index,
                 VertexElement_t element) {
    desc.Add(semantic, index, VertexElementToDxgiFormat(element, compression),
             kInputSlotVertex, offset);
    offset += GetVertexElementSize(element, compression);
  };

  if (fmt & VERTEX_POSITION) add("POSITION", 0, VERTEX_ELEMENT_POSITION);

  // Always exactly two weights.
  if (NumBoneWeights(fmt) > 0)
    add("BLENDWEIGHT", 0, VERTEX_ELEMENT_BONEWEIGHTS2);

  if (fmt & VERTEX_BONE_INDEX)
    add("BLENDINDICES", 0, VERTEX_ELEMENT_BONEINDEX);

  unsigned normal_offset = UINT_MAX;
  if (fmt & VERTEX_NORMAL) {
    normal_offset = offset;
    add("NORMAL", 0, VERTEX_ELEMENT_NORMAL);
  }

  if (fmt & VERTEX_COLOR) add("COLOR", 0, VERTEX_ELEMENT_COLOR);

  // Specular goes into the second COLOR slot.
  if (fmt & VERTEX_SPECULAR) {
    Assert(!(flags & kInputLayoutStaticLit));
    add("COLOR", 1, VERTEX_ELEMENT_SPECULAR);
  }

  constexpr VertexElement_t tex_coord_dimensions[] = {
      VERTEX_ELEMENT_TEXCOORD1D_0, VERTEX_ELEMENT_TEXCOORD2D_0,
      VERTEX_ELEMENT_TEXCOORD3D_0, VERTEX_ELEMENT_TEXCOORD4D_0};
  constexpr int kMaxTexCoordSize{static_cast<int>(std::size(tex_coord_dimensions))};
  // dimhotepus: The element is the first one of its size plus the coordinate
  // index, so each size has VERTEX_MAX_TEXTURE_COORDINATES consecutive ones.
  static_assert(
      VERTEX_ELEMENT_TEXCOORD2D_0 - VERTEX_ELEMENT_TEXCOORD1D_0 ==
              VERTEX_MAX_TEXTURE_COORDINATES &&
          VERTEX_ELEMENT_TEXCOORD3D_0 - VERTEX_ELEMENT_TEXCOORD2D_0 ==
              VERTEX_MAX_TEXTURE_COORDINATES &&
          VERTEX_ELEMENT_TEXCOORD4D_0 - VERTEX_ELEMENT_TEXCOORD3D_0 ==
              VERTEX_MAX_TEXTURE_COORDINATES &&
          VERTEX_ELEMENT_TEXCOORD4D_7 - VERTEX_ELEMENT_TEXCOORD4D_0 + 1 ==
              VERTEX_MAX_TEXTURE_COORDINATES,
      "Texture coordinate elements are not VERTEX_MAX_TEXTURE_COORDINATES "
      "consecutive ones per size.");
  for (unsigned j = 0; j < VERTEX_MAX_TEXTURE_COORDINATES; ++j) {
    const int coord_size = TexCoordSize(j, fmt);
    if (coord_size <= 0) continue;

    // dimhotepus: Sizes 1-4 have an element; the format has 3 bits (up to 7)
    // and a larger size read past tex_coord_dimensions.  Skipped, as
    // ComputeVertexDesc skips it, so the offsets after it match; the shader
    // gets zeros (AddMissingShaderInputs).
    if (coord_size <= kMaxTexCoordSize) {
      const auto element = static_cast<VertexElement_t>(
          tex_coord_dimensions[coord_size - 1] + j);
      add("TEXCOORD", j, element);
    } else {
      AssertMsg(false, "Texture coordinate %u size %d is over %d, skipped.", j,
                coord_size, kMaxTexCoordSize);
    }
  }

  if (fmt & VERTEX_TANGENT_S) add("TANGENT", 0, VERTEX_ELEMENT_TANGENT_S);
  if (fmt & VERTEX_TANGENT_T) add("BINORMAL", 0, VERTEX_ELEMENT_TANGENT_T);

  constexpr int kMaxUserDataSize{VERTEX_ELEMENT_USERDATA4 -
                                 VERTEX_ELEMENT_USERDATA1 + 1};
  static_assert(kMaxUserDataSize == 4,
                "User data elements 1-4 are not consecutive.");
  const int user_data_size = UserDataSize(fmt);
  // dimhotepus: Sizes 1-4 have an element; the format has 3 bits (up to 7) and
  // a larger size became a texture coordinate element.  Skipped, as
  // ComputeVertexDesc skips it.
  AssertMsg(user_data_size <= kMaxUserDataSize,
            "User data size %d is over %d, skipped.", user_data_size,
            kMaxUserDataSize);
  if (user_data_size > 0 && user_data_size <= kMaxUserDataSize) {
    // This is actually only ever used for tangents.
    Assert(user_data_size == 4);
    const auto element = static_cast<VertexElement_t>(
        VERTEX_ELEMENT_USERDATA1 + (user_data_size - 1));
    if (compression == VERTEX_COMPRESSION_ON &&
        COMPRESSED_NORMALS_TYPE ==
            COMPRESSED_NORMALS_COMBINEDTANGENTS_UBYTE4 &&
        normal_offset != UINT_MAX) {
      // Normals and tangents are packed together into a single UBYTE4.
      desc.Add("TANGENT", 0, VertexElementToDxgiFormat(element, compression),
               kInputSlotVertex, normal_offset);
    } else {
      add("TANGENT", 0, element);
    }
  }

  // Specular color for baked static lighting.
  if (flags & kInputLayoutStaticLit) {
    desc.Add("COLOR", 1,
             VertexElementToDxgiFormat(VERTEX_ELEMENT_SPECULAR, compression),
             kInputSlotColorMesh, 0);
  }

  // Flex deltas: position + wrinkle, normal.  A zero buffer is bound when
  // there is no flex data.
  desc.Add("POSITION", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, kInputSlotFlex, 0);
  desc.Add("NORMAL", 1, DXGI_FORMAT_R32G32B32_FLOAT, kInputSlotFlex,
           GetVertexElementSize(VERTEX_ELEMENT_POSITION,
                                VERTEX_COMPRESSION_NONE) +
               GetVertexElementSize(VERTEX_ELEMENT_WRINKLE,
                                    VERTEX_COMPRESSION_NONE));

  // Vertex index for vertex texture reads.
  if (flags & kInputLayoutUsingMorph) {
    desc.Add("POSITION", 2, DXGI_FORMAT_R32_FLOAT, kInputSlotVertexId, 0);
  }
}

DXGI_FORMAT ZeroFormatFor(const D3D11_SIGNATURE_PARAMETER_DESC &param) {
  switch (param.ComponentType) {
    case D3D_REGISTER_COMPONENT_UINT32:
      return DXGI_FORMAT_R32G32B32A32_UINT;
    case D3D_REGISTER_COMPONENT_SINT32:
      return DXGI_FORMAT_R32G32B32A32_SINT;
    default:
      return DXGI_FORMAT_R32G32B32A32_FLOAT;
  }
}

// Shader inputs which the vertex format doesn't have read zeros.
void AddMissingShaderInputs(ID3D11ShaderReflection *reflection,
                            CInputDesc &desc) {
  if (!reflection) return;

  D3D11_SHADER_DESC shader_desc;
  if (FAILED(reflection->GetDesc(&shader_desc))) return;

  for (UINT k = 0; k < shader_desc.InputParameters; ++k) {
    D3D11_SIGNATURE_PARAMETER_DESC param;
    if (FAILED(reflection->GetInputParameterDesc(k, &param))) continue;

    // SV_VertexID and friends are generated.
    if (param.SystemValueType != D3D_NAME_UNDEFINED) continue;
    if (desc.Has(param.SemanticName, param.SemanticIndex)) continue;

    desc.Add(param.SemanticName, param.SemanticIndex, ZeroFormatFor(param),
             s1::shaderapidx11::kInputSlotZero, 0);
  }
}

}  // namespace

namespace s1::shaderapidx11 {

win::com::com_ptr<ID3D11InputLayout> CreateInputLayout(
    VertexFormat_t format, unsigned flags, ID3D11Device *device,
    ID3D11ShaderReflection *reflection, const void *byte_code,
    size_t byte_code_size) {
  Assert(device);
  Assert(byte_code);

  CInputDesc desc;
  ComputeVertexSpec(format, flags, desc);
  AddMissingShaderInputs(reflection, desc);

  s1::win::com::com_ptr<ID3D11InputLayout> input_layout;
  const HRESULT hr{device->CreateInputLayout(
      desc.Data(), desc.Count(), byte_code, byte_code_size, &input_layout)};
  if (FAILED(hr)) {
    Warning(
        "CreateInputLayout: Unable to create input layout for format 0x%llx "
        "(flags 0x%x) w/e %s.\n",
        static_cast<unsigned long long>(format), flags,
        s1::win::com::com_error_category().message(hr).c_str());
    return {};
  }

  SetDebugName(input_layout, "Input Layout");
  return input_layout;
}

}  // namespace s1::shaderapidx11
