#ifndef ENV_FILE_H
#define ENV_FILE_H

struct commit;
struct index_state;
struct object_id;
struct repository;
struct strbuf;

int is_env_file(const char *path);
void append_env_file(struct strbuf *paths, const char *path);
void confirm_env_staging(struct repository *repo, const struct strbuf *paths);

/* The caller holds the lock for the index being updated. */
void confirm_env_index(struct index_state *istate);
void confirm_env_commit(struct repository *repo, const struct object_id *tree,
			struct commit *first_parent);

#endif
