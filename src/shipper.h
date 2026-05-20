#ifndef __EOSBUILDER_SHIPPER__
#define __EOSBUILDER_SHIPPER__

#include <signal.h>

/**
 * The Shipper
 *
 * The shipper thread monitors the output queue and writes
 * out and/or dispatches completed events.
 */

#include <evb/ds.h>

#define MAX_RHDR_WAIT 100000*50

/** Set by SIGINT handler; shipper exits its loop when this is non-zero. */
extern volatile sig_atomic_t evb_shutdown_requested;

extern pthread_t evb_shipper_thread;

// Shipper
void* shipper(void* ptr);

/** Close the active HDF5 writer (safe from sigwait shutdown thread). */
void shipper_close_hdf5_for_shutdown(void);

// Send a whole packet, for a known size.
void send_all(int socket_handle, char* data, int size);

#endif

