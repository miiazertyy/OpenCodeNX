/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "git2_util.h"

#ifndef GIT_WIN32

#include <limits.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>

#ifdef __SWITCH__

/*
 * OpenCodeNX: on the Switch (newlib on libnx) paths carry a device
 * ("sdmc:/x"), which libgit2 would take for a relative path, and realpath
 * may not exist. The app gives libgit2 paths without the device ("/x" is
 * sdmc:/x, the default device), and this resolves "." and ".." by hand
 * (the SD card's FAT has no symbolic links), dropping an sdmc: device.
 */
#include <errno.h>
#include <string.h>
#include <sys/stat.h>

#define OC_PATH_MAX 4096

char *p_realpath(const char *pathname, char *resolved)
{
	char full[OC_PATH_MAX], *out;
	const char *p = pathname, *seg;
	size_t len = 0, n;
	struct stat st;

	if (strncmp(p, "sdmc:", 5) == 0)
		p += 5;
	if (p[0] != '/') {
		if (p_getcwd(full, sizeof(full)) < 0)
			return NULL;
		len = strlen(full);
	}
	if (len + strlen(p) + 1 > sizeof(full)) {
		errno = ENAMETOOLONG;
		return NULL;
	}
	strcpy(full + len, p);

	out = resolved ? resolved : git__malloc(OC_PATH_MAX);
	if (!out)
		return NULL;
	len = 0;
	for (seg = full; *seg; seg += n) {
		while (*seg == '/')
			seg++;
		n = strcspn(seg, "/");
		if (n == 0 || (n == 1 && seg[0] == '.'))
			continue;
		if (n == 2 && seg[0] == '.' && seg[1] == '.') {
			while (len > 0 && out[len - 1] != '/')
				len--;
			if (len > 0)
				len--;
			continue;
		}
		out[len++] = '/';
		memcpy(out + len, seg, n);
		len += n;
	}
	if (len == 0)
		out[len++] = '/';
	out[len] = '\0';

	if (stat(out, &st) < 0) {
		if (!resolved)
			git__free(out);
		return NULL;
	}
	return out;
}

#else

char *p_realpath(const char *pathname, char *resolved)
{
	char *result;

	if ((result = realpath(pathname, resolved)) == NULL)
		return NULL;

#ifdef __OpenBSD__
	/* The OpenBSD realpath function behaves differently,
	 * figure out if the file exists */
	if (access(result, F_OK) < 0) {
		if (!resolved)
			free(result);

		return NULL;
	}
#endif

	/*
	 * If resolved == NULL, the system has allocated the result
	 * string. We need to strdup this into _our_ allocator pool
	 * so that callers can free it with git__free.
	 */
	if (!resolved) {
		char *dup = git__strdup(result);
		free(result);

		result = dup;
	}

	return result;
}

#endif /* __SWITCH__ */

#endif
