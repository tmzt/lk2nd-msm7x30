// SPDX-License-Identifier: BSD-3-Clause
/* Copyright (c) 2023 Nikita Travkin <nikita@trvn.ru> */

#include <compiler.h>
#include <config.h>
#include <debug.h>
#include <dev/fbcon.h>
#include <display_menu.h>
#include <kernel/thread.h>
#include <platform.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include <lk2nd/boot.h>
#include <lk2nd/device/keys.h>
#include <lk2nd/menu.h>
#include <lk2nd/util/minmax.h>
#include <lk2nd/version.h>

#include "../device.h"

// Defined in app/aboot/aboot.c
extern void cmd_continue(const char *arg, void *data, unsigned sz);

#define FONT_WIDTH	(5+1)
#define FONT_HEIGHT	12
#define MIN_LINE	40

enum fbcon_colors {
	WHITE = FBCON_TITLE_MSG,
	SILVER = FBCON_SUBTITLE_MSG,
	YELLOW = FBCON_YELLOW_MSG,
	ORANGE = FBCON_ORANGE_MSG,
	RED = FBCON_RED_MSG,
	GREEN = FBCON_GREEN_MSG,
	WHITE_ON_BLUE = FBCON_SELECT_MSG_BG_COLOR,
};

static int scale_factor = 0;

/*
 * Screen stack. Each screen is a status "mode" (shown in the header) plus a
 * run() that renders it and handles keys until the stack changes. push()/pop()
 * set menu_dirty so a screen blocked in wait_key() wakes, lets the current
 * run() return, and display_current_screen() renders the new top -- this is
 * what makes a screen pushed from another thread (e.g. UMS) appear without a
 * key press. Only the top screen reads keys, so a background screen never acts
 * on them.
 */
struct menu_screen {
	const char *mode;
	void (*run)(void);
};

#define MENU_STACK_MAX 4
static const struct menu_screen *menu_stack[MENU_STACK_MAX];
static int menu_sp = -1;
static volatile int menu_dirty;

static void menu_push(const struct menu_screen *s)
{
	if (menu_sp + 1 < MENU_STACK_MAX) {
		menu_stack[++menu_sp] = s;
		menu_dirty = 1;
	}
}

static void menu_pop(void)
{
	if (menu_sp >= 0) {
		menu_sp--;
		menu_dirty = 1;
	}
}

static const char *menu_current_mode(void)
{
	return menu_sp >= 0 ? menu_stack[menu_sp]->mode : "";
}

static void fbcon_puts(const char *str, unsigned type, int y, bool center)
{
	struct fbcon_config *fb = fbcon_display();
	int line_len = fb->width;
	int text_len = strlen(str) * FONT_WIDTH * scale_factor;
	int x = 0;

	if (center)
		x = (line_len - min(text_len, line_len)) / 2;

	while (*str != 0) {
		fbcon_putc_factor_xy(*str++, type, scale_factor, x, y);
		x += FONT_WIDTH * scale_factor;
		if (x >= line_len)
			return;
	}
}

static __PRINTFLIKE(4, 5) void fbcon_printf(unsigned type, int y, bool center, const char *fmt, ...)
{
	char buf[MIN_LINE * 3];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);

	fbcon_puts(buf, type, y, center);
}

static const uint16_t published_keys[] = {
	KEY_VOLUMEUP,
	KEY_VOLUMEDOWN,
	KEY_POWER,
	KEY_HOME,
};

/**
 * lk2nd_boot_pressed_key() - Get the pressed key, if any.
 */
static uint16_t lk2nd_boot_pressed_key(void)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(published_keys); ++i)
		if (lk2nd_keys_pressed(published_keys[i]))
			return published_keys[i];

	return 0;
}

#define LONG_PRESS_DURATION 1000

static uint16_t wait_key(void)
{
	uint16_t keycode = 0;
	int press_start = 0;
	int press_duration;

	while (!(keycode = lk2nd_boot_pressed_key())) {
		if (menu_dirty)			/* stack changed: caller re-renders */
			return 0;
		thread_sleep(1);
	}

	press_start = current_time();

	while (lk2nd_keys_pressed(keycode)) {
		thread_sleep(1);

		press_duration = current_time() - press_start;
		if (lk2nd_dev.single_key && press_duration > LONG_PRESS_DURATION)
			return KEY_POWER;
	}

	if (lk2nd_dev.single_key)
		keycode = KEY_VOLUMEDOWN;

	/* A small debounce delay */
	thread_sleep(5);

	return keycode;
}

#define xstr(s) str(s)
#define str(s) #s

