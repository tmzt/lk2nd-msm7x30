/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef LK2ND_MENU_H
#define LK2ND_MENU_H

#include <stdbool.h>

/*
 * Run the boot menu through the screen stack (fastboot menu + any pushed
 * screens). This is the entry point aboot calls in place of
 * display_fastboot_menu(). Provided by the lk2nd menu module.
 */
void display_current_screen(void);

/*
 * Push/pop the "Disk mode" screen shown while a USB Mass Storage disk is
 * exported ("USB DISK MOUNTED -- <name> (<ro/rw>)"). UMS calls menu_show_disk()
 * when the disk mounts and menu_hide_disk() when it returns to fastboot; the
 * menu thread renders it and the existing UMS exit-key watcher tears it down.
 * Provided by the lk2nd menu module (lk2nd/device/menu).
 */
void menu_show_disk(const char *name, bool rw);
void menu_hide_disk(void);

#endif /* LK2ND_MENU_H */
