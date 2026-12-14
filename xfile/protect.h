#ifndef XFILE_PROTECT_H
#define XFILE_PROTECT_H

struct repository;
int xfile_protected(struct repository *r, const char *path);
int xfile_tracked(struct repository *r, const char *path);
int xfile_install_rule(struct repository *r, const char *path, char kind);
int xfile_release_rule(struct repository *r, const char *path);
#endif
