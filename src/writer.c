/**
 * Direct HDF5 output for eos-builder (schema matches eos-daq-scripts cdab_to_hdf5).
 * Uses the HDF5 C API only.
 */

#include <hdf5.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <evb/ds.h>
#include <evb/writer.h>

#define HDF5_MAX_BUFFER 1000
#define HDF5_N_BOARDS 17
#define HDF5_N_CHANNELS 16

typedef struct {
  uint64_t id;
  RecordType type;
  CAENEvent caen[NDIGITIZERS];
  ptb_trigger_t ptb;
  MuonEvent muon;
  uint32_t caen_status;
  uint8_t ptb_status;
  uint8_t muon_status;
  struct timespec creation_time;
} EventSnapshot;

typedef struct EosHdf5Sink {
  char path[512];
  RunStart rs;
  hid_t file_id;
  hid_t dcpl_1d;
  hid_t dcpl_2d;
  int n_samples;
  int buffer_count;
  EventSnapshot event_buffer[HDF5_MAX_BUFFER];
  int first;
  int file_created;
  int closed;

  hsize_t dim_1d[1];
  hsize_t size_1d[1];
  hsize_t dimsext_1d[1];
  hsize_t chunk_1d[1];
  hsize_t size_2d[2];
  hsize_t dimsext_2d[2];
  hsize_t chunk_2d[2];

  uint32_t* counters_buf;
  uint32_t* timetags_buf;
  uint32_t* exttimetags_buf;
  uint16_t* samples_buf;
  uint16_t* pattern_buf;
  uint32_t* caen_status_buf;
  uint8_t* ptb_status_buf;
  uint8_t* muon_status_buf;
  uint64_t* timestamp_buf;
  uint64_t* trigger_word_buf;
  uint64_t* word_type_buf;
  uint64_t* muon_timestamp_buf;
  uint64_t* muon_data0_buf;
  uint64_t* muon_data1_buf;
  uint64_t* muon_data2_buf;
  uint32_t* id_buf;
  uint64_t* key_buf;
  int* type_buf;
  int* tv_sec_buf;
  uint64_t* tv_nsec_buf;
  size_t slab_cap;
  size_t samples_cap;
} EosHdf5Sink;

static const int boards[HDF5_N_BOARDS] = {
    19858, 24190, 24191, 24192, 24193, 24194, 24195, 24196,
    24305, 24306, 24307, 24308, 24309, 24310, 24311, 24312, 19857};

static void snapshot_from_event(const Event* e, EventSnapshot* s) {
  s->id = e->id;
  s->type = e->type;
  memcpy(s->caen, e->caen, sizeof(s->caen));
  s->ptb = e->ptb;
  s->muon = e->muon;
  s->caen_status = e->caen_status;
  s->ptb_status = e->ptb_status;
  s->muon_status = e->muon_status;
  s->creation_time = e->creation_time;
}

static int ensure_slab_buffers(EosHdf5Sink* w, size_t n) {
  size_t need_samples = n * (size_t)w->n_samples;

#define REALLOC_FIELD(field, type, count)                                      \
  do {                                                                       \
    type* p = (type*)realloc(w->field, (count) * sizeof(type));              \
    if (!p) return -1;                                                       \
    w->field = p;                                                            \
  } while (0)

  if (w->slab_cap >= n && w->samples_cap >= need_samples) {
    return 0;
  }

  REALLOC_FIELD(counters_buf, uint32_t, n);
  REALLOC_FIELD(timetags_buf, uint32_t, n);
  REALLOC_FIELD(exttimetags_buf, uint32_t, n);
  REALLOC_FIELD(pattern_buf, uint16_t, n);
  if (w->slab_cap < n) {
    REALLOC_FIELD(caen_status_buf, uint32_t, n);
    REALLOC_FIELD(ptb_status_buf, uint8_t, n);
    REALLOC_FIELD(muon_status_buf, uint8_t, n);
    REALLOC_FIELD(timestamp_buf, uint64_t, n);
    REALLOC_FIELD(trigger_word_buf, uint64_t, n);
    REALLOC_FIELD(word_type_buf, uint64_t, n);
    REALLOC_FIELD(muon_timestamp_buf, uint64_t, n);
    REALLOC_FIELD(muon_data0_buf, uint64_t, n);
    REALLOC_FIELD(muon_data1_buf, uint64_t, n);
    REALLOC_FIELD(muon_data2_buf, uint64_t, n);
    REALLOC_FIELD(id_buf, uint32_t, n);
    REALLOC_FIELD(key_buf, uint64_t, n);
    REALLOC_FIELD(type_buf, int, n);
    REALLOC_FIELD(tv_sec_buf, int, n);
    REALLOC_FIELD(tv_nsec_buf, uint64_t, n);
    w->slab_cap = n;
  }
  if (w->samples_cap < need_samples) {
    REALLOC_FIELD(samples_buf, uint16_t, need_samples);
    w->samples_cap = need_samples;
  }
#undef REALLOC_FIELD
  return 0;
}

