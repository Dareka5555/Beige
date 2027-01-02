/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          The computer on NEC's PC-FXGA cards: memory, timing and events of
 *          a PC-FX, and the bus that its KING finds where a PC-FX has its
 *          CD-ROM drive.  On these cards that bus ends at the PC's port, and
 *          a program on the PC is the drive.
 *
 *          Memory, timing and events are from pcfxemu, which is based on
 *          Mednafen's PC-FX module.
 *
 *          This program is free software; you can redistribute it and/or
 *          modify it under the terms of the GNU General Public License as
 *          published by the Free Software Foundation; either version 2 of
 *          the License, or (at your option) any later version.
 *
 * Authors: Mednafen Team,
 *          gameblabla,
 *          Marcos Alves, <xeon4d@gmail.com>
 *
 *          Copyright 2006-2016 Mednafen Team.
 *          Copyright 2026-2027 Marcos Alves.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mednafen/mednafen.h"
#include "mednafen/git.h"
#include "mednafen/pcfx/pcfx_env.h"
#include "mednafen/pcfx/pcfx.h"
#include "mednafen/pcfx/soundbox.h"
#include "mednafen/pcfx/input.h"
#include "mednafen/pcfx/king.h"
#include "mednafen/pcfx/timer.h"
#include "mednafen/pcfx/interrupt.h"
#include "mednafen/pcfx/rainbow.h"
#include "mednafen/pcfx/huc6273.h"
#include "mednafen/hw_cpu/v810/v810_cpu.h"
#include "mednafen/hw_cpu/v810/v810_ktrace.h"
#include "mednafen/cdrom/scsicd.h"
#include "mednafen/state_helpers.h"
#include "video_blit.h"
#include "pcfx_core.h"

static uint8 *BIOSROM = NULL; /* 1 MB */
static uint8 *RAM = NULL;     /* 2 MB */

static uint32 RAM_LPA;		// Last page access (instruction fetch, loads and stores share the one open page)
static v810_timestamp_t RAM_WrDone;	// when the posted DRAM write in flight completes
extern int v810_ifetch_flag, v810_bus_data, v810_fit_rom_wait;
extern uint32 v810_ram_data_n;
/* DRAM timing, measured on a real console (DIAG12 K16/K17, 2026-11-13, StarSoldier3D hwtests/16..19.png):
 *  - page = 2 KB (loads 256 B..1 KB apart: no cost, 2 KB and more: +6.1 clk per pair = two page changes),
 *  - a page change costs 3 clk (K17 load pairs 3.05, K16 refill after a load from another page 3.05, cache-off fetch 2.85),
 *  - instruction fetch shares the open page with data (K17 cache OFF: ld.w from another page +5.7 clk = 2 changes),
 *  - stores are posted: the CPU goes on while the write occupies the DRAM for 2 clk (+3 with a page change, and the
 *    store moves the open page: K17 'st X; ld Y' = 14.0 vs 'st X; ld X' = 8.0).  A second store waits for the first
 *    (K17 st;k nop;st 8K apart: 10.1 at k=0, 10.4 at k=2, hidden from k=4), and a read that finds a write in flight
 *    waits for it plus a 2-clk turnaround (K17 'st X; ld X' 8.0 vs 'ld X; ld X' 5.0). */
/* The once-a-line bus hold (pcfxemu's notes).  FE_game hwtest page 11 (console 2026-12-01 12-14-46.mkv,
 * tests/fe_hwt_p11_test.py) times single accesses in a stopwatch loop: the console holds the bus once a line, in the display
 * as in the vertical blank, for ~22 clk at KING line position ~1115 (inside the horizontal blank: the picture is 0..1023 of
 * 1365).  Read as the main-RAM DRAM refresh, timed off KING's HSYNC like KING's own KRAM refresh (HuHuC6272: 5 refreshes
 * every horizontal blank): ~4 CAS-before-RAS rows a line, 263 x 4 >= the 1024 rows a 4 Mbit DRAM needs every 16 ms.  This is
 * an inference from the timing, not a documented fact.  It holds RAM stores on the DRAM side, cache-off fetches, the 0xFC0
 * timer and the data return of KING-bus reads; not RAM loads, not posted KING-bus writes (mask below).  It replaces
 * KING_IOHold's window at position 330 (king.c, now off by default), which page 11 shows the console does not have.
 * A loop that touches the bus every pass phase-locks to the hold: each line is j passes plus one wait of 1365 - j*P, so
 * page 11's held counts, T1 / page 12 'gap' torn counts and T5 irq counts follow each loop's exact period to the clock.
 * PCFX_BUSHOLD_W (22; 0 turns it off), PCFX_BUSHOLD_R (1115), PCFX_BUSHOLD_MASK:
 *   1 RAM loads  2 RAM stores (CPU)  4 RAM stores (DRAM side)  8 cache-off / refill fetches  16 KING-bus reads (before)
 *   32 KING-bus writes  64 system board reads (timer)  128 system board writes  0x100 KING-bus reads (the data's return)
 * 0x14C fits page 11 best and keeps T4.  Base costs fitted with it (page 11), each with a knob:
 *   PCFX_TIMER_EXTRA=1   a 0xFC0 timer read right behind another bus access costs 4 clk, not 3 (see TIMER_NEAR; page 11 'tmr' 21.3)
 *   PCFX_KSWITCH_R=3     a KING-bus read right after a RAM / system board access costs 3 more (page 11 tets/ksta/vdc 29.5)
 *   PCFX_IODRAIN         an I/O read waits until the posted I/O writes have drained (default 3) */
