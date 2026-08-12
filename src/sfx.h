/* Sound effects for SkyRoads SMS.
 *
 * The road video already spends most of VBlank uploading tiles, so the
 * audio has to be nearly free. Instead of running a tracker we drive the
 * SN76489 directly:
 *
 *   ch0  engine   -- continuous tone, pitch follows ship speed
 *   ch1  events   -- jump / land chirps and the level-complete arpeggio
 *   ch3  noise    -- crash and fall
 *
 * Each effect is a tiny state machine ticked once per frame from the
 * VBlank handler, so the cost is a handful of OUT instructions.
 */
#ifndef SFX_H
#define SFX_H

#define SFX_NONE     0
#define SFX_JUMP     1
#define SFX_CRASH    2
#define SFX_FALL     3
#define SFX_FINISH   4
#define SFX_LAND     5

void sfx_init(void);
void sfx_start(unsigned char id);
void sfx_engine(unsigned char speed_step);   /* 0..15, pitch of the drive */
void sfx_engine_off(void);
void sfx_frame(void);                        /* call once per frame */

#endif
