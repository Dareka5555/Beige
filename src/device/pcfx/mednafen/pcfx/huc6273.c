/* Mednafen - Multi-system Emulator
 *
 * HuC6273 ("Aurora"), the 3D chip of the PC-FXGA: geometry, lighting, a pixel
 * engine with texture, fog, shadow and dither, sprites, and its picture, which
 * takes the place of the lower HuC6270 at the HuC6261.  From pcfxemu, whose
 * command parser, transform, rasteriser and timing this keeps; the buffers,
 * the pixel engine, the sprites and the display are rewritten.
 */

#include "pcfx_env.h"
#include "pcfx.h"
#include "huc6273.h"
#include "interrupt.h"
#include <mednafen/state_helpers.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#ifdef HUC6273_TRACE
// Commands and register writes, one a line, to the file HUC_LOG names.
static FILE* TraceFP(void)
{
 static FILE* fp;
 static bool opened;
 if(!opened)
 {
  opened = true;
  if(getenv("HUC_LOG"))
   fp = fopen(getenv("HUC_LOG"), "w");
 }
 return fp;
}
#endif

// Command opcodes.  Header format is OOOO PPPP LLLLLLLL.
enum
{
 OP_NOP                = 0x0,
 OP_TRIANGLE_STRIP     = 0x1,
 OP_TRIANGLE_LIST      = 0x2,
 OP_POLY_LINE          = 0x3,
 OP_LINE_LIST          = 0x4,
 OP_PUT_IMAGE          = 0x6,
 OP_READ_PIXEL         = 0x7,
 OP_WRITE_TE_REGISTERS = 0x8,
 OP_WRITE_PE_REGISTERS = 0x9,
 OP_MISC               = 0xA,
 OP_READ_TE_REGISTERS  = 0xC,
 OP_READ_PE_REGISTERS  = 0xD,
 OP_WRITE_LUT          = 0xE,
 OP_READ_LUT           = 0xF,
};

// Interrupt bits (daifukkat.su's public notes on the chip).
enum
{
 INT_FSY    = 1 << 1,
 INT_OVF    = 1 << 2,
 INT_AFL    = 1 << 3,
 INT_CSE    = 1 << 4,
 INT_AEMP   = 1 << 5,
 INT_PESYNC = 1 << 6,
 INT_CMDONE = 1 << 7,
 INT_SPDONE = 1 << 8,
 INT_TESYNC = 1 << 9,
 INT_RBDONE = 1 << 10,
 INT_VSY    = 1 << 11,
 INT_HSY    = 1 << 12,
 INT_VBL    = 1 << 13,
 INT_HBL    = 1 << 14,
 INT_RHIT   = 1 << 15,
};

// Control register bits.
enum { TE_CTRL_ICM = 1 << 0, TE_CTRL_NNF = 1 << 1, TE_CTRL_BCE = 1 << 2, TE_CTRL_SPEN = 1 << 4, TE_CTRL_LTEN = 1 << 5,
       TE_CTRL_MSH = 1 << 8, TE_CTRL_RJM = 1 << 9 };
enum { PE_CTRL_FLSHC = 1 << 0, PE_CTRL_FLSHI = 1 << 1, PE_CTRL_RFOG = 1 << 2, PE_CTRL_FOG = 1 << 3, PE_CTRL_TLM = 1 << 4,
       PE_CTRL_TLEN = 1 << 5, PE_CTRL_DZD = 1 << 6, PE_CTRL_PES = 1 << 7, PE_CTRL_OLEN = 1 << 8, PE_CTRL_ZCAT = 1 << 9,
       PE_CTRL_C12M = 1 << 10, PE_CTRL_WDM = 1 << 11, PE_CTRL_SDW = 1 << 12, PE_CTRL_RSDW = 1 << 13, PE_CTRL_FWOZ = 1 << 14,
       PE_CTRL_SSFT = 1 << 15 };
enum { DC_HCE = 1 << 7, DC_ASWP = 1 << 8, DC_DTT = 1 << 11, DC_VOD = 1 << 12 };
enum { MISC_NTRM = 1 << 0, MISC_FGST = 1 << 13, MISC_GSTD = 1 << 14, MISC_SEL = 1 << 15 };
// PE target register: RBSEL bit 0 (Read pixel from the
// Z buffer when 1), WBEN[1..0] in bits 2..1 (01 display buffer, 10 Z buffer).
// WBEN gates every display/Z buffer write: primitives, Put image, Fill buffer.
enum { PE_TGT_RBSEL = 1 << 0, PE_TGT_WBEN_D = 1 << 1, PE_TGT_WBEN_Z = 1 << 2 };


static uint16 FIFOControl;
static uint16 CMTBankSelect;
static uint16 CMTStartAddress;
static uint16 CMTByteCount;
static uint16 InterruptMask;
static uint16 InterruptStatus;
static uint16 ReadBack;
static uint16 HorizontalTiming, VerticalTiming;
static uint16 SCTAddress;
static uint16 SpriteControl;
static uint16 CDResult[2];
static uint16 SPWindowX[2];
static uint16 SPWindowY[2];
static uint16 MiscStatus;
static uint16 ErrorStatus;
static uint16 DisplayControl;
static uint16 StatusControl;
static uint16 RasterHit;
static uint16 TECodeControl;
static uint16 TEAddressControl;
static uint16 PixelEngineTest;
static uint16 MemoryTest;
static uint16 Results[16];
static uint16 TE[256];
static uint16 PE[16];
static uint16 LUT[4];      // the overlay plane's colours, 1 to 3

// HuC6273 has an internal matrix unit used heavily by the 3D programs.  The
// command stream generally builds a destination matrix with Misc op A6, then
// copies it to source/object/normal matrices with A8/A9/AA/AB.  Values here
// are kept in the command/native 1.8.7 fixed-point format unless noted.
static int16 MatrixSrc4[16];
static int16 MatrixDst4[16];
static bool ObjectMatrixValid;

// The chip's memory.  Each of the two display buffers is 256 x 256 words of
// 16 bits: the colour in bits 11..0, and four bits that the overlay plane
// (15..14), the collision flags (15..12), the drawn flags of the hidden clear
// (13..12) and the dither pattern (15..13) share.  The Z buffer is 16 bits
// deep, 0x0000 the farthest and 0xFFFF the nearest.  The texture memory is
// 9 bits wide, 16 banks of 256 x 256; command macros and sprite tables live
// in the low 8 bits of it, two addresses a word.
//
// There are three display buffers here where the chip has two: a command is
// carried out as it arrives, so the next picture may be started while the
// last one still waits for the swap.
enum { BUF_SIZE = 256 * 256, TEX_W = 256, TEX_H = 256, TEX_BANKS = 16 };
static uint16 DispBuffer[3][BUF_SIZE];
static uint16 ZBuffer[BUF_SIZE];
static uint16 Texture[TEX_BANKS][BUF_SIZE];
static int32 FrontBuffer;     // on show
static int32 PendingBuffer;   // finished, waiting for the swap
static int32 DrawBuffer;      // being drawn
static uint8 FrontID;         // which of the chip's two buffers is the front one once the swap is done
// The display control register, and the WDM, C12M and OLEN bits of PE
// control, take effect with a swap: their values for the picture being drawn
// (and for the one that waits), and for the one on show.
static uint16 DrawMode, ShowMode;
static uint16 CurDisplay, ShowDisplay;
static bool ClearDue;         // the new back buffer is still to be cleared
static uint8 FrameCount;      // vertical blanks since the last frame sync
static bool Halted;           // after an automatic swap, until a soft restart
static uint16 CurLine;        // horizontal syncs since the vertical one
static uint16 ShowVTiming;    // vertical timing, taken over at the vertical sync
static bool BlankSeen;        // this field's vertical blank has begun
static uint64 ClearUntil, CMTUntil;
// 12-bit colour words to 9 bits and back, by the I-C mask.
static uint16 PackTable[0x1000], UnpackTable[0x200];

static bool SwapPending;
// The pending swap waits for Vblank (PE frame control SWV=1).
static bool SwapPendingVsync;
// From a swap command until the swap is done, the
// memory controller holds Busy.  Only the PE frame control register and
// buffer memory accesses wait on it, so a dummy swap or a drawing command
// issued in that period stalls the PE until the swap.  While stalled, PE sync
// completions are held here and posted when the swap happens (programs'
// "swap, dummy swap, PE sync, wait" sequence relies on this).
static bool PEStalled;
static uint16 HeldPEBits;

// ---------------------------------------------------------------------------
// Command timing.  The chip's drawing rates are about
// 100,000 triangles per second (a triangle strip transforms one new vertex per
// triangle; a list transforms three and is slower), about 5 M
// pixels per second for Z-compared or texture-mapped 3D pixels, and about
// 10 M pixels per second for 3D pixels without Z compare and for 2D pixels.
// The emulator still draws every command at once.  What is timed is when the
// hardware would report the work done (TE sync, PE sync, read back done, FIFO
// almost empty, sprite done, command macro done, the busy bits in Misc
// status) and when a Vblank swap can happen.  Software that waits on those,
// to read matrix results after a TE sync, or for the swap, then runs at the hardware's pace.
//
// Times are V810 cycles (21.47727 MHz) since power on.  Choices made
// here: the TE (vertices) and the PE (pixels) work in parallel on a command,
// a command's pixels cannot finish before its vertices, matrix operations and
// register writes cost nothing, and the buffer clear after a swap (Display
// control BCM) runs at the 2D pixel rate.
//
// Lit vertices (TE control LTEN, primitives with normals) are slower than
// the maximum rate, by an unknown amount.  HUC_CYC_PER_LIT_VERTEX
// is fitted to videos of two programs on a real PC-FXGA.  BULLY OFF: the
// title loop runs every 2nd Vblank and all three race rounds every 4th; with
// 215 cycles round 3 runs partly every 3rd Vblank.  Same Game FX: its
// title intro (letter grid to "PUSH RUN BUTTON") takes 20.0 s; 300 cycles
// stretch it to 21.4 s, 270 to 20.6 s.  Of the values measured, 225 to 260
// cycles reproduce all of these; 240 (about 11 us, 89,500 lit vertices per
// second) is inside that range.
// ---------------------------------------------------------------------------
enum { HUC_CYC_PER_VERTEX = 215,              // 21.47727 MHz / 100,000
       HUC_CYC_PER_LIT_VERTEX = 240 };        // fitted, see above
#define HUC_CYC_PER_PX_SLOW_X1000 4295         // 21.47727 MHz / 5 M, x1000
#define HUC_CYC_PER_PX_FAST_X1000 2148         // 21.47727 MHz / 10 M, x1000
static uint64 TimeBase;       // cycles before the current emulated frame
static uint32 TimeNowTS;      // current V810 timestamp within the frame
static uint64 TEFree, PEFree, SPFree;
static uint64 SwapReadyTime;
static uint64 CntVerts, CntPxSlow, CntPxFast;
static bool InCommand;
static uint16 CmdBits;
enum { TIMED_BITS = 6, TIMED_QLEN = 1024 };
static const uint16 TimedBit[TIMED_BITS] = { INT_AEMP, INT_PESYNC, INT_TESYNC, INT_RBDONE, INT_SPDONE, INT_CMDONE };
static uint64 TimedQ[TIMED_BITS][TIMED_QLEN];
static uint32 TimedHead[TIMED_BITS], TimedCount[TIMED_BITS];

// Command FIFO fill: 32 words deep; the
// status register reads back the number of free words (AFW).  A command's
// words are counted as in the FIFO until the TE has taken them: all of them
// before the TE starts on it, then in proportion until it is done.  Software
// checks AFW before each write, so it waits
// while the TE is behind.  (Words of a command still being written are not
// counted.)
enum { FIFO_DEPTH = 32, FIFOQ_LEN = 64 };
static uint64 FifoQStart[FIFOQ_LEN], FifoQEnd[FIFOQ_LEN];
static uint32 FifoQWords[FIFOQ_LEN];
static uint32 FifoQHead, FifoQCount;

static inline uint64 HucNow(void) { return TimeBase + TimeNowTS; }
static inline uint64 HucMax(uint64 a, uint64 b) { return a > b ? a : b; }

static uint16 PendingFIFO[0x200];
static uint32 PendingFIFOCountLive;

static inline int huc_min_int(int a, int b) { return a < b ? a : b; }
static inline int huc_max_int(int a, int b) { return a > b ? a : b; }
static inline void huc_swap_int(int *a, int *b) { int t = *a; *a = *b; *b = t; }

static inline bool PendingFIFOEmpty(void) { return PendingFIFOCountLive == 0; }
static inline void PendingFIFOPopFrontN(uint32 count)
{
 if(count >= PendingFIFOCountLive)
 {
  PendingFIFOCountLive = 0;
  return;
 }
 memmove(PendingFIFO, PendingFIFO + count, (PendingFIFOCountLive - count) * sizeof(PendingFIFO[0]));
 PendingFIFOCountLive -= count;
}
static inline void PendingFIFOPush(uint16 v)
{
 if(PendingFIFOCountLive < (uint32)(sizeof(PendingFIFO) / sizeof(PendingFIFO[0])))
  PendingFIFO[PendingFIFOCountLive++] = v;
 else
  InterruptStatus |= INT_OVF;
}

// Post every timed completion that is due by 'now'.
static void TimedPost(uint64 now)
{
 for(int b = 0; b < TIMED_BITS; b++)
 {
  while(TimedCount[b] && TimedQ[b][TimedHead[b]] <= now)
  {
   InterruptStatus |= TimedBit[b];
   TimedHead[b] = (TimedHead[b] + 1) % TIMED_QLEN;
   TimedCount[b]--;
  }
 }
}

// Post 'bits' at time 'due'.  Bits without timing are posted at once.  Each
// unit finishes its work in order, so each queue stays in time order.
static void TimedSchedule(uint16 bits, uint64 due, uint64 now)
{
 for(int b = 0; b < TIMED_BITS; b++)
 {
  if(!(bits & TimedBit[b]))
   continue;
  bits &= ~TimedBit[b];
  if(TimedCount[b])
  {
   const uint32 last = (TimedHead[b] + TimedCount[b] - 1) % TIMED_QLEN;
   if(due < TimedQ[b][last])
    due = TimedQ[b][last];
   if(TimedCount[b] == TIMED_QLEN)
   {
    TimedQ[b][last] = due;
    continue;
   }
  }
  else if(due <= now)
  {
   InterruptStatus |= TimedBit[b];
   continue;
  }
  TimedQ[b][(TimedHead[b] + TimedCount[b]) % TIMED_QLEN] = due;
  TimedCount[b]++;
 }
 InterruptStatus |= bits;
}

static uint32 FifoAvailable(uint64 now)
{
 while(FifoQCount && FifoQEnd[FifoQHead] <= now)
 {
  FifoQHead = (FifoQHead + 1) % FIFOQ_LEN;
  FifoQCount--;
 }
 uint64 used = 0;
 for(uint32 i = 0; i < FifoQCount; i++)
 {
  const uint32 k = (FifoQHead + i) % FIFOQ_LEN;
  if(now < FifoQStart[k] || FifoQEnd[k] <= FifoQStart[k])
   used += FifoQWords[k];
  else
   used += (FifoQWords[k] * (FifoQEnd[k] - now) + (FifoQEnd[k] - FifoQStart[k]) - 1) / (FifoQEnd[k] - FifoQStart[k]);
  if(used >= FIFO_DEPTH)
   return 0;
 }
 return FIFO_DEPTH - (uint32)used;
}

static void FifoQPush(uint64 start, uint64 end, uint32 words)
{
 if(FifoQCount == FIFOQ_LEN)
 {
  FifoQHead = (FifoQHead + 1) % FIFOQ_LEN;
  FifoQCount--;
 }
 const uint32 k = (FifoQHead + FifoQCount) % FIFOQ_LEN;
 FifoQStart[k] = start;
 FifoQEnd[k] = end;
 FifoQWords[k] = words;
 FifoQCount++;
}

static inline uint64 PixelCycles(uint64 slow, uint64 fast)
{
 return (slow * HUC_CYC_PER_PX_SLOW_X1000 + fast * HUC_CYC_PER_PX_FAST_X1000) / 1000;
}