static hid_t scalar_space(void) {
  return H5Screate(H5S_SCALAR);
}

static int create_scalar_attr(hid_t loc, const char* name, hid_t type) {
  hid_t space = scalar_space();
  hid_t attr;

  if (loc < 0) {
    H5Sclose(space);
    return -1;
  }
  attr = H5Acreate2(loc, name, type, space, H5P_DEFAULT, H5P_DEFAULT);
  H5Sclose(space);
  if (attr < 0) {
    return -1;
  }
  H5Aclose(attr);
  return 0;
}

static int update_scalar_attr(hid_t loc, const char* name, hid_t type, const void* value) {
  hid_t attr;

  if (loc < 0) {
    return -1;
  }
  attr = H5Aopen(loc, name, H5P_DEFAULT);
  if (attr < 0) {
    return -1;
  }
  if (H5Awrite(attr, type, value) < 0) {
    H5Aclose(attr);
    return -1;
  }
  H5Aclose(attr);
  return 0;
}

static int create_ds_1d(hid_t parent, const char* name, hid_t type, hid_t dcpl) {
  hsize_t dim = 0;
  hsize_t max = H5S_UNLIMITED;
  hid_t space = H5Screate_simple(1, &dim, &max);
  hid_t dset = H5Dcreate2(parent, name, type, space, H5P_DEFAULT, dcpl, H5P_DEFAULT);
  H5Sclose(space);
  if (dset < 0) {
    return -1;
  }
  H5Dclose(dset);
  return 0;
}

static void create_ds_2d(hid_t parent, const char* name, hid_t type, int n_samples, hid_t dcpl) {
  hsize_t dim[2] = {0, (hsize_t)n_samples};
  hsize_t max[2] = {H5S_UNLIMITED, (hsize_t)n_samples};
  hid_t space = H5Screate_simple(2, dim, max);
  hid_t dset = H5Dcreate2(parent, name, type, space, H5P_DEFAULT, dcpl, H5P_DEFAULT);
  H5Sclose(space);
  if (dset >= 0) {
    H5Dclose(dset);
  }
}

/** Close dataspaces and DCPLs used only at file creation (must be before H5Fclose). */
static void release_create_handles(EosHdf5Sink* w) {
  if (w->dcpl_1d >= 0) {
    H5Pclose(w->dcpl_1d);
    w->dcpl_1d = -1;
  }
  if (w->dcpl_2d >= 0) {
    H5Pclose(w->dcpl_2d);
    w->dcpl_2d = -1;
  }
}

