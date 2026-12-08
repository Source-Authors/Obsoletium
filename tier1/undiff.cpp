//========= Copyright Valve Corporation, All rights reserved. ============//
//
// UnDiff - Apply difference block
//
//=============================================================================//

#include "tier1/diff.h"

#include <cstring>

#include "tier0/platform.h"
#include "tier0/dbg.h"

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

// dimhotepus: This file had a stale copy of ApplyDiffs with old "int" sizes
// (not matching diff.h) while diff.cpp had the real one. Single implementation
// lives here now.
//
// dimhotepus: Previous implementation ignored OldSize and OutSize and trusted
// every length / offset in the diff stream. A truncated or malicious diff
// caused out-of-bounds reads of DiffList / OldBlock and writes past Output.
// Every op is now validated; on malformed input decoding stops and
// ResultListSize is set to -1.
void ApplyDiffs(uint8 const *OldBlock, uint8 const *DiffList,
                intp OldSize, intp DiffListSize, intp &ResultListSize,uint8 *Output,uint32 OutSize)
{
  ResultListSize = -1;

  if ( OldSize < 0 || DiffListSize < 0 || ( !DiffList && DiffListSize ) )
  {
    AssertMsg( false, "ApplyDiffs: bad arguments.\n" );
    return;
  }

  uint8 const *const end_of_diff_list = DiffList + DiffListSize;
  uint8 *const obuf = Output;
  uint8 *const out_end = Output + OutSize;
  // Index into OldBlock where next copy starts (integer, so out-of-range
  // offsets are checked without forming invalid pointers).
  intp copy_pos = 0;

  // Bytes available in diff stream after current position.
  const auto diff_left = [&]() -> intp { return end_of_diff_list - DiffList; };

  // Copy n bytes from old block at copy_pos + ofs, advance copy_pos.
  const auto copy_old = [&]( intp ofs, intp n ) -> bool
  {
    const intp src = copy_pos + ofs;
    if ( src < 0 || src > OldSize || n > OldSize - src || n > out_end - Output )
      return false;
    if ( n )
      memcpy( Output, OldBlock + src, static_cast<size_t>( n ) );
    Output += n;
    copy_pos = src + n;
    return true;
  };

  // Copy n raw bytes from diff stream.
  const auto copy_raw = [&]( intp n ) -> bool
  {
    if ( n > diff_left() || n > out_end - Output )
      return false;
    if ( n )
      memcpy( Output, DiffList, static_cast<size_t>( n ) );
    Output += n;
    DiffList += n;
    return true;
  };

  while ( DiffList < end_of_diff_list )
  {
    const uint8 op = *(DiffList++);
    bool ok;
    if ( op == 0 )
    {
      // 00 NNNN ofs16: big copy from old.
      ok = diff_left() >= 4;
      if ( ok )
      {
        const intp copy_sz = DiffList[0] + 256 * DiffList[1];
        // dimhotepus: Sign extension via int16 instead of "|= 0xffff0000" on int (implementation-defined).
        const intp copy_ofs = static_cast<int16>( static_cast<uint16>( DiffList[2] + DiffList[3] * 256 ) );
        DiffList += 4;
        ok = copy_old( copy_ofs, copy_sz );
      }
    }
    else if ( op & 0x80 )
    {
      const intp short_sz = op & 0x7f;
      if ( short_sz == 0 )
      {
        ok = diff_left() >= 1;
        if ( ok && DiffList[0] == 0 )
        {
          // 80 00 NN NN NN: big raw copy.
          ok = diff_left() >= 4;
          if ( ok )
          {
            const intp copy_sz = DiffList[1] + 256 * DiffList[2] + 65536 * DiffList[3];
            DiffList += 4;
            ok = copy_raw( copy_sz );
          }
        }
        else if ( ok )
        {
          // 80 N ofs16: copy N from old with long delta.
          ok = diff_left() >= 3;
          if ( ok )
          {
            const intp copy_sz = DiffList[0];
            const intp copy_ofs = static_cast<int16>( static_cast<uint16>( DiffList[1] + DiffList[2] * 256 ) );
            DiffList += 3;
            ok = copy_old( copy_ofs, copy_sz );
          }
        }
      }
      else
      {
        // 1NNNNNNN ofs8: copy N from old with short delta.
        ok = diff_left() >= 1;
        if ( ok )
        {
          const intp copy_ofs = static_cast<int8>( DiffList[0] );
          DiffList++;
          ok = copy_old( copy_ofs, short_sz );
        }
      }
    }
    else
    {
      // 0NNNNNNN: copy N literal bytes.
      ok = copy_raw( op & 0x7f );
    }

    if ( !ok )
    {
      AssertMsg( false, "ApplyDiffs: malformed diff stream.\n" );
      return;
    }
  }

  ResultListSize = Output - obuf;
}
