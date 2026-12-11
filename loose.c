#include "git-compat-util.h"
#include "hash.h"
#include "path.h"
#include "object-file.h"
#include "odb.h"
#include "odb/source-files.h"
#include "hex.h"
#include "repository.h"
#include "wrapper.h"
#include "gettext.h"
#include "loose.h"
#include "lockfile.h"
#include "oidtree.h"

static const char *loose_object_header = "# loose-object-idx\n";

#define LOOSE_OBJECT_IDX_LOCK_TIMEOUT_MS 1000

static inline int should_use_loose_object_map(struct repository *repo)
{
	return repo->compat_hash_algo && repo->gitdir;
}

void loose_object_map_init(struct loose_object_map **map,
			   const struct git_hash_algo *storage_algo,
			   const struct git_hash_algo *compat_algo)
{
	struct loose_object_map *m = xmalloc(sizeof(**map));

	m->storage_algo = storage_algo;
	m->compat_algo = compat_algo;
	m->to_compat = kh_init_oid_map();
	m->to_storage = kh_init_oid_map();
	*map = m;
}

static int insert_oid_pair(kh_oid_map_t *map, const struct object_id *key, const struct object_id *value)
{
	khiter_t pos;
	int ret;
	struct object_id *stored;

	pos = kh_put_oid_map(map, *key, &ret);

	/* This item already exists in the map. */
	if (ret == 0)
		return 0;

	stored = xmalloc(sizeof(*stored));
	oidcpy(stored, value);
	kh_value(map, pos) = stored;
	return 1;
}

static int insert_loose_map(struct loose_object_map *map,
			    struct oidtree *cache,
			    const struct object_id *oid,
			    const struct object_id *compat_oid)
{
	int inserted = loose_object_map_add(map, oid, compat_oid);

	if (inserted && cache)
		oidtree_insert(cache, compat_oid, NULL);

	return inserted;
}

static int loose_object_map_read(struct loose_object_map *map,
				 const char *path,
				 struct oidtree *cache)
{
	struct strbuf buf = STRBUF_INIT;
	FILE *fp;
	int ret;

	fp = fopen(path, "rb");
	if (!fp) {
		if (errno == ENOENT)
			return 0;
		return -1;
	}

	if (strbuf_getwholeline(&buf, fp, '\n') || strcmp(buf.buf, loose_object_header)) {
		ret = -1;
		goto out;
	}
	while (!strbuf_getline_lf(&buf, fp)) {
		const char *p;
		struct object_id oid, compat_oid;
		if (parse_oid_hex_algop(buf.buf, &oid, &p, map->storage_algo) ||
		    *p++ != ' ' ||
		    parse_oid_hex_algop(p, &compat_oid, &p, map->compat_algo) ||
		    p != buf.buf + buf.len) {
			ret = -1;
			goto out;
		}
		insert_loose_map(map, cache, &oid, &compat_oid);
	}

	ret = ferror(fp) ? -1 : 0;

out:
	strbuf_release(&buf);
	fclose(fp);

	return ret;
}

int loose_object_map_load(struct odb_source_loose *loose)
{
	struct repository *repo = loose->base.odb->repo;
	char *path;
	int ret;

	if (!should_use_loose_object_map(repo))
		return 0;

	if (!loose->map)
		loose_object_map_init(&loose->map, repo->hash_algo,
				      repo->compat_hash_algo);
	if (!loose->cache) {
		ALLOC_ARRAY(loose->cache, 1);
		oidtree_init(loose->cache);
	}

	insert_loose_map(loose->map, loose->cache, repo->hash_algo->empty_tree,
			 repo->compat_hash_algo->empty_tree);
	insert_loose_map(loose->map, loose->cache, repo->hash_algo->empty_blob,
			 repo->compat_hash_algo->empty_blob);
	insert_loose_map(loose->map, loose->cache, repo->hash_algo->null_oid,
			 repo->compat_hash_algo->null_oid);

	path = xstrfmt("%s/loose-object-idx", loose->base.path);
	ret = loose_object_map_read(loose->map, path, loose->cache);

	free(path);
	return ret;
}

int loose_object_map_lookup(const struct loose_object_map *map,
			    const struct object_id *src,
			    const struct git_hash_algo *to,
			    struct object_id *dest)
{
	kh_oid_map_t *kh_map = (to == map->compat_algo) ?
		map->to_compat : map->to_storage;
	khiter_t pos = kh_get_oid_map(kh_map, *src);

	if (pos < kh_end(kh_map)) {
		oidcpy(dest, kh_value(kh_map, pos));
		return 0;
	}
	return -1;
}

int loose_object_map_add(struct loose_object_map *map,
			 const struct object_id *oid,
			 const struct object_id *compat_oid)
{
	return insert_oid_pair(map->to_compat, oid, compat_oid) |
		insert_oid_pair(map->to_storage, compat_oid, oid);
}

int repo_read_loose_object_map(struct repository *repo)
{
	struct odb_source_files *files = odb_source_files_downcast(repo->objects->source);

	for (struct odb_files_dir *dir = files->dirs; dir; dir = dir->next) {
		if (loose_object_map_load(dir->loose) < 0)
			return -1;
	}

	return 0;
}