extern v810_timestamp_t KING_LineZeroTS;
static int BusHoldR = -1, BusHoldW = 0, BusHoldClose = 1, BusHoldMask = 0x14C;
static int IODrain = 0, TimerExtra = 0, KingSwitchR = 0, BusLastKING = 0;
/* A KING-bus read that starts after the I/O bus has been idle KReadIdle clk or more hands its data to the CPU KReadFirst clk
 * after it samples; one close behind another KING-bus access does not.  FE_game hwtest6 page 1 (console 2026-12-12
 * 22-01-42.mkv): 'in.h 0x300; d nops; in.h 0x300' tears and takes clk a pair exactly as this emulator did with d+1 nops, for
 * every d 0..10 (d=2: 33.30 clk, 0 torn; d=7: 38.46 clk, 115 torn / emulator d=8: 38.46, 116): one clk more between the two
 * samples and one more a pass, so it is the first read's (~19 clk after the last one), not the second's (3..13 clk).
 * PCFX_KREAD_FIRST=1 turns it on.  Off since the CPU's loops have the clock a pass that this stood for (v810_fit_busy).  With the bus hold it fits hwtest6's TORN table (clk/pair within 0.35 clk over d=0..10). */
static int IOWQ = 1;
static int KReadFirst = 0, KReadIdle = 16, KReadPend = 0;
static v810_timestamp_t KBusLastEnd = -0x20000000, TimerLast = -0x20000000;
static v810_timestamp_t RAM_LastTS;	/* the last DRAM cycle, to see whether a hold (refresh) came between */
static v810_timestamp_t BH_LineZero, BH_FreeLo = 1, BH_FreeHi = 0, BH_Start;
static void BusHoldInit(void)
{
 BH_FreeLo = 1; BH_FreeHi = 0;
 BusHoldR = pcfx_env.bushold_r; BusHoldW = pcfx_env.bushold_w; BusHoldMask = pcfx_env.bushold_mask; BusHoldClose = pcfx_env.bushold_close;
 IODrain = pcfx_env.iodrain;	/* an I/O read waits for the queued writes, then 2 clk: FE_game hwtest3 (2026-12-08) */
 TimerExtra = pcfx_env.timer_extra; KingSwitchR = pcfx_env.kswitch_r;
 KReadFirst = pcfx_env.kread_first; KReadIdle = pcfx_env.kread_idle; IOWQ = pcfx_env.io_wq;
}
/* `ts` moved past the hold if a bus cycle starting then would fall in it; *start = when the last hold began */
/* The free stretch of the line found by the last call, [BH_FreeLo, BH_FreeHi), valid while KING_LineZeroTS is BH_LineZero:
   a cycle starting in it is not held and its hold began at BH_Start (= BH_FreeLo - BusHoldW).  Saves the modulo on most of
   the ~100 RAM / bus accesses a line; same result as the full computation. */
static inline v810_timestamp_t PCFX_BusHoldAt(v810_timestamp_t ts, v810_timestamp_t *start)
{
 if(MDFN_LIKELY(ts >= BH_FreeLo && ts < BH_FreeHi && KING_LineZeroTS == BH_LineZero))
 {
  if(start) *start = BH_Start;
  return ts;
 }
 int32 into = (int32)(ts - KING_LineZeroTS - BusHoldR) % 1365;
 if(into < 0) into += 1365;
 if(into < BusHoldW) { ts += BusHoldW - into; into = BusHoldW; }
 BH_LineZero = KING_LineZeroTS;
 BH_Start = ts - into;
 BH_FreeLo = BH_Start + BusHoldW;
 BH_FreeHi = BH_Start + 1365;
 if(start) *start = BH_Start;
 return ts;
}
#define BUSHOLDC(c)	{ if(BusHoldR < 0) BusHoldInit(); if(BusHoldW > 0 && (BusHoldMask & (c))) (*timestamp) = PCFX_BusHoldAt(*timestamp, NULL); }
#define KPOSTHOLD	{ if(BusHoldW > 0 && (BusHoldMask & 0x100)) (*timestamp) = PCFX_BusHoldAt(*timestamp, NULL); }
#define KBUSA(A)	((A) >= 0x300 && (A) <= 0x6FF)
#define KBUS_R		{ if(!BusLastKING) (*timestamp) += KingSwitchR; BusLastKING = 1; \
		  KReadPend = ((*timestamp) - KBusLastEnd >= KReadIdle) ? KReadFirst : 0; }
