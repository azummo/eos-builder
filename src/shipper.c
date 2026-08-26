#include <assert.h>
#include <stdbool.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <netdb.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <limits.h>
#include <unistd.h>
#include <uuid/uuid.h>
#include <jemalloc/jemalloc.h>
#include <evb/config.h>
#include <evb/shipper.h>
#include <evb/ds.h>
#include <evb/version.h>

extern Config* config;
extern Event* events;
extern Record* records;
extern Record* headers;
extern pthread_mutex_t record_lock;

uint32_t bytes_written;
uint32_t events_written;

int ninactive;

void handler(int signal);

char fileid[250] = "";
char filename[700] = "";  // Status line: may name both open files

/**
 * @struct Subrun
 *
 * One open output file and the range of keys it accepts.
 */
typedef struct {
  FILE* fp;  //!< Open file handle, or NULL if not in use
  char name[300];  //!< File name
  int subrun;  //!< Subrun number
  uint64_t low_key;  //!< Lowest key belonging to this subrun
  uint64_t high_key;  //!< Highest key written to this file so far
  double filesize_gb;  //!< Data written to this file in GB
  struct timespec superseded;  //!< When the file became prev
} Subrun;

Subrun cur;  //!< Current subrun, accepts keys >= cur.low_key
Subrun prev;  //!< Previous subrun, accepting keys < cur.low_key

int nstraggler;  //!< Events written to the wrong subrun

RunStart rs;
RunEnd re;

void send_all(int socket_handle, char* data, int size) {
  int total = 0;
  int bytesleft = size;
  int n;

  while (total < size) {
    n = send(socket_handle, data+total, bytesleft, 0);
    if (n == -1) {
      perror("ERROR: send_all");
      break;
    }
    total += n;
    bytesleft -= n;
  }

  assert(total == size);
}

void *convert_function(void *arg) {
    char *command = (char *)arg;
    system(command);
    free(command);
    return NULL;
}

void convert_cdab(char* fileid, int last_subrun_number) {
 pthread_t convert_thread_id;
 char* command = (char*) malloc(600);
 snprintf(command, 600, "%s %s_%03i.cdab %s_%03i.hdf5", config->converter,
          fileid, last_subrun_number, fileid, last_subrun_number);
 int result = pthread_create(&convert_thread_id, NULL, convert_function, command);
 if (result != 0) {
   perror("pthread_create failed");
   free(command);
   return;
 }
  pthread_detach(convert_thread_id);
}

// Print all open files in the status line
void subrun_status() {
  if (prev.fp) snprintf(filename, sizeof(filename), "%s (+%s)", cur.name, prev.name);
  else if (cur.fp) snprintf(filename, sizeof(filename), "%s", cur.name);
  else snprintf(filename, sizeof(filename), "NO RUN ACTIVE");
}

// Open a subrun file and write its RunStart header
void subrun_open(Subrun* s, int subrun_number, uint64_t low_key) {
  memset(s, 0, sizeof(Subrun));
  s->subrun = subrun_number;
  s->low_key = low_key;
  snprintf(s->name, sizeof(s->name), "%s_%03i.cdab", fileid, subrun_number);
  s->fp = fopen(s->name, "wb+");
  if (!s->fp) {
    perror("ERROR: could not open subrun file");
    return;
  }

  CDABHeader cdh;
  cdh.record_type = RUN_START;
  cdh.size = sizeof(RunStart);
  fwrite(&cdh, sizeof(CDABHeader), 1, s->fp);
  fwrite(&rs, sizeof(RunStart), 1, s->fp);
  subrun_status();
}

// Close a subrun file and hand it to the converter
void subrun_close(Subrun* s) {
  if (!s->fp) return;
  fclose(s->fp);
  printf("> Processing subrun %i\n", s->subrun);
  convert_cdab(fileid, s->subrun);
  memset(s, 0, sizeof(Subrun));
  subrun_status();
}