static void opt_continue(void)   { cmd_continue(NULL, NULL, 0); }
static void opt_reboot(void)     { reboot_device(0); }
static void opt_recovery(void)
{
	extern unsigned boot_into_recovery;

	boot_into_recovery = 1;
	cmd_continue(NULL, NULL, 0);
}
static void opt_bootloader(void) { reboot_device(FASTBOOT_MODE); }
static void opt_edl(void)        { reboot_device(EMERGENCY_DLOAD); }
static void opt_shutdown(void)   { shutdown_device(); }

static struct {
	char *name;
	unsigned color;
	void (*action)(void);
} menu_options[] = {
	{ "  Reboot  ", GREEN,  opt_reboot },
	{ " Continue ", WHITE,  opt_continue },
	{ " Recovery ", ORANGE, opt_recovery },
	{ "Bootloader", ORANGE, opt_bootloader },
	{ "    EDL   ", RED,    opt_edl },
	{ " Shutdown ", RED,    opt_shutdown },
};

#define fbcon_printf_ln(color, y, incr, x...) \
	do { \
		fbcon_printf(color, y, x); \
		y += incr; \
	} while(0)

#define fbcon_puts_ln(color, y, incr, center, str) \
	do { \
		fbcon_puts(str, color, y, center); \
		y += incr; \
	} while(0)

#if LK2ND_EXTLINUX_SELECTOR
void display_kernel_menu(struct extlinux_conf *conf);	/* defined below */
#endif

/* Resolve list index @i (which may include the leading "Choose Kernel"
 * entry at 0) to a menu_options[] entry, or report it as the kernel option. */
static const char *menu_option_name(unsigned int i, unsigned int offset, unsigned *color)
{
#if LK2ND_EXTLINUX_SELECTOR
	if (offset && i == 0) {
		*color = GREEN;
		return "Choose Kernel";
	}
#endif
	*color = menu_options[i - offset].color;
	return menu_options[i - offset].name;
}

void display_fastboot_menu(void)
{
	struct fbcon_config *fb = fbcon_display();
	int y, y_menu, old_scale, incr;
	int my_sp = menu_sp;		/* our level: yield if a screen is pushed */
	unsigned int sel = 0, i;
	bool armv8 = is_scm_armv8_support();
#if LK2ND_EXTLINUX_SELECTOR
	/* Offer "Choose Kernel" as the first entry when an extlinux.conf has
	 * more than one label. The scan mounts filesystems, so do it once. */
	struct extlinux_conf *conf = lk2nd_extlinux_scan();
	unsigned int offset = (conf && lk2nd_extlinux_count(conf) > 1) ? 1 : 0;
#else
	const unsigned int offset = 0;
#endif
	unsigned int nopts = ARRAY_SIZE(menu_options) + offset;

	if (!fb)
		return;

	/*
	 * Make sure the specified line lenght fits on the screen.
	 */
	scale_factor = max(1U, min(fb->width, fb->height) / (FONT_WIDTH * MIN_LINE));
	old_scale = scale_factor;

#if LK2ND_EXTLINUX_SELECTOR
redraw:	/* the kernel selector clears the screen, so redraw on return */
#endif
	scale_factor = old_scale;
	incr = FONT_HEIGHT * scale_factor;
	y = incr * 2;

	fbcon_clear();

	/*
	 * Draw the static part of the menu
	 */

	scale_factor += 1;
	incr = FONT_HEIGHT * scale_factor;
	fbcon_puts_ln(WHITE, y, incr, true, xstr(BOARD));

	scale_factor = old_scale;
	incr = FONT_HEIGHT * scale_factor;

	fbcon_puts_ln(SILVER, y, incr, true, LK2ND_VERSION);
	if (lk2nd_dev.model)
		fbcon_puts_ln(SILVER, y, incr, true, lk2nd_dev.model);
	else
		fbcon_puts_ln(RED, y, incr, true, "Unknown (FIXME!)");
	y += incr;

	fbcon_puts_ln(RED, y, incr, true, menu_current_mode());
	y += incr;

	/* Skip lines for the menu */
	y_menu = y;
	y += incr * (nopts + 1);

	if (lk2nd_dev.single_key) {
		fbcon_puts_ln(SILVER, y, incr, true, "Short press to navigate.");
		fbcon_puts_ln(SILVER, y, incr, true, "Long press to select.");
	} else {
		fbcon_printf_ln(SILVER, y, incr, true, "%s to navigate.",
				(lk2nd_dev.menu_keys.navigate ? lk2nd_dev.menu_keys.navigate : "Volume keys"));
		fbcon_printf_ln(SILVER, y, incr, true, "%s to select.",
				(lk2nd_dev.menu_keys.select ? lk2nd_dev.menu_keys.select : "Power key"));
	}

	/*
	 * Draw the device-specific information at the bottom of the screen
	 */

	scale_factor = max(1, scale_factor - 1);
	incr = FONT_HEIGHT * scale_factor;
	y = fb->height - 8 * incr;

	fbcon_puts_ln(WHITE, y, incr, true, "About this device");


	if (lk2nd_dev.panel.name)
		fbcon_printf_ln(SILVER, y, incr, false, " Panel:  %s", lk2nd_dev.panel.name);
	if (lk2nd_dev.battery)
		fbcon_printf_ln(SILVER, y, incr, false, " Battery:  %s", lk2nd_dev.battery);
#if WITH_LK2ND_DEVICE_2ND
	if (lk2nd_dev.bootloader)
		fbcon_printf_ln(SILVER, y, incr, false, " Bootloader:  %s", lk2nd_dev.bootloader);
#endif

	fbcon_printf_ln(armv8 ? GREEN : YELLOW, y, incr, false, " ARM64:  %s",
			armv8 ? "available" : "unavailable");

	/*
	 * Loop to render the menu elements
	 */

	scale_factor = old_scale;
	incr = FONT_HEIGHT * scale_factor;
	while (true) {
		if (menu_sp != my_sp)	/* a screen was pushed/popped: yield to it */
			return;
		y = y_menu;
		fbcon_clear_msg(y / FONT_HEIGHT, (y / FONT_HEIGHT + nopts * scale_factor));
		for (i = 0; i < nopts; ++i) {
			unsigned color;
			const char *name = menu_option_name(i, offset, &color);

			fbcon_printf_ln(
				i == sel ? color : SILVER,
				y, incr, true, "%c %s %c",
				i == sel ? '>' : ' ',
				name,
				i == sel ? '<' : ' '
			);
		}

		fbcon_flush();

		switch (wait_key()) {
		case KEY_POWER:
#if LK2ND_EXTLINUX_SELECTOR
			if (offset && sel == 0) {
				display_kernel_menu(conf);
				goto redraw;	/* selector cleared the screen */
			}
#endif
			y = y_menu + incr * sel;
			fbcon_printf_ln(
				menu_options[sel - offset].color,
				y, incr, true, ">> %s <<",
				menu_options[sel - offset].name
			);
			menu_options[sel - offset].action();
			break;
		case KEY_VOLUMEUP:
			if (sel == 0)
				sel = nopts - 1;
			else
				sel--;
			break;
		case KEY_VOLUMEDOWN:
			sel++;
			if (sel >= nopts)
				sel = 0;
			break;
		}
	}
}

