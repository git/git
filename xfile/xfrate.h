#ifndef XFILE_RATE_H
#define XFILE_RATE_H

/* Called only after a peer has authenticated against the local profile. */
int xr_allow_list(const unsigned char peer[32]);
/* A device has eight data streams in total. Control sessions take no slot.
 * The fd owns the nonblocking OS lock. Close it on every completion path. */
int xr_stream_slot(int serving);
void xr_stream_release(int fd);
/* Returns true after sleeping if another same-endpoint dial is warranted. */
int xr_retry_dial(int error_number, unsigned attempt, unsigned long long start_ms);
unsigned long long xr_clock_ms(void);
#endif
