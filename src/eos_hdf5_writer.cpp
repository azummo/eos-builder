/**
 * Direct HDF5 output for eos-builder (schema matches eos-daq-scripts cdab_to_hdf5).
 */

#include <H5Cpp.h>
#include <evb/ds.h>
#include <evb/hdf5_writer_bridge.h>

#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace H5;

namespace {

struct EventSnapshot {
  uint64_t id;
  RecordType type;
  CAENEvent caen[NDIGITIZERS];
  ptb_trigger_t ptb;
  MuonEvent muon;
  uint32_t caen_status;
  uint8_t ptb_status;
  uint8_t muon_status;
  struct timespec creation_time;
};

static void snapshot_from_event(const Event* e, EventSnapshot* s) {
  s->id = e->id;
  s->type = e->type;
  std::memcpy(s->caen, e->caen, sizeof(s->caen));
  s->ptb = e->ptb;
  s->muon = e->muon;
  s->caen_status = e->caen_status;
  s->ptb_status = e->ptb_status;
  s->muon_status = e->muon_status;
  s->creation_time = e->creation_time;
}

class EosHdf5Sink {
 public:
  EosHdf5Sink(std::string path, RunStart rs)
      : path_(std::move(path)),
        rs_(rs),
        hdf5_file(nullptr),
        samples_space(nullptr),
        event_space(nullptr),
        scalar(nullptr),
        max_buffer(1000),
        n_samples(500),
        n_boards(17),
        n_channels(16),
        length(0),
        first(true),
        file_created(false),
        closed(false),
        boards({{0, 19858},
                {1, 24190},
                {2, 24191},
                {3, 24192},
                {4, 24193},
                {5, 24194},
                {6, 24195},
                {7, 24196},
                {8, 24305},
                {9, 24306},
                {10, 24307},
                {11, 24308},
                {12, 24309},
                {13, 24310},
                {14, 24311},
                {15, 24312},
                {16, 19857}}) {
    dim[0] = 0;
    maxdims[0] = H5S_UNLIMITED;
    chunk_dims[0] = max_buffer;
    dim_samples[0] = 0;
    dim_samples[1] = n_samples;
    maxdims_samples[0] = H5S_UNLIMITED;
    maxdims_samples[1] = n_samples;
    chunk_dims_samples[0] = max_buffer;
    chunk_dims_samples[1] = n_samples;
    size_samples[0] = 0;
    size_samples[1] = n_samples;
  }

  ~EosHdf5Sink() { close(); }

  void append(const Event* e) {
    if (!e) {
      return;
    }
    ensure_file(e);
    if (first) {
      write_attrs(e);
      first = false;
    }
    EventSnapshot snap;
    snapshot_from_event(e, &snap);
    event_buffer.push_back(snap);
    if (static_cast<int>(event_buffer.size()) >= max_buffer) {
      write();
    }
  }

  void close() {
    if (closed) {
      return;
    }
    closed = true;
    if (file_created) {
      if (!event_buffer.empty()) {
        write();
      }
      release_handles();
    } else {
      /* Run with no detector events: still emit meta-only file for parity. */
      n_samples = 200;
      create_hdf5(path_);
      write_meta(rs_);
      release_handles();
    }
  }

 private:
  void ensure_file(const Event* e) {
    if (file_created) {
      return;
    }
    n_samples = e->caen[0].samples;
    if (n_samples <= 0 || n_samples > 200) {
      n_samples = 200;
    }
    dim_samples[1] = n_samples;
    maxdims_samples[1] = n_samples;
    chunk_dims_samples[1] = n_samples;
    size_samples[1] = n_samples;
    create_hdf5(path_);
    write_meta(rs_);
    file_created = true;
  }

  void release_handles() {
    delete scalar;
    scalar = nullptr;
    delete event_space;
    event_space = nullptr;
    delete samples_space;
    samples_space = nullptr;
    delete hdf5_file;
    hdf5_file = nullptr;
  }

