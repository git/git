/* SPDX-License-Identifier: GPL-2.0-only */
/* An invitation requires either two matching, independently confirmed
 * session fingerprints or a one-time 128-bit bearer code. Both modes prove
 * possession of both static keys with Noise before authorizing content. */
#include "git-compat-util.h"
#include "gettext.h"
#include "strbuf.h"
#include "compat/terminal.h"
#include "xfile/transport/xfinvite.h"
#include "xfile/identity/device-key.h"
#include "xfile/transport/xflan.h"
#include "xfile/transport/xfrelay.h"
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <termios.h>

#define XI_WINDOW_MS 300000
#define XI_IO_MS 8000
#define XI_ACK_MS 60000
#define XI_CONFIRM_MS 90000
#define XI_TRIES 16
#define XI_NONCE 16

/* Encrypted fixed-width introductions, in network byte order. */
struct introduction {
	unsigned char origin[32], pub[32];
	char alias[XP_ALIAS];
};
struct owner_intro {
	struct introduction id;
	unsigned char workspace[16], port[2];
};

static int expired(int64_t deadline)
{
	int64_t now = xp_monotonic_ms();
	return now < 0 || now >= deadline;
}

static int socket_setup(int fd)
{
#ifdef SO_NOSIGPIPE
	int yes = 1;
	if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes)))
		return -1;
#endif
	return fcntl(fd, F_SETFD, FD_CLOEXEC);
}

/* Distinct keys for the two directions, each used for a single AEAD
 * record. The salt includes independently random challenges from both ends. */
static int code_keys(int fd, int client, const unsigned char token[16],
			     unsigned char keys[64], int64_t deadline)
{
	static const char label[] = "git-xfile/4 invitation introductions";
	unsigned char salt[2 * XI_NONCE];
	if ((client && xf_random(salt, XI_NONCE)) ||
	    xp_pair_io(fd, salt, XI_NONCE, client, deadline))
		return 6;
	if ((!client && xf_random(salt + XI_NONCE, XI_NONCE)) ||
	    xp_pair_io(fd, salt + XI_NONCE, XI_NONCE, !client, deadline) ||
	    xf_hkdf(salt, sizeof(salt), token, 16, label, sizeof(label) - 1, keys, 64))
		return 6;
	return 0;
}

/* Ephemeral introductions in comparison mode conceal permanent identities
 * from passive observers. They are provisional until BOTH users compare
 * the later Noise session over their independent trusted channel. */
static int compare_keys(int fd, int client, unsigned char keys[64], int64_t deadline)
{
	static const char label[] = "git-xfile/4 comparison introductions";
	unsigned char secret[32], shared[32], pubs[64];
	unsigned char *mine = pubs + (client ? 0 : 32);
	int rc = 6;

	if (xf_random(secret, sizeof(secret)))
		goto out;
	xf_public(mine, secret);
	if (xp_pair_io(fd, pubs, 32, client, deadline) ||
	    xp_pair_io(fd, pubs + 32, 32, !client, deadline) ||
	    xf_x25519(shared, secret, pubs + (client ? 32 : 0)) ||
	    xf_hkdf(pubs, sizeof(pubs), shared, 32, label, sizeof(label) - 1, keys, 64))
		goto out;
	rc = 0;
out:
	xf_wipe(secret, sizeof(secret));
	xf_wipe(shared, sizeof(shared));
	return rc;
}

static int introduction_keys(int fd, int client, int compare, const unsigned char token[16],
			     unsigned char keys[64], int64_t deadline)
{
	unsigned char magic[4] = { 'X', 'I', '4', 'C' };
	if (compare)
		magic[3] = 'S';
	/* Server dispatch already consumed the four-byte preface. */
	if (client && xp_pair_io(fd, magic, sizeof(magic), 1, deadline))
		return 6;
	return compare ? compare_keys(fd, client, keys, deadline) :
			 code_keys(fd, client, token, keys, deadline);
}

