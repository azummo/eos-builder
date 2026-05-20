#include <assert.h>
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
#include <evb/writer.h>
#include <evb/version.h>

extern Config* config;
extern Event* events;
extern Record* records;
extern Record* headers;
extern pthread_mutex_t record_lock;

uint32_t bytes_written;
double file_gigabytes_written;
uint32_t events_written;

int ninactive;

volatile sig_atomic_t evb_shutdown_requested = 0;
pthread_t evb_shipper_thread;

static pthread_mutex_t hdf5_out_mutex = PTHREAD_MUTEX_INITIALIZER;

char fileid[250] = "";
char filename[270] = "";
Hdf5Writer* hdf5_out = NULL;

RunStart rs;
RunEnd re;

void shipper_close_hdf5_for_shutdown(void) {
  pthread_mutex_lock(&hdf5_out_mutex);
  if (hdf5_out) {
    printf("Flushing and closing HDF5 output...\n");
    fflush(stdout);
    hdf5_writer_close(hdf5_out);
    hdf5_out = NULL;
  }
  pthread_mutex_unlock(&hdf5_out_mutex);
}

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

void* shipper(void* ptr) {
  //int run_id = -1;
  //int start_key = 0;

  //sprintf(filename, "run_%i.cdab", 0);
  //printf("> Run %i, key %i => %s\n", run_id, start_key, filename);
  //outfile = fopen(filename, "wb+");

  // Connect to a monitor (optional; continue without it if unavailable)
  struct addrinfo hints, *res;
  int sockfd = -1;
  if (strcmp(config->monitor_address, "") != 0) {
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char portno[50];
    snprintf(portno, 50, "%i", config->monitor_port);
    int gai = getaddrinfo(config->monitor_address, portno, &hints, &res);
    if (gai != 0) {
      printf("# warning: monitor unavailable (%s:%i): %s\n",
             config->monitor_address, config->monitor_port,
             gai_strerror(gai));
    }
    else {
      sockfd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
      if (sockfd == -1) {
        perror("# warning: monitor socket");
      }
      else {
        int r = connect(sockfd, res->ai_addr, res->ai_addrlen);
        if (r == -1) {
          perror("# warning: monitor connect");
          close(sockfd);
          sockfd = -1;
        }
        else {
          printf("* connected to monitor %s:%i\n",
                 config->monitor_address, config->monitor_port);
        }
      }
      freeaddrinfo(res);
    }
  }

  int run_number = 0;
  int subrun_number = 0;
  Record* r;
  bool end_run = false;
  uint64_t h_key = -1;
  uint64_t e_key = -1;

  while (!evb_shutdown_requested) {
    if(!end_run) h_key = record_next(&headers);
    e_key = record_next(&records);

    // Handle run start/stop
    if (h_key != -1) {
      if(!end_run) r = record_pop(&headers, h_key);

      if (r && r->type == RUN_START && h_key <= e_key) {
        RunStart* run_start = (RunStart*) r->data;
        rs = *run_start;
        rs.version_major = VERSION_MAJOR;
        rs.version_minor = VERSION_MINOR;
        rs.version_patch = VERSION_PATCH;
        run_number = rs.run_number;
        subrun_number = 0;

        pthread_mutex_lock(&hdf5_out_mutex);
        if (hdf5_out) {
          printf("# new run %i started with run active.\n", run_number);
          hdf5_writer_close(hdf5_out);
          hdf5_out = NULL;
        }
        pthread_mutex_unlock(&hdf5_out_mutex);
        struct stat sb;
        if (stat(rs.outdir, &sb) == 0 && S_ISDIR(sb.st_mode)){
          sprintf(fileid, "%seos_run_%06i", rs.outdir, run_number);
        }
	else {
          printf("Output directory %s does not exist\n", rs.outdir);
	  printf("Outputting to current directory\n");
          sprintf(fileid, "eos_run_%06i", run_number);
        }
        sprintf(filename, "%s_%03i.hdf5", fileid, subrun_number);
        printf("> Start run %i, key %li => %s\n", run_number, h_key, filename);
        pthread_mutex_lock(&hdf5_out_mutex);
        hdf5_out = hdf5_writer_open(filename, &rs);
        if (!hdf5_out) {
          printf("# error: could not open HDF5 writer for %s\n", filename);
        }
        pthread_mutex_unlock(&hdf5_out_mutex);
      }
      else if (r && r->type == RUN_END && h_key >= e_key) {
        end_run = true;
      }
      else if (r && r->type == RUN_END && (h_key < e_key || e_key == -1)) {
        RunEnd* run_end = (RunEnd*) r->data;
        re = *run_end;
        pthread_mutex_lock(&hdf5_out_mutex);
        if (hdf5_out) {
          printf("< End run %i, key %li => %s\n", run_number, h_key, filename);
          hdf5_writer_close(hdf5_out);
          hdf5_out = NULL;
          sprintf(filename,"NO RUN ACTIVE");
          printf("> Finished HDF5 subrun %i\n", subrun_number);
	  end_run = false;
        }
        pthread_mutex_unlock(&hdf5_out_mutex);
      }
    }

    if (e_key == -1) {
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

      if (!event_ready(e)) {
        printf("# write partial key %li (ptb %i, caen %i, muon %i)\n",
               e->id, e->ptb_status, e->caen_status, e->muon_status);
      }
      // else {
      //   printf("# writing full key %li (ptb %i, caen %i, muon %i)\n",
      //          e->id, e->ptb_status, e->caen_status, e->muon_status);
      // }

      pthread_mutex_lock(&hdf5_out_mutex);
      if (!hdf5_out) {
        pthread_mutex_unlock(&hdf5_out_mutex);
        ninactive++;
        free(e);
        continue;
      }

      hdf5_writer_append_event(hdf5_out, e);
      pthread_mutex_unlock(&hdf5_out_mutex);

      bytes_written += sizeof(Event) + sizeof(CDABHeader);
      file_gigabytes_written += (double)(sizeof(Event) + sizeof(CDABHeader))/1e9;
      events_written++;

      if (file_gigabytes_written > config->max_file_size) {
        pthread_mutex_lock(&hdf5_out_mutex);
        subrun_number++;
        sprintf(filename, "%s_%03i.hdf5", fileid, subrun_number);
        if (hdf5_out) {
          hdf5_writer_close(hdf5_out);
          hdf5_out = NULL;
        }
        hdf5_out = hdf5_writer_open(filename, &rs);
        if (!hdf5_out) {
          printf("# error: could not open HDF5 writer for %s\n", filename);
        }
        printf("> Start subrun %i => %s\n", subrun_number, filename);
        file_gigabytes_written = 0;
        pthread_mutex_unlock(&hdf5_out_mutex);
      }

      if (sockfd > -1) {
        CDABHeader cdh;
        cdh.record_type = DETECTOR_EVENT;
        cdh.size = sizeof(Event);
        send_all(sockfd, (char*) &cdh, sizeof(CDABHeader));
        send_all(sockfd, (char*) e, sizeof(Event));
      }

      free(e);
    }

    else {
      printf("# popped unknown record type %i\n", r->type);
    }
  }
  return NULL;
}