  void create_hdf5(const std::string& hdf5_filename) {
    length = static_cast<int>(event_buffer.size());
    dim[0] = length;
    dim_samples[0] = length;
    dim_samples[1] = n_samples;

    DSetCreatPropList prop;
    prop.setChunk(rank, chunk_dims);

    DSetCreatPropList prop_samples;
    prop_samples.setChunk(rank_samples, chunk_dims_samples);

    hdf5_file = new H5File(hdf5_filename, H5F_ACC_TRUNC);

    Group event_group = hdf5_file->createGroup("event");
    Group meta_group = hdf5_file->createGroup("meta");
    Group caen_group = event_group.createGroup("caen");
    Group ptb_group = event_group.createGroup("ptb");
    Group muon_group = event_group.createGroup("muon");

    samples_space = new DataSpace(rank_samples, dim_samples, maxdims_samples);
    event_space = new DataSpace(rank, dim, maxdims);
    scalar = new DataSpace(0, NULL);

    for (int board = 0; board < n_boards; board++) {
      Group card_group = caen_group.createGroup(std::to_string(boards[board]));
      card_group.createAttribute("type", PredType::NATIVE_UINT16, *scalar);
      card_group.createAttribute("name", PredType::NATIVE_CHAR, *scalar);
      card_group.createAttribute("board_id", PredType::NATIVE_UINT32, *scalar);
      card_group.createAttribute("bits", PredType::NATIVE_UINT32, *scalar);
      card_group.createAttribute("ns_sample", PredType::NATIVE_UINT32, *scalar);
      card_group.createAttribute("samples", PredType::NATIVE_UINT32, *scalar);

      card_group.createDataSet("counters", PredType::NATIVE_UINT32, *event_space, prop);
      card_group.createDataSet("timetags", PredType::NATIVE_UINT32, *event_space, prop);
      card_group.createDataSet("exttimetags", PredType::NATIVE_UINT32, *event_space, prop);

      for (int chan = 0; chan < n_channels; chan++) {
        Group chan_group = card_group.createGroup("ch" + std::to_string(chan));
        chan_group.createAttribute("chan_id", PredType::NATIVE_UINT32, *scalar);
        chan_group.createAttribute("offset", PredType::NATIVE_UINT32, *scalar);
        chan_group.createAttribute("threshold", PredType::NATIVE_UINT32, *scalar);
        chan_group.createAttribute("dynamic_range", PredType::NATIVE_DOUBLE, *scalar);
        chan_group.createDataSet("samples", PredType::NATIVE_UINT16, *samples_space, prop_samples);
        chan_group.createDataSet("pattern", PredType::NATIVE_UINT16, *event_space, prop);
      }
    }

    caen_group.createDataSet("caen_status", PredType::NATIVE_UINT32, *event_space, prop);

    ptb_group.createDataSet("ptb_status", PredType::NATIVE_UINT8, *event_space, prop);
    ptb_group.createDataSet("timestamp", PredType::NATIVE_ULONG, *event_space, prop);
    ptb_group.createDataSet("trigger_word", PredType::NATIVE_ULONG, *event_space, prop);
    ptb_group.createDataSet("word_type", PredType::NATIVE_ULONG, *event_space, prop);

    muon_group.createDataSet("muon_status", PredType::NATIVE_UINT8, *event_space, prop);
    muon_group.createDataSet("timestamp", PredType::NATIVE_ULONG, *event_space, prop);
    muon_group.createDataSet("muon_data0", PredType::NATIVE_ULONG, *event_space, prop);
    muon_group.createDataSet("muon_data1", PredType::NATIVE_ULONG, *event_space, prop);
    muon_group.createDataSet("muon_data2", PredType::NATIVE_ULONG, *event_space, prop);

    event_group.createDataSet("tv_sec", PredType::NATIVE_INT, *event_space, prop);
    event_group.createDataSet("tv_nsec", PredType::NATIVE_ULONG, *event_space, prop);
    event_group.createDataSet("id", PredType::NATIVE_UINT32, *event_space, prop);
    event_group.createDataSet("key", PredType::NATIVE_ULONG, *event_space, prop);
    event_group.createDataSet("type", PredType::NATIVE_INT, *event_space, prop);

    meta_group.createAttribute("type", PredType::NATIVE_UINT32, *scalar);
    meta_group.createAttribute("run_number", PredType::NATIVE_UINT32, *scalar);
    meta_group.createAttribute("outfile", PredType::NATIVE_CHAR, *scalar);
    meta_group.createAttribute("run_type", PredType::NATIVE_INT, *scalar);
    meta_group.createAttribute("source_type", PredType::NATIVE_INT, *scalar);
    meta_group.createAttribute("source_x", PredType::NATIVE_FLOAT, *scalar);
    meta_group.createAttribute("source_y", PredType::NATIVE_FLOAT, *scalar);
    meta_group.createAttribute("source_z", PredType::NATIVE_FLOAT, *scalar);
    meta_group.createAttribute("source_theta", PredType::NATIVE_FLOAT, *scalar);
    meta_group.createAttribute("source_phi", PredType::NATIVE_FLOAT, *scalar);
    meta_group.createAttribute("fiber_number", PredType::NATIVE_INT, *scalar);
    meta_group.createAttribute("laserball_size", PredType::NATIVE_FLOAT, *scalar);
    meta_group.createAttribute("laser_wavelength", PredType::NATIVE_FLOAT, *scalar);
    meta_group.createAttribute("first_event_id", PredType::NATIVE_UINT64, *scalar);
    meta_group.createAttribute("version_major", PredType::NATIVE_UINT64, *scalar);
    meta_group.createAttribute("version_minor", PredType::NATIVE_UINT64, *scalar);
    meta_group.createAttribute("version_patch", PredType::NATIVE_UINT64, *scalar);
  }