#define KBUS_RDONE	{ KBusLastEnd = (*timestamp); (*timestamp) += KReadPend; KReadPend = 0; }
#define KBUS_W		{ BusLastKING = 1; KBusLastEnd = (*timestamp); }
#define OBUS		{ BusLastKING = 0; }
/* TimerExtra only for a timer read right behind another bus access (a store, an I/O write that it waited for, a KING-bus or timer read): page 11's
 * 'tmr' and 'wsk'.  The stopwatch read at the top of its loops ('-' 12.1 clk) has none: its extra clk was the loop's (v810_fit_busy). */
#define TIMER_NEAR	{ if((*timestamp) - RAM_WrDone <= 3 || (*timestamp) - 3 - TimerLast <= 1 || (*timestamp) - 3 - KBusLastEnd <= 1 || KING_IOBusDrain((*timestamp) - 3)) (*timestamp) += TimerExtra; \
			  TimerLast = (*timestamp); }
/* The board's write buffer sits in front of the whole bus: an I/O cycle (KING bus or system board) waits until the posted DRAM
 * writes have finished, then IOWQ - 1 clk (PCFX_IO_WQ, 0: off).  Hwtest page 11 'tsel' (stopwatch, st.h, out.h 0x300):
 * 13.0 -> 14.2 clk a pass (console 14.2); 'wsk' 35.0 -> 36.3 (37.6).  See pcfxemu's notes. */
#define IO_WQWAIT	{ if(IOWQ > 0 && (*timestamp) < RAM_WrDone) (*timestamp) = RAM_WrDone + (IOWQ - 1); }
/* IN_B / IN_H add 3 clk before calling the port read handler (whereas OUT_B / OUT_H add 1).  For glue reads (0xFC0 timer,
 * etc.), check posted DRAM writes 2 clk earlier at T1 (matching PC-FX_MiSTer's necv810_bus_engine.sv + ga_bus.sv: every
 * non-store cycle drains the posted write buffer at T1).  Fixes hwtest p11 'tmr' (st.h; in.h 0xFC0) 20.3 -> 21.3 clk (HW 21.3)
 * while preserving the fitted kswitch_r=3 cost on HuC I/O bus reads (tets/ksta/vdc 29.4..29.5) and fe_lab P2 raster IRQ (0.0). */
#define IO_WQWAIT_R	{ if(IOWQ > 0 && (*timestamp) - 2 < RAM_WrDone) (*timestamp) = RAM_WrDone + 2 + (IOWQ - 1); }
#define BUSHOLD_R	{ if(KBUSA(A & 0xFFF) || (A) >= 0xA0000000) { IO_WQWAIT } else { IO_WQWAIT_R } \
		  v810_bus_data = 2; KT_SIDE(flags, KT_F_PORT) BUSHOLDC(KBUSA(A & 0xFFF) || (A) >= 0xA0000000 ? 16 : 64) \
		  if(IODrain) { const uint32 dw_ = KING_IOBusDrain((*timestamp) - (IODrain - 1)); (*timestamp) += dw_; KT_SIDE(flags, KT_F_DRAIN) KT_SIDE(drainw, dw_) } }
#define BUSHOLD_W	{ IO_WQWAIT v810_bus_data = 2; KT_SIDE(flags, KT_F_PORT) BUSHOLDC(KBUSA(A & 0xFFF) || (A) >= 0xA0000000 ? 32 : 128) }
/* a DRAM cycle: held like any bus cycle, and a hold since the last DRAM cycle closed the open page */
#define RAMHOLD	\
{					\
  if(BusHoldR < 0) BusHoldInit();	\
  if(BusHoldW > 0)			\
  {					\
   v810_timestamp_t hs;			\
   const v810_timestamp_t h_ = PCFX_BusHoldAt(*timestamp, &hs); \
   if(BusHoldMask & (v810_ifetch_flag ? 8 : 1)) (*timestamp) = h_; \
   if(BusHoldClose && RAM_LastTS < hs) RAM_LPA = 1; \
   RAM_LastTS = (*timestamp);		\
  }					\
}
#define RAM_PAGE_PEN	3
#define RAM_WRITE_CLK	2
#define RAM_TURN_CLK	2

static const int RAM_PageSize = 2048;
static const int RAM_PageNOTMask = ~(RAM_PageSize - 1);

static uint16 Last_VDC_AR[2];

#define WantHuC6273 true /* for the handlers below: the cards always have the 3D chip */

bool
PCFX_HuC6273Active(void)
{
    return true;
}

VDC *fx_vdc_chips[2];

static uint16 BackupControl;
static uint8  SaveRAM[2 * 0x8000]; /* BackupRAM + ExBackupRAM */
static uint8 *BackupRAM   = SaveRAM;
static uint8 *ExBackupRAM = SaveRAM + 0x8000;
#define EXBRAM_PLUGGED 0
static uint8 ExBusReset;           /* I/O register at 0700h */

