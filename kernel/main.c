/*
 * Copyright (c) 2008 Travis Geiselbrecht
 *
 * Copyright (c) 2009-2014, The Linux Foundation. All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files
 * (the "Software"), to deal in the Software without restriction,
 * including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
#include <compiler.h>
#include <debug.h>
#include <string.h>
#include <app.h>
#include <arch.h>
#include <platform.h>
#include <target.h>
#include <lk2nd_bisect.h>
#include <lib/heap.h>
#include <kernel/thread.h>
#include <kernel/timer.h>
#include <kernel/dpc.h>
#include <boot_stats.h>

#if WITH_LIB_BIO
#include <lib/bio.h>
#endif
#if WITH_LIB_FS
#include <lib/fs.h>
#endif

extern void *__ctor_list;
extern void *__ctor_end;
extern int __bss_start;
extern int _end;

static int bootstrap2(void *arg);

/*
 * Free-running bring-up watchdog: once armed, the timer-tick ISR preempts even a
 * hung spin loop and reboots to fastboot (flushing the ramoops log), so the last
 * LK2ND_MARK left in ramoops is wherever we hung -- no per-point sentinel needed.
 * Re-enabled with a 10s delay to catch a hang in the (slow) extlinux boot path.
 */
#ifdef LK2ND_INIT_REBOOT_TO_FASTBOOT
static timer_t lk2nd_wd_timer;
static enum handler_return lk2nd_wd_fire(timer_t *t, time_t now, void *arg)
{
	LK2ND_REBOOT();
	return INT_NO_RESCHEDULE;
}
#endif

#if (ENABLE_NANDWRITE)
void bootstrap_nandwrite(void);
#endif

static void call_constructors(void)
{
	void **ctor;

	ctor = &__ctor_list;
	while(ctor != &__ctor_end) {
		void (*func)(void);

		func = (void (*)(void))*ctor;

		func();
		ctor++;
	}
}

uintptr_t __stack_chk_guard;

/* called from crt0.S */
void kmain(void) __NO_RETURN __EXTERNALLY_VISIBLE;
void kmain(void)
{
	thread_t *thr;

	/* Drop LK2ND_MARK breadcrumbs (valid persistent_ram records, so Linux keeps
	 * them); a spinning reboot in bootstrap2 resets warm so we read the last
	 * one. (The ARM9 deadman got overwritten by init's own proc_comm calls.) */
	LK2ND_MARK("k0: kmain entry");

	// get us into some sort of thread context
	thread_init_early();
	LK2ND_MARK("k1: thread_init_early done");

	// early arch stuff
	arch_early_init();
	LK2ND_MARK("k2: arch_early_init done");

	// do any super early platform initialization
	platform_early_init();
	LK2ND_MARK("k3: platform_early_init done");

	// do any super early target initialization
	target_early_init();
	LK2ND_MARK("k4: target_early_init done");

	debug_init();
	LK2ND_MARK("k5: debug_init done");
	dprintf(INFO, "welcome to lk\n\n");
	bs_set_timestamp(BS_BL_START);

	// deal with any static constructors
	dprintf(SPEW, "calling constructors\n");
	call_constructors();
	LK2ND_MARK("k6: constructors done");

	// bring up the kernel heap
	dprintf(SPEW, "initializing heap\n");
	heap_init();
	LK2ND_MARK("k7: heap_init done");

	/* get_canary() issues an `smc` (secure-world call) for hardware RNG, but
	 * msm7x30 has no TrustZone monitor, so the smc faults into garbage. The
	 * stack protector is disabled anyway, so just set a fixed guard. */
	__stack_chk_guard = 0x2d2d2d2d;

	// initialize the threading system
	dprintf(SPEW, "initializing threads\n");
	thread_init();
	LK2ND_MARK("k8: thread_init done");

	// initialize the dpc system
	dprintf(SPEW, "initializing dpc\n");
	dpc_init();

	// initialize kernel timers
	dprintf(SPEW, "initializing timers\n");
	timer_init();

#if (!ENABLE_NANDWRITE)
	// create a thread to complete system initialization
	dprintf(SPEW, "creating bootstrap completion thread\n");
	thr = thread_create("bootstrap2", &bootstrap2, NULL, DEFAULT_PRIORITY, DEFAULT_STACK_SIZE);
	if (!thr)
	{
		panic("failed to create thread bootstrap2\n");
	}
	thread_resume(thr);


	// enable interrupts
	exit_critical_section();

	// become the idle thread
	thread_become_idle();
#else
        bootstrap_nandwrite();
#endif
}

int main(void);

static int bootstrap2(void *arg)
{
	LK2ND_MARK("b0: bootstrap2 top");
#ifdef LK2ND_INIT_REBOOT_TO_FASTBOOT
	/*
	 * Watchdog DISABLED for now. Its reboot-to-fastboot writes restart reason
	 * 0x77665500, so the NEXT boot's check_reboot_mode() returns FASTBOOT_MODE,
	 * sets boot_into_fastboot, and aboot_init skips lk2nd_boot()/extlinux -- the
	 * "extlinux isn't probing every time" loop. Kept here as a one-line re-enable
	 * to catch a genuine hard hang once the boot path is stable.
	 */
	(void)lk2nd_wd_timer;
	(void)lk2nd_wd_fire;
	/* timer_initialize(&lk2nd_wd_timer); */
	/* timer_set_oneshot(&lk2nd_wd_timer, 10000, lk2nd_wd_fire, NULL); */
#endif
	dprintf(SPEW, "top of bootstrap2()\n");

	arch_init();

	// XXX put this somewhere else
#if WITH_LIB_BIO
	bio_init();
#endif
#if WITH_LIB_FS
	fs_init();
#endif
	LK2ND_MARK("b1: arch_init/bio/fs done");

	// initialize the rest of the platform
	dprintf(SPEW, "initializing platform\n");
	platform_init();
	LK2ND_MARK("b2: platform_init done");

	// initialize the target
	dprintf(SPEW, "initializing target\n");
	target_init();
	LK2ND_MARK("b3: target_init done");

	dprintf(SPEW, "calling apps_init()\n");
	apps_init();

	return 0;
}

#if (ENABLE_NANDWRITE)
void bootstrap_nandwrite(void)
{
	dprintf(SPEW, "top of bootstrap2()\n");

	arch_init();

	// initialize the rest of the platform
	dprintf(SPEW, "initializing platform\n");
	platform_init();

	// initialize the target
	dprintf(SPEW, "initializing target\n");
	target_init();

	dprintf(SPEW, "calling nandwrite_init()\n");
	nandwrite_init();

	return 0;
}
#endif
