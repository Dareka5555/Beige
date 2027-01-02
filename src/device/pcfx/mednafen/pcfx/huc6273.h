#ifndef __PCFX_HUC6273_H
#define __PCFX_HUC6273_H

#include "pcfx/pcfx.h"

#ifdef __cplusplus
extern "C" {
#endif

bool HuC6273_Init(void);

uint8 HuC6273_Read8(uint32 A);
uint16 HuC6273_Read16(uint32 A);
void HuC6273_Write16(uint32 A, uint16 V);
void HuC6273_Write32(uint32 A, uint32 V);
void HuC6273_Write8(uint32 A, uint8 V);
void HuC6273_Reset(void);
void HuC6273_HSync(uint32 ts, int line);
void HuC6273_SetTime(uint32 ts);
void HuC6273_EndFrame(uint32 ts_end);
int32 HuC6273_Update(int32 timestamp);
int HuC6273_StateAction(StateMem *sm, int load, int data_only);
bool HuC6273_Line(uint16 *out, int line, int dots);

#ifdef __cplusplus
}
#endif

#endif