/* A RAM load right behind an I/O-bus write (within LdWin clk of the CPU letting go of the write) waits for the queued writes,
 * less LdAdj clk.  FE_game hwtest3 page 7 (console 2026-12-08, 4 KING register writes then one thing, clk a pass over the writes
 * alone): a load right after +8.3, the same load before the writes (after add; bne) 0, 12 nops +6.1 then a load +4.1 more, two
 * loads +10.2, a store 0; the BG address registers the same as the affine ones (+8.2).  A load 4 clk later does not wait at
 * all, so it is not a queue state the load waits for; DIAG12 K19's loads come later in its handler and keep the console's 153.
 * Fit: LdWin 3, LdAdj -3 (Q1 7.9, Q7 10.0, Q9 7.9, Q4 0.8; hwtest3 page 3 error 28.8 -> 21.5).  PCFXEMU_FIT_LDWIN=-1 turns it
 * off; PCFXEMU_FIT_LDADJ sets the offset.
 * PCFXEMU_FIT_LDDRAIN = 1 + n (off): every RAM load waits until the queue is empty, then n clk (breaks K19). */
static int FitLdDrain = -1, FitLdAdj = -3, FitLdWin = 3;
static void FitDrainInit(void)
{
 FitLdDrain = pcfx_env.fit_lddrain; FitLdAdj = pcfx_env.fit_ldadj; FitLdWin = pcfx_env.fit_ldwin;
}
// Checks to see if this main-RAM-area access
// is in the same DRAM page as the last access.
#define RAMLPCHECK	\
{					\
  if((*timestamp) < RAM_WrDone)	\
  { if(!v810_ifetch_flag) { KT_SIDE(turn, RAM_WrDone + RAM_TURN_CLK - (*timestamp)) (*timestamp) = RAM_WrDone + RAM_TURN_CLK; } \
    else if(v810_ifetch_flag == 1 || v810_ifetch_flag == 2) { (*timestamp) = RAM_WrDone; } \
    else if(v810_ifetch_flag == 3) { v810_ifetch_flag = -1; return 0; } } \
  RAMHOLD				\
  if(!v810_ifetch_flag) { BusLastKING = 0; v810_bus_data = 1; v810_ram_data_n++; if(FitLdDrain < 0) FitDrainInit(); \
   if(FitLdDrain) { const uint32 dr_ = KING_IOBusDrain(*timestamp); if(dr_) { (*timestamp) += dr_ + FitLdDrain - 1; KT_SIDE(ldw, dr_ + FitLdDrain - 1) } } \
   else if(FitLdWin >= 0 && (int32)((*timestamp) - KING_IOWriteIssued) <= FitLdWin) { const int32 dr_ = (int32)KING_IOBusDrain(*timestamp) + FitLdAdj; \
    if(dr_ > 0) { (*timestamp) += (uint32)dr_; KT_SIDE(ldw, dr_) } } } \
  if((A & RAM_PageNOTMask) != RAM_LPA)	\
  {					\
   (*timestamp) += RAM_PAGE_PEN;	\
   if(!v810_ifetch_flag) { KT_SIDE(pen, RAM_PAGE_PEN) } \
   RAM_LPA = A & RAM_PageNOTMask;	\
  }					\
}


/* RAM writes are posted into a two-deep queue (see RAM_WRITE_CLK): a store waits only for the write before the last one.
 * FE_game hwtest page 11 (console 2026-12-01): 'stopwatch read, st.h, st.w, st.w' 19.3 clk a pass, 22.0 with a one-deep
 * queue, 18.0 with two; DIAG12 K17 and the KRAM lab (P3 IRQ warm, the handler's pushes) fit it too. */
#define RAM_WR_QUEUE	2
static v810_timestamp_t RAM_WrPrev;	/* when the write queued before the last one completes */
static uint8 RAM_WrPrevWord, RAM_WrDoneWord;	/* necv810_bus_engine.sv full_word_handoff_w */
static inline void RAM_Store(v810_timestamp_t *timestamp, uint32 A, uint8 is_word)
{
 v810_timestamp_t ws, hs = 0;
 if(BusHoldR < 0) BusHoldInit();
 if((*timestamp) < (RAM_WR_QUEUE > 1 ? RAM_WrPrev : RAM_WrDone))
  { const v810_timestamp_t extra_ = (RAM_WR_QUEUE > 1 && !(RAM_WrPrevWord && is_word)) ? 1 : 0;
    const v810_timestamp_t q_ = (RAM_WR_QUEUE > 1 ? RAM_WrPrev + extra_ : RAM_WrDone);
    KT_SIDE(stq, q_ - (*timestamp)) (*timestamp) = q_; }
 if(BusHoldW > 0 && (BusHoldMask & 2)) (*timestamp) = PCFX_BusHoldAt(*timestamp, NULL);
 ws = (*timestamp) > RAM_WrDone ? (*timestamp) : RAM_WrDone;
 if(BusHoldW > 0)
 {
  const v810_timestamp_t h_ = PCFX_BusHoldAt(ws, &hs);
  if(BusHoldMask & 4) ws = h_;
  if(BusHoldClose && RAM_LastTS < hs) RAM_LPA = 1;
  RAM_LastTS = ws;
 }
 BusLastKING = 0;
 v810_bus_data = 1;
 v810_ram_data_n++;
 RAM_WrPrev = RAM_WrDone;
 RAM_WrPrevWord = RAM_WrDoneWord;
 RAM_WrDone = ws + RAM_WRITE_CLK;
 RAM_WrDoneWord = is_word;
 if((A & RAM_PageNOTMask) != RAM_LPA)
 {
  RAM_WrDone += RAM_PAGE_PEN; KT_SIDE(pen, RAM_PAGE_PEN)
  RAM_LPA = A & RAM_PageNOTMask;
 }
}
#define RAMLPCHECK_W_SZ(sz)	{ RAM_Store(timestamp, A, (sz)); }
#define RAMLPCHECK_W		RAMLPCHECK_W_SZ(0)