static int write_ds_1d(hid_t dset, hid_t mem_type, const void* buf, hsize_t offset, hsize_t count) {
  hsize_t new_size[1];
  hsize_t start[1];
  hsize_t cnt[1];
  hid_t filespace;
  hid_t memspace;

  if (dset < 0 || count == 0) {
    return -1;
  }
  new_size[0] = offset + count;
  if (H5Dset_extent(dset, new_size) < 0) {
    return -1;
  }

  filespace = H5Dget_space(dset);
  if (filespace < 0) {
    return -1;
  }
  start[0] = offset;
  cnt[0] = count;
  if (H5Sselect_hyperslab(filespace, H5S_SELECT_SET, start, NULL, cnt, NULL) < 0) {
    H5Sclose(filespace);
    return -1;
  }

  memspace = H5Screate_simple(1, cnt, NULL);
  if (memspace < 0) {
    H5Sclose(filespace);
    return -1;
  }
  if (H5Dwrite(dset, mem_type, memspace, filespace, H5P_DEFAULT, buf) < 0) {
    H5Sclose(memspace);
    H5Sclose(filespace);
    return -1;
  }
  H5Sclose(memspace);
  H5Sclose(filespace);
  return 0;
}

static int write_ds_2d(hid_t dset, hid_t mem_type, const void* buf, hsize_t row_off, hsize_t nrows,
                      hsize_t ncols) {
  hsize_t new_size[2];
  hsize_t start[2];
  hsize_t cnt[2];
  hid_t filespace;
  hid_t memspace;

  if (dset < 0 || nrows == 0 || ncols == 0) {
    return -1;
  }
  new_size[0] = row_off + nrows;
  new_size[1] = ncols;
  if (H5Dset_extent(dset, new_size) < 0) {
    return -1;
  }

  filespace = H5Dget_space(dset);
  if (filespace < 0) {
    return -1;
  }
  start[0] = row_off;
  start[1] = 0;
  cnt[0] = nrows;
  cnt[1] = ncols;
  if (H5Sselect_hyperslab(filespace, H5S_SELECT_SET, start, NULL, cnt, NULL) < 0) {
    H5Sclose(filespace);
    return -1;
  }

  memspace = H5Screate_simple(2, cnt, NULL);
  if (memspace < 0) {
    H5Sclose(filespace);
    return -1;
  }
  if (H5Dwrite(dset, mem_type, memspace, filespace, H5P_DEFAULT, buf) < 0) {
    H5Sclose(memspace);
    H5Sclose(filespace);
    return -1;
  }
  H5Sclose(memspace);
  H5Sclose(filespace);
  return 0;
}

static void write_meta(EosHdf5Sink* w, RunStart r) {
  hid_t meta = H5Gopen2(w->file_id, "meta", H5P_DEFAULT);
  uint64_t vma = r.version_major;
  uint64_t vmi = r.version_minor;
  uint64_t vpa = r.version_patch;

  update_scalar_attr(meta, "type", H5T_NATIVE_UINT32, &r.type);
  update_scalar_attr(meta, "run_number", H5T_NATIVE_UINT32, &r.run_number);
  update_scalar_attr(meta, "outfile", H5T_NATIVE_CHAR, r.outdir);
  update_scalar_attr(meta, "run_type", H5T_NATIVE_INT, &r.run_type);
  update_scalar_attr(meta, "source_type", H5T_NATIVE_INT, &r.source_type);
  update_scalar_attr(meta, "source_x", H5T_NATIVE_FLOAT, &r.source_x);
  update_scalar_attr(meta, "source_y", H5T_NATIVE_FLOAT, &r.source_y);
  update_scalar_attr(meta, "source_z", H5T_NATIVE_FLOAT, &r.source_z);
  update_scalar_attr(meta, "source_theta", H5T_NATIVE_FLOAT, &r.source_theta);
  update_scalar_attr(meta, "source_phi", H5T_NATIVE_FLOAT, &r.source_phi);
  update_scalar_attr(meta, "fiber_number", H5T_NATIVE_INT, &r.fiber_number);
  update_scalar_attr(meta, "laserball_size", H5T_NATIVE_FLOAT, &r.laserball_size);
  update_scalar_attr(meta, "laser_wavelength", H5T_NATIVE_FLOAT, &r.laser_wavelength);
  update_scalar_attr(meta, "first_event_id", H5T_NATIVE_UINT64, &r.first_event_id);
  update_scalar_attr(meta, "version_major", H5T_NATIVE_UINT64, &vma);
  update_scalar_attr(meta, "version_minor", H5T_NATIVE_UINT64, &vmi);
  update_scalar_attr(meta, "version_patch", H5T_NATIVE_UINT64, &vpa);

  H5Gclose(meta);
}

