/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef LK2ND_BOOT_H
#define LK2ND_BOOT_H

void lk2nd_boot(void);

/*
 * extlinux.conf boot support.
 *
 * An extlinux_conf is a parsed config holding one or more labels (kernel
 * entries). probe() parses the config at a mount root, list()/count()
 * enumerate the labels, run() boots one by index, and autorun() boots the
 * default label (the classic "just boot it" path). Free a probed conf with
 * lk2nd_extlinux_free().
 */
struct extlinux_conf;

struct extlinux_conf *lk2nd_extlinux_probe(const char *root);
int lk2nd_extlinux_count(const struct extlinux_conf *conf);
int lk2nd_extlinux_default(const struct extlinux_conf *conf);
int lk2nd_extlinux_list(const struct extlinux_conf *conf, const char **names, int max);
void lk2nd_extlinux_run(struct extlinux_conf *conf, int idx);
void lk2nd_extlinux_free(struct extlinux_conf *conf);
void lk2nd_extlinux_autorun(const char *root);

#endif /* LK2ND_BOOT_H */
