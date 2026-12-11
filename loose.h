#ifndef LOOSE_H
#define LOOSE_H

#include "khash.h"

struct oidtree;
struct repository;
struct odb_source_loose;

struct loose_object_map {
	const struct git_hash_algo *storage_algo;
	const struct git_hash_algo *compat_algo;
	kh_oid_map_t *to_compat;
	kh_oid_map_t *to_storage;
};

void loose_object_map_init(struct loose_object_map **map,
			   const struct git_hash_algo *storage_algo,
			   const struct git_hash_algo *compat_algo);
void loose_object_map_clear(struct loose_object_map **map);

/*
 * Read the loose object index file at `path` and add the mappings it
 * contains to `map`. If `cache` is not NULL, the compatibility object
 * IDs of the newly added mappings are also inserted into it.
 *
 * A missing file is not an error. Returns 0 on success, -1 on error.
 */
int loose_object_map_read(struct loose_object_map *map,
			  const char *path,
			  struct oidtree *cache);

int loose_object_map_load(struct odb_source_loose *loose);

/*
 * Look up the mapping of `src` into the algorithm `to`, which must be
 * either the storage or the compatibility algorithm of the map. If
 * found, the result is stored in `dest`.
 *
 * Returns 0 if the mapping is found, -1 otherwise.
 */
int loose_object_map_lookup(const struct loose_object_map *map,
			    const struct object_id *src,
			    const struct git_hash_algo *to,
			    struct object_id *dest);

/*
 * Add a mapping between `oid` and `compat_oid` in both directions.
 *
 * Returns 1 if newly inserted, 0 if it was already there.
 */
int loose_object_map_add(struct loose_object_map *map,
			 const struct object_id *oid,
			 const struct object_id *compat_oid);

/*
 * Append the mapping between `oid` and `compat_oid` to the loose
 * object index file at `path`, writing the header first if the file
 * is empty.
 *
 * Returns 0 on success, -1 on error.
 */
int loose_object_map_append(struct repository *repo, const char *path,
			    const struct object_id *oid,
			    const struct object_id *compat_oid);

/*
 * Merge the mapping entries of the loose object index at `src` into the one at
 * `dst`. The resulting mapping file is written atomically.
 *
 * Returns 0 on success, a negative error code otherwise.
 */
int loose_object_idx_merge(struct repository *repo, const char *src,
			   const char *dst);

#endif
