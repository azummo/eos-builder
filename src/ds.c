#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <pthread.h>
#include <jemalloc/jemalloc.h>
#include <evb/listener.h>
#include <evb/config.h>
#include <evb/ds.h>
#include <evb/daq.h>

extern Config* config;
extern Event* events;
extern Record* records;
extern Record* headers;
extern time_offsets offsets;
extern pthread_mutex_t events_lock;
extern pthread_mutex_t record_lock;

/** Events */

static Event* event_insert_locked(uint64_t key) {
  Event* e = calloc(1, sizeof(Event));

  if (!e) {
    return NULL;
  }

  pthread_mutex_init(&e->lock, NULL);
  e->id = key;
  e->type = DETECTOR_EVENT;
  e->caen_status = 0;
  e->ptb_status = 0;
  e->muon_status = 0;
  if (!config->ptb_exists) {
    e->ptb.trigger_word = 1;
    e->ptb.timestamp = 0;
    e->ptb.word_type = 0;
  }
  if (!config->muon_exists) {
    e->muon.timestamp = 0;
    e->muon.data[0] = 1;
    e->muon.data[1] = 0;
    e->muon.data[2] = 0;
  }
  clock_gettime(CLOCK_MONOTONIC, &e->creation_time);
  HASH_ADD(hh, events, id, sizeof(uint64_t), e);
  return e;
}

Event* event_acquire(uint64_t key_init, uint64_t* key) {
  uint64_t k_prev = key_init - 1;
  uint64_t k_next = key_init + 1;
  Event *e_prev, *e, *e_next, *e_out;
  int e_mask;

  pthread_mutex_lock(&events_lock);
  HASH_FIND(hh, events, &k_prev, sizeof(uint64_t), e_prev);
  HASH_FIND(hh, events, &key_init, sizeof(uint64_t), e);
  HASH_FIND(hh, events, &k_next, sizeof(uint64_t), e_next);

  e_mask = !(e_prev == NULL);
  e_mask |= !(e == NULL) << 1;
  e_mask |= !(e_next == NULL) << 2;

  if (!e_mask) {
    e_out = event_insert_locked(key_init);
    if (e_out) {
      *key = key_init;
    }
  }
  else if (e_mask == 0x1) {
    e_out = e_prev;
    *key = k_prev;
  }
  else if (e_mask == 0x4) {
    e_out = e_next;
    *key = k_next;
  }
  else if (e_mask == 0x2) {
    e_out = e;
    *key = key_init;
  }
  else {
    printf("# warning, found multiple keys. Key, mask: %lu, %i\n",
           (unsigned long)key_init, e_mask);
    e_out = NULL;
  }
  pthread_mutex_unlock(&events_lock);

  if (!e_out) {
    return NULL;
  }
  pthread_mutex_lock(&e_out->lock);
  return e_out;
}

Event* event_create(uint64_t key_init) {
  uint64_t key;
  return event_acquire(key_init, &key);
}

Event* event_at(uint64_t key) {
  Event* e;
  pthread_mutex_lock(&events_lock);
  HASH_FIND(hh, events, &key, sizeof(uint64_t), e);
  pthread_mutex_unlock(&events_lock);
  return e;
}

void event_push(uint64_t key, Event* e) {
  pthread_mutex_lock(&events_lock);
  HASH_ADD(hh, events, id, sizeof(uint64_t), e);
  pthread_mutex_unlock(&events_lock);
}

Event* event_pop(uint64_t key) {
  Event* e = event_at(key);
  if (e) {
    pthread_mutex_lock(&events_lock);
    HASH_DEL(events, e);
    pthread_mutex_unlock(&events_lock);
  }
  return e;
}

void event_list() {
  for (Event* e=events; e!=NULL; e=e->hh.next) {
    printf("Event: %li\n", e->id);
  }
}

unsigned int event_count() {
  return HASH_COUNT(events);
}

uint8_t event_ready(Event* s) {
  uint8_t ready;

  if (!s) {
    return false;
  }

  pthread_mutex_lock(&s->lock);
  ready = ((s->ptb_status || !config->ptb_exists) &&
           (s->caen_status & config->dig_mask) == config->dig_mask &&
           (s->muon_status || !config->muon_exists));
  pthread_mutex_unlock(&s->lock);
  return ready;
}

/** Runs. */

void accept_run_start(char* data) {
  RunStart* rs = (RunStart*) (data+4);
  rs->first_event_id /= config->evb_slice;
  record_push(&headers, rs->first_event_id, RUN_START, (void*)rs);
}

void accept_run_end(char* data) {
  RunEnd* re = (RunEnd*) (data+4);
  int8_t digid = digid_from_name(re->last_board_name);
  re->last_key = daq_key(re->last_event_id - offsets.caen[digid], NULL);
  record_push(&headers, re->last_key, RUN_END, (void*)re);
}

/** Output records. */

void record_push(Record** rec, uint64_t key, RecordType type, void* data) {
  Record* r = (Record*) malloc(sizeof(Record));
  r->id = key;
  r->type = type;
  r->data = data;
  pthread_mutex_lock(&record_lock);
  HASH_ADD(hh, *rec, id, sizeof(uint64_t), r);
  pthread_mutex_unlock(&record_lock);
}

Record* record_at(Record** rec, uint64_t key) {
  Record* r;
  pthread_mutex_lock(&record_lock);
  HASH_FIND(hh, *rec, &key, sizeof(uint64_t), r);
  pthread_mutex_unlock(&record_lock);
  return r;
}

Record* record_pop(Record** rec, uint64_t key) {
  Record* r = NULL;
  pthread_mutex_lock(&record_lock);
  HASH_FIND(hh, *rec, &key, sizeof(uint64_t), r);
  if (r) HASH_DEL(*rec, r);
  pthread_mutex_unlock(&record_lock);
  return r;
}

unsigned int record_count(Record** rec) {
  pthread_mutex_lock(&record_lock);
  unsigned int count = HASH_COUNT(*rec);
  pthread_mutex_unlock(&record_lock);
  return count;
}

int64_t record_by_id(const Record* a, const Record* b) {
  return (a->id - b->id);
}

uint64_t record_next(Record** rec) {
  if (record_count(rec) == 0) return -1;
  pthread_mutex_lock(&record_lock);
  HASH_SORT(*rec, record_by_id);
  pthread_mutex_unlock(&record_lock);
  return (*rec)->id;
}

