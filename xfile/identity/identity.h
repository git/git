#ifndef XFILE_IDENTITY_H
#define XFILE_IDENTITY_H

#include "xfile/core/item.h"

struct repository;
struct strbuf;

/* Check all effective paths before initializing or unlocking a device. */
int xfile_device_paths(struct repository *repo, struct strbuf *store);
int xfile_prepare_device(struct repository *repo, int legacy_local);

/*
 * Read a 32-byte worktree record, optionally creating it. Missing records
 * return 5. Require an exact match when expected is non-NULL.
 */
int xfile_local_record(struct repository *repo, const char *name, int create,
		       const unsigned char *expected, unsigned char value[32]);
int xfile_check_binding(struct repository *repo, const char *root, int network);
int xfile_link_binding(struct repository *repo, const char *record,
		       const unsigned char *workspace, int create);

enum xfile_device_action {
	XFILE_SHOW_IDENTITY,
	XFILE_CHECK_PROFILE,
	XFILE_IMPORT_PROFILE,
};

int xfile_device_action(struct repository *repo, enum xfile_device_action action,
			const char *path);

/* Resolve public aliases before installing protection. A delegate must
 * also be a recipient when replacing the ACL in the same request. */
int xfile_resolve_grants(struct repository *repo, const char *root,
			 const char *const *to, size_t nr, unsigned char acl[][32],
			 const char *const *via, size_t nvia, unsigned char delegates[][32]);

/* Device operations implemented by xfprofile.c. */
int xp_pin_state_path(char out[XV_PATH]);
int xp_state_path(char out[XV_PATH]);
int xp_file_path(char out[XV_PATH]);
int xp_bootstrap(int allow_new);
int xp_legacy_local(void);
int xp_wrap(unsigned char out[32]);
int xp_validate_recipient(const unsigned char key[32]);
int xp_check_root(const char *root);
int xp_workspace(const char *root, unsigned char out[16]);

#endif
