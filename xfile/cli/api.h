/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XFILE_CLI_API_H
#define XFILE_CLI_API_H

/*
 * One request per exec. The child inherits the caller's credentials and
 * working directory. Its process ID identifies the request until exit.
 * No credential data is passed through a shared command socket.
 */
#define XFILE_ENGINE_API "--xfile-api=1"
#define XFILE_MAX_ARGS 256
#define XFILE_MAX_REQUEST (128 * 1024)

#endif