// Reset or soft restart: every unit goes idle and pending completions go.
static void TimingIdle(void)
{
 const uint64 now = HucNow();
 TEFree = PEFree = SPFree = now;
 SwapReadyTime = 0;
 memset(TimedHead, 0, sizeof(TimedHead));
 memset(TimedCount, 0, sizeof(TimedCount));
 FifoQHead = FifoQCount = 0;
 InCommand = false;
 CmdBits = 0;
}

void HuC6273_SetTime(uint32 ts)
{
 TimeNowTS = ts;
}

void HuC6273_EndFrame(uint32 ts_end)
{
 TimeBase += ts_end;
 TimeNowTS = 0;
}


// The chip's interrupt: on while a status bit whose mask bit is set is up.
static bool IRQOn;

static int32 IRQUpdate(void)
{
 const bool on = (InterruptStatus & InterruptMask) != 0;
 uint64 next = UINT64_MAX;
 if(on != IRQOn)
 {
  IRQOn = on;
  PCFXIRQ_Assert(PCFXIRQ_SOURCE_HUC6273, on);
 }
 if(!on && InterruptMask)
  for(int b = 0; b < TIMED_BITS; b++)
   if((InterruptMask & TimedBit[b]) && TimedCount[b] && TimedQ[b][TimedHead[b]] < next)
    next = TimedQ[b][TimedHead[b]];
 if(next == UINT64_MAX)
  return PCFX_EVENT_NONONO;
 // Far ahead: look again in a while.
 next -= TimeBase;
 return (next > TimeNowTS + 1000000u) ? (int32)(TimeNowTS + 1000000u) : (int32)HucMax(next, TimeNowTS + 1);
}

int32 HuC6273_Update(int32 timestamp)
{
 TimeNowTS = timestamp;
 TimedPost(HucNow());
 return IRQUpdate();
}

// After anything that changes the status, the mask or what is to come.
static void IRQChanged(void)
{
 if(InterruptMask || IRQOn)
  PCFX_SetEvent(PCFX_EVENT_HUC6273, IRQUpdate());
}

extern MDFN_Pixel FXVCE_GetPaletteNative(uint16 index);
static void Complete(uint16 bits);

static inline int16 S16(uint16 v) { return (int16)v; }
static inline uint16 Clamp16(int v) { return (uint16)(v < 0 ? 0 : (v > 0xFFFF ? 0xFFFF : v)); }

static void MatrixIdentity(int16 m[16])
{
 memset(m, 0, sizeof(int16) * 16);
 m[0] = m[5] = m[10] = m[15] = 0x0080;
}

// HuC6273 matrix unit:
//  - 16-bit multiplier, 32-bit accumulator.
//  - 1.0.15 ops: the low 15 bits of the accumulated sum are truncated.
//  - 1.8.7 ops: the low 7 fraction bits and the top 8 integer bits are
//    truncated, with no overflow detection (the result wraps to 16 bits).
//  - Mdst = Mcmd . Msrc for 4x4 and 3x3 ops (command matrix on the left).
//  - 3x3 ops occupy the upper-left 3x3 of the 4x4 register grid (programs read
//    them back from result regs 0,1,2,4,5,6,8,9,10).
static void MatrixOp(const int16 cmd[16], const int16 src[16], int16 dst[16], int dim, int shift)
{
 int16 r[16];
 memcpy(r, dst, sizeof(r));
 for(int row = 0; row < dim; row++)
  for(int col = 0; col < dim; col++)
  {
   uint32 v = 0; // wraps, like the accumulator
   for(int k = 0; k < dim; k++)
    v += (uint32)((int32)cmd[row * 4 + k] * (int32)src[k * 4 + col]);
   r[row * 4 + col] = (int16)(uint16)((int32)v >> shift);
  }
 memcpy(dst, r, sizeof(r));
}

// 3x1 op (1.0.15): Mdst[3] = Msrc[3][3] . Mcmd[3].  The vector lives in
// column 0 of the register grid (programs read it back from result regs 0,4,8).
static void MatrixVecOp(const int16 vec[3], const int16 src[16], int16 dst[16])
{
 for(int row = 0; row < 3; row++)
 {
  uint32 v = 0;
  for(int k = 0; k < 3; k++)
   v += (uint32)((int32)src[row * 4 + k] * (int32)vec[k]);
  dst[row * 4] = (int16)(uint16)((int32)v >> 15);
 }
}

static void CopyMatrixToTEObject(const int16 m[16])
{
 const uint8 a[16] = {2,4,12,14,16,20,22,30,32,34,38,40,48,50,52,54};
 for(int i = 0; i < 16; i++)
  TE[a[i]] = (uint16)m[i];
 ObjectMatrixValid = true;
}

static void CopyMatrixToTESource(const int16 m[16])
{
 const uint8 a[16] = {97,99,101,103,105,107,109,111,113,115,117,119,121,123,125,127};
 for(int i = 0; i < 16; i++)
  TE[a[i]] = (uint16)m[i];
}

static int32 Matrix187Raw(uint8 addr, int32 def)
{
 if(!ObjectMatrixValid)
  return def;
 return (int32)S16(TE[addr]);
}

// Where a display position lies in the buffers.  The 320 x 200 mode puts the
// 64 columns past 255 below the first 200 lines, four lines to a line.
static inline uint32 BufAddr(int x, int y)
{
 if(x < 256)
  return ((uint32)y << 8) | (uint32)x;
 return ((uint32)(((y >> 2) + 200) & 0xFF) << 8) | (uint32)((x - 256) + ((y & 3) << 6));
}

static inline int BufWidth(void) { return (DrawMode & PE_CTRL_WDM) ? 320 : 256; }
static inline int BufHeight(void) { return (DrawMode & PE_CTRL_WDM) ? 200 : 256; }

static void BuildICTables(void)
{
 const uint16 mask = PE[7] & 0x0FFF;
 memset(UnpackTable, 0, sizeof(UnpackTable));
 for(int v = 0; v < 0x1000; v++)
 {
  uint16 out = 0;
  int ob = 0;
  for(int b = 0; b < 12; b++)
   if(mask & (1U << b))
   {
    if(v & (1U << b))
     out |= 1U << ob;
    ob++;
   }
  PackTable[v] = out & 0x1FF;
  if(!(v & ~mask))
   UnpackTable[out & 0x1FF] = (uint16)v;
 }
}

// Between the 12 bits of the display buffer and the 9 of the texture memory
// and of the palette.  C12M=1 turns the packing off.
static inline uint16 PackColour(uint16 v, uint16 mode) { return (mode & PE_CTRL_C12M) ? (v & 0x1FF) : PackTable[v & 0xFFF]; }
static inline uint16 UnpackColour(uint16 t) { return (DrawMode & PE_CTRL_C12M) ? (t & 0x1FF) : UnpackTable[t & 0x1FF]; }

// A 16-bit word of a table in the texture memory, from its even address.
// Tables may run on into the next bank.
static uint16 ReadTableWord(int bank, uint32 addr)
{
 const uint16* t = Texture[(bank + (addr >> 16)) & (TEX_BANKS - 1)];
 addr &= 0xFFFE;
 return (uint16)((t[addr] & 0xFF) | ((t[addr + 1] & 0xFF) << 8));
}

// The place in the texture memory that the clear from a texture, or the copy
// to it, uses for a display position; -1 when it is outside the bank group.
// Banks lie in groups of 4 x 2.
static int32 ClearTexel(int x, int y)
{
 const int w = BufWidth(), h = BufHeight();
 const int nx = ((PE[11] >> 13) & 3) == 1 ? 1 : ((PE[11] >> 13) & 3) == 2 ? 2 : 4;
 const int ny = (PE[12] & 0x2000) ? 1 : 2;
 const int bank = PE[9] & (TEX_BANKS - 1);
 const int sx = x + (PE[11] & 0x1FF), sy = y + (PE[12] & 0xFF);
 int col = (bank & (nx - 1)) + sx / w;
 int row = ((bank >> 2) & (ny - 1)) + sy / h;
 if((col >= nx && !(PE[11] & 0x8000)) || (row >= ny && !(PE[12] & 0x8000)))
  return -1;
 col = (bank & 3 & ~(nx - 1)) + col % nx;
 row = ((bank >> 2) & 1 & ~(ny - 1)) + row % ny;
 return (int32)((((bank & ~7) | (row << 2) | col) << 16) | BufAddr(sx % w, sy % h));
}

static inline uint16* TexelAt(int32 a) { return &Texture[a >> 16][a & 0xFFFF]; }

static inline uint16 WithI(uint16 c, int i)
{
 return (uint16)((c & 0x003F) | ((i < 0 ? 0 : i > 0x3F ? 0x3F : i) << 6));
}

// What happens to the new back buffer after a swap.
static void ClearBackBuffer(uint16 control)
{
 uint16* d = DispBuffer[DrawBuffer];
 const int mode = (control >> 9) & 3;
 const uint16 mask = PE[10], colour = PE[6];
 const int w = BufWidth(), h = BufHeight();

 if((control & DC_DTT) && mode != 2)
  for(int y = 0; y < h; y++)
   for(int x = 0; x < w; x++)
   {
    const int32 a = ClearTexel(x, y);
    if(a >= 0)
     *TexelAt(a) = PackColour(d[BufAddr(x, y)], DrawMode);
   }

 // Hidden clear: on the chip the pixels are marked as not drawn while they
 // are read out to the screen; such a pixel shows the clear colour and passes
 // any Z compare.  So it costs no time.
 if(control & DC_HCE)
  for(int i = 0; i < BUF_SIZE; i++)
  {
   d[i] = (uint16)((((d[i] & ~mask) | (colour & mask)) & 0xC000) | (colour & 0x0FFF));
   ZBuffer[i] = 0;
  }

 if(mode == 1)
  for(int i = 0; i < BUF_SIZE; i++)
   d[i] = (uint16)((d[i] & ~mask) | (colour & mask));
 else if(mode == 2)
 {
  const int shift = (PE[9] >> 8) & 3;
  for(int y = 0; y < h; y++)
   for(int x = 0; x < w; x++)
   {
    const int32 a = ClearTexel(x, y);
    uint16* p = &d[BufAddr(x, y)];
    uint16 v = colour & 0x0FFF;
    if(a >= 0)
    {
     v = UnpackColour(*TexelAt(a));
     if(shift)
      v = WithI(v, shift == 3 ? (v >> 6) << 1 : (v >> 6) >> shift);
    }
    v |= colour & 0xF000;
    *p = (uint16)((*p & ~mask) | (v & mask));
   }
 }
 if(mode == 1 || mode == 2)
  for(int i = 0; i < BUF_SIZE; i++)
   ZBuffer[i] = PE[4];
}

// Everything in the buffers goes to zero: power on only.
static void ClearMemory(void)
{
 memset(DispBuffer, 0, sizeof(DispBuffer));
 memset(ZBuffer, 0, sizeof(ZBuffer));
 memset(Texture, 0, sizeof(Texture));
}

// The part of a swap that waits for it on the chip, done at the swap or when
// the next picture is begun before it: register writes after the swap command
// still count for the clear.
static void FinishSwap(void)
{
 if(!ClearDue)
  return;
 ClearDue = false;
 DrawMode = PE[3];
 CurDisplay = DisplayControl;
 ClearBackBuffer(DisplayControl);
}

static void RequestBufferSwap(uint16 frame_control)
{
 const int bsl = (frame_control >> 1) & 3;
 FinishSwap();

 if(bsl == 2 || bsl == !FrontID)
 {
  // The buffers change places.  The one the chip draws into next is the one
  // on show, which has to stay as it is until the swap: go on in a copy.
  const int t = DrawBuffer;
  const int shown = SwapPending ? PendingBuffer : FrontBuffer;
  DrawBuffer = PendingBuffer;
  PendingBuffer = t;
  if(DrawBuffer != shown)
   memcpy(DispBuffer[DrawBuffer], DispBuffer[shown], sizeof(DispBuffer[0]));
  FrontID = !FrontID;
 }
 else if(!SwapPending)
  memcpy(DispBuffer[PendingBuffer], DispBuffer[FrontBuffer], sizeof(DispBuffer[0]));

 ClearDue = true;
 SwapPending = true;
 SwapPendingVsync = (frame_control & 0x0008) != 0;
 // The swap waits for the drawing issued before it.
 SwapReadyTime = HucMax(HucMax(TEFree, PEFree), HucNow());
}

static void ApplyPendingSwap(uint64 now)
{
 const int old_front = FrontBuffer;
 FinishSwap();
 FrontBuffer = PendingBuffer;
 PendingBuffer = old_front;
 ShowMode = DrawMode;
 ShowDisplay = CurDisplay;
 SwapPending = false;
 SwapPendingVsync = false;
 // The buffer clear after the swap keeps the memory busy before the PE can
 // go on.  Hidden clear (HCE) does not change this clear.
 uint64 resume = HucMax(PEFree, now);
 if((ShowDisplay >> 9) & 3)
  resume += PixelCycles(0, (uint64)256 * 240);
 ClearUntil = resume;
 PEFree = resume;
 // The swap is done: Busy drops and a stalled PE carries on.
 if(PEStalled)
 {
  PEStalled = false;
  TimedSchedule(HeldPEBits, PEFree, now);
  HeldPEBits = 0;
 }
}

// The vertical blank begins: swaps, and the frame sync every FSC of them.
static void VerticalBlank(uint64 now)
{
 const int count = (ShowDisplay & 0x3F) ? (ShowDisplay & 0x3F) : 64;
 InterruptStatus |= INT_VBL;
 // A Vblank swap happens at the first Vblank after the drawing issued before
 // it is done.
 if(SwapPending && SwapReadyTime <= now)
  ApplyPendingSwap(now);
 if(++FrameCount >= count)
 {
  FrameCount = 0;
  InterruptStatus |= INT_FSY;
  if(ShowDisplay & DC_ASWP)
  {
   // Automatic swap: whatever is being drawn stops, the buffers are
   // swapped, and the units rest until a soft restart.
   TimingIdle();
   if(!SwapPending)
    RequestBufferSwap(PE[5]);
   ApplyPendingSwap(now);
   Halted = true;
   PendingFIFOCountLive = 0;
   PEStalled = false;
   HeldPEBits = 0;
  }
 }
}

// At every horizontal sync; line counts them from the vertical one.
void HuC6273_HSync(uint32 ts, int line)
{
#ifdef HUC6273_TRACE
 if(line == 0 && TraceFP()) fprintf(TraceFP(), "FRAME\n");
#endif
 TimeNowTS = ts;
 const uint64 now = HucNow();
 TimedPost(now);
 CurLine = (uint16)line;
 if(line == 0)
 {
  InterruptStatus |= INT_VSY;
  if(!BlankSeen)
   VerticalBlank(now);
  BlankSeen = false;
  ShowVTiming = VerticalTiming;
 }
 else
 {
  if(line == (ShowVTiming >> 7) && !BlankSeen)
  {
   BlankSeen = true;
   VerticalBlank(now);
  }
  if(line == (RasterHit & 0x1FF))
   InterruptStatus |= INT_RHIT;
 }
 if(SwapPending && !SwapPendingVsync && SwapReadyTime <= now)
  ApplyPendingSwap(now);
 InterruptStatus |= INT_HSY | INT_HBL;
 IRQChanged();
}

typedef struct Vtx
{
 // Clip-space position: [x' y' z' W] = Mobj . [x y z 1] (column-vector convention,
 // perspective term in object_matrix[3][2]).
 float cx, cy, cz, cw;
 // Device coordinates (window scale applied) and normalised screen Z (z'/W).
 float fsx, fsy;
 int sx, sy;
 float zs;
 int32 zi;
 float raw_x, raw_y, raw_z;
 uint16 color;
 float u, v;
 float shade;
 float nx, ny, nz;
 float src_nx, src_ny, src_nz;
 bool normal_valid;
 bool src_normal_valid;
} Vtx;

typedef enum
{
 CULL_PROJECTED_AREA,
 CULL_TRANSFORMED_NORMAL,
} CullMode;

// TE default colour register: only the low 12 bits
// are valid (software is to write 0 to the upper four; the register does not
// hold them, see the TE writes).  0 is an ordinary colour; reset loads 0x0FFF.
static inline uint16 DefaultColor(void)
{
 return TE[90] & 0x0FFF;
}

static inline int TEWin(uint8 addr)
{
 return (int)S16(TE[addr]);
}

