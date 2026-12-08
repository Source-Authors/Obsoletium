//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: SSE Math primitives.
//
//=====================================================================================//

// dimhotepus: SSE routines were replaced by DirectXMath (see math_pfns.h / ssemath.h). What was left
// here were internal-linkage constant tables and __m128 / __m64 typedefs nobody referenced: dead data,
// unused-variable warnings, and __m64 / __m128 do not exist on arm64 / RISC-V (build error), while
// mathlib.vpc builds this file on every POSIX target. Kept as empty translation unit for the VPC.
