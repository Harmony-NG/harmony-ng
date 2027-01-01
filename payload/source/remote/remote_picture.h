#ifndef HARMONY_REMOTE_PICTURE_H
#define HARMONY_REMOTE_PICTURE_H

/* Pictures from the Hub (RF_BLOB_KIND_PICTURE): a camera's video (MPEG-1), or a single
 * snapshot (JPEG), shown full screen. The first one turns the screen on. Back or a touch closes
 * the view (other keys still act), and the Hub learns it from the answer to its next picture (RF_BLOB_CLOSED); without a new
 * picture it closes by itself. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void remote_picture_init(void);
/* A picture is in front: it owns the screen (render_frame draws it) */
bool remote_picture_active(void);
/* Draws it into g_backbuffer (render_frame, under the render lock) */
void remote_picture_draw(void);
/* Closes the view for the user; true when there was one (the key or touch does nothing else then) */
bool remote_picture_close(void);
/* A picture of a multicast stream (remote_mcast.h). It waits while one is decoded; false: in place of one that waited */
bool remote_picture_put(const uint8_t *data, size_t len);
/* The user closed the view, and the stream may still go on */
bool remote_picture_refused(void);
/* Main loop: the view ends when no picture came for a while */
void remote_picture_tick(void);

#endif
