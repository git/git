#ifndef XFILE_PROTECT_H
#define XFILE_PROTECT_H

struct repository;

/*
 * Check the path, its ancestors and descendants before a destructive
 * operation. The local snapshot never depends on the device service.
 * Discard the snapshot on a new index transaction, after interactive
 * selection, on local registry edits and at repository teardown.
 */
void xfile_clear_rules(struct repository *r);
int xfile_protected(struct repository *r, const char *path);

#endif