// Window scale: xd = scx * xs + trx, yd = scy * ys + try.
static void VtxFinishProjection(Vtx* v)
{
 const int sx_scale = TEWin(75);
 const int sx_trans = TEWin(77);
 const int sy_scale = TEWin(79);
 const int sy_trans = TEWin(81);
 const float w = v->cw;
 const float xs = v->cx / w;
 const float ys = v->cy / w;
 v->zs = v->cz / w;
 v->fsx = xs * sx_scale + sx_trans;
 v->fsy = ys * sy_scale + sy_trans;
 v->sx = (int)lrintf(v->fsx);
 v->sy = (int)lrintf(v->fsy);
 // Device Z, zd = 65536 x zs + 65535, 0..65535 for the
 // Z clip range -1 < zs <= 0 that is rasterised (rounding at zs near -1
 // would give -1; the Z buffer holds 16 bits).
 int32 zd = (int32)lrintf(v->zs * 65536.0f) + 65535;
 v->zi = zd < 0 ? 0 : (zd > 0xFFFF ? 0xFFFF : zd);
}

static void ProjectVertex(Vtx* out, uint16 xw, uint16 yw, uint16 zw, uint16 color, uint16 u, uint16 v)
{
 CntVerts++;
 const int32 ivx = S16(xw), ivy = S16(yw), ivz = S16(zw);
 out->raw_x = (float)ivx / 32768.0f;
 out->raw_y = (float)ivy / 32768.0f;
 out->raw_z = (float)ivz / 32768.0f;

 // Transform: the object matrix is 1.8.7
 // and the vertex 1.0.15.  The format of the result is not known:
 // x', y', z', W.  It is taken here as 1.8.7, the matrix format: each sum of
 // products is rounded (half adds 1, then floor) and its low 15 bits
 // dropped.  The sum is kept in 64 bits; an overflow of the chip's own
 // accumulator, or a wrap of the result at 16 bits, is not modelled.  Before
 // any object matrix is loaded the identity is used, so those vertices are
 // also cut to 7 fraction bits.
 // The precision matters where surfaces lie very close together.  On
 // BULLY OFF's first opponent car (the canopy over the fin root, the wheel
 // hubs inside the body, the nose) it decides which surface passes the Z
 // compare.  At 1.8.7 the car shows marks the PC-FXGA video shows during the
 // round 1 approach (dark slits and outlines on the front wheels, the hub
 // rings on the middle of the body, a dark hole in the nose); in full float
 // precision none of these appear.  The matrix unit's own ops truncate;
 // truncating here too puts the rear wheel's hub in front of its tire in
 // side views, which the video does not show, so this rounds.
 // Object matrix register layout: rows are not contiguous.
 const uint8 maddr[4][4] = { { 2, 4, 12, 14 }, { 16, 20, 22, 30 }, { 32, 34, 38, 40 }, { 48, 50, 52, 54 } };
 float clip[4];
 for(int r = 0; r < 4; r++)
 {
  const int64 acc = (int64)Matrix187Raw(maddr[r][0], r == 0 ? 0x80 : 0) * ivx +
                    (int64)Matrix187Raw(maddr[r][1], r == 1 ? 0x80 : 0) * ivy +
                    (int64)Matrix187Raw(maddr[r][2], r == 2 ? 0x80 : 0) * ivz +
                    (int64)Matrix187Raw(maddr[r][3], r == 3 ? 0x80 : 0) * 32768;
  clip[r] = (float)((acc + (1 << 14)) >> 15) / 128.0f;
 }
 out->cx = clip[0];
 out->cy = clip[1];
 out->cz = clip[2];
 out->cw = clip[3];
 if(out->cw > 0.0f)
  VtxFinishProjection(out);
 else
 {
  out->fsx = out->fsy = 0.0f;
  out->sx = out->sy = 0;
  out->zs = 0.0f;
  out->zi = 0;
 }

 out->color = color;
 out->u = (float)u;
 out->v = (float)v;
 out->shade = 1.0f;
 out->nx = out->ny = out->nz = 0.0f;
 out->src_nx = out->src_ny = out->src_nz = 0.0f;
 out->normal_valid = false;
 out->src_normal_valid = false;
}

static bool ReadXYZ(const uint16* cmd, size_t count, size_t* pos, Vtx* out, uint16 color, uint16 u, uint16 v)
{
 if(*pos + 3 > count)
  return false;
 ProjectVertex(out, cmd[*pos], cmd[*pos + 1], cmd[*pos + 2], color, u, v);
 *pos += 3;
 return true;
}

// A filled rectangle of a D word and a Z value, each buffer written only when
// PE target WBEN enables it.
static void FillRect(int xl, int yt, int xr, int yb, uint16 d, uint16 z_value)
{
 const bool write_d = (PE[1] & PE_TGT_WBEN_D) != 0;
 const bool write_z = (PE[1] & PE_TGT_WBEN_Z) != 0;
 const uint16 mask = PE[2];
 if(xl > xr) huc_swap_int(&xl, &xr);
 if(yt > yb) huc_swap_int(&yt, &yb);
 xl = huc_min_int(BufWidth() - 1, xl);
 xr = huc_min_int(BufWidth() - 1, xr);
 CntPxFast += (uint64)(xr - xl + 1) * (uint64)(yb - yt + 1);
 for(int y = yt; y <= yb; y++)
  for(int x = xl; x <= xr; x++)
  {
   const uint32 o = BufAddr(x, y);
   uint16* p = &DispBuffer[DrawBuffer][o];
   if(write_d)
    *p = (uint16)((*p & ~mask) | (d & mask));
   if(write_z)
    ZBuffer[o] = z_value;
  }
}

static inline int64 Edge64(int ax, int ay, int bx, int by, int cx, int cy)
{
 return (int64)(cx - ax) * (int64)(by - ay) - (int64)(cy - ay) * (int64)(bx - ax);
}

// The chip's lighting calculation sums ambient, diffuse
// and specular coefficients.  Same Game FX authors coefficients whose
// brightest lit face reaches only about 0.75, while its I/C palette ramps
// put the full-colour point at I=32 of 63.  Console captures show those
// faces at full colour, so saturated material is mapped through a display
// response before it is applied to the I field.  Light neutral ramps
// (Same Game's cursor hand) already sit high in the ramp; the response
// would push every facet to pure white, so they keep the raw factor
// and retain their grey falloff.  The transfer curve of this stage is unknown, so the response is matched to the console capture.
#define PCFX_LIGHT_FLOOR 0.34f
#define PCFX_LIGHT_GAIN  0.86f

static float DisplayLightResponse(float shade)
{
 float f = PCFX_LIGHT_FLOOR + PCFX_LIGHT_GAIN * shade;
 if(f < PCFX_LIGHT_FLOOR) f = PCFX_LIGHT_FLOOR;
 if(f > 1.16f) f = 1.16f;
 return f;
}

static float RawLightFromResponse(float shade)
{
 const float f = (shade - PCFX_LIGHT_FLOOR) / PCFX_LIGHT_GAIN;
 return f > 0.0f ? f : 0.0f;
}

static bool IsLightNeutralNative(MDFN_Pixel c)
{
#if defined(WANT_16BPP)
 const int rmax = (int)(RED_MASK >> RED_SHIFT);
 const int gmax = (int)(GREEN_MASK >> GREEN_SHIFT);
 const int bmax = (int)(BLUE_MASK >> BLUE_SHIFT);
 int r = (int)(((c & RED_MASK) >> RED_SHIFT) * 255 + (rmax >> 1)) / rmax;
 int g = (int)(((c & GREEN_MASK) >> GREEN_SHIFT) * 255 + (gmax >> 1)) / gmax;
 int b = (int)(((c & BLUE_MASK) >> BLUE_SHIFT) * 255 + (bmax >> 1)) / bmax;
#else
 int r = (int)((c >> RED_SHIFT) & 0xFF);
 int g = (int)((c >> GREEN_SHIFT) & 0xFF);
 int b = (int)((c >> BLUE_SHIFT) & 0xFF);
#endif
 const int mx = huc_max_int(r, huc_max_int(g, b));
 const int mn = huc_min_int(r, huc_min_int(g, b));
 const int luma = (77 * r + 150 * g + 29 * b) >> 8;
 return luma >= 150 && (mx - mn) <= 58;
}

// Factor to apply to a colour word's intensity field.  Neutral material
// keeps the raw factor; saturated material uses the display response.
static float ICMaterialShade(uint16 c_word, float shade)
{
 return IsLightNeutralNative(FXVCE_GetPaletteNative(PackColour(c_word, DrawMode))) ? RawLightFromResponse(shade) : shade;
}

// A colour word holds the intensity I in bits 11..6 and the colour C in bits
// 5..0.  The scaled intensity of a texel is formed at the precision the I-C
// mask keeps (5 bits for I5C4) and saturates at that field's maximum.
static int ICIntensityBitsOfMask(uint16 mask)
{
 int n = 0;
 for(int b = 6; b < 12; b++)
  if(mask & (1U << b))
   n++;
 return n;
}

// The scaled intensity is truncated.  The chip's rounding is unknown.
// Truncation is what matches the PC-FXGA captures of BULLY OFF once each
// capture's level curve is matched through the unlit background picture:
// the floor's mean brightness comes out within 1 (of 255) of both the
// video and approximate_bullyoff_256x240.png, where rounding to nearest
// is 8 brighter; over whole frames of the round 1 approach the difference
// is under 2 with truncation and 2 to 6 with rounding.  (v1.0 chose
// rounding from a comparison that scaled the levels but missed the
// captures' raised black level.)
static int ScaleIntensity(int i_src, float factor, int imax)
{
 const float fi = (float)i_src * (factor < 0.0f ? 0.0f : factor);
 const int i = (int)fi;
 return i > imax ? imax : i;
}

static uint16 ICWordLit(uint16 w12, float factor)
{
 if(factor != 1.0f)
 {
  const int ib = (DrawMode & PE_CTRL_C12M) ? 6 : ICIntensityBitsOfMask(PE[7]);
  const int sh = 12 - ib;
  const int imax = (1 << ib) - 1;
  const int i = ScaleIntensity((w12 >> sh) & imax, factor, imax);
  w12 = (uint16)((w12 & 0x0FFF & ~(imax << sh)) | (i << sh));
 }
 return w12;
}

// An intensity of 0 to 64 as the pixel engine takes it: 6.10 fixed point.
static inline int32 FixI(float i6)
{
 return !(i6 > 0.0f) ? 0 : i6 >= 64.0f ? 0xFFFF : (int32)(i6 * 1024.0f);
}

static float Fix115ToFloat(uint16 v)
{
 return (float)S16(v) / 32768.0f;
}

static void Normalize3(float* x, float* y, float* z)
{
 const float l = sqrtf((*x) * (*x) + (*y) * (*y) + (*z) * (*z));
 if(l > 1.0e-9f)
 {
  *x /= l; *y /= l; *z /= l;
 }
}

static void DecodeSourceNormal(uint16 nxw, uint16 nyw, uint16 nzw, float* nx, float* ny, float* nz)
{
 *nx = Fix115ToFloat(nxw);
 *ny = Fix115ToFloat(nyw);
 *nz = Fix115ToFloat(nzw);
 Normalize3(nx, ny, nz);
}

static float LightDot(uint8 ax, uint8 ay, uint8 az, float nx, float ny, float nz)
{
 float lx = Fix115ToFloat(TE[ax]);
 float ly = Fix115ToFloat(TE[ay]);
 float lz = Fix115ToFloat(TE[az]);
 Normalize3(&lx, &ly, &lz);
 // L points from the surface toward the light: a light test program
 // draws L as a line from the origin, and the
 // surfaces facing the end of that line are the lit ones.
 const float d = nx * lx + ny * ly + nz * lz;
 return d > 0.0f ? d : 0.0f;
}

static void TransformNormal(uint16 nxw, uint16 nyw, uint16 nzw, float* tx, float* ty, float* tz)
{
 float nx, ny, nz;
 DecodeSourceNormal(nxw, nyw, nzw, &nx, &ny, &nz);

 // Transform primitive normals by the TE normal matrix (the
 // normal matrix and the primitive normals are both 1.0.15).  The result is
 // renormalised below, so only the direction is used.
 const float m00 = Fix115ToFloat(TE[56]), m01 = Fix115ToFloat(TE[58]), m02 = Fix115ToFloat(TE[60]);
 const float m10 = Fix115ToFloat(TE[62]), m11 = Fix115ToFloat(TE[64]), m12 = Fix115ToFloat(TE[66]);
 const float m20 = Fix115ToFloat(TE[68]), m21 = Fix115ToFloat(TE[70]), m22 = Fix115ToFloat(TE[72]);

 *tx = m00 * nx + m01 * ny + m02 * nz;
 *ty = m10 * nx + m11 * ny + m12 * nz;
 *tz = m20 * nx + m21 * ny + m22 * nz;
 Normalize3(tx, ty, tz);
}

// Lighting: ambient light plus two directional lights, each
// coefficient being light intensity x surface reflectance (TE light
// coefficient register, 0.0.15).  The combining formula is not
// known; this uses the conventional form
//   factor = ambient + diffuse1 * max(0, N.L1) + diffuse2 * max(0, N.L2)
// which multiplies the I (intensity) component of the primitive colour or of
// the texel (PE control TLEN=1, TLM=0), plus the specular terms below when
// TE control SPEN=1.  N is the primitive normal after the TE normal matrix; L
// is the TE light vector, already in view coordinates.
// Specular: there are two specular coefficients and the SPEN enable;
// the term itself is not known.  Blinn half-vector with exponent 8 is an estimate:
// of 4/8/16/32 it best matches the highlight distribution of BULLY OFF's car
// in the PC-FXGA S-Video capture (lum p50/p75/p90 99/124/141 vs 96/119/140).
static float SpecularTerm(uint8 ax, uint8 ay, uint8 az, float nx, float ny, float nz)
{
 const int expo = 8;
 float lx = Fix115ToFloat(TE[ax]);
 float ly = Fix115ToFloat(TE[ay]);
 float lz = Fix115ToFloat(TE[az]);
 Normalize3(&lx, &ly, &lz);
 // Half vector between the light and the viewer (view direction +z).
 float hx = lx, hy = ly, hz = lz + 1.0f;
 Normalize3(&hx, &hy, &hz);
 float d = nx * hx + ny * hy + nz * hz;
 if(d <= 0.0f)
  return 0.0f;
 return powf(d, (float)expo);
}

static float ComputeShadeFromNormal(float nx, float ny, float nz, bool textured)
{
 (void)textured;
 if(!(TE[255] & TE_CTRL_LTEN) || !(TE[255] & TE_CTRL_ICM))
  return 1.0f;
 // TE control NNF: a normal that
 // points in -z (after the normal matrix) is reversed before lighting, so
 // both sides of a surface are lit.  The stored normal is left as it is; the
 // line backface test uses the unreversed one.
 if((TE[255] & TE_CTRL_NNF) && nz < 0.0f)
 {
  nx = -nx; ny = -ny; nz = -nz;
 }

 const float ambient = (float)(TE[55] & 0x7FFF) / 32768.0f;
 const float diff1   = (float)(TE[57] & 0x7FFF) / 32768.0f;
 const float diff2   = (float)(TE[59] & 0x7FFF) / 32768.0f;
 const float spec1   = (float)(TE[61] & 0x7FFF) / 32768.0f;
 const float spec2   = (float)(TE[63] & 0x7FFF) / 32768.0f;
 float f = ambient;
 f += diff1 * LightDot(74, 76, 78, nx, ny, nz);
 f += diff2 * LightDot(80, 82, 84, nx, ny, nz);
 if(TE[255] & TE_CTRL_SPEN)
 {
  f += spec1 * SpecularTerm(74, 76, 78, nx, ny, nz);
  f += spec2 * SpecularTerm(80, 82, 84, nx, ny, nz);
 }
 return DisplayLightResponse(f);
}

static bool ReadNormalShadeEx(const uint16* cmd, size_t count, size_t* pos, float* shade, float* nx, float* ny, float* nz, float* src_nx, float* src_ny, float* src_nz, bool textured)
{
 if(*pos + 3 > count)
  return false;
 DecodeSourceNormal(cmd[*pos], cmd[*pos + 1], cmd[*pos + 2], src_nx, src_ny, src_nz);
 TransformNormal(cmd[*pos], cmd[*pos + 1], cmd[*pos + 2], nx, ny, nz);
 *shade = ComputeShadeFromNormal(*nx, *ny, *nz, textured);
 *pos += 3;
 return true;
}

