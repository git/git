#ifndef OBJECT_CONVERT_H
#define OBJECT_CONVERT_H

struct repository;
struct object_id;
struct git_hash_algo;
struct strbuf;
#include "object.h"

int repo_oid_to_algop(struct repository *repo, const struct object_id *src,
		      const struct git_hash_algo *to, struct object_id *dest);

/*
 * When a commit is converted to another hash algorithm, the headers
 * that Git doesn't convert are copied unchanged. Check whether the
 * header "key" with the given value can be copied like that.
 *
 * Return 0 if the header is known to hold no object ID, or if neither
 * its key nor its value contains a lowercase hex string of exactly
 * algo->hexsz digits. Otherwise the header looks like it holds an
 * object ID that would be left unconverted, so return an error.
 *
 * The value may hold continuation lines, with or without their leading
 * space.
 */
int check_commit_header_copyable(const char *key, size_t key_len,
				 const char *value, size_t len,
				 const struct git_hash_algo *algo);

/*
 * Convert an object file from one hash algorithm to another algorithm.
 * Return -1 on failure, 0 on success.
 */
int convert_object_file(struct repository *repo,
			struct strbuf *outbuf,
			const struct git_hash_algo *from,
			const struct git_hash_algo *to,
			const void *buf, size_t len,
			enum object_type type,
			int gentle);

#endif /* OBJECT_CONVERT_H */
