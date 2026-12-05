/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XF_AUDIT_H
#define XF_AUDIT_H
#include "xfvault.h"
typedef int (*xfa_state)(void *, unsigned char, const struct xv_event *, unsigned char[32], int *);
/* Called only under the worktree vault lock. 'M' compares the desired record
 * digest, 'D' tests record absence, 'G' tests immutable-object absence. */
int xfa_prepare(int, const unsigned char[32], unsigned char, const unsigned char[32], struct xv_event *);
int xfa_recover(int, const unsigned char[32], xfa_state, void *);
int xfa_read(int, const unsigned char[32], xv_event_cb, void *);
#endif