static void write_caen_attrs(EosHdf5Sink* w, const Event* e) {
  char path[128];
  hid_t caen = H5Gopen2(w->file_id, "event/caen", H5P_DEFAULT);
  int board;

  for (board = 0; board < HDF5_N_BOARDS; board++) {
    snprintf(path, sizeof(path), "%d", boards[board]);
    hid_t card = H5Gopen2(caen, path, H5P_DEFAULT);
    int board_ix = board;

    update_scalar_attr(card, "type", H5T_NATIVE_UINT16, &e->caen[board].type);
    update_scalar_attr(card, "name", H5T_NATIVE_CHAR, e->caen[board].name);
    update_scalar_attr(card, "board_id", H5T_NATIVE_INT, &board_ix);
    update_scalar_attr(card, "bits", H5T_NATIVE_UINT16, &e->caen[board].bits);
    update_scalar_attr(card, "ns_sample", H5T_NATIVE_FLOAT, &e->caen[board].ns_sample);
    update_scalar_attr(card, "samples", H5T_NATIVE_UINT16, &e->caen[board].samples);

    int chan;
    for (chan = 0; chan < HDF5_N_CHANNELS; chan++) {
      snprintf(path, sizeof(path), "ch%d", chan);
      hid_t chg = H5Gopen2(card, path, H5P_DEFAULT);
      update_scalar_attr(chg, "chan_id", H5T_NATIVE_UINT32, &e->caen[board].channels[chan].chID);
      update_scalar_attr(chg, "offset", H5T_NATIVE_UINT32, &e->caen[board].channels[chan].offset);
      update_scalar_attr(chg, "threshold", H5T_NATIVE_UINT32, &e->caen[board].channels[chan].threshold);
      update_scalar_attr(chg, "dynamic_range", H5T_NATIVE_FLOAT, &e->caen[board].channels[chan].dynamic_range);
      H5Gclose(chg);
    }
    H5Gclose(card);
  }
  H5Gclose(caen);
}