static bool ReadVertexNormalShade(const uint16* cmd, size_t count, size_t* pos, Vtx* v, bool textured)
{
 if(!ReadNormalShadeEx(cmd, count, pos, &v->shade, &v->nx, &v->ny, &v->nz, &v->src_nx, &v->src_ny, &v->src_nz, textured))
  return false;
 v->normal_valid = true;
 v->src_normal_valid = true;
 return true;
}

static void ApplyFacetNormalEx(Vtx* v, float shade, float nx, float ny, float nz, float src_nx, float src_ny, float src_nz)
{
 v->shade = shade;
 v->nx = nx;
 v->ny = ny;
 v->nz = nz;
 v->src_nx = src_nx;
 v->src_ny = src_ny;
 v->src_nz = src_nz;
 v->normal_valid = true;
 v->src_normal_valid = true;
}

static inline int SignExtendBits(uint16 v, int bits)
{
 const int m = 1 << (bits - 1);
 return (int)((v ^ m) - m);
}

// The source pixel is written when its Z is the same or nearer.  With the
// hidden clear a pixel not yet drawn lets anything pass.
static inline bool ZPass(uint32 o, int32 z)
{
 return (PE[3] & PE_CTRL_ZCAT) || z >= ZBuffer[o] ||
        ((CurDisplay & DC_HCE) && !(DispBuffer[DrawBuffer][o] & 0x3000));
}

// One entry of a sprite control table: 16 words.
static void DrawSpriteEntry(int sct_bank, uint32 sct_no)
{
 uint16 sct[16];
 for(int i = 0; i < 16; i++)
  sct[i] = ReadTableWord(sct_bank, sct_no * 32 + i * 2);

 const int level = sct[0] >> 13;	// 1 plain, 2 with Z, 3 scaled and turned, 4 by a table
 if(level < 1 || level > 4)
  return;
 const uint16 cntl = sct[1];
 const bool hflip = (sct[0] & 0x0100) != 0, vflip = (sct[0] & 0x0200) != 0;
 const bool zcmp = (cntl & 0x2000) != 0 && !(PE[3] & PE_CTRL_ZCAT);
 const bool zwen = (cntl & 0x1000) && (PE[1] & PE_TGT_WBEN_Z);
 const bool write_d = (PE[1] & PE_TGT_WBEN_D) != 0;
 const bool ghost = !(MiscStatus & MISC_GSTD) && ((cntl & 0x4000) || (MiscStatus & MISC_FGST));
 const uint16 flags = (cntl << 8) & 0xF000, check = (uint16)(cntl << 12);
 const int z = level == 1 ? PE[4] : sct[6];
 const int dx = SignExtendBits(sct[2] & 0x03FF, 10), dy = SignExtendBits(sct[3] & 0x01FF, 9);
 const int dw = (sct[4] & 0xFF) + 1, dh = (sct[4] >> 8) + 1;
 const int sx0 = sct[5] & 0xFF, sy0 = sct[5] >> 8;
 const uint16 size = level >= 3 ? sct[7] : sct[4];
 const int sw = (size & 0xFF) + 1, sh = (size >> 8) + 1;
 const uint16* const texture = Texture[sct[0] & (TEX_BANKS - 1)];

 // Where the scan of the source is, in 1/256 texels, and its step; a texel is
 // read at its middle.  Each line starts a step at right angles further on,
 // or where the table says.
 int32 u = 0x80, v = 0x80;
 int32 su = 0x100, sv = 0;
 if(level == 3)
 {
  u += S16(sct[8]) * 256;
  v += S16(sct[9]) * 256;
  su = S16(sct[10]);
  sv = S16(sct[11]);
 }

 const int clip_l = SPWindowX[0] & 0x1FF, clip_r = huc_min_int(SPWindowX[1] & 0x1FF, BufWidth() - 1);
 const int clip_t = SPWindowY[0] & 0xFF, clip_b = huc_min_int(SPWindowY[1] & 0xFF, BufHeight() - 1);

 for(int oy = 0; oy < dh; oy++)
 {
  if(level == 4)
  {
   const uint32 t = sct[13] + oy * 8;
   u = 0x80 + S16(ReadTableWord(sct[12], t)) * 256;
   v = 0x80 + S16(ReadTableWord(sct[12], t + 2)) * 256;
   su = S16(ReadTableWord(sct[12], t + 4));
   sv = S16(ReadTableWord(sct[12], t + 6));
  }
  const int py = dy + (vflip ? dh - 1 - oy : oy);
  if(py >= clip_t && py <= clip_b)
   for(int ox = 0; ox < dw; ox++)
   {
    const int px = dx + (hflip ? dw - 1 - ox : ox);
    if(px < clip_l || px > clip_r)
     continue;
    if(cntl & 0x2000) CntPxSlow++; else CntPxFast++;
    const int32 tu = (u + su * ox) >> 8, tv = (v + sv * ox) >> 8;
    if(tu < 0 || tu >= sw || tv < 0 || tv >= sh)
     continue;
    const uint16 t9 = texture[(((sy0 + tv) & 0xFF) << 8) | ((sx0 + tu) & 0xFF)];
    if(t9 == 0)
     continue;
    const uint32 o = BufAddr(px, py);
    if(zcmp && !ZPass(o, z))
     continue;
    uint16* const p = &DispBuffer[DrawBuffer][o];
    const uint16 old = *p;
    // Collision: which of the flags asked for were there already.
    if(cntl & 0x8000)
     CDResult[(cntl >> 10) & 1] |= (uint16)(((old & check) >> 12) << (((cntl >> 8) & 3) * 4));
    if(write_d)
    {
     const uint16 d = (uint16)((old & 0xF000) | flags | (ghost ? (old & 0x0FFF) : UnpackColour(t9)));
     *p = (uint16)((old & ~PE[2]) | (d & PE[2]));
    }
    if(zwen)
     ZBuffer[o] = (uint16)z;
   }
  u -= sv;
  v += su;
 }
}

static void ExecuteSprites(void)
{
 const int bank = (SCTAddress >> 3) & 0x1F;
 const uint32 first = ((SCTAddress & 7u) << 8) | (SpriteControl >> 8);
 int count = (SCTAddress & 0x0700) | (SpriteControl & 0xFF);
 if(count == 0)
  count = 2048;
 if(SwapPending && SwapPendingVsync)
  PEStalled = true;
 FinishSwap();
 for(int i = 0; i < count; i++)
  DrawSpriteEntry(bank, first + i);
}

static void GetTEWindowClip(int* clip_l, int* clip_t, int* clip_r, int* clip_b)
{
 // The clip window is inclusive (left, top, right,
 // bottom); right < left or bottom < top leaves nothing drawable.
 int l = TE[65] & 0x1FF;
 int t = TE[67] & 0xFF;
 int r = TE[69] & 0x1FF;
 int b = TE[71] & 0xFF;

 *clip_l = huc_min_int(BufWidth() - 1, l);
 *clip_r = huc_min_int(BufWidth() - 1, r);
 *clip_t = huc_min_int(BufHeight() - 1, t);
 *clip_b = huc_min_int(BufHeight() - 1, b);
}

// ---------------------------------------------------------------------------
// 3D primitive rasterisation:
//  - [x' y' z' W] = Mobj . [x y z 1];  xs = x'/W, ys = y'/W, zs = z'/W.
//  - Reject: a primitive with any vertex outside the normalised-screen logical
//    region (-7.0 <= x < 8.0, -7.0 <= y < 8.0, -8.5 <= z <= 7.0) or outside the
//    device-coordinate logical region (-4088 <= x,y < 4096) is discarded whole.
//    A vertex behind the viewpoint (view Z > f, i.e. W <= 0) also rejects.
//  - Z clip: the displayed range is -1.0 < zs <= 0.0; primitives inside the
//    logical region are clipped against the zs = 0 and zs = -1 planes.
//  - Backface cull (TE control BCE): 3-vertex cross product; list triangles
//    and odd strip triangles are front-facing when counter-clockwise (the strip
//    decoder swaps even triangles so every triangle arrives here front=CCW).
// ---------------------------------------------------------------------------

static bool VtxInLogicalRegion(const Vtx* v)
{
 if(!(v->cw > 0.0f))
  return false;
 const float xs = v->cx / v->cw;
 const float ys = v->cy / v->cw;
 const float zs = v->cz / v->cw;
 if(!(xs >= -7.0f && xs < 8.0f && ys >= -7.0f && ys < 8.0f && zs >= -8.5f && zs <= 7.0f))
  return false;
 if(!(v->fsx >= -4088.0f && v->fsx < 4096.0f && v->fsy >= -4088.0f && v->fsy < 4096.0f))
  return false;
 return true;
}

static Vtx LerpClipVtx(const Vtx* A, const Vtx* B, float t)
{
 Vtx o = *A;
 o.cx = A->cx + (B->cx - A->cx) * t;
 o.cy = A->cy + (B->cy - A->cy) * t;
 o.cz = A->cz + (B->cz - A->cz) * t;
 o.cw = A->cw + (B->cw - A->cw) * t;
 o.raw_x = A->raw_x + (B->raw_x - A->raw_x) * t;
 o.raw_y = A->raw_y + (B->raw_y - A->raw_y) * t;
 o.raw_z = A->raw_z + (B->raw_z - A->raw_z) * t;
 o.u = A->u + (B->u - A->u) * t;
 o.v = A->v + (B->v - A->v) * t;
 o.shade = A->shade + (B->shade - A->shade) * t;
 // I-C mode: I is interpolated; C stays that of A.  In index
 // mode the colour word is a palette index and is kept whole.
 if(TE[255] & TE_CTRL_ICM)
 {
  const float ia = (float)((A->color >> 6) & 0x3F), ib = (float)((B->color >> 6) & 0x3F);
  const int i = (int)lrintf(ia + (ib - ia) * t);
  o.color = (uint16)((A->color & ~0x0FC0) | ((i & 0x3F) << 6));
 }
 VtxFinishProjection(&o);
 return o;
}

// Clip a convex polygon against one Z plane.  plane 0: z' <= 0 (zs <= 0);
// plane 1: z' + W > 0 (zs > -1).  Distances are linear in clip space.
static int ClipPolyZ(const Vtx* in, int n, Vtx* out, int plane)
{
 int m = 0;
 for(int i = 0; i < n; i++)
 {
  const Vtx* A = &in[i];
  const Vtx* B = &in[(i + 1) % n];
  const float da = plane ? (A->cz + A->cw) : -A->cz;
  const float db = plane ? (B->cz + B->cw) : -B->cz;
  const bool ina = plane ? (da > 0.0f) : (da >= 0.0f);
  const bool inb = plane ? (db > 0.0f) : (db >= 0.0f);
  if(ina)
   out[m++] = *A;
  if(ina != inb)
   out[m++] = LerpClipVtx(A, B, da / (da - db));
 }
 return m;
}

// Texture buffer texel fetch: the buffer is 9 bits deep, one
// texel per address; u,v (0.8.0) plus the TE uv offset register address a
// 256x256 texel bank selected by PE texture select.  Bits above 8 written
// through the unpack window are discarded by the hardware.
static uint16 FetchTexel9(float uf, float vf)
{
 const int tx = ((int)floorf(uf) + (int)TE[86]) & (TEX_W - 1);
 const int ty = ((int)floorf(vf) + (int)TE[88]) & (TEX_H - 1);
 const uint32 o = (uint32)(ty * TEX_W + tx);
 return Texture[PE[0] & (TEX_BANKS - 1)][o];
}

// The 3D primitives' mesh: a 4 x 4 pattern says which pixels are drawn.
static inline bool MeshDraws(int x, int y)
{
 return (TE[255] & TE_CTRL_MSH) || ((TE[73] >> (((y & 3) << 2) | (x & 3))) & 1);
}

// A texel, lit as PE control says.  False when it is 0, which leaves the
// pixel and its Z as they are.  *i10 holds the primitive's own intensity.
static bool Texel(float uf, float vf, float shade, uint16* c12, int32* i10)
{
 const uint16 t9 = FetchTexel9(uf, vf);
 if(t9 == 0)
  return false;
 uint16 w = UnpackColour(t9);
 int32 i = ((w >> 6) & 0x3F) << 10;
 if((TE[255] & TE_CTRL_ICM) && (PE[3] & PE_CTRL_TLEN))
 {
  if(PE[3] & PE_CTRL_TLM)
   i = *i10;	// the primitive's intensity in place of the texel's
  else if(PE[3] & PE_CTRL_FOG)
   i = FixI((float)((w >> 6) & 0x3F) * shade);	// whole, for the dither below
  else
  {
   w = ICWordLit(w, shade);
   i = ((w >> 6) & 0x3F) << 10;
  }
 }
 *c12 = w;
 *i10 = i;
 return true;
}

// The end of the pixel engine for 3D primitives: shadow, flash, fog and
// dither, then the writes.  i10 is the intensity in 6.10 fixed point, the
// same scale as Z has for fog: farther than the far end adds nothing, the
// near end a whole range.
static void Draw3DPixel(uint32 o, uint16 c12, int32 i10, int32 z)
{
 if(PE[1] & PE_TGT_WBEN_D)
 {
  const uint16 control = PE[3];
  uint16* const p = &DispBuffer[DrawBuffer][o];
  const uint16 old = *p;
  if((control & PE_CTRL_SDW) && (TE[255] & TE_CTRL_ICM))
  {
   // Shadow: what is there already gets darker, or brighter.
   const int shift = (control & PE_CTRL_SSFT) ? 2 : 1;
   const int i = (old >> 6) & 0x3F;
   c12 = WithI(old, (control & PE_CTRL_RSDW) ? i << shift : i >> shift);
  }
  else
  {
   if(control & PE_CTRL_FLSHI)
    i10 = ((PE[8] >> 6) & 0x3F) << 10;
   if(control & PE_CTRL_FLSHC)
    c12 = PE[8];
   if((control & PE_CTRL_FOG) && (TE[255] & TE_CTRL_ICM))
   {
    // The dither is the random number the program keeps in bits 15..13 of
    // the display buffer.  How it is scaled is not known: here it covers one
    // step of the intensity that the I-C mask keeps.
    int32 add = (control & PE_CTRL_FWOZ) ? 0 : z;
    if(!(control & PE_CTRL_DZD))
     add += (old >> 13) << (7 + 6 - ((DrawMode & PE_CTRL_C12M) ? 6 : ICIntensityBitsOfMask(PE[7])));
    i10 += (control & PE_CTRL_RFOG) ? -add : add;
   }
   c12 = WithI(c12, i10 < 0 ? 0 : i10 >> 10);
  }
  *p = (uint16)((old & ~PE[2]) | ((0xF000 | c12) & PE[2]));
 }
 if(PE[1] & PE_TGT_WBEN_Z)
  ZBuffer[o] = (uint16)z;
}

