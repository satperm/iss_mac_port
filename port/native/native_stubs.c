/* CPU-only native build: the GPU library and probe.c helpers are not linked. LOCAL ONLY. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define Z(name) long name(void) { return 0; }
Z(iss_karma_binding_poll) Z(iss_karma_profile_capture_pending) Z(iss_karma_profile_capture) Z(iss_karma_purchase_load)
Z(iss_karma_purchase_save) Z(iss_karma_save_close) Z(iss_karma_save_open) Z(iss_karma_save_part) Z(iss_karma_shard_load)
Z(iss_karma_shard_save) Z(iss_karma_snapshot_load) Z(iss_karma_snapshot_save)





void runtime_restart(void) { fprintf(stderr, "STOP: native: restart requested\n"); exit(40); }