static const struct menu_screen fastboot_screen = {
	.mode = "Fastboot mode",
	.run = display_fastboot_menu,
};

/*
 * display_current_screen() - Run the boot menu via the screen stack.
 *
 * Replaces the direct display_fastboot_menu() call from aboot. The fastboot
 * menu is the base screen; other screens (e.g. UMS "Disk mode") push on top
 * and pop off. Each screen's run() returns when the stack changes, and we
 * render whatever is now on top -- so a screen pushed from another thread
 * appears immediately.
 */
void display_current_screen(void)
{
	if (menu_sp < 0)
		menu_push(&fastboot_screen);

	for (;;) {
		const struct menu_screen *top;

		menu_dirty = 0;
		top = menu_sp >= 0 ? menu_stack[menu_sp] : NULL;
		if (top)
			top->run();
		else
			thread_sleep(20);	/* empty stack: idle */
	}
}

#if LK2ND_EXTLINUX_SELECTOR
/**
 * display_kernel_menu() - Let the user pick an extlinux label to boot.
 * @conf: a probed config (from lk2nd_extlinux_scan()); not freed here.
 *
 * Lists the labels of @conf plus a "Back" entry. Selecting a label boots it
 * (and does not return on success); selecting "Back" returns to the caller.
 */
void display_kernel_menu(struct extlinux_conf *conf);
void display_kernel_menu(struct extlinux_conf *conf)
{
	struct fbcon_config *fb = fbcon_display();
	const char *names[16];
	int count, nopts, y, y_menu, old_scale, incr;
	unsigned int sel = 0, i;

	if (!fb || !conf)
		return;

	count = lk2nd_extlinux_list(conf, names, ARRAY_SIZE(names));
	nopts = count + 1;	/* labels + "Back" */

	scale_factor = max(1U, min(fb->width, fb->height) / (FONT_WIDTH * MIN_LINE));
	old_scale = scale_factor;
	incr = FONT_HEIGHT * scale_factor;

	y = incr * 2;
	fbcon_clear();

	/* Title */
	scale_factor += 1;
	incr = FONT_HEIGHT * scale_factor;
	fbcon_puts_ln(WHITE, y, incr, true, "Choose kernel");

	scale_factor = old_scale;
	incr = FONT_HEIGHT * scale_factor;
	if (lk2nd_dev.model)
		fbcon_puts_ln(SILVER, y, incr, true, lk2nd_dev.model);
	y += incr;

	y_menu = y;

	while (true) {
		y = y_menu;
		fbcon_clear_msg(y / FONT_HEIGHT, y / FONT_HEIGHT + nopts * scale_factor);
		for (i = 0; i < (unsigned)nopts; ++i) {
			bool back = (i == (unsigned)count);

			fbcon_printf_ln(
				i == sel ? (back ? ORANGE : WHITE) : SILVER,
				y, incr, true, "%c %s %c",
				i == sel ? '>' : ' ',
				back ? "Back" : names[i],
				i == sel ? '<' : ' ');
		}

		fbcon_flush();

		switch (wait_key()) {
		case KEY_POWER:
			if (sel < (unsigned)count) {
				y = y_menu + incr * sel;
				fbcon_printf_ln(WHITE, y, incr, true, ">> %s <<", names[sel]);
				/* Boots on success; returns here only on failure. */
				lk2nd_extlinux_run(conf, sel);
			} else {
				return;		/* Back */
			}
			break;
		case KEY_VOLUMEUP:
			sel = (sel == 0) ? (unsigned)nopts - 1 : sel - 1;
			break;
		case KEY_VOLUMEDOWN:
			sel = (sel + 1 >= (unsigned)nopts) ? 0 : sel + 1;
			break;
		}
	}
}
#endif /* LK2ND_EXTLINUX_SELECTOR */