static void RasterTriangle(const Vtx* pa, const Vtx* pb, const Vtx* pc, bool textured)
{
 const Vtx a = *pa;
 const Vtx b = *pb;
 const Vtx c = *pc;
 const int sp_shift = 4;
 const int sp_one = 1 << sp_shift;
 const int ax = (int)lrintf(a.fsx * (float)sp_one), ay = (int)lrintf(a.fsy * (float)sp_one);
 const int bx = (int)lrintf(b.fsx * (float)sp_one), by = (int)lrintf(b.fsy * (float)sp_one);
 const int cx = (int)lrintf(c.fsx * (float)sp_one), cy = (int)lrintf(c.fsy * (float)sp_one);
 const int64 area64 = Edge64(ax, ay, bx, by, cx, cy);
 if(area64 == 0)
  return;

 int minx = huc_max_int(0, (huc_min_int(ax, huc_min_int(bx, cx)) - (sp_one >> 1)) >> sp_shift);
 int maxx = huc_min_int(BufWidth() - 1, (huc_max_int(ax, huc_max_int(bx, cx)) + (sp_one >> 1) + sp_one - 1) >> sp_shift);
 int miny = huc_max_int(0, (huc_min_int(ay, huc_min_int(by, cy)) - (sp_one >> 1)) >> sp_shift);
 int maxy = huc_min_int(BufHeight() - 1, (huc_max_int(ay, huc_max_int(by, cy)) + (sp_one >> 1) + sp_one - 1) >> sp_shift);
 int clip_l, clip_t, clip_r, clip_b;
 GetTEWindowClip(&clip_l, &clip_t, &clip_r, &clip_b);
 minx = huc_max_int(minx, clip_l);
 maxx = huc_min_int(maxx, clip_r);
 miny = huc_max_int(miny, clip_t);
 maxy = huc_min_int(maxy, clip_b);
 if(minx > maxx || miny > maxy)
  return;

 // Every primitive decoder fills in each vertex's colour word (the vertex,
 // facet or default colour); 0 is an ordinary colour.
 const uint16 ca = a.color;
 const uint16 cb = b.color;
 const uint16 cc = c.color;
 const float inv_area = 1.0f / (float)area64;
 // Drawing time: Z-compared or texture-mapped pixels are the slow kind.
 uint64* const px_count = (textured || !(PE[3] & PE_CTRL_ZCAT)) ? &CntPxSlow : &CntPxFast;
 // Perspective-correct attribute weights (1/W).  The hardware interpolates texture
 // coordinates; perspective correction is an
 // assumption carried over from the existing standard path.
 const float iwa = 1.0f / a.cw, iwb = 1.0f / b.cw, iwc = 1.0f / c.cw;
 const bool ic_mode = (TE[255] & TE_CTRL_ICM) != 0;
 // Lit I (6-bit field scale) per vertex: colour-word I x lighting factor.
 const float lit_ia = (float)((ca >> 6) & 0x3F) * ICMaterialShade(ca, a.shade);
 const float lit_ib = (float)((cb >> 6) & 0x3F) * ICMaterialShade(cb, b.shade);
 const float lit_ic = (float)((cc >> 6) & 0x3F) * ICMaterialShade(cc, c.shade);

 for(int y = miny; y <= maxy; y++)
  for(int x = minx; x <= maxx; x++)
  {
   const int px = (x << sp_shift) + (sp_one >> 1);
   const int py = (y << sp_shift) + (sp_one >> 1);
   const int64 w0 = Edge64(bx, by, cx, cy, px, py);
   const int64 w1 = Edge64(cx, cy, ax, ay, px, py);
   const int64 w2 = Edge64(ax, ay, bx, by, px, py);
   if((area64 > 0 && (w0 < 0 || w1 < 0 || w2 < 0)) || (area64 < 0 && (w0 > 0 || w1 > 0 || w2 > 0)))
    continue;
   (*px_count)++;

   const float fa = w0 * inv_area;
   const float fb = w1 * inv_area;
   const float fc = w2 * inv_area;

   if(!MeshDraws(x, y))
    continue;
   const uint32 o = BufAddr(x, y);
   // zs is affine in screen space, so it interpolates linearly.
   const int32 zi = (int32)lrintf(a.zi * fa + b.zi * fb + c.zi * fc);
   // The source pixel is written when Zd <= Zs.
   if(!ZPass(o, zi))
    continue;

   // I is interpolated from the vertices (after lighting); C is taken from
   // the last vertex of the triangle.  I and the lighting factor are
   // interpolated as the first vertex's value plus weighted differences, so a
   // value that is the same at all three vertices comes out exactly; the
   // truncation of I would otherwise drop a whole level on a rounding error.
   // Without I-C mode the last vertex's colour is used for the whole triangle.
   const float lit_i = lit_ia + (lit_ib - lit_ia) * fb + (lit_ic - lit_ia) * fc;
   uint16 c12 = cc;
   int32 i10 = ic_mode ? FixI(lit_i) : ((cc >> 6) & 0x3F) << 10;
   if(textured)
   {
    const float pa_ = fa * iwa, pb_ = fb * iwb, pc_ = fc * iwc;
    const float denom = pa_ + pb_ + pc_;
    const bool persp = fabsf(denom) > 1.0e-12f;
    const float uf = persp ? (a.u * pa_ + b.u * pb_ + c.u * pc_) / denom : a.u * fa + b.u * fb + c.u * fc;
    const float vf = persp ? (a.v * pa_ + b.v * pb_ + c.v * pc_) / denom : a.v * fa + b.v * fb + c.v * fc;
    if(!Texel(uf, vf, a.shade + (b.shade - a.shade) * fb + (c.shade - a.shade) * fc, &c12, &i10))
     continue;
   }
   Draw3DPixel(o, c12, i10, zi);
  }
}

// Reject mode (TE control RJM).
// RJM=0 discards a triangle with two or three vertices at the same screen
// x,y.  RJM=1 draws it: two coinciding vertices give a straight line to the
// third vertex, three give a single point.  Z and I are not interpolated
// along it; the whole line takes the Z and I of the triangle's first vertex,
// meaning the first in the order the triangle was input in the command
// packet (f below).  Colour is otherwise as for every
// primitive: in I-C mode C comes from the last vertex, and in index mode the
// last vertex's colour word is used for the whole primitive.
//
// What follows is not known of the chip; these are the choices made here:
//  - Coincidence is tested on the 1/16-pixel device coordinates this
//    rasteriser already uses.  The hardware's own precision is unknown.
//  - Zero-area triangles with three distinct vertices (collinear) are still
//    discarded; only coinciding vertices are known to matter.
//  - Only Z and I are not interpolated, so texture u,v are
//    interpolated along the line (perspective-correct, as for triangles),
//    from the earlier (packet order) vertex of the coinciding pair, p, to the
//    third vertex, q.
//  - One pixel per step along the major axis between the pixels holding the
//    end points, inside the TE window clip, with the same Z compare and Z
//    write as filled triangles.  The backface cull is not applied (a line has
//    no facing), and a line that would need Z clipping is not drawn.
static void DrawCoincidentLine(const Vtx* f, const Vtx* last, const Vtx* p, const Vtx* q, bool textured,
                               int x0_16, int y0_16, int x1_16, int y1_16)
{
 const uint16 cf = f->color;
 const uint16 cl = last->color;
 const bool ic_mode = (TE[255] & TE_CTRL_ICM) != 0;
 const float lit_i = (float)((cf >> 6) & 0x3F) * ICMaterialShade(cf, f->shade);
 const int32 zi = f->zi;
 const float iwp = 1.0f / p->cw, iwq = 1.0f / q->cw;
 int clip_l, clip_t, clip_r, clip_b;
 GetTEWindowClip(&clip_l, &clip_t, &clip_r, &clip_b);

 int x = x0_16 >> 4, y = y0_16 >> 4;
 const int x1 = x1_16 >> 4, y1 = y1_16 >> 4;
 const int dx = abs(x1 - x), sx = x < x1 ? 1 : -1;
 const int dy = -abs(y1 - y), sy = y < y1 ? 1 : -1;
 const int steps = huc_max_int(dx, -dy);
 int err = dx + dy;
 for(int k = 0; ; k++)
 {
  if(x >= clip_l && x <= clip_r && y >= clip_t && y <= clip_b)
  {
   const uint32 o = BufAddr(x, y);
   if(textured || !(PE[3] & PE_CTRL_ZCAT)) CntPxSlow++; else CntPxFast++;
   if(MeshDraws(x, y) && ZPass(o, zi))
   {
    // I and the lighting factor come from the first vertex, C (I-C mode) or
    // the whole colour (index mode) from the last.
    uint16 c12 = cl;
    int32 i10 = ic_mode ? FixI(lit_i) : ((cl >> 6) & 0x3F) << 10;
    bool draw = true;
    if(textured)
    {
     const float t = steps ? (float)k / (float)steps : 0.0f;
     const float wp = (1.0f - t) * iwp, wq = t * iwq;
     draw = Texel((p->u * wp + q->u * wq) / (wp + wq), (p->v * wp + q->v * wq) / (wp + wq), f->shade, &c12, &i10);
    }
    if(draw)
     Draw3DPixel(o, c12, i10, zi);
   }
  }
  if(x == x1 && y == y1)
   break;
  const int e2 = 2 * err;
  if(e2 >= dy) { err += dy; x += sx; }
  if(e2 <= dx) { err += dx; y += sy; }
 }
}

static void DrawTriangleEx(Vtx a, Vtx b, Vtx c, bool textured, CullMode cull_mode, int first_idx)
{
 (void)cull_mode;

 // Reject.
 if(!VtxInLogicalRegion(&a) || !VtxInLogicalRegion(&b) || !VtxInLogicalRegion(&c))
  return;

 // RJM=1: coinciding vertices are drawn as a line or point (see above).
 // first_idx is 0 when a is the packet's first vertex, 1 when b is (strip
 // triangles that were swapped so that a front-facing one arrives
 // counter-clockwise).
 if(TE[255] & TE_CTRL_RJM)
 {
  const int ax = (int)lrintf(a.fsx * 16.0f), ay = (int)lrintf(a.fsy * 16.0f);
  const int bx = (int)lrintf(b.fsx * 16.0f), by = (int)lrintf(b.fsy * 16.0f);
  const int cx = (int)lrintf(c.fsx * 16.0f), cy = (int)lrintf(c.fsy * 16.0f);
  const bool ab = (ax == bx && ay == by), bc = (bx == cx && by == cy), ac = (ax == cx && ay == cy);
  if(ab || bc || ac)
  {
   if(!(a.zs <= 0.0f && b.zs <= 0.0f && c.zs <= 0.0f && a.zs > -1.0f && b.zs > -1.0f && c.zs > -1.0f))
    return;
   const Vtx* f = first_idx ? &b : &a;
   if(ab)
    DrawCoincidentLine(f, &c, f, &c, textured, ax, ay, cx, cy);
   else if(bc)
    DrawCoincidentLine(f, &c, &b, &a, textured, bx, by, ax, ay);
   else
    DrawCoincidentLine(f, &c, &a, &b, textured, ax, ay, bx, by);
   return;
  }
 }

 // Backface cull: sign of the projected 3-vertex area.
 {
  const int64 area = (int64)lrintf((c.fsx - a.fsx) * 16.0f) * (int64)lrintf((b.fsy - a.fsy) * 16.0f) -
                     (int64)lrintf((c.fsy - a.fsy) * 16.0f) * (int64)lrintf((b.fsx - a.fsx) * 16.0f);
  if(area == 0)
   return;
  if((TE[255] & TE_CTRL_BCE) && area < 0)
   return;
 }

 // Z clip against zs = 0 and zs = -1.
 const bool need_clip = !(a.zs <= 0.0f && b.zs <= 0.0f && c.zs <= 0.0f &&
                          a.zs > -1.0f && b.zs > -1.0f && c.zs > -1.0f);
 if(!need_clip)
 {
  RasterTriangle(&a, &b, &c, textured);
  return;
 }

 Vtx p0[3] = { a, b, c };
 Vtx p1[8], p2[8];
 int n = ClipPolyZ(p0, 3, p1, 0);
 if(n < 3)
  return;
 n = ClipPolyZ(p1, n, p2, 1);
 for(int i = 1; i + 1 < n; i++)
  RasterTriangle(&p2[0], &p2[i], &p2[i + 1], textured);
}

// Vertices passed in packet order (a is the first vertex).
static void DrawTriangle(Vtx a, Vtx b, Vtx c, bool textured, CullMode cull_mode)
{
 DrawTriangleEx(a, b, c, textured, cull_mode, 0);
}

// 3D lines (poly line and line list).  They go through
// the same TE path as triangles: transform, rejection of the whole segment
// when an end point is outside the logical region, Z
// clipping against zs = 0 and zs = -1, the TE clip window, the Z
// compare / Z write of the pixel engine and PE WBEN.
// Colour: in I-C mode I is interpolated between the end
// points (after lighting) and C is the second (last) vertex's; in index mode
// the last vertex's colour word is used for the whole line.
// The line rasterisation rule is not known; this steps one pixel along
// the major axis between the end points' pixels.
static void RasterLine3D(const Vtx* p, const Vtx* q)
{
 int clip_l, clip_t, clip_r, clip_b;
 GetTEWindowClip(&clip_l, &clip_t, &clip_r, &clip_b);
 const bool ic_mode = (TE[255] & TE_CTRL_ICM) != 0;
 const uint16 cl = q->color;
 const float lit_p = (float)((p->color >> 6) & 0x3F) * ICMaterialShade(p->color, p->shade);
 const float lit_q = (float)((cl >> 6) & 0x3F) * ICMaterialShade(cl, q->shade);

 int x = p->sx, y = p->sy;
 const int x1 = q->sx, y1 = q->sy;
 const int dx = abs(x1 - x), sx = x < x1 ? 1 : -1;
 const int dy = -abs(y1 - y), sy = y < y1 ? 1 : -1;
 const int steps = huc_max_int(dx, -dy);
 int err = dx + dy;
 for(int k = 0; ; k++)
 {
  if(x >= clip_l && x <= clip_r && y >= clip_t && y <= clip_b)
  {
   const float t = steps ? (float)k / (float)steps : 0.0f;
   const uint32 o = BufAddr(x, y);
   // zs is affine in screen space.
   const int32 zi = (int32)lrintf((float)p->zi + (float)(q->zi - p->zi) * t);
   if(!(PE[3] & PE_CTRL_ZCAT)) CntPxSlow++; else CntPxFast++;
   if(MeshDraws(x, y) && ZPass(o, zi))
    Draw3DPixel(o, cl, ic_mode ? FixI(lit_p + (lit_q - lit_p) * t) : ((cl >> 6) & 0x3F) << 10, zi);
  }
  if(x == x1 && y == y1)
   break;
  const int e2 = 2 * err;
  if(e2 >= dy) { err += dy; x += sx; }
  if(e2 <= dx) { err += dx; y += sy; }
 }
}

// p is the segment's first vertex and q its second (last) one.
static void DrawLine3D(Vtx p, Vtx q)
{
 if(!VtxInLogicalRegion(&p) || !VtxInLogicalRegion(&q))
  return;
 // Backface removal for lines: with
 // BCE=1 a line whose two vertices both have a -z normal (after the normal
 // matrix) is not drawn, whatever NNF says.  Lines without normals are kept.
 if((TE[255] & TE_CTRL_BCE) && p.normal_valid && q.normal_valid && p.nz < 0.0f && q.nz < 0.0f)
  return;
 // Z clip against zs <= 0 (-z' >= 0) and zs > -1 (z' + W > 0).
 for(int plane = 0; plane < 2; plane++)
 {
  const float dp = plane ? (p.cz + p.cw) : -p.cz;
  const float dq = plane ? (q.cz + q.cw) : -q.cz;
  const bool inp = plane ? (dp > 0.0f) : (dp >= 0.0f);
  const bool inq = plane ? (dq > 0.0f) : (dq >= 0.0f);
  if(!inp && !inq)
   return;
  if(inp != inq)
  {
   const Vtx m = LerpClipVtx(&p, &q, dp / (dp - dq));
   if(inp)
   {
    // The cut end takes the place of q but keeps q's colour word (the last
    // vertex supplies C / the index).
    const uint16 qc = q.color;
    q = m;
    if(!(TE[255] & TE_CTRL_ICM))
     q.color = qc;
    else
     q.color = (uint16)((qc & ~0x0FC0) | (m.color & 0x0FC0));
   }
   else
   {
    const uint16 pc = p.color;
    p = m;
    if(!(TE[255] & TE_CTRL_ICM))
     p.color = pc;
   }
  }
 }
 RasterLine3D(&p, &q);
}

static void Complete(uint16 bits)
{
 if(InCommand)
 {
  // ProcessCommandTimed posts these when the command is done.
  CmdBits |= bits;
  MiscStatus &= ~((1 << 3) | (1 << 4) | (1 << 11) | (1 << 12));
  ErrorStatus = 0x0011;
  return;
 }
 if(PEStalled)
 {
  HeldPEBits |= bits & INT_PESYNC;
  bits &= ~INT_PESYNC;
 }
 InterruptStatus |= bits | INT_AEMP;
 MiscStatus &= ~((1 << 3) | (1 << 4) | (1 << 11) | (1 << 12)); // PE/TE/clear/CMT busy clear
 ErrorStatus = 0x0011; // idle-ish TE/PE status; no error code.
}