  void write_meta(RunStart r) {
    Group meta_group = hdf5_file->openGroup("meta");
    meta_group.openAttribute("type").write(PredType::NATIVE_UINT32, &r.type);
    meta_group.openAttribute("run_number").write(PredType::NATIVE_UINT32, &r.run_number);
    meta_group.openAttribute("outfile").write(PredType::NATIVE_CHAR, &r.outdir);
    meta_group.openAttribute("run_type").write(PredType::NATIVE_INT, &r.run_type);
    meta_group.openAttribute("source_type").write(PredType::NATIVE_INT, &r.source_type);
    meta_group.openAttribute("source_x").write(PredType::NATIVE_FLOAT, &r.source_x);
    meta_group.openAttribute("source_y").write(PredType::NATIVE_FLOAT, &r.source_y);
    meta_group.openAttribute("source_z").write(PredType::NATIVE_FLOAT, &r.source_z);
    meta_group.openAttribute("source_theta").write(PredType::NATIVE_FLOAT, &r.source_theta);
    meta_group.openAttribute("source_phi").write(PredType::NATIVE_FLOAT, &r.source_phi);
    meta_group.openAttribute("fiber_number").write(PredType::NATIVE_INT, &r.fiber_number);
    meta_group.openAttribute("laserball_size").write(PredType::NATIVE_FLOAT, &r.laserball_size);
    meta_group.openAttribute("laser_wavelength").write(PredType::NATIVE_FLOAT, &r.laser_wavelength);
    meta_group.openAttribute("first_event_id").write(PredType::NATIVE_UINT64, &r.first_event_id);
    /* Match legacy cdab_to_hdf5 attribute dtypes (uint64 writes for version fields). */
    uint64_t vma = r.version_major;
    uint64_t vmi = r.version_minor;
    uint64_t vpa = r.version_patch;
    meta_group.openAttribute("version_major").write(PredType::NATIVE_UINT64, &vma);
    meta_group.openAttribute("version_minor").write(PredType::NATIVE_UINT64, &vmi);
    meta_group.openAttribute("version_patch").write(PredType::NATIVE_UINT64, &vpa);
  }

  void write_attrs(const Event* e) {
    Group caen_group = hdf5_file->openGroup("event/caen");
    for (int board = 0; board < n_boards; board++) {
      Group card_group = caen_group.openGroup(std::to_string(boards[board]));
      card_group.openAttribute("type").write(PredType::NATIVE_UINT16, &e->caen[board].type);
      card_group.openAttribute("name").write(PredType::NATIVE_CHAR, &e->caen[board].name);
      int board_ix = board;
      card_group.openAttribute("board_id").write(PredType::NATIVE_INT, &board_ix);
      card_group.openAttribute("bits").write(PredType::NATIVE_UINT16, &e->caen[board].bits);
      card_group.openAttribute("ns_sample").write(PredType::NATIVE_FLOAT, &e->caen[board].ns_sample);
      card_group.openAttribute("samples").write(PredType::NATIVE_UINT16, &e->caen[board].samples);
      for (int chan = 0; chan < n_channels; chan++) {
        Group chan_group = card_group.openGroup("ch" + std::to_string(chan));
        chan_group.openAttribute("chan_id").write(PredType::NATIVE_UINT32, &e->caen[board].channels[chan].chID);
        chan_group.openAttribute("offset").write(PredType::NATIVE_UINT32, &e->caen[board].channels[chan].offset);
        chan_group.openAttribute("threshold").write(PredType::NATIVE_UINT32, &e->caen[board].channels[chan].threshold);
        chan_group.openAttribute("dynamic_range").write(PredType::NATIVE_FLOAT, &e->caen[board].channels[chan].dynamic_range);
      }
    }
  }