static void create_hdf5_file(EosHdf5Sink* w) {
  hid_t fcpl = H5Pcreate(H5P_FILE_CREATE);

  w->file_id = H5Fcreate(w->path, H5F_ACC_TRUNC, fcpl, H5P_DEFAULT);
  H5Pclose(fcpl);

  w->chunk_1d[0] = HDF5_MAX_BUFFER;
  w->chunk_2d[0] = HDF5_MAX_BUFFER;
  w->chunk_2d[1] = (hsize_t)w->n_samples;

  w->dcpl_1d = H5Pcreate(H5P_DATASET_CREATE);
  H5Pset_chunk(w->dcpl_1d, 1, w->chunk_1d);
  H5Pset_alloc_time(w->dcpl_1d, H5D_ALLOC_TIME_INCR);

  w->dcpl_2d = H5Pcreate(H5P_DATASET_CREATE);
  H5Pset_chunk(w->dcpl_2d, 2, w->chunk_2d);
  H5Pset_alloc_time(w->dcpl_2d, H5D_ALLOC_TIME_INCR);

  hid_t event_g = H5Gcreate2(w->file_id, "event", H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT);
  hid_t meta_g = H5Gcreate2(w->file_id, "meta", H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT);
  hid_t caen_g = H5Gcreate2(event_g, "caen", H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT);
  hid_t ptb_g = H5Gcreate2(event_g, "ptb", H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT);
  hid_t muon_g = H5Gcreate2(event_g, "muon", H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT);

  int board;
  for (board = 0; board < HDF5_N_BOARDS; board++) {
    char bname[16];
    snprintf(bname, sizeof(bname), "%d", boards[board]);
    hid_t card = H5Gcreate2(caen_g, bname, H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT);

    create_scalar_attr(card, "type", H5T_NATIVE_UINT16);
    create_scalar_attr(card, "name", H5T_NATIVE_CHAR);
    create_scalar_attr(card, "board_id", H5T_NATIVE_UINT32);
    create_scalar_attr(card, "bits", H5T_NATIVE_UINT32);
    create_scalar_attr(card, "ns_sample", H5T_NATIVE_UINT32);
    create_scalar_attr(card, "samples", H5T_NATIVE_UINT32);

    create_ds_1d(card, "counters", H5T_NATIVE_UINT32, w->dcpl_1d);
    create_ds_1d(card, "timetags", H5T_NATIVE_UINT32, w->dcpl_1d);
    create_ds_1d(card, "exttimetags", H5T_NATIVE_UINT32, w->dcpl_1d);

    int chan;
    for (chan = 0; chan < HDF5_N_CHANNELS; chan++) {
      char cname[8];
      snprintf(cname, sizeof(cname), "ch%d", chan);
      hid_t chg = H5Gcreate2(card, cname, H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT);
      create_scalar_attr(chg, "chan_id", H5T_NATIVE_UINT32);
      create_scalar_attr(chg, "offset", H5T_NATIVE_UINT32);
      create_scalar_attr(chg, "threshold", H5T_NATIVE_UINT32);
      create_scalar_attr(chg, "dynamic_range", H5T_NATIVE_DOUBLE);
      create_ds_2d(chg, "samples", H5T_NATIVE_UINT16, w->n_samples, w->dcpl_2d);
      create_ds_1d(chg, "pattern", H5T_NATIVE_UINT16, w->dcpl_1d);
      H5Gclose(chg);
    }
    H5Gclose(card);
  }

  create_ds_1d(caen_g, "caen_status", H5T_NATIVE_UINT32, w->dcpl_1d);

  create_ds_1d(ptb_g, "ptb_status", H5T_NATIVE_UINT8, w->dcpl_1d);
  create_ds_1d(ptb_g, "timestamp", H5T_NATIVE_ULONG, w->dcpl_1d);
  create_ds_1d(ptb_g, "trigger_word", H5T_NATIVE_ULONG, w->dcpl_1d);
  create_ds_1d(ptb_g, "word_type", H5T_NATIVE_ULONG, w->dcpl_1d);

  create_ds_1d(muon_g, "muon_status", H5T_NATIVE_UINT8, w->dcpl_1d);
  create_ds_1d(muon_g, "timestamp", H5T_NATIVE_ULONG, w->dcpl_1d);
  create_ds_1d(muon_g, "muon_data0", H5T_NATIVE_ULONG, w->dcpl_1d);
  create_ds_1d(muon_g, "muon_data1", H5T_NATIVE_ULONG, w->dcpl_1d);
  create_ds_1d(muon_g, "muon_data2", H5T_NATIVE_ULONG, w->dcpl_1d);

  create_ds_1d(event_g, "tv_sec", H5T_NATIVE_INT, w->dcpl_1d);
  create_ds_1d(event_g, "tv_nsec", H5T_NATIVE_ULONG, w->dcpl_1d);
  create_ds_1d(event_g, "id", H5T_NATIVE_UINT32, w->dcpl_1d);
  create_ds_1d(event_g, "key", H5T_NATIVE_ULONG, w->dcpl_1d);
  create_ds_1d(event_g, "type", H5T_NATIVE_INT, w->dcpl_1d);

  create_scalar_attr(meta_g, "type", H5T_NATIVE_UINT32);
  create_scalar_attr(meta_g, "run_number", H5T_NATIVE_UINT32);
  create_scalar_attr(meta_g, "outfile", H5T_NATIVE_CHAR);
  create_scalar_attr(meta_g, "run_type", H5T_NATIVE_INT);
  create_scalar_attr(meta_g, "source_type", H5T_NATIVE_INT);
  create_scalar_attr(meta_g, "source_x", H5T_NATIVE_FLOAT);
  create_scalar_attr(meta_g, "source_y", H5T_NATIVE_FLOAT);
  create_scalar_attr(meta_g, "source_z", H5T_NATIVE_FLOAT);
  create_scalar_attr(meta_g, "source_theta", H5T_NATIVE_FLOAT);
  create_scalar_attr(meta_g, "source_phi", H5T_NATIVE_FLOAT);
  create_scalar_attr(meta_g, "fiber_number", H5T_NATIVE_INT);
  create_scalar_attr(meta_g, "laserball_size", H5T_NATIVE_FLOAT);
  create_scalar_attr(meta_g, "laser_wavelength", H5T_NATIVE_FLOAT);
  create_scalar_attr(meta_g, "first_event_id", H5T_NATIVE_UINT64);
  create_scalar_attr(meta_g, "version_major", H5T_NATIVE_UINT64);
  create_scalar_attr(meta_g, "version_minor", H5T_NATIVE_UINT64);
  create_scalar_attr(meta_g, "version_patch", H5T_NATIVE_UINT64);

  H5Gclose(muon_g);
  H5Gclose(ptb_g);
  H5Gclose(caen_g);
  H5Gclose(event_g);
  H5Gclose(meta_g);
  /* Keep dcpl_* open until sink_close; datasets copy chunk layout at create time. */
}