static void DoWriteTE(uint8 option, const uint16* body, size_t n)
{
 switch(option)
 {
  case 0:
  {
   const uint8 a[16] = {2,4,12,14,16,20,22,30,32,34,38,40,48,50,52,54};
   for(size_t i=0;i<n && i<16;i++)
    TE[a[i]] = body[i];
   ObjectMatrixValid = true;
   break;
  }
  case 1: { const uint8 a[9]  = {56,58,60,62,64,66,68,70,72}; for(size_t i=0;i<n && i<9;i++) TE[a[i]] = body[i]; break; }
  case 2: { const uint8 a[3]  = {74,76,78}; for(size_t i=0;i<n && i<3;i++) TE[a[i]] = body[i]; break; }
  case 3: { const uint8 a[3]  = {80,82,84}; for(size_t i=0;i<n && i<3;i++) TE[a[i]] = body[i]; break; }
  case 4: { const uint8 a[5]  = {55,57,59,61,63}; for(size_t i=0;i<n && i<5;i++) TE[a[i]] = body[i]; break; }
  case 6: if(n) TE[255] = body[0]; break;
  case 7: { const uint8 a[4]  = {65,67,69,71}; for(size_t i=0;i<n && i<4;i++) TE[a[i]] = body[i]; break; }
  case 8: { const uint8 a[4]  = {75,77,79,81}; for(size_t i=0;i<n && i<4;i++) TE[a[i]] = body[i]; break; }
  case 9: if(n) TE[73] = body[0]; break;
  case 0xA: { const uint8 a[16] = {97,99,101,103,105,107,109,111,113,115,117,119,121,123,125,127}; for(size_t i=0;i<n && i<16;i++) { TE[a[i]] = body[i]; MatrixSrc4[i] = S16(body[i]); } break; }
  case 0xB:
  {
   // Source matrix[6]: the six Vertex test extrema
   // X max, Y max, Z max, X min, Y min, Z min, which are source matrix
   // elements 0..5 ([0][0]..[1][1]).
   const uint8 a[6] = {97,99,101,103,105,107};
   for(size_t i = 0; i < n && i < 6; i++) { TE[a[i]] = body[i]; MatrixSrc4[i] = S16(body[i]); }
   break;
  }
  case 0xC: { const uint8 a[2]  = {86,88}; for(size_t i=0;i<n && i<2;i++) TE[a[i]] = body[i]; break; }
  case 0xD: if(n) TE[90] = body[0] & 0x0FFF; break;  // 12-bit register
  case 0xF:
   // The TE control register (address 255) cannot be
   // written by Write TE register (with address); only option 6 writes it.
   // Same Game FX relies on this: it repeatedly issues 8F03 00FF 0035
   // (SPEN on).  Captures of the game show no specular washout; honouring
   // the write turns its pieces white.
   for(size_t i = 0; i + 1 < n; i += 2)
   {
    const uint8 addr = body[i] & 0xFF;
    if(addr == 90)
     TE[addr] = body[i + 1] & 0x0FFF;  // default colour: 12 bits
    else if(addr != 255)
     TE[addr] = body[i + 1];
   }
   break;
 }
 Complete(INT_TESYNC);
}

static void DoWritePE(uint8 option, const uint16* body, size_t n)
{
 if(n)
 {
  const uint16 v = body[0];
  PE[option] = option == 3 ? (v & ~PE_CTRL_PES) : v;
  if(option == 7)
   BuildICTables();
  // SWP (bit 0) swaps, as BSL (bits 2..1) says: 00 and 01 put that buffer in
  // front, 10 exchanges them, 11 does nothing.
  if(option == 5 && (v & 0x0001) && ((v >> 1) & 3) != 3)
   RequestBufferSwap(v);
 }
 Complete(INT_PESYNC);
}

// Option 0: one Z for all, the rectangle, pixels.  Option 1: the rectangle,
// texels for the texture memory.  Option 2: the rectangle, pairs of pixel and Z.
static void DoPutImage(uint8 option, const uint16* body, size_t n)
{
 const uint16 default_z = body[0];
 const size_t step = option == 2 ? 2 : 1;
 if(option == 0 && n)
 {
  body++;
  n--;
 }
 if(option <= 2 && n >= 4)
 {
  const bool write_d = (PE[1] & PE_TGT_WBEN_D) != 0;
  const bool write_z = (PE[1] & PE_TGT_WBEN_Z) != 0;
  uint16* const texture = Texture[PE[0] & (TEX_BANKS - 1)];
  int xl = body[0] & 0x1FF, yt = body[1] & 0xFF, xr = body[2] & 0x1FF, yb = body[3] & 0xFF;
  if(xl > xr) huc_swap_int(&xl, &xr);
  if(yt > yb) huc_swap_int(&yt, &yb);
  size_t p = 4;
  for(int y = yt; y <= yb && p + step <= n; y++)
   for(int x = xl; x <= xr && p + step <= n; x++, p += step)
   {
    if(x >= BufWidth())
     continue;
    const uint32 o = BufAddr(x, y);
    if(option == 1)
    {
     texture[o] = PackColour(body[p], DrawMode);
     continue;
    }
    if(write_d)
    {
     uint16* const d = &DispBuffer[DrawBuffer][o];
     *d = (uint16)((*d & ~PE[2]) | (body[p] & PE[2]));
    }
    if(write_z)
     ZBuffer[o] = option == 2 ? body[p + 1] : default_z;
   }
  CntPxFast += (p - 4) / step;
 }
 Complete(INT_PESYNC);
}

static void DoTriangleList(uint8 option, const uint16* body, size_t n)
{
 size_t p = 0;
 const uint16 dc = DefaultColor();

 if(option == 0) // Vertex color, no normal.
 {
  while(p + 12 <= n)
  {
   Vtx v[3];
   for(int i=0;i<3;i++) { uint16 c = body[p++]; ReadXYZ(body,n,&p,&v[i],c,0,0); }
   DrawTriangle(v[0],v[1],v[2],false,CULL_PROJECTED_AREA);
  }
 }
 else if(option == 1) // Vertex color + vertex normal.
 {
  while(p + 21 <= n)
  {
   Vtx v[3];
   for(int i=0;i<3;i++)
   {
    uint16 c = body[p++];
    ReadXYZ(body,n,&p,&v[i],c,0,0);
    ReadVertexNormalShade(body,n,&p,&v[i],false);
   }
   DrawTriangle(v[0],v[1],v[2],false,CULL_TRANSFORMED_NORMAL);
  }
 }
 else if(option == 2) // Facet color + facet normal.
 {
  while(p + 13 <= n)
  {
   Vtx v[3];
   ReadXYZ(body,n,&p,&v[0],0,0,0);
   ReadXYZ(body,n,&p,&v[1],0,0,0);
   uint16 c = body[p++];
   ReadXYZ(body,n,&p,&v[2],c,0,0);
   float sh = 1.0f;
   float nx = 0.0f, ny = 0.0f, nz = 0.0f;
   float snx = 0.0f, sny = 0.0f, snz = 0.0f;
   ReadNormalShadeEx(body,n,&p,&sh,&nx,&ny,&nz,&snx,&sny,&snz,false);
   for(int i = 0; i < 3; i++) { v[i].color = c; ApplyFacetNormalEx(&v[i], sh, nx, ny, nz, snx, sny, snz); }
   DrawTriangle(v[0],v[1],v[2],false,CULL_PROJECTED_AREA);
  }
 }
 else if(option == 4) // Texture, no normal.
 {
  while(p + 15 <= n)
  {
   Vtx v[3];
   for(int i=0;i<3;i++)
   {
    uint16 u = body[p++], vv = body[p++];
    ReadXYZ(body,n,&p,&v[i],dc,u,vv);
   }
   DrawTriangle(v[0],v[1],v[2],true,CULL_PROJECTED_AREA);
  }
 }
 else if(option == 5) // Texture + vertex normal.
 {
  while(p + 24 <= n)
  {
   Vtx v[3];
   for(int i=0;i<3;i++)
   {
    uint16 u = body[p++], vv = body[p++];
    ReadXYZ(body,n,&p,&v[i],dc,u,vv);
    ReadVertexNormalShade(body,n,&p,&v[i],true);
   }
   DrawTriangle(v[0],v[1],v[2],true,CULL_TRANSFORMED_NORMAL);
  }
 }
 else if(option == 6) // Texture + facet normal.
 {
  while(p + 18 <= n)
  {
   Vtx v[3];
   for(int i=0;i<3;i++)
   {
    uint16 u = body[p++], vv = body[p++];
    ReadXYZ(body,n,&p,&v[i],dc,u,vv);
   }
   float sh = 1.0f;
   float nx = 0.0f, ny = 0.0f, nz = 0.0f;
   float snx = 0.0f, sny = 0.0f, snz = 0.0f;
   ReadNormalShadeEx(body,n,&p,&sh,&nx,&ny,&nz,&snx,&sny,&snz,true);
   for(int i = 0; i < 3; i++) ApplyFacetNormalEx(&v[i], sh, nx, ny, nz, snx, sny, snz);
   DrawTriangle(v[0],v[1],v[2],true,CULL_PROJECTED_AREA);
  }
 }
 else if(option == 8) // Default color, no normal.
 {
  while(p + 9 <= n)
  {
   Vtx v[3];
   for(int i=0;i<3;i++) ReadXYZ(body,n,&p,&v[i],dc,0,0);
   DrawTriangle(v[0],v[1],v[2],false,CULL_PROJECTED_AREA);
  }
 }
 else if(option == 9) // Default color + vertex normal.
 {
  while(p + 18 <= n)
  {
   Vtx v[3];
   for(int i=0;i<3;i++)
   {
    ReadXYZ(body,n,&p,&v[i],dc,0,0);
    ReadVertexNormalShade(body,n,&p,&v[i],false);
   }
   DrawTriangle(v[0],v[1],v[2],false,CULL_TRANSFORMED_NORMAL);
  }
 }
 else if(option == 0xA) // Default color + facet normal.
 {
  while(p + 12 <= n)
  {
   Vtx v[3];
   for(int i=0;i<3;i++) ReadXYZ(body,n,&p,&v[i],dc,0,0);
   float sh = 1.0f;
   float nx = 0.0f, ny = 0.0f, nz = 0.0f;
   float snx = 0.0f, sny = 0.0f, snz = 0.0f;
   ReadNormalShadeEx(body,n,&p,&sh,&nx,&ny,&nz,&snx,&sny,&snz,false);
   for(int i = 0; i < 3; i++) ApplyFacetNormalEx(&v[i], sh, nx, ny, nz, snx, sny, snz);
   DrawTriangle(v[0],v[1],v[2],false,CULL_PROJECTED_AREA);
  }
 }
 Complete(INT_PESYNC);
}

static void DoTriangleStrip(uint8 option, const uint16* body, size_t n)
{
 Vtx verts[0x400];
 size_t verts_count = 0;
 size_t p = 0;
 const uint16 dc = DefaultColor();

 if(option == 2 || option == 6 || option == 0xA) // Facet-normal strip.
 {
  const bool textured = (option == 6);
  while(p < n)
  {
   Vtx v;
   if(textured)
   {
    if(p + 5 > n) break;
    uint16 u = body[p++], vv = body[p++];
    if(!ReadXYZ(body, n, &p, &v, dc, u, vv)) break;
   }
   else if(option == 2)
   {
    // From the third vertex on, each vertex is preceded by the
    // facet colour of the triangle it completes (the first two carry none).
    uint16 fc = dc;
    if(verts_count >= 2)
    {
     if(p + 4 > n) break;
     fc = body[p++];
    }
    else if(p + 3 > n) break;
    if(!ReadXYZ(body, n, &p, &v, fc, 0, 0)) break;
   }
   else
   {
    if(p + 3 > n) break;
    if(!ReadXYZ(body, n, &p, &v, dc,0,0)) break;
   }
   if(verts_count < sizeof(verts) / sizeof(verts[0])) verts[verts_count++] = v;
   if(verts_count >= 3)
   {
    float sh = 1.0f;
    float nx = 0.0f, ny = 0.0f, nz = 0.0f;
    float snx = 0.0f, sny = 0.0f, snz = 0.0f;
    if(!ReadNormalShadeEx(body, n, &p, &sh, &nx, &ny, &nz, &snx, &sny, &snz, textured))
     break;
    Vtx a = verts[verts_count - 3];
    Vtx b = verts[verts_count - 2];
    Vtx c = verts[verts_count - 1];
    if(option == 2)
     a.color = b.color = c.color;
    ApplyFacetNormalEx(&a, sh, nx, ny, nz, snx, sny, snz);
    ApplyFacetNormalEx(&b, sh, nx, ny, nz, snx, sny, snz);
    ApplyFacetNormalEx(&c, sh, nx, ny, nz, snx, sny, snz);
    // Even-numbered triangles (counting from 1) are swapped so that a
    // front-facing one arrives counter-clockwise; the packet's first vertex
    // (a) is then argument 2.
    if((verts_count - 1) & 1)
     DrawTriangleEx(b, a, c, textured, CULL_PROJECTED_AREA, 1);
    else
     DrawTriangle(a, b, c, textured, CULL_PROJECTED_AREA);
   }
  }
  Complete(INT_PESYNC);
  return;
 }

 while(p < n)
 {
  Vtx v;
  if(option == 0) // Vertex color.
  {
   if(p + 4 > n) break;
   uint16 c = body[p++];
   ReadXYZ(body,n,&p,&v,c,0,0);
  }
  else if(option == 1) // Vertex color + vertex normal.
  {
   if(p + 7 > n) break;
   uint16 c = body[p++];
   ReadXYZ(body,n,&p,&v,c,0,0);
   ReadVertexNormalShade(body,n,&p,&v,false);
  }
  else if(option == 4) // Texture.
  {
   if(p + 5 > n) break;
   uint16 u = body[p++], vv = body[p++];
   ReadXYZ(body,n,&p,&v,dc,u,vv);
  }
  else if(option == 5) // Texture + vertex normal.
  {
   if(p + 8 > n) break;
   uint16 u = body[p++], vv = body[p++];
   ReadXYZ(body,n,&p,&v,dc,u,vv);
   ReadVertexNormalShade(body,n,&p,&v,true);
  }
  else if(option == 8) // Default color.
  {
   if(p + 3 > n) break;
   ReadXYZ(body,n,&p,&v,dc,0,0);
  }
  else if(option == 9) // Default color + vertex normal.
  {
   if(p + 6 > n) break;
   ReadXYZ(body,n,&p,&v,dc,0,0);
   ReadVertexNormalShade(body,n,&p,&v,false);
  }
  else
   break;
  if(verts_count < sizeof(verts) / sizeof(verts[0])) verts[verts_count++] = v;
 }
 for(size_t i = 2; i < verts_count; i++)
 {
  const bool textured = (option == 4 || option == 5);
  const CullMode cull_mode = (option == 1 || option == 5 || option == 9) ? CULL_TRANSFORMED_NORMAL : CULL_PROJECTED_AREA;
  // Swapped triangles keep the packet's first vertex (i-2) as argument 2.
  if(i & 1)
   DrawTriangleEx(verts[i-1], verts[i-2], verts[i], textured, cull_mode, 1);
  else
   DrawTriangle(verts[i-2], verts[i-1], verts[i], textured, cull_mode);
 }
 Complete(INT_PESYNC);
}

// Packet layouts of poly lines and line lists:
//  0 vertex colour:            c x y z
//  1 vertex colour + normal:   c x y z nx ny nz
//  2 facet colour + normal:    poly line: x y z, then per segment c x y z nx ny nz;
//                              line list: per line x y z c x y z nx ny nz
//  8 default colour:           x y z
//  9 default colour + normal:  x y z nx ny nz
//  A default colour + facet:   poly line: x y z, then per segment x y z nx ny nz;
//                              line list: per line x y z x y z nx ny nz
static void DoLines(uint8 option, const uint16* body, size_t n, bool list)
{
 if(!(option == 0 || option == 1 || option == 2 || option == 8 || option == 9 || option == 0xA))
 {
  Complete(INT_PESYNC);
  return;
 }
 Vtx verts[0x100];
 size_t verts_count = 0;
 size_t p = 0;
 const uint16 dc = DefaultColor();
 const bool facet = (option == 2 || option == 0xA);
 const bool vnormal = (option == 1 || option == 9);
 while(p < n && verts_count < sizeof(verts) / sizeof(verts[0]))
 {
  // Does this vertex complete a segment?
  const bool completes = list ? (verts_count & 1) != 0 : verts_count >= 1;
  uint16 c = dc;
  if(option == 0 || option == 1 || (option == 2 && completes))
  {
   if(p >= n) break;
   c = body[p++];
  }
  Vtx v;
  if(!ReadXYZ(body, n, &p, &v, c, 0, 0))
   break;
  if(vnormal && !ReadVertexNormalShade(body, n, &p, &v, false))
   break;
  verts[verts_count++] = v;
  if(facet && completes)
  {
   float sh = 1.0f, nx = 0.0f, ny = 0.0f, nz = 0.0f, snx = 0.0f, sny = 0.0f, snz = 0.0f;
   if(!ReadNormalShadeEx(body, n, &p, &sh, &nx, &ny, &nz, &snx, &sny, &snz, false))
    break;
   Vtx a = verts[verts_count - 2];
   Vtx b = verts[verts_count - 1];
   a.color = b.color = c;
   ApplyFacetNormalEx(&a, sh, nx, ny, nz, snx, sny, snz);
   ApplyFacetNormalEx(&b, sh, nx, ny, nz, snx, sny, snz);
   DrawLine3D(a, b);
  }
 }
 if(!facet)
 {
  for(size_t i = 1; i < verts_count; i += (list ? 2 : 1))
   DrawLine3D(verts[i - 1], verts[i]);
 }
 Complete(INT_PESYNC);
}