  void fill_caen_board_buffers(int board) {
    counters_buffer.clear();
    timetags_buffer.clear();
    exttimetags_buffer.clear();
    for (const auto& event : event_buffer) {
      counters_buffer.push_back(event.caen[board].counter);
      timetags_buffer.push_back(event.caen[board].timetags);
      exttimetags_buffer.push_back(event.caen[board].exttimetags);
    }
  }

  void fill_caen_chan_buffers(int board, int chan) {
    samples_buffer.clear();
    pattern_buffer.clear();
    for (const auto& event : event_buffer) {
      pattern_buffer.push_back(event.caen[board].channels[chan].pattern);
      for (int i = 0; i < n_samples; i++) {
        samples_buffer.push_back(event.caen[board].channels[chan].samples[i]);
      }
    }
  }

  void fill_other_buffers() {
    id_buffer.clear();
    key_buffer.clear();
    type_buffer.clear();
    caen_status_buffer.clear();
    ptb_status_buffer.clear();
    muon_status_buffer.clear();
    timestamp_buffer.clear();
    trigger_word_buffer.clear();
    word_type_buffer.clear();
    muon_timestamp_buffer.clear();
    muon_data0_buffer.clear();
    muon_data1_buffer.clear();
    muon_data2_buffer.clear();
    tv_sec_buffer.clear();
    tv_nsec_buffer.clear();
    for (const auto& event : event_buffer) {
      id_buffer.push_back(event.caen[0].counter);
      key_buffer.push_back(event.id);
      type_buffer.push_back(event.type);
      caen_status_buffer.push_back(event.caen_status);
      ptb_status_buffer.push_back(event.ptb_status);
      muon_status_buffer.push_back(event.muon_status);
      timestamp_buffer.push_back(event.ptb.timestamp);
      trigger_word_buffer.push_back(event.ptb.trigger_word);
      word_type_buffer.push_back(event.ptb.word_type);
      muon_timestamp_buffer.push_back(event.muon.timestamp);
      muon_data0_buffer.push_back(event.muon.data[0]);
      muon_data1_buffer.push_back(event.muon.data[1]);
      muon_data2_buffer.push_back(event.muon.data[2]);
      tv_sec_buffer.push_back(event.creation_time.tv_sec);
      tv_nsec_buffer.push_back(event.creation_time.tv_nsec);
    }
  }

  void write() {
    if (event_buffer.empty()) {
      return;
    }

    dimsext[0] = static_cast<hsize_t>(event_buffer.size());
    size[0] = dim[0] + dimsext[0];

    dimsext_samples[0] = static_cast<hsize_t>(event_buffer.size());
    dimsext_samples[1] = static_cast<hsize_t>(n_samples);
    offset_samples[0] = size_samples[0];
    offset_samples[1] = 0;
    size_samples[0] = dim_samples[0] + dimsext_samples[0];
    size_samples[1] = dim_samples[1];

    DataSpace memspace(rank, dimsext, NULL);
    DataSpace memspace_samples(rank_samples, dimsext_samples, NULL);

    Group caen_group = hdf5_file->openGroup("event/caen");

    for (int board = 0; board < n_boards; board++) {
      Group card_group = caen_group.openGroup(std::to_string(boards[board]));
      DataSet counters_set = card_group.openDataSet("counters");
      DataSet timetags_set = card_group.openDataSet("timetags");
      DataSet exttimetags_set = card_group.openDataSet("exttimetags");
      counters_set.extend(size);
      timetags_set.extend(size);
      exttimetags_set.extend(size);

      DataSpace counters_space(counters_set.getSpace());
      counters_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
      DataSpace timetags_space(timetags_set.getSpace());
      timetags_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
      DataSpace exttimetags_space(exttimetags_set.getSpace());
      exttimetags_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);

      fill_caen_board_buffers(board);
      counters_set.write(&counters_buffer[0], PredType::NATIVE_UINT32, memspace, counters_space);
      timetags_set.write(&timetags_buffer[0], PredType::NATIVE_UINT32, memspace, timetags_space);
      exttimetags_set.write(&exttimetags_buffer[0], PredType::NATIVE_UINT32, memspace, exttimetags_space);

      for (int chan = 0; chan < n_channels; chan++) {
        Group channel_group = card_group.openGroup("ch" + std::to_string(chan));
        DataSet samples_set = channel_group.openDataSet("samples");
        DataSet pattern_set = channel_group.openDataSet("pattern");
        samples_set.extend(size_samples);
        pattern_set.extend(size);

        DataSpace samples_space_sel(samples_set.getSpace());
        samples_space_sel.selectHyperslab(H5S_SELECT_SET, dimsext_samples, offset_samples);
        DataSpace pattern_space(pattern_set.getSpace());
        pattern_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);

        fill_caen_chan_buffers(board, chan);
        samples_set.write(&samples_buffer[0], PredType::NATIVE_UINT16, memspace_samples, samples_space_sel);
        pattern_set.write(&pattern_buffer[0], PredType::NATIVE_UINT16, memspace, pattern_space);
      }
    }

