//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose:
//
// $NoKeywords: $
//=============================================================================//

#include "tier1/diff.h"

#include <cstring>

#include "tier0/platform.h"
#include "tier0/dbg.h"
#include "mathlib/mathlib.h"

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"


// format of diff output:
// 0NN (N=1..127)  copy next N literaly
//
// 1NN (N=1..127) ofs (-128..127) copy next N bytes from original, changin offset by N bytes from
// last copy end
// 100 N ofs(-32768..32767) copy next N, with larger delta offset
// 00 NNNN(1..65535) ofs(-32768..32767) big copy from old
// 80 00 NN NN NN big raw copy
//
// available codes (could be used for additonal compression ops)
// long offset form whose offset could have fit in short offset

// note - this algorithm uses storage equal to 8* the old buffer size. 64k=.5mb


enum {
  MIN_MATCH_LEN = 8,
  ACCEPTABLE_MATCH_LEN = 4096
};

struct BlockPtr
{
  BlockPtr *Next;
  uint8 const *dataptr;
};

template<class T,class V> static inline void AddToHead(T * & head, V * node)
{
   node->Next=head;
   head=node;
}  

// dimhotepus: Was *(uint16 const *) at arbitrary byte offsets: misaligned
// (UB, traps on some ARM / RISC-V) and aliasing-violating. Same native-endian
// value through memcpy, so produced diffs are unchanged.
static inline uint16 S1_Load16( uint8 const *p )
{
	uint16 v;
	memcpy( &v, p, sizeof(v) );
	return v;
}

static void Fail([[maybe_unused]] char const *msg)
{
	AssertMsg(0, "%s", msg);
}

// dimhotepus: ApplyDiffs lives in undiff.cpp (it was duplicated here and there).

static void CopyPending(intp len, uint8 const *rawbytes,uint8 * &outbuf, uint8 const *limit)
{
//    printf("copy raw len=%d\n",len);
  if (len<128)
  {
    if (limit-outbuf < len+1)
      Fail("diff buffer overrun");
    *(outbuf++)=static_cast<uint8>(len);
    memcpy(outbuf,rawbytes,len);
    outbuf+=len;
  }
  else
  {
    if (limit-outbuf < len+5)
      Fail("diff buffer overrun");
    // dimhotepus: Explicit byte stores below and in FindDiffs* (-Wconversion / MSVC C4244).
    *(outbuf++)=0x80;
    *(outbuf++)=0x00;
    *(outbuf++)=static_cast<uint8>(len & 255);
    *(outbuf++)=static_cast<uint8>((len>>8) & 255);
    *(outbuf++)=static_cast<uint8>((len>>16) & 255);
    memcpy(outbuf,rawbytes,len);
    outbuf+=len;
  }
}

static uint32 hasher(uint8 const *mdata)
{
  // attempt to scramble the bits of h1 and h2 together
  uint32 ret=0;
  for(intp i=0;i<MIN_MATCH_LEN;i++)
  {
    ret=ret<<4;
    ret+=(*mdata++);
  }
  return ret;
}

