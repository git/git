/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "xfile/core/item.h"
#include "xfile/protect/validate.h"
#include "xfile/protect/xfunicode.h"

/* Authenticated old records remain listable and removable even if their names
 * are now excluded by stronger device-name rules. New capture/application
 * always validates the current rules. */
static int legacy_component_ok(const unsigned char *s, size_t n)
{
	size_t i;
	if (!n || n > 255 || s[n - 1] == '.' || s[n - 1] == ' ' ||
	    (n >= 4 && !strncasecmp((const char *)s, ".git", 4) && (n == 4 || s[4] == '~')) ||
	    (n >= 5 && !strncasecmp((const char *)s, "git~", 4)))
		return 0;
	for (i = 0; i < n; i++) {
		unsigned c = s[i];
		if (c < 128) {
			if (c < 32 || c == 127 || strchr("\\:*?\"<>|", c))
				return 0;
		} else {
			/* Conservative portable set: ASCII plus unified CJK ideographs.
			 * Other Unicode needs normalization and portable case folding. */
			unsigned cp;
			if (c < 0xe0 || c > 0xef || i + 2 >= n ||
			    (s[i + 1] & 0xc0) != 0x80 || (s[i + 2] & 0xc0) != 0x80)
				return 0;
			cp = ((c & 15) << 12) | ((s[i + 1] & 63) << 6) | (s[i + 2] & 63);
			if (cp < 0x4e00 || cp > 0x9fff)
				return 0;
			i += 2;
		}
	}
	{
		size_t stem = 0;
		while (stem < n && s[stem] != '.')
			stem++;
		if ((stem == 3 && (!strncasecmp((const char *)s, "con", 3) ||
				   !strncasecmp((const char *)s, "prn", 3) || !strncasecmp((const char *)s, "nul", 3) ||
				   !strncasecmp((const char *)s, "aux", 3))) ||
		    (stem == 4 && (!strncasecmp((const char *)s, "com", 3) || !strncasecmp((const char *)s, "lpt", 3)) &&
		     s[3] >= '0' && s[3] <= '9'))
			return 0;
	}
	return 1;
}

static int path_ok(const char *path, int legacy)
{
	const char *s = path, *end;
	unsigned depth = 0;
	if (!s || !*s || strlen(s) >= XV_PATH)
		return 0;
	for (;;) {
		if (++depth > 128)
			return 0;
		end = strchr(s, '/');
		if (!xfu_valid_component(s, end ? (size_t)(end - s) : strlen(s)) &&
		    !(legacy && legacy_component_ok((const unsigned char *)s, end ? (size_t)(end - s) : strlen(s))))
			return 0;
		if (!end)
			return 1;
		s = end + 1;
	}
}

int xfile_path_ok(const char *path)
{
	return path_ok(path, 0);
}

int xfile_stored_path_ok(const char *path)
{
	return path_ok(path, 1);
}
