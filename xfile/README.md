# XFile boundaries

XFile shares selected, untracked paths between devices. Git still owns the
index, object database, refs and history. A worktree path is the common
coordinate. Each XFile revision identifies a local snapshot outside Git history.

## Build and call paths

* Git links the read-only part of **protect/**. Staging, cleanup and checkout
  consult worktree-local rules. They need neither credentials nor a running
  device service. Only explicit XFile operations update the registry.
  Taking the index lock starts a new protection snapshot. Interactive
  clean checks the final selection again after the prompt, before it
  removes any candidate.
* The builtins in `builtin/xfile.c` handle help, version and dispatch.
  `xfile/cli/options.c` uses Git's parse-options API. Grant options require
  an exact name and an attached value. Use `--` before a path that starts
  with a dash. Use `git xfile clone` to receive files. Ordinary `git clone`
  never starts XFile.
* The optional xfile-engine executable links **core/**, **identity/**,
  **vault/**, **transport/**, **crypto/**, the registry writer and Git
  utilities. The engine can be omitted with NO_XFILE_ENGINE or the Meson
  xfile_engine option. CMake builds the Git side only.
* A foreground client can set a whole-request deadline. The process ID
  names one live API request. Cancellation propagates to the active Git
  helper group before the engine exits. Ordinary frame deadlines apply
  even without a request timeout.
* **tests/** supplies the dependency checks and peer fixtures. The entry
  points stay in ../t/ so Git's test harness discovers them.

## Ownership

Core borrows the repository and error buffer until teardown. Opening
the context resolves only the worktree. The first operation needing
storage unlocks one store. A failed activation requires a fresh context.
Identity manages the device profile and a separate, owner-only unlock file.
A missing key for an existing identity requires recovery. No system
keychain or background service is needed. STUN and TURN are opt-in.
Vault owns the wrapping key and clears it on error and close. Journal
recovery and GC share private transaction helpers and run under the
exclusive vault lock.
The item types in core/item.h carry metadata only. The stream API in
vault/stream.h is the only Vault interface for Transport.

Core selects the discovery backend in `xfile/core/discovery.c`. Only
protected configuration can select Git-hosted announcements. The CLI
supplies the requested scope and whether it can prompt. Core checks the
checkout bindings before using the selected backend and the caller
clears the discovery state when the request ends.

Core selects the invitation scope and rechecks the project binding before
accepting a peer. Identity resolves recipients and delegates from one
profile snapshot. Refreshing a local-only item does not grant access.
Core fixes publication scope or the receive policy before starting a
transfer. Vault binds a publisher to its authenticated peer and checks
the selected revision and live grants. An inventory refresh can invalidate
a withdrawn subscription. Only fetch streams can apply data, using the
guard supplied by Core. The guard locks and refreshes the Git index before
installing protection. A failed transfer must not undo a protection rule.

Identity opens an opaque device key for each client or listener. Workers
borrow it until they finish. The handle supplies the public ID, the lease
cache identifier, the bulletin agreement and the authenticated handshake.
Crypto owns the encrypted session and backend interface. Transport still
runs in the same engine process. These C interfaces constrain module
dependencies. All code in the process runs with the same privileges.

A direct link freezes the displayed selection before pairing, checks the
confirmed device against protected policy, and serves only that peer until
the process exits. Pairing stores the peer profile. Only an explicit
directory invitation adds a persistent grant. Vault keeps snapshot encoding
and verified extraction together in snapshot.c. The catalog owns record
changes. apply.c verifies received data and handles atomic replacement.
recovery.c checks the owner, path and revision before replaying an intent.
gc.c reclaims unused data only after recovery succeeds.

## Checks

Run t7529 through t7532 from ../t/ after building. Set GIT_TEST_XFILE_TCP=true
on a host that permits local listeners. The Core test needs no network.
The stream driver checks access restrictions without opening a store.
Its `grants` mode uses two private test stores and temporary keys to
exercise expiry and withdrawal. Peer tests use isolated homes, the
default unlock file and loopback connections. They check the source,
recipient, third device and local bare remote inventories. No Git
hosting account is needed.

Set GIT_TEST_XFILE_PAIRING=true in addition to GIT_TEST_XFILE_TCP=true
on an isolated Python 3 test host to exercise interactive pairing.
It needs the standard invitation and data ports available on the host.
Run t7530 with GIT_TEST_LONG=true to exercise TURN renewal over a slow
stream. The tests use a local relay fixture and a mock SSH helper.