int FindDiffsForLargeFiles(uint8 const *NewBlock, uint8 const *OldBlock,
                            intp NewSize, intp OldSize, intp &DiffListSize,uint8 *Output,
                            uint32 OutSize,
                            int hashsize)
{
  
  int ret=0;
  if (OldSize!=NewSize)
    ret=1;
  // first, build the hash table
  auto **HashedMatches=new BlockPtr* [hashsize];
  memset(HashedMatches,0,sizeof(HashedMatches[0])*hashsize);
  BlockPtr *Blocks=nullptr;
  if (OldSize)
    Blocks=new BlockPtr[OldSize];
  BlockPtr *FreeList=Blocks;
  // now, build the hash table
  uint8 const *walk=OldBlock;
  if (OldBlock && OldSize)
    while((walk-OldBlock)<(OldSize-MIN_MATCH_LEN)) // dimhotepus: no out-of-range pointer when OldSize < MIN_MATCH_LEN
    {
      uint32 hash1=hasher(walk);
      hash1 &=(hashsize-1);
      BlockPtr *newnode=FreeList;
      FreeList++;
      newnode->dataptr=walk;
      AddToHead(HashedMatches[hash1],newnode);
      walk++;
    }
  else
    ret=1;
  // now, we have the hash table which may be used to search. begin the output step
  intp pending_raw_len=0;
  walk=NewBlock;
  uint8 *outbuf=Output;
  uint8 const *lastmatchend=OldBlock;
  while(walk<NewBlock+NewSize)
  {
    intp longest=0;
    BlockPtr *longest_block=nullptr;
    if ((walk-NewBlock)<(NewSize-MIN_MATCH_LEN)) // dimhotepus: no out-of-range pointer when NewSize < MIN_MATCH_LEN
    {
      // check for a match
      uint32 hash1=hasher(walk);
      hash1 &= (hashsize-1);
      // now, find the longest match in the hash table. If we find one >MIN_MATCH_LEN, take it
      for(BlockPtr *b=HashedMatches[hash1];b;b=b->Next)
      {
        // find the match length
        intp match_of=b->dataptr-lastmatchend;
        if ((match_of>-32768) && (match_of<32767))
        {
          intp max_mlength=min((intp)65535,((intp)OldBlock+OldSize-(intp)b->dataptr));
          max_mlength=min(max_mlength,((intp)NewBlock+NewSize-(intp)walk));
          intp i;
		  for(i=0;i<max_mlength;i++)
            if (walk[i]!=b->dataptr[i])
              break;
          if ((i>MIN_MATCH_LEN) && (i>longest))
          {
            longest=i;
            longest_block=b;
            if (longest>ACCEPTABLE_MATCH_LEN)
              break;
          }
        }
      }
    }
    // now, we have a match maybe
    if (longest_block)
    {      
      if (pending_raw_len)                                  // must output
      {
        ret=1;
        CopyPending(pending_raw_len,walk-pending_raw_len,outbuf,Output+OutSize);
        pending_raw_len=0;
      }
      // now, output copy block
      intp match_of=longest_block->dataptr-lastmatchend;
      intp nremaining=OutSize-(outbuf-Output);
      
      if (match_of)
        ret=1;
//        printf("copy from %x to %x len=%d\n", match_of,outbuf-Output,longest);
      if (longest>127)
      {
        // use really long encoding
        if (nremaining<5)
          Fail("diff buff needs increase");
        *(outbuf++)=00;
        *(outbuf++)=static_cast<uint8>(longest & 255);
        *(outbuf++)=static_cast<uint8>((longest>>8) & 255);
        *(outbuf++)=static_cast<uint8>(match_of & 255);
        *(outbuf++)=static_cast<uint8>((match_of>>8) & 255);
        
      }
      else
      {
        if ((match_of>=-128) && (match_of<128))
        {
          if (nremaining<2)
            Fail("diff buff needs increase");
          *(outbuf++)=static_cast<uint8>(128+longest);
          *(outbuf++)=static_cast<uint8>(match_of&255);
        }
        else
        {
          // use long encoding
          if (nremaining<4)
            Fail("diff buff needs increase");
          *(outbuf++)=0x80;          
          *(outbuf++)=static_cast<uint8>(longest);
          *(outbuf++)=static_cast<uint8>(match_of & 255);
          *(outbuf++)=static_cast<uint8>((match_of>>8) & 255);
        }
      }
      lastmatchend=longest_block->dataptr+longest;
      walk+=longest;
    }
    else
    {
      walk++;
      pending_raw_len++;
    }
  }
  // now, flush pending raw copy
  if (pending_raw_len)                                  // must output
  {
    ret=1;
    CopyPending(pending_raw_len,walk-pending_raw_len,outbuf,Output+OutSize);
  }
  delete[] HashedMatches;
  delete[] Blocks;
  DiffListSize=outbuf-Output;
  return ret;
}