static int loose_object_map_write(const struct loose_object_map *loose_map, int fd)
{
	kh_oid_map_t *map = loose_map->to_compat;
	struct strbuf buf = STRBUF_INIT;
	khiter_t iter;
	int ret = -1;

	iter = kh_begin(map);
	if (write_in_full(fd, loose_object_header, strlen(loose_object_header)) < 0)
		goto out;

	for (; iter != kh_end(map); iter++) {
		if (kh_exist(map, iter)) {
			if (oideq(&kh_key(map, iter), loose_map->storage_algo->empty_tree) ||
			    oideq(&kh_key(map, iter), loose_map->storage_algo->empty_blob))
				continue;
			strbuf_addf(&buf, "%s %s\n", oid_to_hex(&kh_key(map, iter)), oid_to_hex(kh_value(map, iter)));
			if (write_in_full(fd, buf.buf, buf.len) < 0)
				goto out;
			strbuf_reset(&buf);
		}
	}

	ret = 0;

out:
	strbuf_release(&buf);

	return ret;
}

int loose_object_map_append(struct repository *repo, const char *path,
			    const struct object_id *oid,
			    const struct object_id *compat_oid)
{
	struct lock_file lock;
	int fd;
	struct stat st;
	struct strbuf buf = STRBUF_INIT;

	repo_hold_lock_file_for_update_timeout(repo, &lock,
					       path, LOCK_DIE_ON_ERROR,
					       LOOSE_OBJECT_IDX_LOCK_TIMEOUT_MS);

	fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0666);
	if (fd < 0)
		goto errout;
	if (fstat(fd, &st) < 0)
		goto errout;
	if (!st.st_size && write_in_full(fd, loose_object_header, strlen(loose_object_header)) < 0)
		goto errout;

	strbuf_addf(&buf, "%s %s\n", oid_to_hex(oid), oid_to_hex(compat_oid));
	if (write_in_full(fd, buf.buf, buf.len) < 0)
		goto errout;
	if (close(fd))
		goto errout;
	adjust_shared_perm(repo, path);
	rollback_lock_file(&lock);
	strbuf_release(&buf);
	return 0;
errout:
	error_errno(_("failed to write loose object index %s"), path);
	if (fd >= 0)
		close(fd);
	rollback_lock_file(&lock);
	strbuf_release(&buf);
	return -1;
}

static int write_one_object(struct odb_source_loose *loose,
			    const struct object_id *oid,
			    const struct object_id *compat_oid)
{
	char *path = xstrfmt("%s/loose-object-idx", loose->base.path);
	int ret = loose_object_map_append(loose->base.odb->repo, path,
					  oid, compat_oid);

	free(path);
	return ret;
}

int repo_add_loose_object_map(struct odb_source_loose *loose,
			      const struct object_id *oid,
			      const struct object_id *compat_oid)
{
	int inserted = 0;

	if (!should_use_loose_object_map(loose->base.odb->repo))
		return 0;

	inserted = insert_loose_map(loose->map, loose->cache, oid, compat_oid);
	if (inserted)
		return write_one_object(loose, oid, compat_oid);
	return 0;
}

int repo_loose_object_map_oid(struct repository *repo,
			      const struct object_id *src,
			      const struct git_hash_algo *to,
			      struct object_id *dest)
{
	struct odb_source_files *files = odb_source_files_downcast(repo->objects->source);

	for (struct odb_files_dir *dir = files->dirs; dir; dir = dir->next) {
		if (!dir->loose->map)
			continue;
		if (!loose_object_map_lookup(dir->loose->map, src, to, dest))
			return 0;
	}
	return -1;
}

void loose_object_map_clear(struct loose_object_map **map)
{
	struct loose_object_map *m = *map;
	struct object_id *oid;

	if (!m)
		return;

	kh_foreach_value(m->to_compat, oid, free(oid));
	kh_foreach_value(m->to_storage, oid, free(oid));
	kh_destroy_oid_map(m->to_compat);
	kh_destroy_oid_map(m->to_storage);
	free(m);
	*map = NULL;
}

int loose_object_idx_merge(struct repository *repo, const char *src,
			   const char *dst)
{
	struct lock_file lock = LOCK_INIT;
	struct loose_object_map *map;
	int ret;
	int fd;

	loose_object_map_init(&map, repo->hash_algo,
			      repo->compat_hash_algo);

	if (loose_object_map_read(map, src, NULL) < 0) {
		ret = error(_("unable to read loose object index %s"), src);
		goto out;
	}

	fd = repo_hold_lock_file_for_update_timeout(repo, &lock, dst, 0,
						    LOOSE_OBJECT_IDX_LOCK_TIMEOUT_MS);
	if (fd < 0) {
		ret = error_errno(_("unable to lock %s"), dst);
		goto out;
	}

	if (loose_object_map_read(map, dst, NULL) < 0) {
		ret = error(_("unable to read loose object index %s"), dst);
		goto out;
	}

	if (loose_object_map_write(map, fd) < 0) {
		ret = error_errno(_("unable to write %s"),
				  get_lock_file_path(&lock));
		goto out;
	}

	if (commit_lock_file(&lock) < 0) {
		ret = error_errno(_("unable to write %s"), dst);
		goto out;
	}

	ret = 0;

out:
	loose_object_map_clear(&map);
	rollback_lock_file(&lock);

	return ret;
}