    fill_other_buffers();

    DataSet caen_status_set = caen_group.openDataSet("caen_status");
    caen_status_set.extend(size);
    DataSpace caen_status_space(caen_status_set.getSpace());
    caen_status_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
    caen_status_set.write(&caen_status_buffer[0], PredType::NATIVE_UINT32, memspace, caen_status_space);

    Group ptb_group = hdf5_file->openGroup("/event/ptb/");
    DataSet ptb_status_set = ptb_group.openDataSet("ptb_status");
    DataSet timestamp_set = ptb_group.openDataSet("timestamp");
    DataSet trigger_word_set = ptb_group.openDataSet("trigger_word");
    DataSet word_type_set = ptb_group.openDataSet("word_type");
    ptb_status_set.extend(size);
    timestamp_set.extend(size);
    trigger_word_set.extend(size);
    word_type_set.extend(size);

    DataSpace ptb_status_space(ptb_status_set.getSpace());
    ptb_status_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
    DataSpace timestamp_space(timestamp_set.getSpace());
    timestamp_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
    DataSpace trigger_word_space(trigger_word_set.getSpace());
    trigger_word_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
    DataSpace word_type_space(word_type_set.getSpace());
    word_type_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);

    ptb_status_set.write(&ptb_status_buffer[0], PredType::NATIVE_UINT8, memspace, ptb_status_space);
    timestamp_set.write(&timestamp_buffer[0], PredType::NATIVE_ULONG, memspace, timestamp_space);
    trigger_word_set.write(&trigger_word_buffer[0], PredType::NATIVE_ULONG, memspace, trigger_word_space);
    word_type_set.write(&word_type_buffer[0], PredType::NATIVE_ULONG, memspace, word_type_space);

    Group muon_group = hdf5_file->openGroup("/event/muon/");
    DataSet muon_status_set = muon_group.openDataSet("muon_status");
    DataSet muon_timestamp_set = muon_group.openDataSet("timestamp");
    DataSet muon_data0_set = muon_group.openDataSet("muon_data0");
    DataSet muon_data1_set = muon_group.openDataSet("muon_data1");
    DataSet muon_data2_set = muon_group.openDataSet("muon_data2");
    muon_status_set.extend(size);
    muon_timestamp_set.extend(size);
    muon_data0_set.extend(size);
    muon_data1_set.extend(size);
    muon_data2_set.extend(size);

    DataSpace muon_status_space(muon_status_set.getSpace());
    muon_status_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
    DataSpace muon_timestamp_space(muon_timestamp_set.getSpace());
    muon_timestamp_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
    DataSpace muon_data0_space(muon_data0_set.getSpace());
    muon_data0_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
    DataSpace muon_data1_space(muon_data1_set.getSpace());
    muon_data1_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
    DataSpace muon_data2_space(muon_data2_set.getSpace());
    muon_data2_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);

    muon_status_set.write(&muon_status_buffer[0], PredType::NATIVE_UINT8, memspace, muon_status_space);
    muon_timestamp_set.write(&muon_timestamp_buffer[0], PredType::NATIVE_ULONG, memspace, muon_timestamp_space);
    muon_data0_set.write(&muon_data0_buffer[0], PredType::NATIVE_ULONG, memspace, muon_data0_space);
    muon_data1_set.write(&muon_data1_buffer[0], PredType::NATIVE_ULONG, memspace, muon_data1_space);
    muon_data2_set.write(&muon_data2_buffer[0], PredType::NATIVE_ULONG, memspace, muon_data2_space);

    Group event_group = hdf5_file->openGroup("/event/");
    DataSet id_set = event_group.openDataSet("id");
    DataSet key_set = event_group.openDataSet("key");
    DataSet type_set = event_group.openDataSet("type");
    DataSet tv_sec_set = event_group.openDataSet("tv_sec");
    DataSet tv_nsec_set = event_group.openDataSet("tv_nsec");
    id_set.extend(size);
    key_set.extend(size);
    type_set.extend(size);
    tv_sec_set.extend(size);
    tv_nsec_set.extend(size);

    DataSpace id_space(id_set.getSpace());
    id_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
    DataSpace key_space(key_set.getSpace());
    key_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
    DataSpace type_space(type_set.getSpace());
    type_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
    DataSpace tv_sec_space(tv_sec_set.getSpace());
    tv_sec_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);
    DataSpace tv_nsec_space(tv_nsec_set.getSpace());
    tv_nsec_space.selectHyperslab(H5S_SELECT_SET, dimsext, dim);

    id_set.write(&id_buffer[0], PredType::NATIVE_UINT32, memspace, id_space);
    key_set.write(&key_buffer[0], PredType::NATIVE_ULONG, memspace, key_space);
    type_set.write(&type_buffer[0], PredType::NATIVE_INT, memspace, type_space);
    tv_sec_set.write(&tv_sec_buffer[0], PredType::NATIVE_INT, memspace, tv_sec_space);
    tv_nsec_set.write(&tv_nsec_buffer[0], PredType::NATIVE_ULONG, memspace, tv_nsec_space);

    dim[0] = size[0];
    dim_samples[0] = size_samples[0];
    dim_samples[1] = size_samples[1];

    event_buffer.clear();
  }

  std::string path_;
  RunStart rs_;

  std::vector<EventSnapshot> event_buffer;
  std::vector<uint32_t> counters_buffer;
  std::vector<uint32_t> timetags_buffer;
  std::vector<uint32_t> exttimetags_buffer;
  std::vector<uint16_t> samples_buffer;
  std::vector<uint16_t> pattern_buffer;
  std::vector<uint32_t> caen_status_buffer;
  std::vector<uint8_t> ptb_status_buffer;
  std::vector<uint8_t> muon_status_buffer;
  std::vector<uint64_t> timestamp_buffer;
  std::vector<uint64_t> trigger_word_buffer;
  std::vector<uint64_t> word_type_buffer;
  std::vector<uint64_t> muon_timestamp_buffer;
  std::vector<uint64_t> muon_data0_buffer;
  std::vector<uint64_t> muon_data1_buffer;
  std::vector<uint64_t> muon_data2_buffer;
  std::vector<uint32_t> id_buffer;
  std::vector<uint64_t> key_buffer;
  std::vector<int> type_buffer;
  std::vector<int> tv_sec_buffer;
  std::vector<uint64_t> tv_nsec_buffer;

  H5File* hdf5_file;
  DataSpace* samples_space;
  DataSpace* event_space;
  DataSpace* scalar;

  int max_buffer;
  int n_samples;
  int n_boards;
  int n_channels;

  static const int rank = 1;
  static const int rank_samples = 2;
  int length;
  hsize_t dim[rank];
  hsize_t maxdims[rank];
  hsize_t size[rank];
  hsize_t dimsext[rank];
  hsize_t chunk_dims[rank];
  hsize_t dim_samples[rank_samples];
  hsize_t maxdims_samples[rank_samples];
  hsize_t size_samples[rank_samples];
  hsize_t dimsext_samples[rank_samples];
  hsize_t chunk_dims_samples[rank_samples];
  hsize_t offset_samples[rank_samples];

  bool first;
  bool file_created;
  bool closed;

  std::map<int, int> boards;
};

}  // namespace

extern "C" Hdf5Writer* hdf5_writer_open(const char* path, const RunStart* rs) {
  if (!path || !rs) {
    return nullptr;
  }
  auto* sink = new (std::nothrow) EosHdf5Sink(path, *rs);
  return reinterpret_cast<Hdf5Writer*>(sink);
}

extern "C" void hdf5_writer_append_event(Hdf5Writer* w, const Event* e) {
  if (!w) {
    return;
  }
  reinterpret_cast<EosHdf5Sink*>(w)->append(e);
}

extern "C" void hdf5_writer_close(Hdf5Writer* w) {
  if (!w) {
    return;
  }
  auto* sink = reinterpret_cast<EosHdf5Sink*>(w);
  sink->close();
  delete sink;
}