static void DoMisc(uint8 option, const uint16* body, size_t n)
{
 if(option == 0 && n >= 6)
 {
  // Fill D/Z buffer: xleft, ytop, xright, ybottom, d, z.
  FillRect(body[0] & 0x1FF, body[1] & 0xFF, body[2] & 0x1FF, body[3] & 0xFF, body[4], body[5]);
  Complete(INT_PESYNC);
  return;
 }

 if(option == 1)
 {
  // Vertex test: each vertex (x, y, z, 1.0.15) is
  // transformed by the object matrix as for drawing, and the largest and
  // smallest x', y', z' (1.8.7) are kept in source matrix[0..5]:
  // [0] X max, [1] Y max, [2] Z max, [3] X min, [4] Y min, [5] Z min.  The
  // program sets their starting values with Write TE register (source
  // matrix[6]) and reads them through Matrix copy (source to result).
  // The x', y', z' values are taken as ProjectVertex computes them (rounded,
  // 1.8.7); whether the TE saturates a value past 16 bits is not known.
  const uint8 maddr[3][4] = { { 2, 4, 12, 14 }, { 16, 20, 22, 30 }, { 32, 34, 38, 40 } };
  for(size_t p = 0; p + 3 <= n; p += 3)
  {
   const int32 v[3] = { S16(body[p]), S16(body[p + 1]), S16(body[p + 2]) };
   CntVerts++;
   for(int r = 0; r < 3; r++)
   {
    const int64 acc = (int64)Matrix187Raw(maddr[r][0], r == 0 ? 0x80 : 0) * v[0] +
                      (int64)Matrix187Raw(maddr[r][1], r == 1 ? 0x80 : 0) * v[1] +
                      (int64)Matrix187Raw(maddr[r][2], r == 2 ? 0x80 : 0) * v[2] +
                      (int64)Matrix187Raw(maddr[r][3], 0) * 32768;
    const int16 c = (int16)(uint16)(uint32)((acc + (1 << 14)) >> 15);
    if(c > MatrixSrc4[r]) MatrixSrc4[r] = c;
    if(c < MatrixSrc4[r + 3]) MatrixSrc4[r + 3] = c;
   }
  }
  CopyMatrixToTESource(MatrixSrc4);
  Complete(INT_TESYNC);
  return;
 }

 if(option >= 3 && option <= 0xF)
 {
  switch(option)
  {
   case 3: // matrix op 3 x vector (1.0.15)
    if(n >= 3)
    {
     const int16 vec[3] = { S16(body[0]), S16(body[1]), S16(body[2]) };
     MatrixVecOp(vec, MatrixSrc4, MatrixDst4);
    }
    break;
   case 4: // matrix op 4x4 (1.0.15)
   case 6: // matrix op 4x4 (1.8.7)
    if(n >= 16)
    {
     int16 cmd[16];
     for(int i = 0; i < 16; i++) cmd[i] = S16(body[i]);
     MatrixOp(cmd, MatrixSrc4, MatrixDst4, 4, option == 4 ? 15 : 7);
    }
    break;
   case 5: // matrix op 3x3 (1.0.15)
   case 7: // matrix op 3x3 (1.8.7)
    if(n >= 9)
    {
     int16 cmd[16] = { 0 };
     for(int r = 0; r < 3; r++)
      for(int c = 0; c < 3; c++)
       cmd[r * 4 + c] = S16(body[r * 3 + c]);
     MatrixOp(cmd, MatrixSrc4, MatrixDst4, 3, option == 5 ? 15 : 7);
    }
    break;
   case 8: // destination -> source
    memcpy(MatrixSrc4, MatrixDst4, sizeof(MatrixSrc4));
    CopyMatrixToTESource(MatrixSrc4);
    break;
   case 9: // destination -> object
    CopyMatrixToTEObject(MatrixDst4);
    break;
   case 0xA: // destination -> normal (3x3)
   {
    const uint8 a[9]  = {56,58,60,62,64,66,68,70,72};
    for(int i = 0; i < 9; i++)
     TE[a[i]] = (uint16)MatrixDst4[(i / 3) * 4 + (i % 3)];
    break;
   }
   case 0xB: // destination -> result
    for(int i = 0; i < 16; i++)
     Results[i] = (uint16)MatrixDst4[i];
    break;
   case 0xC: // source[6] -> result[0..5]
    for(int i = 0; i < 6; i++)
     Results[i] = (uint16)MatrixSrc4[i];
    break;
   case 0xD: // result -> source
    for(int i = 0; i < 16; i++)
     MatrixSrc4[i] = S16(Results[i]);
    CopyMatrixToTESource(MatrixSrc4);
    break;
   case 0xE: // destination vector -> light1 vector
   case 0xF: // destination vector -> light2 vector
   {
    const uint8 l1[3] = {74,76,78}, l2[3] = {80,82,84};
    const uint8* a = (option == 0xE) ? l1 : l2;
    for(int i = 0; i < 3; i++)
     TE[a[i]] = (uint16)MatrixDst4[i * 4];
    break;
   }
  }
  Complete(INT_TESYNC);
  return;
 }

 if(option == 2)
  Complete(INT_TESYNC);
 else
  Complete(INT_PESYNC | INT_TESYNC);
}

static void ProcessCommand(const uint16* cmd, size_t count)
{
 if(!count)
  return;
 if(cmd[0] == 0xBEEF)
  return;
#ifdef HUC6273_TRACE
 if(TraceFP()) { fprintf(TraceFP(), "CMD"); for(size_t i = 0; i < count; i++) fprintf(TraceFP(), " %04x", cmd[i]); fprintf(TraceFP(), "\n"); }
#endif

 const uint16 h = cmd[0];
 const uint8 op = (h >> 12) & 0xF;
 const uint8 option = (h >> 8) & 0xF;
 const uint16* body = cmd + 1;
 const size_t n = count - 1;

 // While a Vblank swap is pending, a PE frame control write
 // (dummy swap or another swap), a read of a PE register or a command that
 // touches buffer memory waits for the swap.  Other PE register writes do not
 // wait: they overtake the swap and the clear that follows it.
 const bool memory = op == OP_TRIANGLE_STRIP || op == OP_TRIANGLE_LIST ||
                     op == OP_POLY_LINE || op == OP_LINE_LIST ||
                     op == OP_PUT_IMAGE || op == OP_READ_PIXEL ||
                     (op == OP_MISC && option == 0);
 if(SwapPending && SwapPendingVsync &&
    (memory || (op == OP_WRITE_PE_REGISTERS && option == 5) || op == OP_READ_PE_REGISTERS))
  PEStalled = true;
 if(memory)
  FinishSwap();

 switch(op)
 {
  case OP_NOP: Complete(INT_AEMP); break;
  case OP_TRIANGLE_STRIP: DoTriangleStrip(option, body, n); break;
  case OP_TRIANGLE_LIST: DoTriangleList(option, body, n); break;
  case OP_POLY_LINE: DoLines(option, body, n, false); break;
  case OP_LINE_LIST: DoLines(option, body, n, true); break;
  case OP_PUT_IMAGE: DoPutImage(option, body, n); break;
  case OP_READ_PIXEL:
   if(n >= 2)
   {
    const int x = body[0] & 0x1FF, y = body[1] & 0xFF;
    if(option == 1)
    {
     // A texel of the PE texture select bank
     ReadBack = UnpackColour(Texture[PE[0] & (TEX_BANKS - 1)][BufAddr(x, y)]);
    }
    else
     ReadBack = (PE[1] & PE_TGT_RBSEL) ? ZBuffer[BufAddr(x, y)] : DispBuffer[DrawBuffer][BufAddr(x, y)];
   }
   Complete(INT_RBDONE);
   break;
  case OP_WRITE_TE_REGISTERS: DoWriteTE(option, body, n); break;
  case OP_WRITE_PE_REGISTERS: DoWritePE(option, body, n); break;
  case OP_MISC: DoMisc(option, body, n); break;
  case OP_READ_TE_REGISTERS:
   ReadBack = n ? TE[body[0] & 0xFF] : 0;
   Complete(INT_RBDONE);
   break;
  case OP_READ_PE_REGISTERS:
   ReadBack = PE[option];
   Complete(INT_RBDONE);
   break;
  case OP_WRITE_LUT:
   if(n)
    LUT[option & 3] = body[0] & 0x0FFF;
   Complete(INT_PESYNC);
   break;
  case OP_READ_LUT:
   ReadBack = LUT[option & 3];
   Complete(INT_RBDONE);
   break;
 default:
   Complete(INT_CSE);
   break;
 }
}

// AEMP is due once, when the FIFO has drained: replace any earlier pending one.
static void FifoEmptied(uint64 now)
{
 TimedPost(now);
 TimedCount[0] = 0;  // TimedBit[0] is INT_AEMP
 TimedSchedule(INT_AEMP, HucMax(TEFree, now), now);
}

// Run one command and post its completions when the hardware would have
// finished it (see "Command timing" above).
static void ProcessCommandTimed(const uint16* cmd, size_t count)
{
 if(!count || cmd[0] == 0xBEEF)
  return;
 const uint64 now = HucNow();
 const uint64 v0 = CntVerts, slow0 = CntPxSlow, fast0 = CntPxFast;
 const uint8 op = (cmd[0] >> 12) & 0xF;
 const uint8 option = (cmd[0] >> 8) & 0xF;

 InCommand = true;
 CmdBits = 0;
 ProcessCommand(cmd, count);
 InCommand = false;

 const uint64 te_start = HucMax(now, TEFree);
 // Lit vertices: TE control LTEN in I-C mode, on a primitive with normals
 // (vertex normal options 1, 5, 9; facet normal options 2, 6, A).
 const bool lit = (op == OP_TRIANGLE_STRIP || op == OP_TRIANGLE_LIST || op == OP_POLY_LINE || op == OP_LINE_LIST) &&
                  (option == 1 || option == 2 || option == 5 || option == 6 || option == 9 || option == 0xA) &&
                  (TE[255] & TE_CTRL_LTEN) && (TE[255] & TE_CTRL_ICM);
 const uint64 te_end = te_start + (CntVerts - v0) * (uint64)(lit ? HUC_CYC_PER_LIT_VERTEX : HUC_CYC_PER_VERTEX);
 TEFree = te_end;
 const bool draws = op == OP_TRIANGLE_STRIP || op == OP_TRIANGLE_LIST || op == OP_POLY_LINE ||
                    op == OP_LINE_LIST || op == OP_PUT_IMAGE || op == OP_READ_PIXEL ||
                    (op == OP_MISC && option == 0);
 if(draws)
  PEFree = HucMax(HucMax(PEFree, te_start) + PixelCycles(CntPxSlow - slow0, CntPxFast - fast0), te_end);
 const uint64 pe_done = HucMax(PEFree, te_end);
 const bool pe_read = op == OP_READ_PIXEL || op == OP_READ_PE_REGISTERS || op == OP_READ_LUT;

 uint16 bits = CmdBits;
 // TESYNC is raised only by the TE
 // sync command, PESYNC only by a PE control register write with PES set
 // (bit 7).  The command handlers raise them more widely, which did no harm
 // while everything finished at once; with timing, a late one from another
 // command would end a wait early.
 if(!(op == OP_MISC && option == 2))
  bits &= ~INT_TESYNC;
 if(!(op == OP_WRITE_PE_REGISTERS && option == 3 && count > 1 && (cmd[1] & 0x0080)))
  bits &= ~INT_PESYNC;
 if(PEStalled)
 {
  const uint16 held = bits & (pe_read ? (INT_PESYNC | INT_RBDONE) : INT_PESYNC);
  HeldPEBits |= held;
  bits &= ~held;
 }
 TimedSchedule(bits & INT_PESYNC, pe_done, now);
 TimedSchedule(bits & INT_RBDONE, pe_read ? pe_done : te_end, now);
 TimedSchedule(bits & ~(INT_PESYNC | INT_RBDONE | INT_AEMP), te_end, now);

 // FIFO: the command's words wait for the TE.  AEMP (with the default
 // AEMPWD of 32: the FIFO is empty) is due when the TE has taken everything
 // queued so far; AFL when the free words fall to AFLWD.
 if(te_end > now)
  FifoQPush(te_start, te_end, (uint32)count);
 FifoEmptied(now);
 if(FifoAvailable(now) <= (uint32)(FIFOControl & 0xF))
  InterruptStatus |= INT_AFL;
}

static void DrainFIFO(void)
{
 for(;;)
 {
  if(PendingFIFOEmpty())
   return;
  if(PendingFIFO[0] == 0xBEEF)
  {
   PendingFIFOPopFrontN(1);
   continue;
  }
  const uint16 header = PendingFIFO[0];
  const uint8 op = (header >> 12) & 0xF;

  // NOP is only opcode 0/option 0 in the command set.  Texture streams
  // place raw pixel halfwords between 0x61FF PutImage chunks; these data words
  // often decode as opcode 0 with nonzero option/length.  Drop opcode-0 words
  // singly so the FIFO parser can resynchronize on the next real command
  // header instead of consuming a large fake NOP packet.
  if(op == OP_NOP)
  {
   PendingFIFOPopFrontN(1);
   FifoEmptied(HucNow());
   continue;
  }

  uint8 length = header & 0xFF;
  if(length == 0)
   length = 1;
  if(PendingFIFOCountLive < length)
   return;
  ProcessCommandTimed(&PendingFIFO[0], length);
  PendingFIFOPopFrontN(length);
 }
}

static void RunCMT(void)
{
 uint32 pos = CMTStartAddress;
 uint32 remaining = CMTByteCount >> 1;
 if(!remaining)
  return;
 while(remaining && !Halted)
 {
  const uint16 h = ReadTableWord(CMTBankSelect, pos);
  if(h == 0xBEEF)
  {
   pos += 2;
   remaining--;
   continue;
  }
  uint32 len = h & 0xFF;
  if(len == 0) len = 1;
  if(len > remaining)
   break;
  uint16 tmp[0x100];
  for(uint32 i = 0; i < len; i++)
   tmp[i] = ReadTableWord(CMTBankSelect, pos + i * 2);
  ProcessCommandTimed(tmp, len);
  pos += len * 2;
  remaining -= len;
 }
 CMTUntil = HucMax(TEFree, HucNow());
 TimedSchedule(INT_CMDONE, HucMax(HucMax(TEFree, PEFree), HucNow()), HucNow());
}

uint8 HuC6273_Read8(uint32 A)
{
 uint16 v = HuC6273_Read16(A & ~1);
 return (uint8)(v >> ((A & 1) * 8));
}

