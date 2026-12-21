/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_RULES_INTERNAL_H
#define XFILE_RULES_INTERNAL_H

struct strbuf;
struct string_list;

int xfile_paths_overlap(const char *a, const char *b);
int xfile_read_rules_file(const char *file, struct strbuf *out);
/* NULL paths validates the input without retaining any records. */
int xfile_parse_registry(struct strbuf *data, struct string_list *paths);

#endif
