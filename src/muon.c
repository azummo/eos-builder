#include <stdio.h>
#include <arpa/inet.h>
#include <evb/config.h>
#include <evb/ds.h>
#include <evb/listener.h>
#include <evb/muon.h>
#include <inttypes.h> // For PRIu64

// 64-bit host<->network byte order helpers
static inline uint64_t ntohll(uint64_t x) {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return ((uint64_t)ntohl((uint32_t)(x >> 32))) |
           ((uint64_t)ntohl((uint32_t)(x & 0xFFFFFFFF)) << 32);
#else
    return x;
#endif
}

extern Config* config;
extern Event* events;
extern Record* records;

extern pthread_mutex_t record_lock;
extern time_offsets offsets;

uint64_t muon_key(uint64_t timestamp, uint64_t* ts) {
  uint64_t t;
  if(config->evb_muon_clk_scale == (uint64_t)config->evb_muon_clk_scale) {
    t = timestamp * (uint64_t)config->evb_muon_clk_scale;
//    printf("uint64_t ");
  }
  else {
    t = timestamp * config->evb_muon_clk_scale;
//    printf("float ");
  }
//  printf("[muon] Scaled Timestamp: 0x%016" PRIx64 "\n", t);
  if (ts) *ts = t;
  return t / config->evb_slice;
}

void accept_muon(char* data) {
  // The production sender transmits a batch: [n_events][events[n]] where each event is
  // [timestamp][data0][data1][data2] (4 x uint64_t)
  MuonData* p = (MuonData*) (data+4);

//  printf("Processing muon packet with 0x%016" PRIx64 " events\n", (uint64_t)p->n_events);
  for (uint16_t i=0; i < p->n_events; i++) {
    if (i>=20) {
      printf("Builder received > 20 muon events: n_events = %" PRIu64 "\n", 20);//p->n_events);
      break;
    }

    if(p->events[i].data[0] == 0) continue;
    uint64_t abs_t = p->events[i].data[0] & 0x7fffffffffffff;
//    printf("Muon absolute timestamp: 0x%016" PRIx64 "\n", abs_t);
    // Baseline first, then run-relative time (same order as PTB: ts after offsets.ptb is set).
    if (offsets.muon == 0) {
      offsets.muon = abs_t;
//      printf("[muon] offset: 0x%016" PRIx64 "\n", offsets.muon);
    }
    uint64_t t = abs_t - offsets.muon;



    uint64_t key = muon_key(t, NULL);

    // Print out the timestamp and each data word as uint64_t

    printf("[muon] key: 0x%016" PRIx64 ", timestamp: 0x%016" PRIx64 ", raw timestamp: 0x%016" PRIx64 ", data: [0x%016" PRIx64 ", 0x%016" PRIx64 ", 0x%016" PRIx64 "]\n",
            key,
            (uint64_t)t,
            (uint64_t)abs_t,
            (uint64_t)p->events[i].data[0],
            (uint64_t)p->events[i].data[1],
            (uint64_t)p->events[i].data[2]);

    Event* e_prev = event_at(key-1);
    Event* e = event_at(key);
    Event* e_next = event_at(key+1);

    int e_mask = !(e_prev == NULL);
    e_mask |= !(e == NULL) << 1;
    e_mask |= !(e_next == NULL) << 2;

    if (!e_mask) {
      e = event_create(key);
      pthread_mutex_lock(&e->lock);
      // Populate muon data for this event
      e->muon.timestamp = t;
      e->muon.data[0] = p->events[i].data[0];
      e->muon.data[1] = p->events[i].data[1];
      e->muon.data[2] = p->events[i].data[2];
      e->muon_status = 1;
      pthread_mutex_unlock(&e->lock);
    }
    else {
      if (e_mask == 0x1) {
        e = e_prev;
        key -= 1;
      }
      else if (e_mask == 0x4) {
        e = e_next;
        key += 1;
      }
      else if (e_mask != 0x2) {
        printf("# warning, found multiple keys. Key, mask: %lu, %i\n", key, e_mask);
        continue;
      }

      if (e->muon_status) {
        printf("# collision for muon, key %lu!\n", key);
        continue;
      }

      pthread_mutex_lock(&e->lock);
      e->muon.timestamp = t;
      e->muon.data[0] = p->events[i].data[0];
      e->muon.data[1] = p->events[i].data[1];
      e->muon.data[2] = p->events[i].data[2];
      e->muon_status = 1;
      pthread_mutex_unlock(&e->lock);
    }

    if (event_ready(e)) {
      record_push(&records, key, DETECTOR_EVENT, (void*)e);
    }
  }
}
