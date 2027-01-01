#ifndef HARMONY_RF_MCAST_H
#define HARMONY_RF_MCAST_H

/* One video picture for several screen remotes. Remotes that report RF_CAP13_MCAST get it at the same
 * time, by multicast from a dongle that can (rf_radio_mcast()): without ACKs, so a remote that misses a part shows
 * the next picture instead. The others get a copy each (rf_blob_send()). */

#include <stddef.h>
#include <stdint.h>

#include "rf_blob.h"

/* data to the n slots, in calls from one thread at a time. *shown: bit slot - 1 of the remotes that
 * got it, *closed: of those whose user closed the view. Those get no more until no call came for
 * RF_MCAST_END_MS. Blocks for the time on the air. */
rf_blob_result_t rf_mcast_picture(FILE *f, uint32_t size, const uint8_t *slots, int n, uint8_t *shown,
                                  uint8_t *closed, char *err, size_t err_sz);

/* A remote's RF_MSG_MCAST_VIDEO (the receive thread) */
void rf_mcast_note(uint8_t slot, const uint8_t *payload);

#endif