/* next_host_ts: when the PC's side is asked next, see pcfx_core_host_fn */
static v810_timestamp_t next_pad_ts, next_timer_ts, next_adpcm_ts, next_king_ts, next_huc_ts, next_host_ts;

static pcfx_core_host_fn host_sync;
static void             *host_priv;
static uint64_t          base_clock; /* the card's clocks at timestamp 0 */

void PCFX_FixNonEvents(void)
{
	if(next_pad_ts & 0x40000000)
		next_pad_ts = PCFX_EVENT_NONONO;

	if(next_timer_ts & 0x40000000)
		next_timer_ts = PCFX_EVENT_NONONO;

	if(next_adpcm_ts & 0x40000000)
		next_adpcm_ts = PCFX_EVENT_NONONO;

	if(next_king_ts & 0x40000000)
		next_king_ts = PCFX_EVENT_NONONO;

	if(next_huc_ts & 0x40000000)
		next_huc_ts = PCFX_EVENT_NONONO;
}

void PCFX_Event_Reset(void)
{
	next_pad_ts = PCFX_EVENT_NONONO;
	next_timer_ts = PCFX_EVENT_NONONO;
	next_adpcm_ts = PCFX_EVENT_NONONO;
	next_king_ts = PCFX_EVENT_NONONO;
	next_huc_ts = PCFX_EVENT_NONONO;
}

static inline uint32 CalcNextTS(void)
{
	v810_timestamp_t next_timestamp = next_king_ts;
	if(next_timestamp > next_pad_ts)
		next_timestamp  = next_pad_ts;

	if(next_timestamp > next_timer_ts)
		next_timestamp = next_timer_ts;

	if(next_timestamp > next_adpcm_ts)
		next_timestamp = next_adpcm_ts;

	if(next_timestamp > next_huc_ts)
		next_timestamp = next_huc_ts;

	if(next_timestamp > next_host_ts)
		next_timestamp = next_host_ts;

	return(next_timestamp);
}

static void RebaseTS(const v810_timestamp_t timestamp, const v810_timestamp_t new_base_timestamp)
{
	/*
	assert(next_pad_ts > timestamp);
	assert(next_timer_ts > timestamp);
	assert(next_adpcm_ts > timestamp);
	assert(next_king_ts > timestamp);
	*/
	next_pad_ts -= (timestamp - new_base_timestamp);
	next_timer_ts -= (timestamp - new_base_timestamp);
	next_adpcm_ts -= (timestamp - new_base_timestamp);
	next_king_ts -= (timestamp - new_base_timestamp);
	next_huc_ts -= (timestamp - new_base_timestamp);
	next_host_ts -= (timestamp - new_base_timestamp);
	base_clock += timestamp - new_base_timestamp;
	RAM_WrDone = (RAM_WrDone > timestamp) ? new_base_timestamp + (RAM_WrDone - timestamp) : 0;
	RAM_LastTS = new_base_timestamp - (timestamp - RAM_LastTS);
	/* (these only matter within a few clk, so they stop at a time long past) */
	KBusLastEnd = (timestamp - KBusLastEnd > 1000) ? new_base_timestamp - 1000 : new_base_timestamp - (timestamp - KBusLastEnd);
	TimerLast = (timestamp - TimerLast > 1000) ? new_base_timestamp - 1000 : new_base_timestamp - (timestamp - TimerLast);
	RAM_WrPrev = (RAM_WrPrev > timestamp) ? new_base_timestamp + (RAM_WrPrev - timestamp) : 0;
	//printf("RTS: %d %d %d %d\n", next_pad_ts, next_timer_ts, next_adpcm_ts, next_king_ts);
}


void PCFX_SetEvent(const int type, const v810_timestamp_t next_timestamp)
{
	//assert(next_timestamp > v810_timestamp);
	switch(type)
	{
		case PCFX_EVENT_PAD:
			next_pad_ts = next_timestamp;
		break;
		case PCFX_EVENT_TIMER:
			next_timer_ts = next_timestamp;
		break;
		case PCFX_EVENT_ADPCM:
			next_adpcm_ts = next_timestamp;
		break;
		case PCFX_EVENT_KING:
			next_king_ts = next_timestamp;
		break;
		case PCFX_EVENT_HUC6273:
			next_huc_ts = next_timestamp;
		break;
	}
	if(next_timestamp < V810_GetEventNT())
		V810_SetEventNT(next_timestamp);
}

static void bus_update(void);

