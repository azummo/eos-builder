#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <jemalloc/jemalloc.h>
#include <evb/config.h>
#include <evb/listener.h>
#include <evb/shipper.h>
#include <evb/monitor.h>
#include <evb/ds.h>

/**
 * Event Builder for Eos, C edition
 *
 * Enqueues incoming raw data in hash table buffers, and
 * writes out to disk and/or a socket as events are finished.
 *
 * Andy Mastbaum (mastbaum@physics.rutgers.edu), March 2024
 * Andy Mastbaum (mastbaum@hep.upenn.edu), June 2011
 */ 

Config* config = NULL;
Event* events = NULL;
Record* records = NULL;
Record* headers = NULL;
pthread_mutex_t record_lock;
pthread_mutex_t events_lock;

static sigset_t evb_sigint_set;

static void* evb_sigwait_thread(void* arg) {
  (void)arg;
  for (;;) {
    int sig = 0;
    int err = sigwait(&evb_sigint_set, &sig);
    if (err != 0) {
      fprintf(stderr, "sigwait: %s\n", strerror(err));
      continue;
    }
    if (sig == SIGINT) {
      printf("\nCaught SIGINT, stopping shipper and flushing HDF5...\n");
      fflush(stdout);
      evb_shutdown_requested = 1;
      pthread_join(evb_shipper_thread, NULL);
      shipper_close_hdf5_for_shutdown();
      close_sockets();
      exit(0);
    }
  }
  return NULL;
}

int main(int argc, char* argv[]) {
    printf("* eos-builder\n");

    if(argc != 2) {
        printf("Usage: %s <config.json>\n", argv[0]);
        exit(1);
    }
    else {
      config = config_parse(argv[1]);
      config_print(config);
    }

    pthread_mutex_init(&record_lock, NULL);
    pthread_mutex_init(&events_lock, NULL);

    sigemptyset(&evb_sigint_set);
    sigaddset(&evb_sigint_set, SIGINT);
    if (pthread_sigmask(SIG_BLOCK, &evb_sigint_set, NULL) != 0) {
      perror("pthread_sigmask(SIGINT)");
      exit(1);
    }

    pthread_t tsigwait;
    if (pthread_create(&tsigwait, NULL, evb_sigwait_thread, NULL) != 0) {
      perror("pthread_create(sigwait)");
      exit(1);
    }
    pthread_detach(tsigwait);

    // fake RunStart for testing
    RunStart* rhdr = (RunStart*) malloc(sizeof(RunStart));
    rhdr->type = RUN_START;
    rhdr->run_number = 0;
    sprintf(rhdr->outdir, config->output_dir);
    record_push(&headers, 0, RUN_START, rhdr);

    // launch listener (input), shipper (output), monitor threads
    pthread_t tlistener;
    pthread_create(&tlistener, NULL, listener, (void*)&config->evb_port);
    pthread_create(&evb_shipper_thread, NULL, shipper, NULL);
    pthread_t tmonitor;
    pthread_create(&tmonitor, NULL, monitor, NULL);

    // wait for threads to join before exiting
    pthread_join(tlistener, NULL);
    pthread_join(evb_shipper_thread, NULL);
    pthread_join(tmonitor, NULL);

    return 0;
}