static int introduction_io(int fd, int send_record, const unsigned char key[32],
			   void *clear, size_t n, int64_t deadline)
{
	unsigned char nonce[12] = { 0 }, wire[sizeof(struct owner_intro) + 16];
	if (n > sizeof(wire) - 16)
		return 6;
	if (send_record && xf_seal(key, nonce, NULL, 0, clear, n, wire, wire + n))
		return 6;
	if (xp_pair_io(fd, wire, n + 16, send_record, deadline))
		return 6;
	if (!send_record && xf_open(key, nonce, NULL, 0, wire, n, wire + n, clear))
		return 6;
	return 0;
}

/* Bind both identities, the complete introductions and their roles to the
 * two Noise transport keys. A forwarding endpoint cannot change the
 * fingerprint; a terminating intermediary creates two different sessions. */
static void comparison_string(const struct xp_session *s, int client,
			      const struct introduction *id, const struct owner_intro *owner,
			      char out[30])
{
	static const char label[] = "git-xfile/4 bilateral session verification";
	struct xf_sha256_ctx hash;
	unsigned char digest[32];
	char hex[25];
	unsigned i;
	xf_sha256_init(&hash);
	xf_sha256_update(&hash, label, sizeof(label) - 1);
	xf_sha256_update(&hash, client ? s->send_key : s->recv_key, 32);
	xf_sha256_update(&hash, client ? s->recv_key : s->send_key, 32);
	xf_sha256_update(&hash, id, sizeof(*id));
	xf_sha256_update(&hash, owner, sizeof(*owner));
	xf_sha256_final(&hash, digest);
	xp_hex(digest, 12, hex);
	for (i = 0; i < 6; i++) {
		memcpy(out + i * 5, hex + i * 4, 4);
		out[i * 5 + 4] = i == 5 ? 0 : '-';
	}
	xf_wipe(&hash, sizeof(hash));
	xf_wipe(digest, sizeof(digest));
}

/*
 * Some terminals provide a controlling terminal on stdin but no usable
 * /dev/tty. Only accept a read/write descriptor for the foreground group.
 * Never accept an invitation code or confirmation from a pipe or file.
 */
static int pairing_terminal(void)
{
	int fd, flags;

	if (!isatty(STDIN_FILENO) || tcgetpgrp(STDIN_FILENO) != getpgrp())
		return -1;
	fd = open("/dev/tty", O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd >= 0)
		return fd;
	flags = fcntl(STDIN_FILENO, F_GETFL);
	if (flags < 0 || (flags & O_ACCMODE) != O_RDWR)
		return -1;
	return dup(STDIN_FILENO);
}

/* Read the user's own TTY and the authenticated peer in either order.
 * A peer refusal interrupts the local prompt and EOF never implies consent. */
static int confirm_comparison(struct xp_session *s, int client,
			      const struct introduction *id, const struct owner_intro *owner,
			      int64_t end)
{
	struct pollfd pf[2];
	char fingerprint[30], line[8];
	size_t n;
	int tty, local = 0, remote = 0, rc = 5;
	int64_t now = xp_monotonic_ms();
	if (now < 0)
		return 7;
	s->deadline_ms = now + XI_CONFIRM_MS;
	if (end && end < s->deadline_ms)
		s->deadline_ms = end;
	tty = pairing_terminal();
	if (tty < 0) {
		error(_("XFile pairing requires a foreground terminal"));
		return 5;
	}
	/* Discard input left over from an earlier, refused attempt. */
	if (tcflush(tty, TCIFLUSH))
		goto out;
	comparison_string(s, client, id, owner, fingerprint);
	if (dprintf(tty, "Device: %s\nVerification fingerprint: %s\n"
		    "Compare both devices. Type yes to pair (Enter cancels): ",
		    client ? owner->id.alias : id->alias, fingerprint) < 0)
		goto out;
	pf[0].events = pf[1].events = POLLIN;
	while (!local || !remote) {
		unsigned char verdict;
		ssize_t nr;
		int ready;
		now = xp_monotonic_ms();
		if (now < 0 || now >= s->deadline_ms)
			goto out;
		pf[0].fd = local ? -1 : tty;
		pf[1].fd = remote ? -1 : s->fd;
		ready = poll(pf, ARRAY_SIZE(pf), (int)(s->deadline_ms - now));
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0)
			goto out;
		if (pf[1].revents) {
			if (xp_recv(s, &verdict, 1, &n) || n != 1 || verdict != 'Y')
				goto out;
			remote = 1;
		}
		if (pf[0].revents) {
			nr = read(tty, line, sizeof(line));
			if (nr < 0 && (errno == EAGAIN || errno == EINTR))
				continue;
			if (nr != 4 || memcmp(line, "yes\n", 4))
				goto out;
			if (xp_send(s, "Y", 1))
				goto out;
			local = 1;
		}
	}
	rc = 0;
