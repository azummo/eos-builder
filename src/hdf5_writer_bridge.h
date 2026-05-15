#ifndef __EOSBUILDER_HDF5_WRITER_BRIDGE__
#define __EOSBUILDER_HDF5_WRITER_BRIDGE__

#include <evb/ds.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Opaque handle wrapping the C++ HDF5 writer (same layout as cdab_to_hdf5). */
typedef struct Hdf5Writer Hdf5Writer;

/**
 * Open a new subrun HDF5 file (file on disk is created on the first appended event,
 * once n_samples is known from CAEN data).
 */
Hdf5Writer* hdf5_writer_open(const char* path, const RunStart* rs);

/** Append one detector event (buffers and periodically flushes like cdab_to_hdf5). */
void hdf5_writer_append_event(Hdf5Writer* w, const Event* e);

/** Flush buffers and close the HDF5 file. */
void hdf5_writer_close(Hdf5Writer* w);

#ifdef __cplusplus
}
#endif

#endif
