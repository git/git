/* SPDX-License-Identifier: GPL-2.0-only */
#include "xfile/core/posix-dir.h"
#include "xfile/vault/parts.h"
#include "xfile/vault/vault-internal.h"
#include "xfile/crypto/xfcrypto.h"
#include <sys/stat.h>
#include <sys/file.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int private_dir(int fd)
{
	struct stat sb;
	return fd >= 0 && !fstat(fd, &sb) && S_ISDIR(sb.st_mode) &&
	       sb.st_uid == geteuid() && !(sb.st_mode & 077);
}

static int clean_old_parts(int dirfd, int discard_all)
{
	DIR *dir;
	struct dirent *e;
	time_t now = time(NULL);
	int dupfd = dup(dirfd), rc = 0;
	if (dupfd < 0)
		return 7;
	dir = fdopendir(dupfd);
	if (!dir) {
		close(dupfd);
		return 7;
	}
	while ((e = readdir(dir)) != NULL) {
		char exp[17], *end;
		struct stat sb, active;
		uint64_t expiry;
		int fd;
		if (strlen(e->d_name) != 86 || e->d_name[16] != '-' || (strcmp(e->d_name + 81, ".part") && strcmp(e->d_name + 81, ".bits")))
			continue;
		memcpy(exp, e->d_name, 16);
		exp[16] = 0;
		errno = 0;
		expiry = strtoull(exp, &end, 16);
		if (errno || *end || now < 0)
			continue;
		if (fstatat(dirfd, e->d_name, &sb, AT_SYMLINK_NOFOLLOW) || !S_ISREG(sb.st_mode))
			continue;
		if (!discard_all && (!expiry || expiry > (uint64_t)now) && sb.st_mtime > now - 86400)
			continue;
		fd = openat(dirfd, e->d_name, O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
		if (fd >= 0) {
			if (!flock(fd, LOCK_EX | LOCK_NB) && !fstat(fd, &active) &&
			    active.st_dev == sb.st_dev && active.st_ino == sb.st_ino &&
			    active.st_mtime == sb.st_mtime && unlinkat(dirfd, e->d_name, 0) && errno != ENOENT)
				rc = 7;
			close(fd);
		}
	}
	closedir(dir);
	return rc || fsync(dirfd) ? 7 : 0;
}

int xv_gc_parts(const struct xv_ctx *ctx, int discard_all)
{
	int root = open(ctx->storage->path, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	int dir, rc;
	if (!private_dir(root)) {
		if (root >= 0) close(root);
		return 7;
	}
	dir = openat(root, "parts", O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	rc = dir < 0 ? (errno == ENOENT ? 0 : 7) : 0;
	close(root);
	if (dir >= 0) {
		rc = private_dir(dir) ? clean_old_parts(dir, discard_all) : 7;
		close(dir);
	}
	return rc;
}

int xv_part_open(struct xv_partial *part, const struct xv_ctx *ctx,
		 const unsigned char marker[XV_PART_MARKER], uint64_t expires)
{
	unsigned char digest[32];
	char mapname[87], hex[65];
	size_t i;
	struct stat sb, named;
	int root;
	part->fd = part->dir = -1;
	root = open(ctx->storage->path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (!private_dir(root)) {
		if (root >= 0)
			close(root);
		return 7;
	}
	if (mkdirat(root, "parts", 0700) && errno != EEXIST) {
		close(root);
		return 7;
	}
	part->dir = openat(root, "parts", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	close(root);
	if (!private_dir(part->dir))
		return 7;
	(void)clean_old_parts(part->dir, 0);
	xf_hmac(ctx->storage->wrap, 32, marker, XV_PART_MARKER, digest);
	for (i = 0; i < sizeof(digest); i++)
		snprintf(hex + 2 * i, 3, "%02x", digest[i]);
	snprintf(part->name, sizeof(part->name), "%016" PRIx64 "-%s.part", expires, hex);
	part->fd = openat(part->dir, part->name, O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
	if (part->fd < 0 || fstat(part->fd, &sb) || !S_ISREG(sb.st_mode) || sb.st_nlink != 1 ||
	    sb.st_uid != geteuid() || (sb.st_mode & 077))
		return 7;
	if (flock(part->fd, LOCK_EX | LOCK_NB))
		return 3;
	if (fstatat(part->dir, part->name, &named, AT_SYMLINK_NOFOLLOW) ||
	    named.st_ino != sb.st_ino || named.st_dev != sb.st_dev)
		return 3;
	/* Keep the authenticated v1 bitmap name and derive only its key. */
	memcpy(mapname, part->name, 81);
	memcpy(mapname + 81, ".bits", 6);
	xf_hmac(ctx->storage->wrap, 32, mapname, strlen(mapname), part->map_key);
	return 0;
}

void xv_part_close(struct xv_partial *p, int discard)
{
	xf_wipe(p->map_key, sizeof(p->map_key));
	if (p->fd >= 0) {
		if (discard)
			unlinkat(p->dir, p->name, 0);
		close(p->fd);
	}
	if (p->dir >= 0)
		close(p->dir);
}
