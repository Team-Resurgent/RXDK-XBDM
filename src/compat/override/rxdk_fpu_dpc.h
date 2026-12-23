/*
 * 2026 - Team Resurgent
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Replaces rxdk-libs' build/generated/rxdk_fpu_dpc.h when libxnet is compiled into xbdm.
 *
 * rxdk-libs saves the FPU/SSE state around every DPC because title code may use it there.
 * xbdm's network stack is built with -mno-sse -mno-mmx and has no floating-point math, so
 * its DPCs cannot disturb the interrupted thread's registers, and like the 5849 xbdm it
 * registers the routines directly.
 */
#ifndef RXDK_FPU_SAFE_DPC_H
#define RXDK_FPU_SAFE_DPC_H
#define RXDK_FPU_SAFE_DPC_DEFINE(Routine)
#define RXDK_FPU_SAFE_DPC(Routine) ((PKDEFERRED_ROUTINE)(Routine))
#endif