void display_default_image_on_screen(void);
void display_default_image_on_screen(void)
{
	struct fbcon_config *fb = fbcon_display();
	int y, incr;

	/*
	 * Make sure the specified line lenght fits on the screen.
	 */
	scale_factor = max(1U, min(fb->width, fb->height) / (FONT_WIDTH * MIN_LINE));
	incr = FONT_HEIGHT * scale_factor;
	y = fb->height - 3 * incr;

	fbcon_clear_msg(y / FONT_HEIGHT, y / FONT_HEIGHT + 3 * scale_factor);

	fbcon_puts_ln(WHITE, y, incr, true, xstr(BOARD));
	fbcon_puts_ln(SILVER, y, incr, true, LK2ND_VERSION);
	fbcon_flush();
}

/* ---- "Disk mode": the USB Mass Storage screen ---- */
static const char *disk_name;
static bool disk_rw;

static void disk_screen_render(void)
{
	struct fbcon_config *fb = fbcon_display();
	const char *key = lk2nd_dev.menu_keys.select ? lk2nd_dev.menu_keys.select
						     : "Power key";
	int y, incr, old_scale;

	if (!fb)
		return;

	scale_factor = max(1U, min(fb->width, fb->height) / (FONT_WIDTH * MIN_LINE));
	old_scale = scale_factor;
	incr = FONT_HEIGHT * scale_factor;
	y = incr * 2;

	fbcon_clear();

	scale_factor += 1;
	incr = FONT_HEIGHT * scale_factor;
	fbcon_puts_ln(WHITE, y, incr, true, xstr(BOARD));

	scale_factor = old_scale;
	incr = FONT_HEIGHT * scale_factor;
	if (lk2nd_dev.model)
		fbcon_puts_ln(SILVER, y, incr, true, lk2nd_dev.model);

	fbcon_puts_ln(RED, y, incr, true, menu_current_mode());	/* "Disk mode" */
	y += incr;

	/* rw is the riskier mode (whole partition writable) -- flag it. */
	fbcon_printf_ln(disk_rw ? ORANGE : WHITE, y, incr, true,
			"USB DISK MOUNTED -- %s (%s)",
			disk_name ? disk_name : "disk", disk_rw ? "rw" : "ro");
	y += incr;
	fbcon_printf_ln(SILVER, y, incr, true,
			"Press %s to return to fastboot", key);

	fbcon_flush();
}

/*
 * The disk screen only renders; the exit key is handled by the UMS watcher
 * (which tears the gadget down and pops us). We just render once and wait to
 * be popped, then drain the held exit key so the menu below us does not act on
 * it. Because we (not the fastboot menu) are the top screen, the menu never
 * sees the keys -- which is the whole point of the stack.
 */
static void disk_screen_run(void)
{
	int my_sp = menu_sp;

	disk_screen_render();
	while (menu_sp == my_sp)
		thread_sleep(20);

	while (lk2nd_boot_pressed_key())
		thread_sleep(1);
}

static const struct menu_screen disk_screen = {
	.mode = "Disk mode",
	.run = disk_screen_run,
};

void menu_show_disk(const char *name, bool rw)
{
	disk_name = name;
	disk_rw = rw;
	menu_push(&disk_screen);
}

void menu_hide_disk(void)
{
	if (menu_sp >= 0 && menu_stack[menu_sp] == &disk_screen)
		menu_pop();
}