// Checks if it is no longer possible for more events to arrive
bool keys_drained(struct timespec since, uint64_t boundary) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  // Wait until the hold period has expired
  if (timediff(since, now) < config->subrun_hold) return false;
  // Check for remaining events in the queue
  if (event_min_key() < boundary) return false;
  // Check for remaining events in the record hash table
  uint64_t rk = record_next(&records);
  if (rk != NO_KEY && rk < boundary) return false;
  return true;
}

// Retire the previous subrun once all events have been written
void subrun_retire() {
  if (!prev.fp) return;
  if (!keys_drained(prev.superseded, cur.low_key)) return;
  printf("< Closed subrun %i => %s\n", prev.subrun, prev.name);
  subrun_close(&prev);
}

// Flush every open output file (for SIGINT)
void shipper_close_all() {
  if (prev.fp) fclose(prev.fp);
  if (cur.fp) fclose(cur.fp);
  memset(&prev, 0, sizeof(Subrun));
  memset(&cur, 0, sizeof(Subrun));
  subrun_status();
}

void* shipper(void* ptr) {
  memset(&cur, 0, sizeof(Subrun));
  memset(&prev, 0, sizeof(Subrun));
  subrun_status();

  // Connect to a monitor
  struct addrinfo hints, *res;
  int sockfd = -1;
  if (strcmp(config->monitor_address, "") != 0) {
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char portno[50];
    snprintf(portno, 50, "%i", config->monitor_port);
    assert(getaddrinfo(config->monitor_address, portno, &hints, &res) == 0);
    sockfd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    assert(sockfd != -1);
    int r = connect(sockfd, res->ai_addr, res->ai_addrlen);
    if (r == -1) {
      printf("# error connecting to monitor %s:%i\n",
             config->monitor_address, config->monitor_port);
    }
    assert(r != -1);
    printf("* connected to monitor %s:%i\n",
           config->monitor_address, config->monitor_port);
  }

  signal(SIGINT, &handler);
  int run_number = 0;
  Record* r;
  bool end_run = false;
  bool end_run_held = false;
  struct timespec end_run_seen;
  uint64_t h_key = NO_KEY;
  uint64_t e_key = NO_KEY;

  while (1) {
    // Always check if the subrun can be retired, even if no new events have arrived
    subrun_retire();

    if(!end_run) h_key = record_next(&headers);
    e_key = record_next(&records);

    // Handle run start/stop
    if (h_key != NO_KEY) {
      if(!end_run) r = record_pop(&headers, h_key);

      if (r && r->type == RUN_START && h_key <= e_key) {
        RunStart* run_start = (RunStart*) r->data;
        rs = *run_start;
        rs.version_major = VERSION_MAJOR;
        rs.version_minor = VERSION_MINOR;
        rs.version_patch = VERSION_PATCH;
        run_number = rs.run_number;

        if (cur.fp || prev.fp) {
          // The RUN_START header arrived before the previous run ended
          // We are forced to close the previous subruns and write the
          // remaining events into the new run with a warning.
          unsigned int queued = record_count(&records) + event_count();
          printf("# new run %i started with run active: %u queued events "
                 "will be written to run %i\n",
                 run_number, queued, run_number);
          // Close and process the previous subruns
          subrun_close(&prev);
          subrun_close(&cur);
        }
        struct stat sb;
        if (stat(rs.outdir, &sb) == 0 && S_ISDIR(sb.st_mode)){
          snprintf(fileid, sizeof(fileid), "%seos_run_%06i", rs.outdir, run_number);
        }
        else {
          printf("Output directory %s does not exist\n", rs.outdir);
          printf("Outputting to current directory\n");
          snprintf(fileid, sizeof(fileid), "eos_run_%06i", run_number);
        }
        subrun_open(&cur, 0, 0);
        printf("> Start run %i, key %li => %s\n", run_number, h_key, cur.name);
      }
      else if (r && r->type == RUN_END && h_key >= e_key) {
        end_run = true;
      }
      else if (r && r->type == RUN_END && (h_key < e_key || e_key == NO_KEY)) {
        if (cur.fp) {
          // Hold the final file open for the same hold period a subrun rollover gets
          if (!end_run_held) {
            // Save the RunEnd header to write out to the file last
            re = *(RunEnd*) r->data;
            clock_gettime(CLOCK_MONOTONIC, &end_run_seen);
            end_run_held = true;
            end_run = true;
            printf("< End run %i, key %li, holding %s for %0.1f s\n",
                   run_number, h_key, cur.name, config->subrun_hold);
          }

          struct timespec now;
          clock_gettime(CLOCK_MONOTONIC, &now);
          // Close file after extended hold period, even if data is still arriving
          bool overdue = timediff(end_run_seen, now) > 4 * config->subrun_hold;
          if (overdue) {
            printf("# run %i still receiving data %0.1f s after run end, "
                   "closing anyway\n", run_number, timediff(end_run_seen, now));
          }

          if (overdue || keys_drained(end_run_seen, NO_KEY)) {
            CDABHeader cdh;
            cdh.record_type = RUN_END;
            cdh.size = sizeof(RunEnd);
            fwrite(&cdh, sizeof(CDABHeader), 1, cur.fp);
            fwrite(&re, sizeof(RunEnd), 1, cur.fp);

            printf("< End run %i, key %li => %s\n", run_number, h_key, cur.name);
            subrun_close(&prev);
            subrun_close(&cur);
            end_run = false;
            end_run_held = false;
          }
        }
      }
    }

    if (e_key == NO_KEY) {
      usleep(100);
      continue;
    }

    Record* r = record_pop(&records, e_key);

    if (!r) {
      printf("popped null Record pointer!? key=%li\n", e_key);
      continue;
    }

    if (r->type == DETECTOR_EVENT) {
      Event* e = event_pop(e_key);

      if (!e) {
        printf("popped null Event pointer!? key=%li\n", e_key);
        continue;
      }

      if (!cur.fp) {
        ninactive++;
        free(e);
        continue;
      }

      if (!event_ready(e)) {
        printf("# write partial key %li (ptb %i, caen %i, muon %i)\n",
               e->id, e->ptb_status, e->caen_status, e->muon_status);
      }
      else {
        printf("# writing full key %li (ptb %i, caen %i, muon %i)\n",
               e->id, e->ptb_status, e->caen_status, e->muon_status);
      }

      CDABHeader cdh;
      cdh.record_type = DETECTOR_EVENT;
      cdh.size = sizeof(Event);

      // Route each event to the correct subrun file
      Subrun* dest = (prev.fp && e->id < cur.low_key) ? &prev : &cur;
      if (e->id < dest->low_key) {
        // The subrun this key belongs to has already been written out.
        // Write it to the current subrun, and print a warning.
        nstraggler++;
        printf("# straggler key %li below subrun %i start %li. Increase "
               "builder.subrun_hold, or builder.max_file_size\n",
               e->id, dest->subrun, dest->low_key);
      }

      fwrite(&cdh, sizeof(CDABHeader), 1, dest->fp);
      fwrite(e, sizeof(Event), 1, dest->fp);
      if (e->id > dest->high_key) dest->high_key = e->id;
      dest->filesize_gb += (double)(sizeof(Event) + sizeof(CDABHeader))/1e9;
      bytes_written += sizeof(Event) + sizeof(CDABHeader);
      events_written++;

      if (sockfd > -1) {
        send_all(sockfd, (char*) &cdh, sizeof(CDABHeader));
        send_all(sockfd, (char*) e, sizeof(Event));
      }

      free(e);

      if (cur.filesize_gb > config->max_file_size) {
        if (prev.fp) {
          printf("# subrun %i rolled over with subrun %i still draining\n",
                 cur.subrun, prev.subrun);
          subrun_close(&prev);
        }
        prev = cur;
        clock_gettime(CLOCK_MONOTONIC, &prev.superseded);
        subrun_open(&cur, prev.subrun + 1, prev.high_key + 1);
        printf("> Start subrun %i => %s (subrun %i draining, keys < %li)\n",
               cur.subrun, cur.name, prev.subrun, cur.low_key);
      }
    }

    else {
      printf("# popped unknown record type %i\n", r->type);
    }
  }
}