static void fill_caen_board(EosHdf5Sink* w, int board, size_t n) {
  size_t i;
  for (i = 0; i < n; i++) {
    w->counters_buf[i] = w->event_buffer[i].caen[board].counter;
    w->timetags_buf[i] = w->event_buffer[i].caen[board].timetags;
    w->exttimetags_buf[i] = w->event_buffer[i].caen[board].exttimetags;
  }
}

static void fill_caen_chan(EosHdf5Sink* w, int board, int chan, size_t n) {
  size_t i, s;
  size_t k = 0;
  for (i = 0; i < n; i++) {
    w->pattern_buf[i] = w->event_buffer[i].caen[board].channels[chan].pattern;
    for (s = 0; s < (size_t)w->n_samples; s++) {
      w->samples_buf[k++] = w->event_buffer[i].caen[board].channels[chan].samples[s];
    }
  }
}

static void fill_other(EosHdf5Sink* w, size_t n) {
  size_t i;
  for (i = 0; i < n; i++) {
    w->id_buf[i] = w->event_buffer[i].caen[0].counter;
    w->key_buf[i] = w->event_buffer[i].id;
    w->type_buf[i] = (int)w->event_buffer[i].type;
    w->caen_status_buf[i] = w->event_buffer[i].caen_status;
    w->ptb_status_buf[i] = w->event_buffer[i].ptb_status;
    w->muon_status_buf[i] = w->event_buffer[i].muon_status;
    w->timestamp_buf[i] = w->event_buffer[i].ptb.timestamp;
    w->trigger_word_buf[i] = w->event_buffer[i].ptb.trigger_word;
    w->word_type_buf[i] = w->event_buffer[i].ptb.word_type;
    w->muon_timestamp_buf[i] = w->event_buffer[i].muon.timestamp;
    w->muon_data0_buf[i] = w->event_buffer[i].muon.data[0];
    w->muon_data1_buf[i] = w->event_buffer[i].muon.data[1];
    w->muon_data2_buf[i] = w->event_buffer[i].muon.data[2];
    w->tv_sec_buf[i] = (int)w->event_buffer[i].creation_time.tv_sec;
    w->tv_nsec_buf[i] = (uint64_t)w->event_buffer[i].creation_time.tv_nsec;
  }
}