static void
host_event(const v810_timestamp_t timestamp)
{
    uint64_t now = base_clock + timestamp;
    uint64_t next;

    /* KING has to have got as far as the PC sees it. */
    next_king_ts = KING_Update(timestamp);
    next         = host_sync(now, host_priv);
    bus_update();
    next_king_ts = KING_Update(timestamp);

    next -= now;
    if (next > 1000000)
        next = 1000000;
    next_host_ts = timestamp + (v810_timestamp_t) next;
}

int32 MDFN_FASTCALL
pcfx_event_handler(const v810_timestamp_t timestamp)
{
    if (timestamp >= next_king_ts)
        next_king_ts = KING_Update(timestamp);

    if (timestamp >= next_pad_ts)
        next_pad_ts = FXINPUT_Update(timestamp);

    if (timestamp >= next_timer_ts)
        next_timer_ts = FXTIMER_Update(timestamp);

    if (timestamp >= next_adpcm_ts)
        next_adpcm_ts = SoundBox_ADPCMUpdate(timestamp);

    if (timestamp >= next_huc_ts)
        next_huc_ts = HuC6273_Update(timestamp);

    if (timestamp >= next_host_ts)
        host_event(timestamp);

    return CalcNextTS();
}

void
ForceEventUpdates(const uint32 timestamp)
{
    next_king_ts  = KING_Update(timestamp);
    next_pad_ts   = FXINPUT_Update(timestamp);
    next_timer_ts = FXTIMER_Update(timestamp);
    next_adpcm_ts = SoundBox_ADPCMUpdate(timestamp);
    next_huc_ts   = HuC6273_Update(timestamp);

    V810_SetEventNT(CalcNextTS());
}

#include "mednafen/pcfx/io-handler.inc"
#include "mednafen/pcfx/mem-handler.inc"

/* The bus between KING and the PC.  KING is its initiator, as in a PC-FX; the
   lines of the target are the port's. */
scsicd_bus_t cd_bus;

#define FIFO_SIZE 1024 /* the card has 512 bytes; the PC waits in time */

static uint8_t  fifo[FIFO_SIZE];
static unsigned fifo_head;
static unsigned fifo_count;
static int      fifo_block;    /* more than one byte at once: ACK shows till the last is taken */
static int      bus_req;       /* the PC asks for a byte */
static int      bus_rst_latch;
static void   (*bus_irq)(int);

static void
bus_lines(uint32_t mask, bool on)
{
    cd_bus.signals = on ? (cd_bus.signals | mask) : (cd_bus.signals & ~mask);
}

static void
fifo_clear(void)
{
    fifo_head = fifo_count = 0;
    fifo_block = 0;
}

/* REQ for the next byte, as soon as the last one's ACK is gone; the PC's own
   REQ stays until the PC takes it back. */
static void
bus_update(void)
{
    const bool was = SCSICD_GetREQ();
    bool       on  = bus_req != 0;

    if (fifo_count > 0) {
        cd_bus.DB = fifo[fifo_head];
        on |= !SCSICD_GetACK();
    }
    if (!SCSICD_GetIO())
        cd_bus.DB = 0;

    bus_lines(SCSICD_REQ_mask, on && SCSICD_GetBSY());
    if (SCSICD_GetREQ() && !was && (bus_irq != NULL))
        bus_irq(SCSICD_IRQ_MAGICAL_REQ);
}

void
pcfx_core_bus_out(int bsy, int cd, int io, int msg)
{
    bus_lines(SCSICD_BSY_mask, bsy);
    bus_lines(SCSICD_CD_mask, cd);
    bus_lines(SCSICD_IO_mask, io);
    bus_lines(SCSICD_MSG_mask, msg);
    if (!bsy)
        fifo_clear();
    bus_update();
}

void
pcfx_core_bus_req(int on)
{
    bus_req = on;
    bus_update();
}

void
pcfx_core_bus_byte(uint8_t val)
{
    if (fifo_count < FIFO_SIZE) {
        fifo[(fifo_head + fifo_count) % FIFO_SIZE] = val;
        fifo_count++;
        if (fifo_count > 1)
            fifo_block = 1;
    }
    bus_update();
}

void
pcfx_core_bus_clear_rst(void)
{
    bus_rst_latch = SCSICD_GetRST();
}

void
pcfx_core_bus_get(pcfx_core_bus_t *bus)
{
    bus->data    = SCSICD_GetDB();
    /* NEC's program writes a block and waits for this bit alone to go before
       it changes the phase, so it covers the whole block. */
    bus->ack     = SCSICD_GetACK() || fifo_block;
    bus->sel     = SCSICD_GetSEL();
    bus->atn     = SCSICD_GetATN();
    bus->rst     = bus_rst_latch;
    bus->pending = (int) fifo_count;
}

void
SCSICD_Init(int type, int cdda_time_div, PCFX_RawAudioMixer *audio_mixer, uint32_t TransferRate,
            uint32_t SystemClock, void (*IRQFunc)(int), void (*SSCFunc)(uint8_t, int))
{
    bus_irq = IRQFunc;
}

void
SCSICD_Close(void)
{
    bus_irq = NULL;
}

/* The card is reset: KING lets go of its lines, the PC's side stays. */
void
SCSICD_Power(scsicd_timestamp_t system_timestamp)
{
    bus_lines(SCSICD_kingRST_mask | SCSICD_kingACK_mask | SCSICD_kingATN_mask | SCSICD_kingSEL_mask, false);
    cd_bus.DB_initiator = 0;
    fifo_clear();
}