out:
	if (rc) {
		(void)xp_send(s, "N", 1);
		(void)dprintf(tty, "\nPairing cancelled.\n");
	}
	close(tty);
	return rc;
}

struct invitation {
	struct owner_intro intro;
	struct xp_device_key *secret;
	unsigned char token[16];
};

/* `used` is set BEFORE invoking a callback which may have persistent effects.
 * In particular a lost ACK never makes the same bearer code usable again. */
static int serve_invitation(int fd, const struct invitation *o, xi_accept_fn save,
			    void *data, int64_t deadline, int64_t end, int compare, int *used)
{
	struct introduction id;
	struct owner_intro intro = o->intro;
	struct xp_session s;
	struct xp_node peer = { 0 };
	unsigned char keys[64], confirm, result;
	size_t n;
	int rc = 6;
	if (introduction_keys(fd, 0, compare, o->token, keys, deadline) ||
	    introduction_io(fd, 0, keys, &id, sizeof(id), deadline) ||
	    !xi_alias_ok(id.alias) || !strcmp(id.alias, intro.id.alias) ||
	    memcmp(id.origin, intro.id.origin, 32) || !memcmp(id.pub, intro.id.pub, 32) ||
	    introduction_io(fd, 1, keys + 32, &intro, sizeof(intro), deadline) ||
	    xp_device_handshake(&s, fd, 0, o->secret, NULL, intro.workspace, deadline) ||
	    memcmp(s.remote, id.pub, 32) || expired(deadline))
		goto out;
	if (compare) {
		rc = confirm_comparison(&s, 0, &id, &intro, end);
		if (rc)
			goto out;
		s.deadline_ms = xp_monotonic_ms() + XI_IO_MS;
		if (s.deadline_ms > end)
			s.deadline_ms = end;
	}
	/* The receiver checks its project pin before we make the grant. */
	rc = 6;
	if (xp_recv(&s, &confirm, 1, &n) || n != 1 || expired(s.deadline_ms))
		goto out;
	if (confirm != 'Y') {
		rc = confirm == 'N' ? 5 : 6;
		goto out;
	}
	memcpy(peer.pub, s.remote, sizeof(peer.pub));
	memcpy(peer.alias, id.alias, strlen(id.alias) + 1);
	memcpy(peer.endpoint, "receive:only", sizeof("receive:only"));
	*used = 1;
	rc = save(intro.workspace, &peer, data);
	result = (unsigned char)(rc >= 0 && rc <= 8 ? rc : 7);
	/* Filesystem locks and a durable ACL transaction may take longer than
	 * the network handshake. Once committed, never reuse the invitation. */
	s.deadline_ms = xp_monotonic_ms() + XI_IO_MS;
	(void)xp_send(&s, &result, 1);
out:
	xf_wipe(&s, sizeof(s));
	xf_wipe(keys, sizeof(keys));
	return rc;
}

static int show_code(const unsigned char token[16])
{
	char code[33];
	int tty = pairing_terminal();
	int rc;

	if (tty < 0)
		return 5;
	xp_hex(token, 16, code);
	rc = dprintf(tty, "Invitation code: %s\nValid for five minutes and one device. "
		     "Give this code only to the intended recipient.\n", code) < 0 ? 7 : 0;
	close(tty);
	xf_wipe(code, sizeof(code));
	return rc;
}