static void flush_buffer(EosHdf5Sink* w) {
  char path[256];
  size_t n;
  hsize_t offset;
  int board, chan;
  hid_t dset;

  if (w->buffer_count == 0) {
    return;
  }
  n = (size_t)w->buffer_count;
  if (ensure_slab_buffers(w, n) != 0) {
    fprintf(stderr, "writer: out of memory\n");
    return;
  }

  offset = w->dim_1d[0];
  w->dimsext_1d[0] = (hsize_t)n;
  w->size_1d[0] = offset + (hsize_t)n;

  hid_t caen_g = H5Gopen2(w->file_id, "event/caen", H5P_DEFAULT);

  for (board = 0; board < HDF5_N_BOARDS; board++) {
    snprintf(path, sizeof(path), "event/caen/%d", boards[board]);
    fill_caen_board(w, board, n);

    snprintf(path, sizeof(path), "event/caen/%d/counters", boards[board]);
    dset = H5Dopen2(w->file_id, path, H5P_DEFAULT);
    write_ds_1d(dset, H5T_NATIVE_UINT32, w->counters_buf, offset, (hsize_t)n);
    H5Dclose(dset);

    snprintf(path, sizeof(path), "event/caen/%d/timetags", boards[board]);
    dset = H5Dopen2(w->file_id, path, H5P_DEFAULT);
    write_ds_1d(dset, H5T_NATIVE_UINT32, w->timetags_buf, offset, (hsize_t)n);
    H5Dclose(dset);

    snprintf(path, sizeof(path), "event/caen/%d/exttimetags", boards[board]);
    dset = H5Dopen2(w->file_id, path, H5P_DEFAULT);
    write_ds_1d(dset, H5T_NATIVE_UINT32, w->exttimetags_buf, offset, (hsize_t)n);
    H5Dclose(dset);

    for (chan = 0; chan < HDF5_N_CHANNELS; chan++) {
      fill_caen_chan(w, board, chan, n);
      snprintf(path, sizeof(path), "event/caen/%d/ch%d/samples", boards[board], chan);
      dset = H5Dopen2(w->file_id, path, H5P_DEFAULT);
      write_ds_2d(dset, H5T_NATIVE_UINT16, w->samples_buf, w->size_2d[0], (hsize_t)n, (hsize_t)w->n_samples);
      H5Dclose(dset);

      snprintf(path, sizeof(path), "event/caen/%d/ch%d/pattern", boards[board], chan);
      dset = H5Dopen2(w->file_id, path, H5P_DEFAULT);
      write_ds_1d(dset, H5T_NATIVE_UINT16, w->pattern_buf, offset, (hsize_t)n);
      H5Dclose(dset);
    }
  }
  H5Gclose(caen_g);

  fill_other(w, n);

  dset = H5Dopen2(w->file_id, "event/caen/caen_status", H5P_DEFAULT);
  write_ds_1d(dset, H5T_NATIVE_UINT32, w->caen_status_buf, offset, (hsize_t)n);
  H5Dclose(dset);

#define WRITE_EVT(subpath, type, buf)                                          \
  do {                                                                         \
    snprintf(path, sizeof(path), "event/%s", subpath);                         \
    dset = H5Dopen2(w->file_id, path, H5P_DEFAULT);                            \
    write_ds_1d(dset, type, buf, offset, (hsize_t)n);                           \
    H5Dclose(dset);                                                            \
  } while (0)

  WRITE_EVT("ptb/ptb_status", H5T_NATIVE_UINT8, w->ptb_status_buf);
  WRITE_EVT("ptb/timestamp", H5T_NATIVE_ULONG, w->timestamp_buf);
  WRITE_EVT("ptb/trigger_word", H5T_NATIVE_ULONG, w->trigger_word_buf);
  WRITE_EVT("ptb/word_type", H5T_NATIVE_ULONG, w->word_type_buf);
  WRITE_EVT("muon/muon_status", H5T_NATIVE_UINT8, w->muon_status_buf);
  WRITE_EVT("muon/timestamp", H5T_NATIVE_ULONG, w->muon_timestamp_buf);
  WRITE_EVT("muon/muon_data0", H5T_NATIVE_ULONG, w->muon_data0_buf);
  WRITE_EVT("muon/muon_data1", H5T_NATIVE_ULONG, w->muon_data1_buf);
  WRITE_EVT("muon/muon_data2", H5T_NATIVE_ULONG, w->muon_data2_buf);
  WRITE_EVT("id", H5T_NATIVE_UINT32, w->id_buf);
  WRITE_EVT("key", H5T_NATIVE_ULONG, w->key_buf);
  WRITE_EVT("type", H5T_NATIVE_INT, w->type_buf);
  WRITE_EVT("tv_sec", H5T_NATIVE_INT, w->tv_sec_buf);
  WRITE_EVT("tv_nsec", H5T_NATIVE_ULONG, w->tv_nsec_buf);
#undef WRITE_EVT

  w->dim_1d[0] = w->size_1d[0];
  w->size_2d[0] = w->dim_1d[0];
  w->buffer_count = 0;
}

