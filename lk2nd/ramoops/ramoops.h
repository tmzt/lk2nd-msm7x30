/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Shared Linux pstore/ramoops persistent_ram buffer header. The on-RAM layout
 * matches struct persistent_ram_buffer (no ECC) in Linux fs/pstore/ram_core.c:
 *
 *     u32 sig ("DBGC"); u32 start/offt; u32 size; u8 data[];
 */
#ifndef __LK2ND_RAMOOPS_H
#define __LK2ND_RAMOOPS_H

#include <stdint.h>

#define PERSISTENT_RAM_SIG	(0x43474244)	/* "DBGC" */

struct pram_buf {
	uint32_t sig;
	uint32_t offt;	/* write offset into data[] (Linux: start) */
	uint32_t size;
	uint8_t  data[];
};

#endif /* __LK2ND_RAMOOPS_H */
