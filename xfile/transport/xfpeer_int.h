#ifndef XF_PEER_INT_H
#define XF_PEER_INT_H
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#include "xfile/transport/xfpeer.h"
#include "xfile/identity/device-key.h"
#include "xfile/crypto/xfcrypto.h"
#include "xfile/identity/profile.h"
#include "xfile/crypto/noise.h"

int xp_range_serve(const struct xv_stream *, struct xp_session *, const struct xp_profile *,
		   const struct xp_device_key *, const unsigned char[32],
		   const unsigned char *, size_t);
#endif