static void ensure_file(EosHdf5Sink* w, const Event* e) {
  if (w->file_created) {
    return;
  }
  w->n_samples = e->caen[0].samples;
  if (w->n_samples <= 0 || w->n_samples > 200) {
    w->n_samples = 200;
  }
  create_hdf5_file(w);
  write_meta(w, w->rs);
  w->size_2d[1] = (hsize_t)w->n_samples;
  w->file_created = 1;
}

static void sink_close(EosHdf5Sink* w) {
  if (w->closed) {
    return;
  }
  w->closed = 1;
  if (w->file_created) {
    flush_buffer(w);
  } else {
    w->n_samples = 200;
    create_hdf5_file(w);
    write_meta(w, w->rs);
  }
  release_create_handles(w);
  if (w->file_id >= 0) {
    if (H5Fflush(w->file_id, H5F_SCOPE_GLOBAL) < 0) {
      fprintf(stderr, "writer: H5Fflush failed\n");
    }
    if (H5Fclose(w->file_id) < 0) {
      fprintf(stderr, "writer: H5Fclose failed\n");
    }
    w->file_id = -1;
  }
}

static void sink_append(EosHdf5Sink* w, const Event* e) {
  if (!e || w->closed) {
    return;
  }
  ensure_file(w, e);
  if (w->first) {
    write_caen_attrs(w, e);
    w->first = 0;
  }
  snapshot_from_event(e, &w->event_buffer[w->buffer_count]);
  w->buffer_count++;
  if (w->buffer_count >= HDF5_MAX_BUFFER) {
    flush_buffer(w);
  }
}

Hdf5Writer* hdf5_writer_open(const char* path, const RunStart* rs) {
  EosHdf5Sink* w;

  if (!path || !rs) {
    return NULL;
  }
  w = (EosHdf5Sink*)calloc(1, sizeof(EosHdf5Sink));
  if (!w) {
    return NULL;
  }
  strncpy(w->path, path, sizeof(w->path) - 1);
  w->path[sizeof(w->path) - 1] = '\0';
  w->rs = *rs;
  w->file_id = -1;
  w->dcpl_1d = -1;
  w->dcpl_2d = -1;
  w->n_samples = 500;
  w->first = 1;
  w->dim_1d[0] = 0;
  w->size_1d[0] = 0;
  w->size_2d[0] = 0;
  w->size_2d[1] = 0;
  return (Hdf5Writer*)w;
}

void hdf5_writer_append_event(Hdf5Writer* handle, const Event* e) {
  if (handle) {
    sink_append((EosHdf5Sink*)handle, e);
  }
}

void hdf5_writer_close(Hdf5Writer* handle) {
  EosHdf5Sink* w = (EosHdf5Sink*)handle;
  if (!w) {
    return;
  }
  sink_close(w);
  free(w->counters_buf);
  free(w->timetags_buf);
  free(w->exttimetags_buf);
  free(w->samples_buf);
  free(w->pattern_buf);
  free(w->caen_status_buf);
  free(w->ptb_status_buf);
  free(w->muon_status_buf);
  free(w->timestamp_buf);
  free(w->trigger_word_buf);
  free(w->word_type_buf);
  free(w->muon_timestamp_buf);
  free(w->muon_data0_buf);
  free(w->muon_data1_buf);
  free(w->muon_data2_buf);
  free(w->id_buf);
  free(w->key_buf);
  free(w->type_buf);
  free(w->tv_sec_buf);
  free(w->tv_nsec_buf);
  free(w);
}