void
SCSICD_SetDB(uint8_t data)
{
    cd_bus.DB_initiator = data;
}

void
SCSICD_SetACK(bool set)
{
    if (set && !SCSICD_GetACK()) {
        bus_lines(SCSICD_kingACK_mask, true);
        if (!bus_req)
            bus_lines(SCSICD_REQ_mask, false);
    } else if (!set && SCSICD_GetACK()) {
        bus_lines(SCSICD_kingACK_mask, false);
        /* That byte is done with. */
        if (fifo_count > 0) {
            fifo_head = (fifo_head + 1) % FIFO_SIZE;
            fifo_count--;
            if (fifo_count == 0)
                fifo_block = 0;
        }
    }
}

void
SCSICD_SetSEL(bool set)
{
    bus_lines(SCSICD_kingSEL_mask, set);
}

void
SCSICD_SetRST(bool set)
{
    bus_lines(SCSICD_kingRST_mask, set);
    if (set) {
        bus_rst_latch = 1;
        fifo_clear();
        bus_update();
    }
}

void
SCSICD_SetATN(bool set)
{
    bus_lines(SCSICD_kingATN_mask, set);
}

/* What the PC does comes with its own event. */
uint32_t
SCSICD_Run(scsicd_timestamp_t timestamp)
{
    bus_update();
    return 0x3fffffff;
}

void
SCSICD_ResetTS(uint32_t ts_base)
{
    /* Nothing here counts time. */
}

bool
SCSICD_LegacyBehaviour(void)
{
    return false;
}

/* The music is the PC's drive's. */
void
SCSICD_SetCDDAVolume(float left, float right)
{
}

int
SCSICD_StateAction(StateMem *sm, const unsigned load, const bool data_only, const char *sname)
{
    return 1;
}

int
MDFNSS_StateAction(void *st, int load, int data_only, SFORMAT *sf, const char *name, bool optional)
{
    return 1;
}

/* The picture: of an interlaced one, each field's lines on their own. */
static MDFN_Pixel framebuffer[PCFX_CORE_WIDTH * PCFX_CORE_HEIGHT];
static int        interlaced;

MDFN_Pixel *__restrict__ internal_pix   = framebuffer;
const uint32_t           internal_pitch = PCFX_CORE_WIDTH;

void
pcfx_headless_video_set_interlaced(int on)
{
    if (interlaced != on)
        memset(framebuffer, 0, sizeof(framebuffer));
    interlaced = on;
}

void
pcfx_headless_video_note_field(int odd)
{
}

int
pcfx_headless_video_field_row(int odd)
{
    return odd;
}

static void
vdc_a_irq(bool asserted)
{
    PCFXIRQ_Assert(PCFXIRQ_SOURCE_VDCA, asserted);
}

static void
vdc_b_irq(bool asserted)
{
    PCFXIRQ_Assert(PCFXIRQ_SOURCE_VDCB, asserted);
}

static uint16_t pad_buttons[2];

void
pcfx_core_pads(const uint16_t pads[2])
{
    memcpy(pad_buttons, pads, sizeof(pad_buttons));
}

static bool
no_trap(uint32 trap_id)
{
    return false;
}

void
pcfx_core_reset(void)
{
    const uint32 timestamp = v810_timestamp;

    ForceEventUpdates(timestamp);

    next_pad_ts = next_timer_ts = next_adpcm_ts = next_king_ts = next_huc_ts = PCFX_EVENT_NONONO;

    RAM_LPA     = 0;
    RAM_WrDone  = 0;
    RAM_LastTS  = 0;
    KBusLastEnd = TimerLast = -1000;
    RAM_WrPrev     = 0;
    RAM_WrPrevWord = 0;
    RAM_WrDoneWord = 0;

    ExBusReset    = 0;
    BackupControl = 0;

    Last_VDC_AR[0] = 0;
    Last_VDC_AR[1] = 0;

    memset(RAM, 0x00, 0x200000);
    memset(PCFXGA_PIORegs, 0x00, sizeof(PCFXGA_PIORegs));

    for (int i = 0; i < 2; i++) {
        int32 unused MDFN_NOWARN_UNUSED = VDC_Reset(fx_vdc_chips[i]);
    }

    KING_Reset(timestamp);
    SoundBox_Reset(timestamp);
    RAINBOW_Reset();
    PCFXIRQ_Reset();
    HuC6273_Reset();
    FXTIMER_Reset();
    V810_Reset();

    ForceEventUpdates(timestamp);
}

