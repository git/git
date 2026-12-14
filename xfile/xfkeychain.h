/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_KEYCHAIN_H
#define XF_KEYCHAIN_H

enum xk_result {
	XK_OK,
	XK_ABSENT,
	XK_DUPLICATE,
	XK_DENIED,
};

int xk_supported(void);
enum xk_result xk_read(const char *account, unsigned char key[32]);
enum xk_result xk_add(const char *account, const unsigned char key[32]);

/* Explicit enrollment from an existing owner-controlled recovery file. */
int xp_keychain_import(void);

#endif