int FindDiffs(uint8 const *NewBlock, uint8 const *OldBlock,
               intp NewSize, intp OldSize, intp &DiffListSize,uint8 *Output,uint32 OutSize)
{
  
  int ret=0;
  if (OldSize!=NewSize)
    ret=1;
  // first, build the hash table
  BlockPtr *HashedMatches[65536];
  BitwiseClear(HashedMatches);
  BlockPtr *Blocks=nullptr;
  if (OldSize)
    Blocks=new BlockPtr[OldSize];
  BlockPtr *FreeList=Blocks;
  // now, build the hash table
  uint8 const *walk=OldBlock;
  if (OldBlock && OldSize)
    while((walk-OldBlock)<(OldSize-MIN_MATCH_LEN)) // dimhotepus: no out-of-range pointer when OldSize < MIN_MATCH_LEN
    {
      uint16 hash1=static_cast<uint16>( S1_Load16( walk ) + S1_Load16( walk + 4 ) );
      BlockPtr *newnode=FreeList;
      FreeList++;
      newnode->dataptr=walk;
      AddToHead(HashedMatches[hash1],newnode);
      walk++;
    }
  else
    ret=1;
  // now, we have the hash table which may be used to search. begin the output step
  intp pending_raw_len=0;
  walk=NewBlock;
  uint8 *outbuf=Output;
  uint8 const *lastmatchend=OldBlock;
  while(walk<NewBlock+NewSize)
  {
    intp longest=0;
    BlockPtr *longest_block=nullptr;
    if ((walk-NewBlock)<(NewSize-MIN_MATCH_LEN)) // dimhotepus: no out-of-range pointer when NewSize < MIN_MATCH_LEN
    {
      // check for a match
      uint16 hash1=static_cast<uint16>( S1_Load16( walk ) + S1_Load16( walk + 4 ) );
      // now, find the longest match in the hash table. If we find one >MIN_MATCH_LEN, take it
      for(BlockPtr *b=HashedMatches[hash1];b;b=b->Next)
      {
        // find the match length
        intp match_of=b->dataptr-lastmatchend;
        if ((match_of>-32768) && (match_of<32767))
        {
          intp max_mlength=min((intp)65535,((intp)OldBlock+OldSize-(intp)b->dataptr));
          max_mlength=min(max_mlength,((intp)NewBlock+NewSize-(intp)walk));
          intp i;
		  for(i=0;i<max_mlength;i++)
            if (walk[i]!=b->dataptr[i])
              break;
          if ((i>MIN_MATCH_LEN) && (i>longest))
          {
            longest=i;
            longest_block=b;
          }
        }
      }
    }
    // now, we have a match maybe
    if (longest_block)
    {
      if (pending_raw_len)                                  // must output
      {
        ret=1;
        CopyPending(pending_raw_len,walk-pending_raw_len,outbuf,Output+OutSize);
        pending_raw_len=0;
      }
      // now, output copy block
      intp match_of=longest_block->dataptr-lastmatchend;
      intp nremaining=OutSize-(outbuf-Output);
      if (match_of)
        ret=1;
      if (longest>127)
      {
        // use really long encoding
        if (nremaining<5)
          Fail("diff buff needs increase");
        *(outbuf++)=00;
        *(outbuf++)=static_cast<uint8>(longest & 255);
        *(outbuf++)=static_cast<uint8>((longest>>8) & 255);
        *(outbuf++)=static_cast<uint8>(match_of & 255);
        *(outbuf++)=static_cast<uint8>((match_of>>8) & 255);
      }
      else
      {
        if ((match_of>=-128) && (match_of<128))
        {
          if (nremaining<2)
            Fail("diff buff needs increase");
          *(outbuf++)=static_cast<uint8>(128+longest);
          *(outbuf++)=static_cast<uint8>(match_of&255);
        }
        else
        {
          // use long encoding
          if (nremaining<4)
            Fail("diff buff needs increase");
          *(outbuf++)=0x80;
          *(outbuf++)=static_cast<uint8>(longest);
          *(outbuf++)=static_cast<uint8>(match_of & 255);
          *(outbuf++)=static_cast<uint8>((match_of>>8) & 255);
        }
      }
      lastmatchend=longest_block->dataptr+longest;
      walk+=longest;
    }
    else
    {
      walk++;
      pending_raw_len++;
    }
  }
  // now, flush pending raw copy
  if (pending_raw_len)                                  // must output
  {
    ret=1;
    CopyPending(pending_raw_len,walk-pending_raw_len,outbuf,Output+OutSize);
  }
  delete[] Blocks;
  DiffListSize=outbuf-Output;
  return ret;
}


