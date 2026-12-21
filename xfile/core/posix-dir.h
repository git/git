/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_POSIX_DIR_H
#define XFILE_POSIX_DIR_H

#include "git-compat-util.h"

/*
 * Work with raw filesystem names here. In particular, fdopendir() returns
 * a native DIR even when Git wraps opendir() for macOS precomposition.
 */
#ifdef PRECOMPOSE_UNICODE
#undef DIR
#undef dirent
#undef closedir
#undef opendir
#undef readdir
#endif

#endif