int
pcfx_core_init(const uint8_t *bios, int sample_rate, pcfx_core_host_fn sync, void *priv)
{
    static const uint8 format[] = {
        0x24, 0x8A, 0xDF, 0x50, 0x43, 0x46, 0x58, 0x53, 0x72, 0x61, 0x6D, 0x80,
        0x00, 0x01, 0x01, 0x00, 0x01, 0x40, 0x00, 0x00, 0x01, 0xF9, 0x03, 0x00,
        0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const uint8 fat[] = { 0xF9, 0xFF, 0xFF };
    uint32             ram_at  = 0x00000000;
    uint32             rom_at  = 0xFFF00000;

    host_sync    = sync;
    host_priv    = priv;
    base_clock   = 0;
    next_host_ts = 0;
    memset(&cd_bus, 0, sizeof(cd_bus));
    fifo_clear();
    bus_req       = 0;
    bus_rst_latch = 0;
    interlaced    = 0;
    memset(framebuffer, 0, sizeof(framebuffer));

    PCFXEnv_Init();
    V810_Init();
    V810_SetEmuTrapHandler(no_trap);

    RAM     = V810_SetFastMap(&ram_at, 0x200000, 1);
    BIOSROM = V810_SetFastMap(&rom_at, 0x100000, 1);
    if ((RAM == NULL) || (BIOSROM == NULL)) {
        V810_Kill();
        return 0;
    }
    memcpy(BIOSROM, bios, 0x100000);

    for (int i = 0; i < 2; i++) {
        fx_vdc_chips[i] = VDC_New(setting_nospritelimit, 65536);
        VDC_SetWSHook(fx_vdc_chips[i], NULL);
        VDC_SetIRQHook(fx_vdc_chips[i], i ? vdc_b_irq : vdc_a_irq);
    }

    SoundBox_Init();
    RAINBOW_Init(setting_rainbow_chromaip);
    FXINPUT_Init();
    for (int i = 0; i < 2; i++) {
        pad_buttons[i] = 0;
        FXINPUT_SetInput(i, 0, &pad_buttons[i]);
    }
    FXTIMER_Init();
    KING_Init();
    KING_SetPixelFormat(); /* the colour tables too */
    SoundBox_SetSoundRate(sample_rate);

    memset(SaveRAM, 0, sizeof(SaveRAM));
    memcpy(BackupRAM, format, sizeof(format));
    memcpy(BackupRAM + 0x80, fat, sizeof(fat));

    /* The bus is 16 bits wide but for the RAM, and for one direction of the
       bit strings' windows to the video chips. */
    for (int i = 0; i < 256; i++) {
        V810_SetMemReadBus32(i, (i == 0) || ((i >= 0xB0) && (i <= 0xBF)));
        V810_SetMemWriteBus32(i, (i == 0) || ((i >= 0xA0) && (i <= 0xAF)));
    }

    V810_SetMemReadHandlers(mem_rbyte, mem_rhword, mem_rword);
    V810_SetMemWriteHandlers(mem_wbyte, mem_whword, mem_wword);
    V810_SetIOReadHandlers(port_rbyte, port_rhword, NULL);
    V810_SetIOWriteHandlers(port_wbyte, port_whword, NULL);

    pcfx_core_reset();
    return 1;
}

void
pcfx_core_close(void)
{
    for (int i = 0; i < 2; i++) {
        VDC_Delete(fx_vdc_chips[i]);
        fx_vdc_chips[i] = NULL;
    }
    FXINPUT_Kill();
    RAINBOW_Close();
    KING_Close();
    SoundBox_Kill();
    V810_Kill();
    RAM = BIOSROM = NULL;
}

void
pcfx_core_break(void)
{
    V810_Exit();
}

/* Time goes by, but not for the card: it is held in reset. */
void
pcfx_core_skip(uint64_t clocks)
{
    base_clock += clocks;
}

uint64_t
pcfx_core_clock(void)
{
    return base_clock + v810_timestamp;
}

uint32_t
pcfx_core_pc(void)
{
    return V810_GetPC();
}

void
pcfx_core_frame(pcfx_core_frame_t *frame)
{
    static int32       rects[PCFX_CORE_HEIGHT];
    EmulateSpecStruct  spec = { 0 };
    v810_timestamp_t   timestamp;

    rects[0]             = ~0;
    spec.LineWidths      = rects;
    spec.SoundBuf        = frame->sound;
    spec.SoundBufMaxSize = PCFX_CORE_SAMPLES;

    FXINPUT_Frame();
    KING_StartFrame(fx_vdc_chips, &spec);
    timestamp = V810_Run(pcfx_event_handler);

    PCFX_FixNonEvents();
    ForceEventUpdates(timestamp);

    /* KING before the sound box, whose sound it changes until the end. */
    KING_EndFrame(timestamp);
    frame->samples = SoundBox_Flush(timestamp, frame->sound, PCFX_CORE_SAMPLES);

    HuC6273_EndFrame(timestamp);
    KING_ResetTS(0);
    next_timer_ts = FXTIMER_Update(timestamp);
    FXTIMER_ResetTS(0);
    FXINPUT_ResetTS(0);
    SoundBox_ResetTS(0);
    RebaseTS(timestamp, 0);
    V810_ResetTS(0);

    frame->pixels = framebuffer;
    frame->pitch  = PCFX_CORE_WIDTH;
    frame->width  = spec.DisplayRect.w;
    frame->height = interlaced ? 480 : 240;
}

void
PCFX_CheckRootSave(void)
{
}

void
SCSICD_DebugDump(void)
{
}
