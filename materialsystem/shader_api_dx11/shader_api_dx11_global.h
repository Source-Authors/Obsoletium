// Copyright Valve Corporation, All rights reserved.

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_SHADER_API_DX11_GLOBAL_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_SHADER_API_DX11_GLOBAL_H_

#include "shaderapi_global.h"
#include "tier2/tier2.h"

class IMaterialSystemHardwareConfig;

enum {
  // Shadow state flag: modulate the constant color into the vertex color.
  SHADER_HAS_CONSTANT_COLOR = 0x80000000
};

// The main hardware config interface
inline IMaterialSystemHardwareConfig *HardwareConfig() {
  return g_pMaterialSystemHardwareConfig;
}

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_SHADER_API_DX11_GLOBAL_H_
