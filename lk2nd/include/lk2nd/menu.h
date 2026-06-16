/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef LK2ND_MENU_H
#define LK2ND_MENU_H

#include <stdbool.h>

/*
 * Full-screen status shown while a USB Mass Storage disk is exported:
 *   "USB DISK MOUNTED -- <name> (<ro/rw>)" and how to return to fastboot.
 * Provided by the lk2nd menu module (lk2nd/device/menu).
 */
void display_ums_screen(const char *name, bool rw);

#endif /* LK2ND_MENU_H */
