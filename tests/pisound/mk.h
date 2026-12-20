/*
 * tests/pisound/mk.h - what audiod.c takes from SIEOS's mk.h, for the host
 * test (tests/pisound/test.c gives the functions).
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mk/abi.h"
#include "mk/proto.h"

long sys_clock(void);
long sys_sleep(uint64_t ns);
long sys_yield(void);
long sys_ident(int pid, mk_ident_t *id);
long sys_fdt(void *buf, size_t size);
void *map_phys(uint64_t pa, size_t size);
void *dma_alloc(size_t size, uint64_t *pa);
long port_create(const char *name);
long port_find(const char *name);
long irq_bind(int irq, long port);
long irq_ack(int irq);
long ipc_call(long port, msg_t *m);
long ipc_recv(long port, msg_t *m);
long ipc_reply(long token, msg_t *m);
static inline long ipc_reply_recv(long token, long port, msg_t *m) { ipc_reply(token, m); return ipc_recv(port, m); }
static inline long reply_val(long token, long v) { msg_t m = { .w = { (uint64_t)v } }; return ipc_reply(token, &m); }
void dma_sync(volatile void *p, size_t n);
#define dma_wmb() __asm__ volatile("" : : : "memory")
static inline uint32_t mmio_r32(volatile void *a) { return *(volatile uint32_t *)a; }
static inline void mmio_w32(volatile void *a, uint32_t v) { *(volatile uint32_t *)a = v; }
