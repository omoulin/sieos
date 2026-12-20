/* tests/pisound/pci.h - no PCI here. Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "mk.h"
typedef struct { uint32_t id; int irq; int64_t bus_off; uint32_t at; } pci_t;
static inline int pci_scan(pci_t *p, int reg, uint32_t val, uint32_t mask, int nth) { (void)p; (void)reg; (void)val; (void)mask; (void)nth; return -1; }
static inline uint32_t pci_cfg(const pci_t *p, int reg) { (void)p; (void)reg; return 0; }
static inline void pci_cfgw(const pci_t *p, int reg, uint32_t v) { (void)p; (void)reg; (void)v; }
static inline uint64_t pci_bar(pci_t *p, int i, uint64_t *len) { (void)p; (void)i; *len = 0; return 0; }