int xi_offer(const char *requested, unsigned invite_port, unsigned data_port,
	     const char *alias, const unsigned char workspace[16],
	     const unsigned char origin[32], int compare, xi_accept_fn save, void *data)
{
	struct invitation o = { 0 };
	char iface[16], ep[64];
	struct pollfd fds[2];
	int rc, used = 0, listener = -1, discovery = -1;
	int64_t end, probe_period = 0;
	unsigned attempts = 0, probes = 0;
	int multicast = !requested || strcmp(requested, "none");
	if (!alias || !xi_alias_ok(alias) || !invite_port || invite_port > 65535 ||
	    !data_port || data_port > 65535 || data_port == invite_port ||
	    !save || (multicast && xi_interface(requested, iface)))
		return 2;
	if (!isatty(STDIN_FILENO))
		return 5;
	rc = xp_device_open(&o.secret);
	if (rc)
		goto out;
	memcpy(o.intro.id.alias, alias, strlen(alias) + 1);
	memcpy(o.intro.id.origin, origin, 32);
	memcpy(o.intro.workspace, workspace, 16);
	o.intro.port[0] = (unsigned char)(data_port >> 8);
	o.intro.port[1] = (unsigned char)data_port;
	xp_device_public(o.intro.id.pub, o.secret);
	rc = 7;
	if (!compare && xf_random(o.token, sizeof(o.token)))
		goto out;
	snprintf(ep, sizeof(ep), "tcp:0.0.0.0:%u", invite_port);
	listener = xp_socket_open(ep, 1);
	if (listener < 0)
		goto out;
	if (multicast)
		discovery = xi_lan_open(iface);
	if (multicast && discovery < 0)
		fprintf(stderr, "xfile: multicast unavailable; use the invitation TCP endpoint\n");
	if (compare) {
		fprintf(stderr, "Invitation open for comparison.\n");
		rc = 0;
	} else
		rc = show_code(o.token);
	if (rc)
		goto out;
	fds[0].fd = listener;
	fds[1].fd = discovery;
	fds[0].events = fds[1].events = POLLIN;
	end = xp_monotonic_ms();
	rc = 5;
	if (end < 0)
		goto out;
	end += XI_WINDOW_MS;
	while (!used && attempts < XI_TRIES) {
		int64_t now = xp_monotonic_ms(), deadline;
		unsigned char magic[4];
		int fd, ready;
		if (now < 0 || now >= end)
			break;
		ready = poll(fds, ARRAY_SIZE(fds), (int)(end - now));
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0 || (fds[0].revents & (POLLERR | POLLNVAL | POLLHUP)))
			break;
		if (fds[1].revents & POLLIN)
			xi_lan_answer(discovery, iface, origin, alias, invite_port);
		if (!(fds[0].revents & POLLIN))
			continue;
		fd = accept(listener, NULL, NULL);
		if (fd < 0)
			continue;
		now = xp_monotonic_ms();
		deadline = now + 200;
		if (deadline > end)
			deadline = end;
		if (now >= 0 && !socket_setup(fd) &&
		    !xp_pair_io(fd, magic, sizeof(magic), 0, deadline)) {
			if (!memcmp(magic, "XI4P", 4)) {
				if (now - probe_period >= 1000 || !probe_period) {
					probes = 0;
					probe_period = now;
				}
				if (probes < 16) {
					probes++;
					xi_probe_reply(fd, origin, alias, deadline);
				}
			} else {
				attempts++;
				deadline = now + XI_IO_MS;
				if (!memcmp(magic, compare ? "XI4S" : "XI4C", 4))
					rc = serve_invitation(fd, &o, save, data,
							      deadline < end ? deadline : end,
							      end, compare, &used);
			}
		}
		close(fd);
	}
out:
	if (discovery >= 0)
		close(discovery);
	if (listener >= 0)
		close(listener);
	xp_device_close(o.secret);
	xf_wipe(&o, sizeof(o));
	return rc;
}

