// Copyright Valve Corporation, All rights reserved.
//
// See dxbc_linker_dx11.h.  Token formats follow d3d10TokenizedProgramFormat.hpp
// and d3d11TokenizedProgramFormat.hpp from the Windows Driver Kit.

#include "dxbc_linker_dx11.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <map>

namespace s1::shaderapidx11::dxbc {

namespace {

constexpr uint32_t FourCC(char a, char b, char c, char d) {
  return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
         (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
         (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) |
         (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
}

constexpr uint32_t kFourCCDxbc{FourCC('D', 'X', 'B', 'C')};
constexpr uint32_t kFourCCIsgn{FourCC('I', 'S', 'G', 'N')};
constexpr uint32_t kFourCCIsg1{FourCC('I', 'S', 'G', '1')};
constexpr uint32_t kFourCCOsgn{FourCC('O', 'S', 'G', 'N')};
constexpr uint32_t kFourCCOsg1{FourCC('O', 'S', 'G', '1')};
constexpr uint32_t kFourCCOsg5{FourCC('O', 'S', 'G', '5')};
constexpr uint32_t kFourCCShdr{FourCC('S', 'H', 'D', 'R')};
constexpr uint32_t kFourCCShex{FourCC('S', 'H', 'E', 'X')};

constexpr size_t kContainerHeaderSize{32};
constexpr size_t kChecksumSkip{20};

// D3D_NAME values.
constexpr uint32_t kNameUndefined{0};
constexpr uint32_t kNamePosition{1};
constexpr uint32_t kNameTarget{64};
constexpr uint32_t kNameDepth{65};
constexpr uint32_t kNamePrimitiveId{7};
constexpr uint32_t kNameIsFrontFace{9};
constexpr uint32_t kNameSampleIndex{10};

// Opcodes.
constexpr uint32_t kOpCustomData{0x35};
constexpr uint32_t kOpSample{0x45};
constexpr uint32_t kOpSampleC{0x46};
constexpr uint32_t kOpSampleCLz{0x47};
constexpr uint32_t kOpSampleL{0x48};
constexpr uint32_t kOpSampleD{0x49};
constexpr uint32_t kOpSampleB{0x4a};
constexpr uint32_t kOpLod{0x6c};
constexpr uint32_t kOpGather4{0x6d};
constexpr uint32_t kOpGather4C{0x7e};
constexpr uint32_t kOpGather4Po{0x7f};
constexpr uint32_t kOpGather4PoC{0x80};
constexpr uint32_t kOpDclResource{0x58};
constexpr uint32_t kOpDclConstantBuffer{0x59};
constexpr uint32_t kOpDclSampler{0x5a};
constexpr uint32_t kOpDclIndexRange{0x5b};
constexpr uint32_t kOpDclInput{0x5f};
constexpr uint32_t kOpDclInputPsSiv{0x64};
constexpr uint32_t kOpDclOutput{0x65};
constexpr uint32_t kOpDclOutputSiv{0x67};
constexpr uint32_t kOpDclTemps{0x68};
constexpr uint32_t kOpDclGlobalFlags{0x6a};
constexpr uint32_t kOpMov{0x36};
constexpr uint32_t kOpHsDecls{0x71};
constexpr uint32_t kOpDclStream{0x8f};
constexpr uint32_t kOpDclResourceStructured{0xa2};
constexpr uint32_t kOpDclGsInstanceCount{0xce};
// eval_snapped, eval_sample_index, eval_centroid: must read a real input.
constexpr uint32_t kOpEvalSnapped{0xcb};
constexpr uint32_t kOpEvalCentroid{0xcd};

// Operand types.
constexpr uint32_t kOperandTemp{0};
constexpr uint32_t kOperandInput{1};
constexpr uint32_t kOperandOutput{2};
constexpr uint32_t kOperandOutputDepth{12};
constexpr uint32_t kOperandImmediate32{4};
constexpr uint32_t kOperandImmediate64{5};

// Operand component counts.
constexpr uint32_t kComponents0{0};
constexpr uint32_t kComponents1{1};
constexpr uint32_t kComponents4{2};

// 4 component selection modes.
constexpr uint32_t kSelectMask{0};
constexpr uint32_t kSelectSwizzle{1};
constexpr uint32_t kSelectOne{2};

// Index representations.
constexpr uint32_t kIndexImm32{0};
constexpr uint32_t kIndexImm64{1};
constexpr uint32_t kIndexRelative{2};
constexpr uint32_t kIndexImm32PlusRelative{3};
constexpr uint32_t kIndexImm64PlusRelative{4};

// Extended operand token types / modifiers.
constexpr uint32_t kExtendedOperandModifier{1};
constexpr uint32_t kModifierNeg{1};
constexpr uint32_t kModifierAbs{2};
constexpr uint32_t kModifierAbsNeg{3};

// Interpolation modes.
constexpr uint32_t kInterpolationLinear{2};
constexpr uint32_t kInterpolationLinearCentroid{3};
constexpr uint32_t kInterpolationLinearNoPerspective{4};
constexpr uint32_t kInterpolationLinearNoPerspectiveCentroid{5};

constexpr uint32_t kMaxInputRegisters{32};

[[nodiscard]] uint32_t ReadU32(const uint8_t *p) {
  uint32_t v;
  std::memcpy(&v, p, sizeof(v));
  return v;
}

void WriteU32(uint8_t *p, uint32_t v) { std::memcpy(p, &v, sizeof(v)); }

void AppendU32(std::vector<uint8_t> &out, uint32_t v) {
  const size_t at{out.size()};
  out.resize(at + sizeof(v));
  WriteU32(out.data() + at, v);
}

struct Chunk {
  uint32_t m_FourCC{0};
  const uint8_t *m_Data{nullptr};
  uint32_t m_Size{0};
};

[[nodiscard]] bool ReadChunks(const void *byte_code, size_t size,
                              std::vector<Chunk> &chunks) {
  const auto *data = static_cast<const uint8_t *>(byte_code);
  if (!data || size < kContainerHeaderSize) return false;
  if (ReadU32(data) != kFourCCDxbc) return false;

  const uint32_t total_size{ReadU32(data + 24)};
  const uint32_t count{ReadU32(data + 28)};
  if (total_size > size || total_size < kContainerHeaderSize) return false;
  if (count > (total_size - kContainerHeaderSize) / 4) return false;

  chunks.clear();
  chunks.reserve(count);

  for (uint32_t i{0}; i < count; ++i) {
    const uint32_t offset{ReadU32(data + kContainerHeaderSize + 4 * i)};
    if (offset > total_size || total_size - offset < 8) return false;

    Chunk chunk;
    chunk.m_FourCC = ReadU32(data + offset);
    chunk.m_Size = ReadU32(data + offset + 4);
    chunk.m_Data = data + offset + 8;
    if (chunk.m_Size > total_size - offset - 8) return false;

    chunks.push_back(chunk);
  }

  return true;
}

[[nodiscard]] const Chunk *FindChunk(const std::vector<Chunk> &chunks,
                                     std::initializer_list<uint32_t> fourccs) {
  for (const Chunk &chunk : chunks) {
    for (uint32_t fourcc : fourccs) {
      if (chunk.m_FourCC == fourcc) return &chunk;
    }
  }
  return nullptr;
}

[[nodiscard]] bool ParseSignature(const Chunk &chunk, Signature &signature) {
  signature.m_Elements.clear();
  if (chunk.m_Size < 8) return false;

  const bool v1{chunk.m_FourCC == kFourCCIsg1 || chunk.m_FourCC == kFourCCOsg1};
  const bool v5{chunk.m_FourCC == kFourCCOsg5};
  const size_t element_size{v1 ? 32u : (v5 ? 28u : 24u)};

  const uint32_t count{ReadU32(chunk.m_Data)};
  const uint32_t first{ReadU32(chunk.m_Data + 4)};
  if (first > chunk.m_Size || count > (chunk.m_Size - first) / element_size)
    return false;

  const auto read_name = [&chunk](uint32_t offset, std::string &name) {
    if (offset >= chunk.m_Size) return false;
    const char *begin{reinterpret_cast<const char *>(chunk.m_Data) + offset};
    const size_t max_size{chunk.m_Size - offset};
    const size_t length{strnlen(begin, max_size)};
    if (length == max_size) return false;
    name.assign(begin, length);
    return true;
  };

  signature.m_Elements.resize(count);
  for (uint32_t i{0}; i < count; ++i) {
    const uint8_t *p{chunk.m_Data + first + i * element_size};
    SignatureElement &e{signature.m_Elements[i]};

    if (v1 || v5) {
      e.m_Stream = ReadU32(p);
      p += 4;
    }

    if (!read_name(ReadU32(p), e.m_SemanticName)) return false;
    e.m_SemanticIndex = ReadU32(p + 4);
    e.m_SystemValue = ReadU32(p + 8);
    e.m_ComponentType = ReadU32(p + 12);
    e.m_Register = ReadU32(p + 16);
    e.m_Mask = p[20];
    e.m_ReadWriteMask = p[21];
    if (v1) e.m_MinPrecision = ReadU32(p + 24);
  }

  return true;
}

// Builds signature chunk data in the format of |fourcc| (ISGN / OSGN or
// ISG1 / OSG1).
[[nodiscard]] std::vector<uint8_t> WriteSignature(uint32_t fourcc,
                                                  const Signature &signature) {
  const bool v1{fourcc == kFourCCIsg1 || fourcc == kFourCCOsg1};
  const size_t element_size{v1 ? 32u : 24u};
  const size_t count{signature.m_Elements.size()};

  // Unique names, in first use order.
  std::vector<std::string> names;
  std::vector<uint32_t> name_index(count);
  for (size_t i{0}; i < count; ++i) {
    const std::string &name{signature.m_Elements[i].m_SemanticName};
    const auto it = std::find(names.begin(), names.end(), name);
    name_index[i] = static_cast<uint32_t>(it - names.begin());
    if (it == names.end()) names.push_back(name);
  }

  std::vector<uint32_t> name_offset(names.size());
  size_t strings_at{8 + count * element_size};
  size_t at{strings_at};
  for (size_t i{0}; i < names.size(); ++i) {
    name_offset[i] = static_cast<uint32_t>(at);
    at += names[i].size() + 1;
  }
  // FXC pads the string table with 0xAB.
  const size_t total{(at + 3) & ~static_cast<size_t>(3)};

  std::vector<uint8_t> out(total, 0xAB);
  WriteU32(out.data(), static_cast<uint32_t>(count));
  WriteU32(out.data() + 4, 8);

  for (size_t i{0}; i < count; ++i) {
    const SignatureElement &e{signature.m_Elements[i]};
    uint8_t *p{out.data() + 8 + i * element_size};

    if (v1) {
      WriteU32(p, e.m_Stream);
      p += 4;
    }

    WriteU32(p, name_offset[name_index[i]]);
    WriteU32(p + 4, e.m_SemanticIndex);
    WriteU32(p + 8, e.m_SystemValue);
    WriteU32(p + 12, e.m_ComponentType);
    WriteU32(p + 16, e.m_Register);
    p[20] = e.m_Mask;
    p[21] = e.m_ReadWriteMask;
    p[22] = 0;
    p[23] = 0;
    if (v1) WriteU32(p + 24, e.m_MinPrecision);
  }

  for (size_t i{0}; i < names.size(); ++i) {
    std::memcpy(out.data() + name_offset[i], names[i].c_str(),
                names[i].size() + 1);
  }

  return out;
}

[[nodiscard]] bool EqualsNoCase(const std::string &a, const char *b) {
  const size_t size{std::strlen(b)};
  if (a.size() != size) return false;
  for (size_t i{0}; i < size; ++i) {
    char x{a[i]}, y{b[i]};
    if (x >= 'a' && x <= 'z') x = static_cast<char>(x - 'a' + 'A');
    if (y >= 'a' && y <= 'z') y = static_cast<char>(y - 'a' + 'A');
    if (x != y) return false;
  }
  return true;
}

[[nodiscard]] int LowestComponent(uint8_t mask) {
  for (int c{0}; c < 4; ++c) {
    if (mask & (1u << c)) return c;
  }
  return -1;
}

[[nodiscard]] bool IsGeneratedSystemValue(uint32_t system_value) {
  return system_value == kNamePrimitiveId || system_value == kNameIsFrontFace ||
         system_value == kNameSampleIndex;
}

[[nodiscard]] bool IsDeclaration(uint32_t opcode) {
  return (opcode >= kOpDclResource && opcode <= kOpDclGlobalFlags) ||
         opcode == kOpHsDecls ||
         (opcode >= kOpDclStream && opcode <= kOpDclResourceStructured) ||
         opcode == kOpDclGsInstanceCount;
}

// Where a pixel shader input component reads from after linking.
struct ComponentTarget {
  enum class Kind : uint8_t { kNone, kMapped, kMissing };

  Kind m_Kind{Kind::kNone};
  // kMapped.
  uint8_t m_Register{0};
  uint8_t m_Component{0};
  // kMissing.
  float m_Value{0.0f};
};

using ComponentMap =
    std::array<std::array<ComponentTarget, 4>, kMaxInputRegisters>;

struct ChunkReplacement {
  const Chunk *m_Chunk;
  const uint8_t *m_Data;
  size_t m_Size;
};

// Rebuilds a container with some chunks replaced, chunk order unchanged,
// and computes its checksum.
void RebuildContainer(const void *original, const std::vector<Chunk> &chunks,
                      std::initializer_list<ChunkReplacement> replacements,
                      std::vector<uint8_t> &out) {
  const size_t chunk_count{chunks.size()};
  out.assign(kContainerHeaderSize + 4 * chunk_count, 0);
  std::memcpy(out.data(), original, kContainerHeaderSize);

  for (size_t i{0}; i < chunk_count; ++i) {
    const Chunk &chunk{chunks[i]};
    WriteU32(out.data() + kContainerHeaderSize + 4 * i,
             static_cast<uint32_t>(out.size()));

    const uint8_t *data{chunk.m_Data};
    size_t size{chunk.m_Size};
    for (const ChunkReplacement &r : replacements) {
      if (r.m_Chunk == &chunk) {
        data = r.m_Data;
        size = r.m_Size;
      }
    }

    AppendU32(out, chunk.m_FourCC);
    AppendU32(out, static_cast<uint32_t>(size));
    out.insert(out.end(), data, data + size);
  }

  WriteU32(out.data() + 24, static_cast<uint32_t>(out.size()));

  uint32_t checksum[4];
  ComputeChecksum(out.data(), out.size(), checksum);
  std::memcpy(out.data() + 4, checksum, sizeof(checksum));
}

// Two ways to make the program read the linked registers:
//   * direct: every v# operand reads the new register / components.  No
//     overhead, but an operand must not read components which now come from
//     different registers (FXC packs two float2 inputs in one register and
//     may read both at once), or mix linked and unwritten inputs.
//   * temps: a prologue copies the linked inputs into new temp registers in
//     the original layout, and v# operands read those.  Handles any operand
//     except pull model evaluation (eval_*), which still reads directly.
class ProgramRewriter {
 public:
  ProgramRewriter(const uint32_t *tokens, size_t count,
                  const ComponentMap &map, bool use_temps)
      : m_In{tokens}, m_Count{count}, m_Map{map}, m_UseTemps{use_temps} {}

  [[nodiscard]] bool Rewrite(std::vector<uint32_t> &out, std::string &error);

 private:
  struct InputDeclaration {
    uint32_t m_Opcode{0};
    uint32_t m_Interpolation{0};
    uint32_t m_Mask{0};
    uint32_t m_Name{0};
    bool m_HasName{false};
    bool m_Used{false};
  };

  [[nodiscard]] bool Fail(std::string message) {
    m_Error = std::move(message);
    return false;
  }

  [[nodiscard]] bool CollectInputDeclaration(size_t at, uint32_t length,
                                             bool &is_input);
  [[nodiscard]] bool CopyOperand(size_t &pos, size_t end,
                                 std::vector<uint32_t> &out, uint32_t opcode);
  [[nodiscard]] bool RewriteInputOperand(uint32_t token,
                                         const std::vector<uint32_t> &extended,
                                         size_t &pos, size_t end,
                                         std::vector<uint32_t> &out,
                                         uint32_t opcode);
  void EmitInputDeclarations(std::vector<uint32_t> &out) const;
  void EmitPrologue(std::vector<uint32_t> &out) const;

  const uint32_t *m_In;
  size_t m_Count;
  const ComponentMap &m_Map;

  // New input declarations by register.
  std::array<InputDeclaration, kMaxInputRegisters> m_Declarations{};
  std::string m_Error;
  // > 0 while copying a relative index operand.
  int m_RelativeDepth{0};

  bool m_UseTemps;
  // Temp mode: original input register p lives in temp m_TempBase + p.
  uint32_t m_TempBase{0};
  // Original input registers the program declares.
  uint32_t m_DeclaredInputs{0};
};

bool ProgramRewriter::CollectInputDeclaration(size_t at, uint32_t length,
                                              bool &is_input) {
  is_input = false;

  const uint32_t opcode_token{m_In[at]};
  const uint32_t opcode{opcode_token & 0x7ff};
  if (opcode < kOpDclInput || opcode > kOpDclInputPsSiv) return true;
  if (length < 3) return Fail("Truncated input declaration.");

  const uint32_t operand{m_In[at + 1]};
  if (((operand >> 12) & 0xff) != kOperandInput) return true;

  is_input = true;

  if ((operand >> 31) || ((operand >> 20) & 3) != 1 ||
      ((operand >> 22) & 7) != kIndexImm32 || (operand & 3) != kComponents4 ||
      ((operand >> 2) & 3) != kSelectMask)
    return Fail("Unsupported input declaration operand.");

  const uint32_t reg{m_In[at + 2]};
  if (reg >= kMaxInputRegisters) return Fail("Input register out of range.");

  const bool has_name{opcode == 0x60 || opcode == 0x61 || opcode == 0x63 ||
                      opcode == kOpDclInputPsSiv};
  if (has_name && length < 4) return Fail("Truncated input declaration.");

  m_DeclaredInputs |= 1u << reg;

  const uint32_t mask{(operand >> 4) & 0xf};
  const uint32_t interpolation{(opcode_token >> 11) & 0xf};
  const uint32_t name{has_name ? m_In[at + 3] : 0};

  for (uint32_t c{0}; c < 4; ++c) {
    if (!(mask & (1u << c))) continue;

    const ComponentTarget &target{m_Map[reg][c]};
    if (target.m_Kind != ComponentTarget::Kind::kMapped) continue;

    InputDeclaration &decl{m_Declarations[target.m_Register]};
    if (!decl.m_Used) {
      decl.m_Used = true;
      decl.m_Opcode = opcode;
      decl.m_Interpolation = interpolation;
      decl.m_HasName = has_name;
      decl.m_Name = name;
    } else {
      if (decl.m_Opcode != opcode || decl.m_HasName != has_name ||
          decl.m_Name != name)
        return Fail("Inputs with different system values share register v" +
                    std::to_string(target.m_Register) + ".");

      if (decl.m_Interpolation != interpolation) {
        // Centroid differs per input (CENTROIDMASK), a register has one
        // interpolation mode: keep centroid.
        const auto merge = [](uint32_t a, uint32_t b, uint32_t plain,
                              uint32_t centroid, uint32_t &merged) {
          if ((a == plain || a == centroid) && (b == plain || b == centroid)) {
            merged = centroid;
            return true;
          }
          return false;
        };

        uint32_t merged;
        if (!merge(decl.m_Interpolation, interpolation, kInterpolationLinear,
                   kInterpolationLinearCentroid, merged) &&
            !merge(decl.m_Interpolation, interpolation,
                   kInterpolationLinearNoPerspective,
                   kInterpolationLinearNoPerspectiveCentroid, merged))
          return Fail("Inputs with different interpolation modes share register v" +
                      std::to_string(target.m_Register) + ".");

        decl.m_Interpolation = merged;
      }
    }

    decl.m_Mask |= 1u << target.m_Component;
  }

  return true;
}

void ProgramRewriter::EmitInputDeclarations(std::vector<uint32_t> &out) const {
  for (uint32_t reg{0}; reg < kMaxInputRegisters; ++reg) {
    const InputDeclaration &decl{m_Declarations[reg]};
    if (!decl.m_Used) continue;

    const uint32_t length{decl.m_HasName ? 4u : 3u};
    out.push_back(decl.m_Opcode | (decl.m_Interpolation << 11) |
                  (length << 24));
    // 4 components, mask selection, input, 1D immediate index.
    out.push_back(kComponents4 | (kSelectMask << 2) | (decl.m_Mask << 4) |
                  (kOperandInput << 12) | (1u << 20) | (kIndexImm32 << 22));
    out.push_back(reg);
    if (decl.m_HasName) out.push_back(decl.m_Name);
  }
}

void ProgramRewriter::EmitPrologue(std::vector<uint32_t> &out) const {
  const auto temp_operand = [](uint32_t mask) {
    return kComponents4 | (kSelectMask << 2) | (mask << 4) |
           (kOperandTemp << 12) | (1u << 20) | (kIndexImm32 << 22);
  };

  for (uint32_t reg{0}; reg < kMaxInputRegisters; ++reg) {
    if (!(m_DeclaredInputs & (1u << reg))) continue;

    const auto &components = m_Map[reg];
    const uint32_t temp{m_TempBase + reg};

    // Components of no input: defined zeros instead of garbage.
    uint32_t none_mask{0};
    for (uint32_t c{0}; c < 4; ++c) {
      if (components[c].m_Kind == ComponentTarget::Kind::kNone)
        none_mask |= 1u << c;
    }

    // Unwritten inputs and unused components: one immediate move.
    uint32_t constant_mask{none_mask};
    std::array<float, 4> constants{};
    for (uint32_t c{0}; c < 4; ++c) {
      if (components[c].m_Kind == ComponentTarget::Kind::kMissing) {
        constant_mask |= 1u << c;
        constants[c] = components[c].m_Value;
      }
    }

    if (constant_mask) {
      out.push_back(kOpMov | (8u << 24));
      out.push_back(temp_operand(constant_mask));
      out.push_back(temp);
      out.push_back(kComponents4 | (kOperandImmediate32 << 12));
      for (uint32_t c{0}; c < 4; ++c) {
        uint32_t bits;
        std::memcpy(&bits, &constants[c], sizeof(bits));
        out.push_back(bits);
      }
    }

    // Linked inputs: one move per source register.
    uint32_t done{0};
    for (uint32_t c{0}; c < 4; ++c) {
      const ComponentTarget &t{components[c]};
      if (t.m_Kind != ComponentTarget::Kind::kMapped || (done & (1u << c)))
        continue;

      uint32_t mask{0}, swizzle{0};
      for (uint32_t d{c}; d < 4; ++d) {
        const ComponentTarget &u{components[d]};
        if (u.m_Kind == ComponentTarget::Kind::kMapped &&
            u.m_Register == t.m_Register) {
          mask |= 1u << d;
          swizzle |= static_cast<uint32_t>(u.m_Component) << (2 * d);
        }
      }
      // Unselected swizzle slots read the first linked component.
      for (uint32_t d{0}; d < 4; ++d) {
        if (!(mask & (1u << d)))
          swizzle |= static_cast<uint32_t>(t.m_Component) << (2 * d);
      }
      done |= mask;

      out.push_back(kOpMov | (5u << 24));
      out.push_back(temp_operand(mask));
      out.push_back(temp);
      out.push_back(kComponents4 | (kSelectSwizzle << 2) | (swizzle << 4) |
                    (kOperandInput << 12) | (1u << 20) | (kIndexImm32 << 22));
      out.push_back(t.m_Register);
    }
  }
}

bool ProgramRewriter::RewriteInputOperand(uint32_t token,
                                          const std::vector<uint32_t> &extended,
                                          size_t &pos, size_t end,
                                          std::vector<uint32_t> &out,
                                          uint32_t opcode) {
  if (((token >> 20) & 3) != 1 || ((token >> 22) & 7) != kIndexImm32)
    return Fail("Indexed input operand.");
  if (pos >= end) return Fail("Truncated input operand.");

  const uint32_t reg{m_In[pos++]};
  if (reg >= kMaxInputRegisters) return Fail("Input register out of range.");

  const bool pull_model{opcode >= kOpEvalSnapped && opcode <= kOpEvalCentroid};
  if (m_UseTemps && !pull_model) {
    if (!(m_DeclaredInputs & (1u << reg)))
      return Fail("Operand reads undeclared input v" + std::to_string(reg) + ".");

    // Same component selection, the temp holds the original layout.
    out.push_back((token & ~(0xffu << 12)) | (kOperandTemp << 12));
    out.insert(out.end(), extended.begin(), extended.end());
    out.push_back(m_TempBase + reg);
    return true;
  }

  const uint32_t components{token & 3};
  const uint32_t mode{(token >> 2) & 3};

  // Components the operand reads, in selector order.
  std::array<uint32_t, 4> selectors{};
  uint32_t selector_count{0};

  if (components == kComponents1) {
    selectors[selector_count++] = 0;
  } else if (components == kComponents4) {
    if (mode == kSelectMask) {
      const uint32_t mask{(token >> 4) & 0xf};
      for (uint32_t c{0}; c < 4; ++c) {
        if (mask & (1u << c)) selectors[selector_count++] = c;
      }
    } else if (mode == kSelectSwizzle) {
      for (uint32_t i{0}; i < 4; ++i)
        selectors[selector_count++] = (token >> (4 + 2 * i)) & 3;
    } else if (mode == kSelectOne) {
      selectors[selector_count++] = (token >> 4) & 3;
    } else {
      return Fail("Unknown component selection mode.");
    }
  } else {
    return Fail("Unsupported input operand component count.");
  }

  // All read components must come from one register or all be missing.
  int target_register{-1};
  int first_target_component{-1};
  bool any_missing{false};

  for (uint32_t i{0}; i < selector_count; ++i) {
    const ComponentTarget &t{m_Map[reg][selectors[i]]};
    if (t.m_Kind == ComponentTarget::Kind::kMapped) {
      if (target_register < 0) {
        target_register = t.m_Register;
        first_target_component = t.m_Component;
      } else if (target_register != t.m_Register) {
        return Fail("Operand v" + std::to_string(reg) +
                    " reads inputs which link to different registers.");
      }
    } else if (t.m_Kind == ComponentTarget::Kind::kMissing) {
      any_missing = true;
    }
  }

  if (target_register >= 0 && any_missing)
    return Fail("Operand v" + std::to_string(reg) +
                " reads both linked and unwritten inputs.");

  if (target_register >= 0) {
    // Remap the component selection.
    uint32_t new_token{token & ~(0xffu << 4)};
    const auto component_of = [&](uint32_t c) -> uint32_t {
      const ComponentTarget &t{m_Map[reg][c]};
      return t.m_Kind == ComponentTarget::Kind::kMapped
                 ? t.m_Component
                 : static_cast<uint32_t>(first_target_component);
    };

    if (components == kComponents1) {
      if (component_of(0) != 0)
        return Fail("Scalar input operand links to a non x component.");
    } else if (mode == kSelectMask) {
      uint32_t mask{0};
      for (uint32_t i{0}; i < selector_count; ++i)
        mask |= 1u << component_of(selectors[i]);
      new_token |= mask << 4;
    } else if (mode == kSelectSwizzle) {
      for (uint32_t i{0}; i < 4; ++i)
        new_token |= component_of(selectors[i]) << (4 + 2 * i);
    } else {
      new_token |= component_of(selectors[0]) << 4;
    }

    out.push_back(new_token);
    out.insert(out.end(), extended.begin(), extended.end());
    out.push_back(static_cast<uint32_t>(target_register));
    return true;
  }

  if (!any_missing)
    return Fail("Operand v" + std::to_string(reg) +
                " reads no input signature element.");

  if (opcode >= kOpEvalSnapped && opcode <= kOpEvalCentroid)
    return Fail("Pull model evaluation of an unwritten input.");
  if (m_RelativeDepth > 0)
    return Fail("Unwritten input used as relative index.");
  if (components == kComponents4 && mode == kSelectMask)
    return Fail("Masked operand of an unwritten input.");

  // The vertex shader does not write it: read a constant instead.
  uint32_t modifier{0};
  for (uint32_t ext : extended) {
    if ((ext & 0x3f) == kExtendedOperandModifier) modifier = (ext >> 6) & 0xff;
  }

  const auto value_of = [&](uint32_t c) {
    const ComponentTarget &t{m_Map[reg][c]};
    float v{t.m_Kind == ComponentTarget::Kind::kMissing ? t.m_Value : 0.0f};
    if (modifier == kModifierAbs || modifier == kModifierAbsNeg) v = std::abs(v);
    if (modifier == kModifierNeg || modifier == kModifierAbsNeg) v = -v;
    uint32_t bits;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
  };

  if (components == kComponents1 ||
      (components == kComponents4 && mode == kSelectOne)) {
    out.push_back(kComponents1 | (kOperandImmediate32 << 12));
    out.push_back(value_of(selectors[0]));
  } else {
    out.push_back(kComponents4 | (kOperandImmediate32 << 12));
    for (uint32_t i{0}; i < 4; ++i) out.push_back(value_of(selectors[i]));
  }

  return true;
}

bool ProgramRewriter::CopyOperand(size_t &pos, size_t end,
                                  std::vector<uint32_t> &out, uint32_t opcode) {
  if (pos >= end) return Fail("Truncated operand.");

  const uint32_t token{m_In[pos++]};

  std::vector<uint32_t> extended;
  for (bool more{(token >> 31) != 0}; more;) {
    if (pos >= end) return Fail("Truncated extended operand.");
    const uint32_t ext{m_In[pos++]};
    extended.push_back(ext);
    more = (ext >> 31) != 0;
  }

  const uint32_t type{(token >> 12) & 0xff};
  if (type == kOperandInput)
    return RewriteInputOperand(token, extended, pos, end, out, opcode);

  out.push_back(token);
  out.insert(out.end(), extended.begin(), extended.end());

  const auto copy_relative = [&]() {
    ++m_RelativeDepth;
    const bool ok{CopyOperand(pos, end, out, opcode)};
    --m_RelativeDepth;
    return ok;
  };

  const auto copy = [&](size_t n) {
    if (end - pos < n) return false;
    out.insert(out.end(), m_In + pos, m_In + pos + n);
    pos += n;
    return true;
  };

  if (type == kOperandImmediate32) {
    const uint32_t components{token & 3};
    const size_t n{components == kComponents1 ? 1u
                   : components == kComponents4 ? 4u
                                                : 0u};
    if (!copy(n)) return Fail("Truncated immediate operand.");
  } else if (type == kOperandImmediate64) {
    return Fail("64 bit immediate operand.");
  }

  const uint32_t dimension{(token >> 20) & 3};
  for (uint32_t i{0}; i < dimension; ++i) {
    const uint32_t representation{(token >> (22 + 3 * i)) & 7};
    switch (representation) {
      case kIndexImm32:
        if (!copy(1)) return Fail("Truncated operand index.");
        break;
      case kIndexImm64:
        if (!copy(2)) return Fail("Truncated operand index.");
        break;
      case kIndexRelative:
        if (!copy_relative()) return false;
        break;
      case kIndexImm32PlusRelative:
        if (!copy(1)) return Fail("Truncated operand index.");
        if (!copy_relative()) return false;
        break;
      case kIndexImm64PlusRelative:
        if (!copy(2)) return Fail("Truncated operand index.");
        if (!copy_relative()) return false;
        break;
      default:
        return Fail("Unknown operand index representation.");
    }
  }

  return true;
}

bool ProgramRewriter::Rewrite(std::vector<uint32_t> &out, std::string &error) {
  // Token 1 is the program length in tokens, the chunk may be padded.
  if (m_Count < 2 || m_In[1] < 2 || m_In[1] > m_Count) {
    error = "Bad shader program length.";
    return false;
  }
  m_Count = m_In[1];

  // Pass 1: instruction bounds and input declarations.
  struct Instruction {
    size_t m_At;
    uint32_t m_Length;
    bool m_InputDeclaration;
  };
  std::vector<Instruction> instructions;

  for (size_t at{2}; at < m_Count;) {
    const uint32_t opcode{m_In[at] & 0x7ff};

    uint32_t length;
    if (opcode == kOpCustomData) {
      if (m_Count - at < 2) {
        error = "Truncated custom data.";
        return false;
      }
      length = m_In[at + 1];
    } else {
      length = (m_In[at] >> 24) & 0x7f;
    }

    if (!length || length > m_Count - at) {
      error = "Bad instruction length.";
      return false;
    }

    bool is_input{false};
    if (opcode == kOpDclIndexRange && length >= 2 &&
        ((m_In[at + 1] >> 12) & 0xff) == kOperandInput) {
      error = "Indexed inputs (dcl_indexRange).";
      return false;
    }
    if (!CollectInputDeclaration(at, length, is_input)) {
      error = m_Error;
      return false;
    }

    instructions.push_back({at, length, is_input});
    at += length;
  }

  // Temp mode: inputs go behind the temps the program uses.
  bool has_dcl_temps{false};
  if (m_UseTemps) {
    for (const Instruction &instruction : instructions) {
      if ((m_In[instruction.m_At] & 0x7ff) == kOpDclTemps &&
          instruction.m_Length >= 2) {
        m_TempBase = m_In[instruction.m_At + 1];
        has_dcl_temps = true;
      }
    }
  }
  uint32_t input_count{0};
  for (uint32_t reg{0}; reg < kMaxInputRegisters; ++reg) {
    if (m_DeclaredInputs & (1u << reg)) input_count = reg + 1;
  }
  const uint32_t temp_count{m_TempBase + input_count};

  // Pass 2: emit.
  out.clear();
  out.reserve(m_Count + 64);
  out.push_back(m_In[0]);
  out.push_back(0);  // Length, patched below.

  bool declarations_emitted{false};
  bool prologue_emitted{false};

  for (const Instruction &instruction : instructions) {
    const size_t at{instruction.m_At};
    const uint32_t opcode_token{m_In[at]};
    const uint32_t opcode{opcode_token & 0x7ff};

    if (instruction.m_InputDeclaration) {
      if (!declarations_emitted) {
        EmitInputDeclarations(out);
        declarations_emitted = true;
      }
      continue;
    }

    if (m_UseTemps && opcode == kOpDclTemps) {
      out.push_back(opcode_token);
      out.push_back(temp_count);
      continue;
    }

    if (opcode == kOpCustomData || IsDeclaration(opcode)) {
      out.insert(out.end(), m_In + at, m_In + at + instruction.m_Length);
      continue;
    }

    // First instruction after the declarations.
    if (!declarations_emitted) {
      EmitInputDeclarations(out);
      declarations_emitted = true;
    }
    if (m_UseTemps && !prologue_emitted) {
      if (!has_dcl_temps) {
        out.push_back(kOpDclTemps | (2u << 24));
        out.push_back(temp_count);
      }
      EmitPrologue(out);
      prologue_emitted = true;
    }

    const size_t end{at + instruction.m_Length};
    const size_t out_at{out.size()};
    size_t pos{at + 1};

    out.push_back(opcode_token);
    for (bool more{(opcode_token >> 31) != 0}; more;) {
      if (pos >= end) {
        error = "Truncated extended opcode.";
        return false;
      }
      out.push_back(m_In[pos]);
      more = (m_In[pos++] >> 31) != 0;
    }

    while (pos < end) {
      if (!CopyOperand(pos, end, out, opcode)) {
        error = m_Error;
        return false;
      }
    }

    const size_t new_length{out.size() - out_at};
    if (new_length > 0x7f) {
      error = "Instruction too long after rewrite.";
      return false;
    }
    out[out_at] = (opcode_token & ~(0x7fu << 24)) |
                  (static_cast<uint32_t>(new_length) << 24);
  }

  if (!declarations_emitted) EmitInputDeclarations(out);

  out[1] = static_cast<uint32_t>(out.size());
  return true;
}

// MD5 block function.
void Md5Transform(uint32_t state[4], const uint8_t block[64]) {
  static constexpr uint32_t kSine[64] = {
      0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a,
      0xa8304613, 0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
      0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340,
      0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
      0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8,
      0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
      0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa,
      0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
      0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92,
      0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
      0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
  static constexpr uint32_t kShift[64] = {
      7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
      5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
      4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
      6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};

  uint32_t m[16];
  for (int i{0}; i < 16; ++i) m[i] = ReadU32(block + 4 * i);

  uint32_t a{state[0]}, b{state[1]}, c{state[2]}, d{state[3]};
  for (uint32_t i{0}; i < 64; ++i) {
    uint32_t f, g;
    if (i < 16) {
      f = (b & c) | (~b & d);
      g = i;
    } else if (i < 32) {
      f = (d & b) | (~d & c);
      g = (5 * i + 1) & 15;
    } else if (i < 48) {
      f = b ^ c ^ d;
      g = (3 * i + 5) & 15;
    } else {
      f = c ^ (b | ~d);
      g = (7 * i) & 15;
    }

    const uint32_t rotated{a + f + kSine[i] + m[g]};
    a = d;
    d = c;
    c = b;
    b = b + ((rotated << kShift[i]) | (rotated >> (32 - kShift[i])));
  }

  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
}

}  // namespace

const SignatureElement *Signature::Find(const char *semantic_name,
                                        uint32_t semantic_index) const {
  for (const SignatureElement &e : m_Elements) {
    if (e.m_SemanticIndex == semantic_index &&
        EqualsNoCase(e.m_SemanticName, semantic_name))
      return &e;
  }
  return nullptr;
}

bool ReadSignature(const void *byte_code, size_t byte_code_size, bool output,
                   Signature &signature) {
  std::vector<Chunk> chunks;
  if (!ReadChunks(byte_code, byte_code_size, chunks)) return false;

  const Chunk *chunk{output
                         ? FindChunk(chunks, {kFourCCOsgn, kFourCCOsg1, kFourCCOsg5})
                         : FindChunk(chunks, {kFourCCIsgn, kFourCCIsg1})};
  if (!chunk) return false;

  return ParseSignature(*chunk, signature);
}

bool SignaturesLink(const Signature &vs_outputs, const Signature &ps_inputs) {
  uint32_t used_registers{0};
  for (const SignatureElement &o : vs_outputs.m_Elements) {
    if (o.m_Register < 32) used_registers |= 1u << o.m_Register;
  }

  for (const SignatureElement &i : ps_inputs.m_Elements) {
    const SignatureElement *o{
        vs_outputs.Find(i.m_SemanticName.c_str(), i.m_SemanticIndex)};

    if (!o) {
      // Generated by the rasterizer, must not overlap linked registers.
      if (IsGeneratedSystemValue(i.m_SystemValue) && i.m_Register < 32 &&
          !(used_registers & (1u << i.m_Register)))
        continue;
      return false;
    }

    if (o->m_Register != i.m_Register || (i.m_Mask & ~o->m_Mask) ||
        o->m_ComponentType != i.m_ComponentType)
      return false;
  }

  return true;
}

LinkResult LinkPixelShader(const void *ps_byte_code, size_t ps_byte_code_size,
                           const Signature &vs_outputs,
                           std::vector<uint8_t> &linked, std::string &error) {
  linked.clear();
  error.clear();

  std::vector<Chunk> chunks;
  if (!ReadChunks(ps_byte_code, ps_byte_code_size, chunks)) {
    error = "Not a DXBC container.";
    return LinkResult::kFailed;
  }

  const Chunk *input_chunk{FindChunk(chunks, {kFourCCIsgn, kFourCCIsg1})};
  const Chunk *program_chunk{FindChunk(chunks, {kFourCCShex, kFourCCShdr})};
  if (!input_chunk || !program_chunk) {
    error = "No input signature or shader program.";
    return LinkResult::kFailed;
  }

  Signature ps_inputs;
  if (!ParseSignature(*input_chunk, ps_inputs)) {
    error = "Bad input signature.";
    return LinkResult::kFailed;
  }

  if (SignaturesLink(vs_outputs, ps_inputs)) return LinkResult::kAlreadyLinked;

  // Map each input component to where the vertex shader writes it.
  ComponentMap map{};

  uint32_t next_free_register{0};
  for (const SignatureElement &o : vs_outputs.m_Elements)
    next_free_register = std::max(next_free_register, o.m_Register + 1);

  Signature new_inputs;

  for (const SignatureElement &i : ps_inputs.m_Elements) {
    if (i.m_Register >= kMaxInputRegisters) {
      error = "Input register out of range.";
      return LinkResult::kFailed;
    }

    SignatureElement element{i};
    element.m_Mask = 0;
    element.m_ReadWriteMask = 0;

    const SignatureElement *o{
        vs_outputs.Find(i.m_SemanticName.c_str(), i.m_SemanticIndex)};

    if (!o && IsGeneratedSystemValue(i.m_SystemValue)) {
      // Rasterizer generated: move behind the linked registers.
      if (next_free_register >= kMaxInputRegisters) {
        error = "No free input register for " + i.m_SemanticName + ".";
        return LinkResult::kFailed;
      }

      element.m_Register = next_free_register++;
      element.m_Mask = i.m_Mask;
      element.m_ReadWriteMask = i.m_ReadWriteMask;

      for (uint32_t c{0}; c < 4; ++c) {
        if (!(i.m_Mask & (1u << c))) continue;
        ComponentTarget &t{map[i.m_Register][c]};
        t.m_Kind = ComponentTarget::Kind::kMapped;
        t.m_Register = static_cast<uint8_t>(element.m_Register);
        t.m_Component = static_cast<uint8_t>(c);
      }

      new_inputs.m_Elements.push_back(element);
      continue;
    }

    if (o && o->m_ComponentType != i.m_ComponentType) {
      error = "Component type of " + i.m_SemanticName +
              std::to_string(i.m_SemanticIndex) + " differs.";
      return LinkResult::kFailed;
    }

    // D3D9 defaults: colors read 1, the rest 0.
    const float missing_value{EqualsNoCase(i.m_SemanticName, "COLOR") ? 1.0f
                                                                       : 0.0f};
    const int shift{o ? LowestComponent(o->m_Mask) - LowestComponent(i.m_Mask)
                      : 0};

    for (int c{0}; c < 4; ++c) {
      if (!(i.m_Mask & (1u << c))) continue;

      ComponentTarget &t{map[i.m_Register][c]};
      const int target{c + shift};

      if (o && target >= 0 && target < 4 && (o->m_Mask & (1u << target))) {
        t.m_Kind = ComponentTarget::Kind::kMapped;
        t.m_Register = static_cast<uint8_t>(o->m_Register);
        t.m_Component = static_cast<uint8_t>(target);

        element.m_Register = o->m_Register;
        element.m_Mask |= static_cast<uint8_t>(1u << target);
        if (i.m_ReadWriteMask & (1u << c))
          element.m_ReadWriteMask |= static_cast<uint8_t>(1u << target);
      } else {
        t.m_Kind = ComponentTarget::Kind::kMissing;
        t.m_Value = missing_value;
      }
    }

    if (element.m_Mask) new_inputs.m_Elements.push_back(element);
  }

  std::stable_sort(new_inputs.m_Elements.begin(), new_inputs.m_Elements.end(),
                   [](const SignatureElement &a, const SignatureElement &b) {
                     if (a.m_Register != b.m_Register)
                       return a.m_Register < b.m_Register;
                     return LowestComponent(a.m_Mask) < LowestComponent(b.m_Mask);
                   });

  // Rewrite the program.
  if (program_chunk->m_Size % 4) {
    error = "Bad shader program size.";
    return LinkResult::kFailed;
  }

  std::vector<uint32_t> program_in(program_chunk->m_Size / 4);
  std::memcpy(program_in.data(), program_chunk->m_Data, program_chunk->m_Size);

  std::vector<uint32_t> program_out;
  ProgramRewriter direct{program_in.data(), program_in.size(), map, false};
  if (!direct.Rewrite(program_out, error)) {
    std::string temps_error;
    ProgramRewriter temps{program_in.data(), program_in.size(), map, true};
    if (!temps.Rewrite(program_out, temps_error)) {
      error += " Temp copy: " + temps_error;
      return LinkResult::kFailed;
    }
    error.clear();
  }

  const std::vector<uint8_t> signature_out{
      WriteSignature(input_chunk->m_FourCC, new_inputs)};

  RebuildContainer(
      ps_byte_code, chunks,
      {{input_chunk, signature_out.data(), signature_out.size()},
       {program_chunk, reinterpret_cast<const uint8_t *>(program_out.data()),
        program_out.size() * sizeof(uint32_t)}},
      linked);

  return LinkResult::kRewritten;
}

namespace {

// Copies one operand, replacing output register |depth_register| (DEPTH
// declared as a user output) by oDepth.
[[nodiscard]] bool CopyOperandDepth(const std::vector<uint32_t> &in, size_t &pos,
                                    size_t end, uint32_t depth_register,
                                    std::vector<uint32_t> &out,
                                    std::string &error) {
  if (pos >= end) {
    error = "Truncated operand.";
    return false;
  }

  const uint32_t token{in[pos++]};
  std::vector<uint32_t> extended;
  for (bool more{(token >> 31) != 0}; more;) {
    if (pos >= end) {
      error = "Truncated extended operand.";
      return false;
    }
    extended.push_back(in[pos]);
    more = (in[pos++] >> 31) != 0;
  }

  const uint32_t type{(token >> 12) & 0xff};
  const uint32_t dimension{(token >> 20) & 3};

  if (type == kOperandOutput && dimension == 1 &&
      ((token >> 22) & 7) == kIndexImm32 && pos < end &&
      in[pos] == depth_register) {
    ++pos;
    // 1 component oDepth, no index.  Keeps the extended operand bit.
    out.push_back((token & 0x80000000u) | kComponents1 |
                  (kOperandOutputDepth << 12));
    out.insert(out.end(), extended.begin(), extended.end());
    return true;
  }

  out.push_back(token);
  out.insert(out.end(), extended.begin(), extended.end());

  const auto copy = [&](size_t n) {
    if (end - pos < n) return false;
    out.insert(out.end(), in.begin() + static_cast<ptrdiff_t>(pos),
               in.begin() + static_cast<ptrdiff_t>(pos + n));
    pos += n;
    return true;
  };

  if (type == kOperandImmediate32) {
    const uint32_t components{token & 3};
    if (!copy(components == kComponents1 ? 1u
              : components == kComponents4 ? 4u
                                           : 0u)) {
      error = "Truncated immediate operand.";
      return false;
    }
  } else if (type == kOperandImmediate64) {
    error = "64 bit immediate operand.";
    return false;
  }

  for (uint32_t i{0}; i < dimension; ++i) {
    const uint32_t representation{(token >> (22 + 3 * i)) & 7};
    bool ok{true};
    switch (representation) {
      case kIndexImm32:
        ok = copy(1);
        break;
      case kIndexImm64:
        ok = copy(2);
        break;
      case kIndexRelative:
        ok = CopyOperandDepth(in, pos, end, depth_register, out, error);
        break;
      case kIndexImm32PlusRelative:
        ok = copy(1) &&
             CopyOperandDepth(in, pos, end, depth_register, out, error);
        break;
      case kIndexImm64PlusRelative:
        ok = copy(2) &&
             CopyOperandDepth(in, pos, end, depth_register, out, error);
        break;
      default:
        ok = false;
        break;
    }
    if (!ok) {
      if (error.empty()) error = "Bad operand index.";
      return false;
    }
  }

  return true;
}

}  // namespace

LinkResult FixLegacySystemValues(const void *byte_code, size_t byte_code_size,
                                 bool vertex_shader, std::vector<uint8_t> &fixed,
                                 std::string &error) {
  fixed.clear();
  error.clear();

  std::vector<Chunk> chunks;
  if (!ReadChunks(byte_code, byte_code_size, chunks)) {
    error = "Not a DXBC container.";
    return LinkResult::kFailed;
  }

  const Chunk *output_chunk{FindChunk(chunks, {kFourCCOsgn, kFourCCOsg1})};
  const Chunk *program_chunk{FindChunk(chunks, {kFourCCShex, kFourCCShdr})};
  if (!output_chunk || !program_chunk) {
    // No outputs (e.g. depth only pixel shader): nothing to fix.
    return LinkResult::kAlreadyLinked;
  }

  Signature outputs;
  if (!ParseSignature(*output_chunk, outputs)) {
    error = "Bad output signature.";
    return LinkResult::kFailed;
  }

  // Vertex shader POSITION output register, which needs dcl_output_siv.
  int position_register{-1};
  // Pixel shader DEPTH output register, which becomes oDepth.
  int depth_register{-1};
  bool changed{false};

  for (SignatureElement &e : outputs.m_Elements) {
    if (e.m_SystemValue != kNameUndefined) continue;

    if (vertex_shader) {
      if (e.m_SemanticIndex == 0 && EqualsNoCase(e.m_SemanticName, "POSITION")) {
        e.m_SemanticName = "SV_Position";
        e.m_SystemValue = kNamePosition;
        position_register = static_cast<int>(e.m_Register);
        changed = true;
      }
    } else if (EqualsNoCase(e.m_SemanticName, "COLOR")) {
      if (e.m_SemanticIndex != e.m_Register) {
        error = "COLOR" + std::to_string(e.m_SemanticIndex) +
                " output is not in register o" +
                std::to_string(e.m_SemanticIndex) + ".";
        return LinkResult::kFailed;
      }
      e.m_SemanticName = "SV_Target";
      e.m_SystemValue = kNameTarget;
      changed = true;
    } else if (EqualsNoCase(e.m_SemanticName, "DEPTH")) {
      if (e.m_SemanticIndex != 0 || depth_register >= 0) {
        error = "Unsupported DEPTH output.";
        return LinkResult::kFailed;
      }
      depth_register = static_cast<int>(e.m_Register);
      e.m_SemanticName = "SV_Depth";
      e.m_SystemValue = kNameDepth;
      // oDepth is not an o# register.
      e.m_Register = 0xffffffffu;
      changed = true;
    }
  }

  // SV_Target is declared by a plain dcl_output, only SV_Position needs
  // dcl_output_siv.
  if (!changed) return LinkResult::kAlreadyLinked;

  std::vector<uint32_t> program;
  if (program_chunk->m_Size % 4 || program_chunk->m_Size < 8) {
    error = "Bad shader program size.";
    return LinkResult::kFailed;
  }
  program.resize(program_chunk->m_Size / 4);
  std::memcpy(program.data(), program_chunk->m_Data, program_chunk->m_Size);

  if (position_register >= 0 || depth_register >= 0) {
    const size_t count{std::min<size_t>(program[1], program.size())};
    std::vector<uint32_t> out;
    out.reserve(program.size() + 1);
    out.push_back(program[0]);
    out.push_back(0);

    bool found{false};
    for (size_t at{2}; at < count;) {
      const uint32_t opcode{program[at] & 0x7ff};
      const uint32_t length{opcode == kOpCustomData && at + 1 < count
                                ? program[at + 1]
                                : (program[at] >> 24) & 0x7f};
      if (!length || length > count - at) {
        error = "Bad instruction length.";
        return LinkResult::kFailed;
      }

      const bool is_output_declaration{
          opcode == kOpDclOutput && length == 3 &&
          ((program[at + 1] >> 12) & 0xff) == kOperandOutput};

      if (is_output_declaration && position_register >= 0 &&
          program[at + 2] == static_cast<uint32_t>(position_register)) {
        // dcl_output o#.mask -> dcl_output_siv o#.mask, position
        out.push_back((program[at] & ~0x7ffu & ~(0x7fu << 24)) |
                      kOpDclOutputSiv | (4u << 24));
        out.push_back(program[at + 1]);
        out.push_back(program[at + 2]);
        out.push_back(kNamePosition);
        found = true;
      } else if (is_output_declaration && depth_register >= 0 &&
                 program[at + 2] == static_cast<uint32_t>(depth_register)) {
        // dcl_output o#.x -> dcl_output oDepth
        out.push_back(kOpDclOutput | (2u << 24));
        out.push_back(kComponents1 | (kOperandOutputDepth << 12));
        found = true;
      } else if (depth_register >= 0 && opcode != kOpCustomData &&
                 !IsDeclaration(opcode)) {
        // Instruction writing the depth register: o# -> oDepth.
        const size_t out_at{out.size()};
        size_t pos{at + 1};
        out.push_back(program[at]);
        for (bool more{(program[at] >> 31) != 0}; more;) {
          if (pos >= at + length) {
            error = "Truncated extended opcode.";
            return LinkResult::kFailed;
          }
          out.push_back(program[pos]);
          more = (program[pos++] >> 31) != 0;
        }
        while (pos < at + length) {
          if (!CopyOperandDepth(program, pos, at + length,
                                static_cast<uint32_t>(depth_register), out,
                                error))
            return LinkResult::kFailed;
        }
        const size_t new_length{out.size() - out_at};
        out[out_at] = (program[at] & ~(0x7fu << 24)) |
                      (static_cast<uint32_t>(new_length) << 24);
      } else {
        out.insert(out.end(), program.begin() + static_cast<ptrdiff_t>(at),
                   program.begin() + static_cast<ptrdiff_t>(at + length));
      }

      at += length;
    }

    if (!found) {
      error = "No dcl_output for the POSITION / DEPTH output.";
      return LinkResult::kFailed;
    }

    out[1] = static_cast<uint32_t>(out.size());
    program = std::move(out);
  }

  const std::vector<uint8_t> signature_out{
      WriteSignature(output_chunk->m_FourCC, outputs)};

  RebuildContainer(
      byte_code, chunks,
      {{output_chunk, signature_out.data(), signature_out.size()},
       {program_chunk, reinterpret_cast<const uint8_t *>(program.data()),
        program.size() * sizeof(uint32_t)}},
      fixed);

  return LinkResult::kRewritten;
}

bool ReadShaderBindings(const void *byte_code, size_t byte_code_size,
                        ShaderBindings &bindings) {
  bindings = ShaderBindings{};

  std::vector<Chunk> chunks;
  if (!ReadChunks(byte_code, byte_code_size, chunks)) return false;

  const Chunk *program_chunk{FindChunk(chunks, {kFourCCShex, kFourCCShdr})};
  if (!program_chunk || program_chunk->m_Size < 8) return false;

  const size_t size{program_chunk->m_Size / 4};
  const auto token = [&](size_t i) { return ReadU32(program_chunk->m_Data + 4 * i); };
  const size_t program_size{std::min<size_t>(token(1), size)};

  constexpr uint32_t kOperandSampler{6};
  constexpr uint32_t kOperandResource{7};
  constexpr uint32_t kOperandConstantBuffer{8};
  constexpr uint32_t kSamplerModeComparison{1};

  // Operand with |dimension| immediate 32 bit indices (SM4 / SM5.0 register
  // operands, no SM5.1 register spaces)?
  const auto is_register = [&](uint32_t operand, uint32_t type,
                               uint32_t dimension) {
    if (((operand >> 12) & 0xff) != type || ((operand >> 20) & 3) != dimension ||
        (operand >> 31))
      return false;
    for (uint32_t i{0}; i < dimension; ++i)
      if (((operand >> (22 + 3 * i)) & 7) != kIndexImm32) return false;
    return true;
  };

  // Skips the operand at |pos| (< |end|), false when malformed.
  const auto skip_operand = [&](auto &self, size_t &pos, size_t end) -> bool {
    if (pos >= end) return false;
    const uint32_t operand{token(pos++)};
    for (bool more{(operand >> 31) != 0}; more;) {
      if (pos >= end) return false;
      more = (token(pos++) >> 31) != 0;
    }
    const uint32_t type{(operand >> 12) & 0xff};
    if (type == kOperandImmediate32 || type == kOperandImmediate64) {
      const uint32_t components{operand & 3};
      size_t n{components == kComponents1 ? 1u
               : components == kComponents4 ? 4u
                                            : 0u};
      if (type == kOperandImmediate64) n *= 2;
      if (end - pos < n) return false;
      pos += n;
    }
    const uint32_t dimension{(operand >> 20) & 3};
    for (uint32_t i{0}; i < dimension; ++i) {
      switch ((operand >> (22 + 3 * i)) & 7) {
        case kIndexImm32:
          if (end - pos < 1) return false;
          pos += 1;
          break;
        case kIndexImm64:
          if (end - pos < 2) return false;
          pos += 2;
          break;
        case kIndexRelative:
          if (!self(self, pos, end)) return false;
          break;
        case kIndexImm32PlusRelative:
          if (end - pos < 1) return false;
          pos += 1;
          if (!self(self, pos, end)) return false;
          break;
        case kIndexImm64PlusRelative:
          if (end - pos < 2) return false;
          pos += 2;
          if (!self(self, pos, end)) return false;
          break;
        default:
          return false;
      }
    }
    return true;
  };

  for (size_t at{2}; at < program_size;) {
    const uint32_t opcode_token{token(at)};
    const uint32_t opcode{opcode_token & 0x7ff};
    const uint32_t length{opcode == kOpCustomData && at + 1 < program_size
                              ? token(at + 1)
                              : (opcode_token >> 24) & 0x7f};
    if (!length || length > program_size - at) return false;

    // Texture and sampler pairs of sample* / gather* / lod: operands are
    // dest, address, [offset (gather4_po*)], resource, sampler, ...
    if (opcode == kOpSample || opcode == kOpSampleC || opcode == kOpSampleCLz ||
        opcode == kOpSampleL || opcode == kOpSampleD || opcode == kOpSampleB ||
        opcode == kOpLod || opcode == kOpGather4 || opcode == kOpGather4C ||
        opcode == kOpGather4Po || opcode == kOpGather4PoC) {
      const size_t end{at + length};
      size_t pos{at + 1};
      // Extended opcode tokens (texel offsets, resource dimension / return
      // type).
      bool ok{true};
      for (bool more{(opcode_token >> 31) != 0}; more && ok;) {
        ok = pos < end;
        if (ok) more = (token(pos++) >> 31) != 0;
      }
      const size_t skip{opcode == kOpGather4Po || opcode == kOpGather4PoC ? 3u
                                                                         : 2u};
      for (size_t i{0}; i < skip && ok; ++i) ok = skip_operand(skip_operand, pos, end);

      if (ok && end - pos >= 4 && is_register(token(pos), kOperandResource, 1)) {
        const uint32_t texture{token(pos + 1)};
        pos += 2;
        if (is_register(token(pos), kOperandSampler, 1)) {
          const uint32_t sampler{token(pos + 1)};
          if (sampler < 16 && texture < kMaxBindingResources &&
              bindings.m_SamplerTextures[sampler] ==
                  ShaderBindings::kNoTexture) {
            bindings.m_SamplerTextures[sampler] =
                static_cast<uint8_t>(texture);
          }
        }
      }
    }

    // Declarations come first, but scan the whole program: a declaration this
    // reader doesn't know (IsDeclaration) must not hide the ones after it.  A
    // missed dcl_constantbuffer would leave the shader without constants.

    // Extended opcode tokens shift the operands.
    const bool extended{(opcode_token >> 31) != 0};

    if (!extended && opcode == kOpDclResource && length >= 3 &&
        is_register(token(at + 1), kOperandResource, 1)) {
      // dcl_resource t#, dimension in the opcode token.
      const uint32_t reg{token(at + 2)};
      if (reg < kMaxBindingResources)
        bindings.m_ResourceDimensions[reg] =
            static_cast<uint8_t>((opcode_token >> 11) & 0x1f);
    } else if (!extended && opcode == kOpDclSampler && length >= 3 &&
               is_register(token(at + 1), kOperandSampler, 1)) {
      // dcl_sampler s#, mode in the opcode token.
      const uint32_t reg{token(at + 2)};
      if (reg < 16) {
        const auto bit = static_cast<uint16_t>(1u << reg);
        bindings.m_Samplers |= bit;
        if (((opcode_token >> 11) & 0xf) == kSamplerModeComparison)
          bindings.m_ComparisonSamplers |= bit;
      }
    } else if (!extended && opcode == kOpDclConstantBuffer && length >= 4 &&
               is_register(token(at + 1), kOperandConstantBuffer, 2)) {
      // dcl_constantbuffer cb#[size].
      const uint32_t reg{token(at + 2)};
      if (reg < kMaxBindingConstantBuffers)
        bindings.m_ConstantBufferRegisters[reg] = token(at + 3);
    }

    at += length;
  }

  return true;
}

bool ReadResourceDimensions(const void *byte_code, size_t byte_code_size,
                            uint8_t *dimensions, size_t count) {
  std::fill(dimensions, dimensions + count, static_cast<uint8_t>(0));

  ShaderBindings bindings;
  if (!ReadShaderBindings(byte_code, byte_code_size, bindings)) return false;

  std::copy_n(bindings.m_ResourceDimensions,
              std::min(count, kMaxBindingResources), dimensions);
  return true;
}

void ComputeChecksum(const void *container, size_t size, uint32_t checksum[4]) {
  checksum[0] = 0x67452301;
  checksum[1] = 0xefcdab89;
  checksum[2] = 0x98badcfe;
  checksum[3] = 0x10325476;

  if (size <= kChecksumSkip) return;

  const auto *data = static_cast<const uint8_t *>(container) + kChecksumSkip;
  const size_t data_size{size - kChecksumSkip};
  const size_t full_size{data_size & ~static_cast<size_t>(63)};
  const size_t rest{data_size - full_size};
  const uint32_t bit_count{static_cast<uint32_t>(data_size * 8)};

  for (size_t at{0}; at < full_size; at += 64) Md5Transform(checksum, data + at);

  // Not the standard MD5 padding: the bit count goes first in the last block
  // and (bit count >> 2) | 1 last.
  uint8_t block[64];
  if (rest >= 56) {
    std::memset(block, 0, sizeof(block));
    std::memcpy(block, data + full_size, rest);
    block[rest] = 0x80;
    Md5Transform(checksum, block);

    std::memset(block, 0, sizeof(block));
    WriteU32(block, bit_count);
    WriteU32(block + 60, (bit_count >> 2) | 1);
    Md5Transform(checksum, block);
  } else {
    std::memset(block, 0, sizeof(block));
    WriteU32(block, bit_count);
    std::memcpy(block + 4, data + full_size, rest);
    block[4 + rest] = 0x80;
    WriteU32(block + 60, (bit_count >> 2) | 1);
    Md5Transform(checksum, block);
  }
}

}  // namespace s1::shaderapidx11::dxbc
