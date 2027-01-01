#ifndef REMOTE_MCAST_H
#define REMOTE_MCAST_H

/* Video that the Hub sends to several remotes at once (RF_MSG_MCAST_VIDEO, rf_proto.h). The radio with the
 * changed firmware (tools/cc2544/fast_v72.asm, mlisten) listens on the channel and address that the Hub
 * names, without ACKs: a picture with a part missing is left out. Each picture stands alone (an I picture). */

#include <stdbool.h>
#include <stdint.h>

#include "rf_proto.h"

/* The Hub's RF_MSG_MCAST_VIDEO (the receive thread) */
void remote_mcast_start(const rf_frame_t *f);
/* The 61 bytes of a large frame; false: none of these, or nothing listens */
bool remote_mcast_data(const uint8_t *data);
/* The radio listens: the Hub sends its state in the stream, and each frame that the remote sends costs a picture */
bool remote_mcast_listens(void);
/* Main loop: the radio goes back when the user closed the picture, when no frame came for a while, and
 * when something else needs it */
void remote_mcast_tick(uint64_t now_ms);
/* At the start: a remote_ui that was stopped left the radio listening */
void remote_mcast_init(void);

#endif