static int enter_code(unsigned char token[16])
{
	struct termios term;
	char line[2 * 16 + 2];
	ssize_t n;
	int tty = pairing_terminal();
	int rc = 5;

	if (tty < 0)
		return 5;
	/* Git restores the terminal on signals as well as on normal exit. */
	if (save_term(SAVE_TERM_STDIN))
		goto out;
	if (tcgetattr(STDIN_FILENO, &term))
		goto restore;
	term.c_lflag |= ICANON;
	term.c_lflag &= ~(ECHO | ECHONL);
	if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &term) ||
	    dprintf(tty, "Invitation code (Enter to cancel): ") < 0)
		goto restore;
	n = xread(STDIN_FILENO, line, sizeof(line));
	if (n > 1) {
		rc = 2;
		if (n == (ssize_t)sizeof(line) - 1 && line[n - 1] == '\n') {
			line[n - 1] = 0;
			rc = xp_decode_hex(line, token, 16) ? 2 : 0;
		}
	}
	xf_wipe(line, sizeof(line));
	(void)dprintf(tty, "\n");
restore:
	restore_term();
out:
	close(tty);
	return rc;
}

int xi_join(const char *endpoint, const char *alias, const unsigned char origin[32],
	    int compare, xi_accept_fn check, xi_accept_fn save, void *data)
{
	struct introduction id = { 0 };
	struct owner_intro owner;
	struct xp_session s;
	struct xp_node peer = { 0 };
	struct in_addr address;
	struct xp_device_key *secret = NULL;
	unsigned char token[16], keys[64], response;
	char host[16], invite_port[6];
	unsigned port;
	int64_t deadline;
	int rc, fd = -1;
	size_t n;
	if (!endpoint || !alias || !xi_alias_ok(alias) || !check || !save ||
	    xp_endpoint(endpoint, host, sizeof(host), invite_port) != 0 ||
	    inet_pton(AF_INET, host, &address) != 1 ||
	    !address.s_addr || ntohl(address.s_addr) >= 0xe0000000U)
		return 2;
	rc = compare ? 0 : enter_code(token);
	if (rc)
		goto out;
	rc = xp_device_open(&secret);
	if (rc)
		goto out;
	fd = xp_socket_open(endpoint, 0);
	rc = 5;
	if (fd < 0)
		goto out;
	memcpy(id.alias, alias, strlen(alias) + 1);
	memcpy(id.origin, origin, 32);
	xp_device_public(id.pub, secret);
	rc = 6;
	deadline = xp_monotonic_ms();
	if (deadline < 0)
		goto out;
	deadline += XI_IO_MS;
	if (introduction_keys(fd, 1, compare, token, keys, deadline) ||
	    introduction_io(fd, 1, keys, &id, sizeof(id), deadline) ||
	    introduction_io(fd, 0, keys + 32, &owner, sizeof(owner), deadline) ||
	    memcmp(owner.id.origin, origin, 32) || !xi_alias_ok(owner.id.alias) ||
	    !strcmp(owner.id.alias, alias) || !memcmp(owner.id.pub, id.pub, 32))
		goto out;
	port = ((unsigned)owner.port[0] << 8) | owner.port[1];
	if (!port || xp_device_handshake(&s, fd, 1, secret, owner.id.pub, owner.workspace, deadline))
		goto out;
	if (compare) {
		rc = confirm_comparison(&s, 1, &id, &owner, 0);
		if (rc)
			goto out;
	}
	memcpy(peer.pub, owner.id.pub, 32);
	memcpy(peer.alias, owner.id.alias, strlen(owner.id.alias) + 1);
	snprintf(peer.endpoint, sizeof(peer.endpoint), "tcp:%s:%u", host, port);
	s.deadline_ms = xp_monotonic_ms() + XI_IO_MS;
	rc = check(owner.workspace, &peer, data);
	if (rc) {
		(void)xp_send(&s, "N", 1);
		goto out;
	}
	rc = 6;
	if (xp_send(&s, "Y", 1))
		goto out;
	s.deadline_ms = xp_monotonic_ms() + XI_ACK_MS;
	if (xp_recv(&s, &response, 1, &n) || n != 1)
		goto out;
	if (response) {
		rc = response <= 8 ? response : 6;
		goto out;
	}
	rc = save(owner.workspace, &peer, data);
out:
	if (fd >= 0)
		close(fd);
	xp_device_close(secret);
	xf_wipe(token, sizeof(token));
	xf_wipe(keys, sizeof(keys));
	xf_wipe(&s, sizeof(s));
	return rc;
}
