/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_PATH_H
#define XFILE_PATH_H

/* Only authenticated old records may use the legacy spelling rules. */
int xfile_stored_path_ok(const char *path);
int xfile_path_ok(const char *path);

#endif