uint16 HuC6273_Read16(uint32 A)
{
 const uint64 now = HucNow();
 A &= 0xFFFFE;
 if(A >= 0x10000 && A < 0x40000)
 {
  // The texture memory, packed (two texels' low 8 bits a word) or not.
  FinishSwap();
  if(A < 0x20000)
   return ReadTableWord(CMTBankSelect, A & 0xFFFF);
  return Texture[CMTBankSelect & (TEX_BANKS - 1)][(A - 0x20000) >> 1];
 }

 switch(A)
 {
  case 0x00000:
  case 0x00002: return (CMTUntil > now || Halted) ? 0 : FifoAvailable(now); // AFW: free FIFO words (see FifoAvailable)
  case 0x00004: return FIFOControl;
  case 0x00006: return CMTBankSelect;
  case 0x00008: return CMTStartAddress;
  case 0x0000A: return CMTByteCount;
  case 0x0000C: return InterruptMask;
  case 0x0000E: return 0;
  case 0x00010: TimedPost(now); return InterruptStatus;
  case 0x00012: return ReadBack;
  case 0x00014: return HorizontalTiming;
  case 0x00016: return VerticalTiming;
  case 0x00018: return SCTAddress;
  case 0x0001A: return SpriteControl;
  case 0x0001C: return CDResult[0];
  case 0x0001E: return CDResult[1];
  case 0x00020: return SPWindowX[0];
  case 0x00022: return SPWindowY[0];
  case 0x00024: return SPWindowX[1];
  case 0x00026: return SPWindowY[1];
  case 0x00028:
  {
   // What can be written, and the busy bits, which follow the command timing:
   // PBSY 3, TBSY 4, SBSY 5, MBSY 6 (a Vblank swap is waiting), RZBSY 7,
   // VSY 9, VBL 10, BCBSY 11 (buffer clear), CMBSY 12.
   uint16 v = MiscStatus;
   if(PEFree > now) v |= (1 << 3) | (1 << 7);
   if(TEFree > now || (TECodeControl & 1)) v |= 1 << 4;
   if(SPFree > now) v |= 1 << 5;
   if(SwapPending && SwapPendingVsync) v |= 1 << 6;
   if(CurLine < 3) v |= 1 << 9;
   if(CurLine < (ShowVTiming & 0x7F) || CurLine >= (ShowVTiming >> 7)) v |= 1 << 10;
   if(ClearUntil > now) v |= 1 << 11;
   if(CMTUntil > now) v |= 1 << 12;
   return v;
  }
  case 0x0002A: return ErrorStatus;
  case 0x0002C: return DisplayControl;
  case 0x0002E: return (1 << 8) | 1; // 9 bits wide, 16 banks; revision 1
  case 0x00030: return TECodeControl;
  case 0x00032: return TEAddressControl;
  case 0x0003C: return RasterHit;
  case 0x00040: return PixelEngineTest;
  case 0x00042: return MemoryTest;
 }
 if(A >= 0x00060 && A <= 0x0007E)
  return Results[(A >> 1) & 0xF];
 return 0;
}

// Everything but the memories as after a hard reset.
static void ResetRegisters(void)
{
 TimingIdle();
 FIFOControl = 0x0205;
 CMTBankSelect = 0;
 CMTStartAddress = 0;
 CMTByteCount = 0;
 InterruptMask = 0;
 InterruptStatus = INT_AEMP;
 ReadBack = 0;
 HorizontalTiming = 0x94A9;
 VerticalTiming = ShowVTiming = 0x8193;
 SCTAddress = SpriteControl = 0;
 CDResult[0] = CDResult[1] = 0;
 SPWindowX[0] = SPWindowX[1] = 0;
 SPWindowY[0] = SPWindowY[1] = 0xFF;
 MiscStatus = 0;
 ErrorStatus = 0x0011;
 DisplayControl = CurDisplay = ShowDisplay = 0x1200;
 RasterHit = 0;
 TECodeControl = TEAddressControl = 0;
 PixelEngineTest = MemoryTest = 0;
 memset(Results, 0, sizeof(Results));
 memset(TE, 0, sizeof(TE));
 memset(PE, 0, sizeof(PE));
 memset(LUT, 0, sizeof(LUT));
 MatrixIdentity(MatrixSrc4);
 MatrixIdentity(MatrixDst4);
 ObjectMatrixValid = false;
 TE[2] = TE[20] = TE[38] = 0x0080; // object matrix identity, 1.8.7
 // The window scale, window clip, mesh pattern and default colour are
 // undefined at reset; start from a 256x256 scale, the 256x240 display as
 // clip window, no mesh and white.
 TE[75] = 0x0080; TE[77] = 0x0080; TE[79] = 0xFF80; TE[81] = 0x0080;
 TE[69] = 255; TE[71] = 239;
 TE[73] = 0xFFFF;
 TE[90] = 0x0FFF;
 // PE reset values: target WBEN=11 RBSEL=0, mask and clear mask all ones, PE
 // control ZCAT=1 with every other bit 0, clear Z 0x0000 (the farthest
 // value), frame control SWV=1 BSL=10 SWP=0, I-C mask I3C6.
 PE[1] = PE_TGT_WBEN_D | PE_TGT_WBEN_Z;
 PE[2] = 0xFFFF;
 PE[3] = DrawMode = ShowMode = PE_CTRL_ZCAT;
 PE[5] = 0x000C;
 PE[7] = 0x0E3F;
 PE[10] = 0xFFFF;
 BuildICTables();
 PendingFIFOCountLive = 0;
 FrontBuffer = 0;
 DrawBuffer = 1;
 PendingBuffer = 2;
 FrontID = 0;
 SwapPending = SwapPendingVsync = false;
 PEStalled = false;
 HeldPEBits = 0;
 ClearDue = false;
 ClearUntil = CMTUntil = 0;
 FrameCount = 0;
 Halted = false;
}

static void WriteRegister(uint32 A, uint16 V)
{
#ifdef HUC6273_TRACE
 if(A > 3 && TraceFP()) fprintf(TraceFP(), "REG %05x %04x\n", A, V);
#endif
 const uint64 now = HucNow();
 switch(A)
 {
  case 0x00000:
  case 0x00002:
   // Nobody listens while a command macro runs, or after an automatic swap.
   if(CMTUntil > now || Halted)
    break;
   PendingFIFOPush(V);
   DrainFIFO();
   break;
  case 0x00004: FIFOControl = V; break;
  case 0x00006: CMTBankSelect = V & 0x1F; break;
  case 0x00008: CMTStartAddress = V & 0xFFFE; break;
  case 0x0000A:
   CMTByteCount = V & 0xFFFE;
   FinishSwap();
   RunCMT();
   break;
  case 0x0000C: InterruptMask = V; break;
  case 0x0000E: InterruptStatus &= ~V; break;
  case 0x00010: InterruptStatus |= V; break; // for tests: raises them
  case 0x00012: ReadBack = V; InterruptStatus |= INT_RBDONE; break;
  case 0x00014: HorizontalTiming = V; break;
  case 0x00016: VerticalTiming = V; break;
  case 0x00018: SCTAddress = V; break;
  case 0x0001A:
  {
   // Sprites are drawn at the pixel rates (Z-compared ones are the slow kind).
   const uint64 slow0 = CntPxSlow, fast0 = CntPxFast;
   SpriteControl = V;
   ExecuteSprites();
   SPFree = HucMax(now, SPFree) + PixelCycles(CntPxSlow - slow0, CntPxFast - fast0);
   Complete(0);
   TimedSchedule(INT_SPDONE, SPFree, now);
   break;
  }
  case 0x0001C: CDResult[0] = V; break;
  case 0x0001E: CDResult[1] = V; break;
  case 0x00020: SPWindowX[0] = V; break;
  case 0x00022: SPWindowY[0] = V; break;
  case 0x00024: SPWindowX[1] = V; break;
  case 0x00026: SPWindowY[1] = V; break;
  case 0x00028: MiscStatus = V & (MISC_SEL | MISC_GSTD | MISC_FGST | MISC_NTRM); break;
  case 0x0002C: DisplayControl = V; break;
  case 0x0002E:
   StatusControl = V;
   if(V & 2)
    ResetRegisters();
   else if(V & 1)
   {
    // The units stop and the FIFO is emptied; registers and memories stay,
    // and so does a swap that waits.
    TimingIdle();
    PendingFIFOCountLive = 0;
    CMTUntil = 0;
    Halted = false;
    PEStalled = false;
    HeldPEBits = 0;
    InterruptStatus |= INT_AEMP;
    ErrorStatus = 0x0011;
   }
   break;
  case 0x00030: TECodeControl = V; break;
  case 0x00032: TEAddressControl = V; break;
  case 0x0003C:
   RasterHit = V;
   if(CurLine && CurLine == (V & 0x1FF))
    InterruptStatus |= INT_RHIT;
   break;
  case 0x00040: PixelEngineTest = V; break;
  case 0x00042: MemoryTest = V; break;
 }
}

void HuC6273_Write16(uint32 A, uint16 V)
{
 A &= 0xFFFFE;
 if(A >= 0x10000 && A < 0x40000)
 {
  uint16* const t = Texture[CMTBankSelect & (TEX_BANKS - 1)];
  FinishSwap();
  if(A < 0x20000)
  {
   t[A & 0xFFFF] = V & 0xFF;
   t[(A & 0xFFFF) + 1] = V >> 8;
  }
  else
   t[(A - 0x20000) >> 1] = V & 0x1FF;
  return;
 }
 WriteRegister(A, V);
 IRQChanged();
}

// The low half first; the command FIFO answers at two addresses for this.
void HuC6273_Write32(uint32 A, uint32 V)
{
 A &= 0xFFFFC;
#ifdef HUC6273_TRACE
 if(TraceFP()) fprintf(TraceFP(), "W32 %05x %08x\n", A, V);
#endif
 HuC6273_Write16(A, (uint16)V);
 HuC6273_Write16(A + 2, (uint16)(V >> 16));
}

void HuC6273_Write8(uint32 A, uint8 V)
{
 uint16 old = HuC6273_Read16(A & ~1);
 if(A & 1)
  old = (old & 0x00FF) | ((uint16)V << 8);
 else
  old = (old & 0xFF00) | V;
 HuC6273_Write16(A & ~1, old);
}

void HuC6273_Reset(void)
{
 ResetRegisters();
 StatusControl = 0;
 CurLine = 0;
 BlankSeen = false;
 ClearMemory();
 IRQOn = false;
 PCFXIRQ_Assert(PCFXIRQ_SOURCE_HUC6273, false);
}

int HuC6273_StateAction(StateMem *sm, int load, int data_only)
{
 uint32 PendingFIFOCount = 0;
 uint16 PendingFIFOData[0x200];
 memset(PendingFIFOData, 0, sizeof(PendingFIFOData));

 if(!load)
 {
  PendingFIFOCount = (uint32)(PendingFIFOCountLive < 0x200 ? PendingFIFOCountLive : 0x200);
  for(uint32 i = 0; i < PendingFIFOCount; i++)
   PendingFIFOData[i] = PendingFIFO[i];
 }

 SFORMAT StateRegs[] =
 {
  SFVAR(FIFOControl),
  SFVAR(CMTBankSelect),
  SFVAR(CMTStartAddress),
  SFVAR(CMTByteCount),
  SFVAR(InterruptMask),
  SFVAR(InterruptStatus),
  SFVAR(ReadBack),
  SFVAR(HorizontalTiming),
  SFVAR(VerticalTiming),
  SFVAR(SCTAddress),
  SFVAR(SpriteControl),
  SFARRAY16(CDResult, 2),
  SFARRAY16(SPWindowX, 2),
  SFARRAY16(SPWindowY, 2),
  SFVAR(MiscStatus),
  SFVAR(ErrorStatus),
  SFVAR(DisplayControl),
  SFVAR(StatusControl),
  SFVAR(RasterHit),
  SFVAR(TECodeControl),
  SFVAR(TEAddressControl),
  SFVAR(PixelEngineTest),
  SFVAR(MemoryTest),
  SFARRAY16(Results, 16),
  SFARRAY16(TE, 256),
  SFARRAY16(PE, 16),
  SFARRAY16(LUT, 4),
  SFARRAY16(MatrixSrc4, 16),
  SFARRAY16(MatrixDst4, 16),
  SFVAR(ObjectMatrixValid),
  SFARRAY16(&DispBuffer[0][0], 3 * BUF_SIZE),
  SFARRAY16(ZBuffer, BUF_SIZE),
  SFARRAY16(&Texture[0][0], TEX_BANKS * BUF_SIZE),
  SFVAR(FrontID),
  SFVAR(DrawMode),
  SFVAR(ShowMode),
  SFVAR(CurDisplay),
  SFVAR(ShowDisplay),
  SFVAR(FrameCount),
  SFVAR(Halted),
  SFVAR(CurLine),
  SFVAR(ShowVTiming),
  SFVAR(BlankSeen),
  SFVAR(ClearDue),
  SFVAR(ClearUntil),
  SFVAR(CMTUntil),
  SFVAR(FrontBuffer),
  SFVAR(DrawBuffer),
  SFVAR(PendingBuffer),
  SFVAR(SwapPending),
  SFVAR(SwapPendingVsync),
  SFVAR(PEStalled),
  SFVAR(HeldPEBits),
  SFVAR(TimeBase),
  SFVAR(TimeNowTS),
  SFVAR(TEFree),
  SFVAR(PEFree),
  SFVAR(SPFree),
  SFVAR(SwapReadyTime),
  SFARRAY64(&TimedQ[0][0], TIMED_BITS * TIMED_QLEN),
  SFARRAY32(TimedHead, TIMED_BITS),
  SFARRAY32(TimedCount, TIMED_BITS),
  SFARRAY64(FifoQStart, FIFOQ_LEN),
  SFARRAY64(FifoQEnd, FIFOQ_LEN),
  SFARRAY32(FifoQWords, FIFOQ_LEN),
  SFVAR(FifoQHead),
  SFVAR(FifoQCount),
  SFVAR(PendingFIFOCount),
  SFARRAY16(PendingFIFOData, 0x200),
  SFEND
 };

 int ret = MDFNSS_StateAction(sm, load, data_only, StateRegs, "HUC3", true);
 if(load)
 {
  if(FrontBuffer < 0 || FrontBuffer > 2) FrontBuffer = 0;
  if(DrawBuffer < 0 || DrawBuffer > 2 || DrawBuffer == FrontBuffer) DrawBuffer = (FrontBuffer + 1) % 3;
  if(PendingBuffer < 0 || PendingBuffer > 2 || PendingBuffer == FrontBuffer || PendingBuffer == DrawBuffer) PendingBuffer = 3 - FrontBuffer - DrawBuffer;
  FrontID &= 1;
  BuildICTables();
  if(!SwapPending) { SwapPendingVsync = false; PEStalled = false; HeldPEBits = 0; }
  HeldPEBits &= INT_PESYNC | INT_RBDONE;
  for(int b = 0; b < TIMED_BITS; b++)
  {
   TimedHead[b] %= TIMED_QLEN;
   if(TimedCount[b] > TIMED_QLEN) TimedCount[b] = TIMED_QLEN;
  }
  InCommand = false;
  FifoQHead %= FIFOQ_LEN;
  if(FifoQCount > FIFOQ_LEN) FifoQCount = FIFOQ_LEN;
  PendingFIFOCountLive = 0;
  if(PendingFIFOCount > 0x200) PendingFIFOCount = 0x200;
  for(uint32 i = 0; i < PendingFIFOCount; i++)
   PendingFIFOPush(PendingFIFOData[i]);
 }
 return ret;
}

bool HuC6273_Init(void)
{
 HuC6273_Reset();
 return TRUE;
}

// The chip's pixels for a line of the picture, as the HuC6261 takes them in
// place of the lower HuC6270's: 9 bits, bit 8 set for its sprite palette.
// line counts from the vertical sync; a line has 256 dots, or 342 with the
// faster dot clock.  False when the HuC6270 is the one connected.
bool HuC6273_Line(uint16* out, int line, int dots)
{
 if(!(MiscStatus & MISC_SEL))
  return false;
 memset(out, 0, dots * sizeof(*out));

 // The timing registers place the picture after the syncs.  67 and 89 dots
 // after the horizontal one is where the line seen here begins.
 const bool wide = (ShowMode & PE_CTRL_WDM) != 0;
 const int top = ShowVTiming & 0x7F, left = HorizontalTiming & 0x7F;
 const int y = line - top;
 const int w = huc_min_int(wide ? 320 : 256, (HorizontalTiming >> 7) - left);
 const int x0 = left + (wide ? 7 : 6) - (dots > 256 ? 89 : 67);
 if((ShowDisplay & DC_VOD) || y < 0 || y >= huc_min_int(wide ? 200 : 256, (ShowVTiming >> 7) - top))
  return true;

 const uint16* const src = DispBuffer[FrontBuffer];
 for(int x = huc_max_int(0, -x0); x < w && x0 + x < dots; x++)
 {
  const uint16 d = src[BufAddr(x, y)];
  const bool undrawn = (ShowDisplay & DC_HCE) && !(d & 0x3000);
  if((ShowMode & PE_CTRL_OLEN) && (d >> 14))
   out[x0 + x] = LUT[d >> 14] & 0x1FF;
  else
   out[x0 + x] = PackColour(undrawn ? PE[6] : d, ShowMode);
 }
 return true;
}