int FindDiffsLowMemory(uint8 const *NewBlock, uint8 const *OldBlock,
                        intp NewSize, intp OldSize, intp &DiffListSize,uint8 *Output,uint32 OutSize)
{
  
  int ret=0;
  if (OldSize!=NewSize)
    ret=1;
  uint8 const *old_data_hash[256];
  BitwiseClear(old_data_hash);
  intp pending_raw_len=0;
  uint8 const *walk=NewBlock;
  uint8 const *oldptr=OldBlock;
  uint8 *outbuf=Output;
  uint8 const *lastmatchend=OldBlock;
  while(walk<NewBlock+NewSize)
  {
    while( (oldptr-OldBlock<walk-NewBlock+40) && (oldptr-OldBlock<OldSize-MIN_MATCH_LEN))
    {
      uint16 hash1=static_cast<uint16>((oldptr[0]+oldptr[1]+oldptr[2]+oldptr[3]) & (std::size(old_data_hash)-1));
      old_data_hash[hash1]=oldptr;
      oldptr++;
    }
    intp longest=0;
    uint8 const *longest_block=nullptr;
    if ((walk-NewBlock)<(NewSize-MIN_MATCH_LEN)) // dimhotepus: no out-of-range pointer when NewSize < MIN_MATCH_LEN
    {
      // check for a match
      uint16 hash1=static_cast<uint16>((walk[0]+walk[1]+walk[2]+walk[3]) & (std::size(old_data_hash)-1));
      if (old_data_hash[hash1])
      {
        intp max_bytes_to_compare=min(NewBlock+NewSize-walk,OldBlock+OldSize-old_data_hash[hash1]);
        intp nmatches;
		for(nmatches=0;nmatches<max_bytes_to_compare;nmatches++)
          if (walk[nmatches]!=old_data_hash[hash1][nmatches])
            break;
        if (nmatches>MIN_MATCH_LEN)
        {
          longest_block=old_data_hash[hash1];
          longest=nmatches;
        }
      }
    }
    // now, we have a match maybe
    if (longest_block)
    {
      if (pending_raw_len)                                  // must output
      {
        ret=1;
        CopyPending(pending_raw_len,walk-pending_raw_len,outbuf,Output+OutSize);
        pending_raw_len=0;
      }
      // now, output copy block
      intp match_of=longest_block-lastmatchend;
      intp nremaining=OutSize-(outbuf-Output);
      if (match_of)
        ret=1;
      if (longest>127)
      {
        // use really long encoding
        if (nremaining<5)
          Fail("diff buff needs increase");
        *(outbuf++)=00;
        *(outbuf++)=static_cast<uint8>(longest & 255);
        *(outbuf++)=static_cast<uint8>((longest>>8) & 255);
        *(outbuf++)=static_cast<uint8>(match_of & 255);
        *(outbuf++)=static_cast<uint8>((match_of>>8) & 255);
      }
      else
      {
        if ((match_of>=-128) && (match_of<128))
        {
          if (nremaining<2)
            Fail("diff buff needs increase");
          *(outbuf++)=static_cast<uint8>(128+longest);
          *(outbuf++)=static_cast<uint8>(match_of&255);
        }
        else
        {
          // use long encoding
          if (nremaining<4)
            Fail("diff buff needs increase");
          *(outbuf++)=0x80;
          *(outbuf++)=static_cast<uint8>(longest);
          *(outbuf++)=static_cast<uint8>(match_of & 255);
          *(outbuf++)=static_cast<uint8>((match_of>>8) & 255);
        }
      }
      lastmatchend=longest_block+longest;
      walk+=longest;
    }
    else
    {
      walk++;
      pending_raw_len++;
    }
  }
  // now, flush pending raw copy
  if (pending_raw_len)                                  // must output
  {
    ret=1;
    CopyPending(pending_raw_len,walk-pending_raw_len,outbuf,Output+OutSize);
  }
  DiffListSize=outbuf-Output;
  return ret;
}


