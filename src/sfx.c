/* PSG sound effects -- see sfx.h for the channel plan.
 *
 * Writes go straight to the SN76489 latch port (0x7f):
 *   1cctdddd  latch: cc=channel, t=1 volume / t=0 tone, dddd = low 4 bits
 *   0-dddddd  data:  high 6 bits of a tone value
 * Volume is an ATTENUATION: 0 = loudest, 15 = silent.
 */
#include "sfx.h"

__sfr __at 0x7F PSG_PORT;

#define ATT(ch, v)   PSG_PORT = (unsigned char)(0x90 | ((ch) << 5) | (v))
#define TONE(ch, n)  do {                                                  \
        PSG_PORT = (unsigned char)(0x80 | ((ch) << 5) | ((n) & 0x0f));     \
        PSG_PORT = (unsigned char)(((n) >> 4) & 0x3f);                     \
    } while (0)

static unsigned char cur;        /* effect playing on ch1/ch3 */
static unsigned char ctr;        /* frames remaining */
static unsigned char step;
static unsigned char eng_att;    /* current engine attenuation */

void sfx_init(void)
{
    ATT(0, 15);
    ATT(1, 15);
    ATT(2, 15);
    ATT(3, 15);
    cur = SFX_NONE;
    ctr = 0;
    eng_att = 15;
}

/* Engine: a low tone whose period shortens as the ship speeds up. Kept
 * quiet (attenuation 11) so the effects stay audible over it. */
void sfx_engine(unsigned char speed_step)
{
    unsigned int n;
    if (speed_step > 15) speed_step = 15;
    n = (unsigned int)(0x3f0 - ((unsigned int)speed_step * 0x28));
    TONE(0, n);
    if (eng_att != 11) { eng_att = 11; ATT(0, 11); }
}

void sfx_engine_off(void)
{
    if (eng_att != 15) { eng_att = 15; ATT(0, 15); }
}

void sfx_start(unsigned char id)
{
    /* crash/fall outrank a chirp already playing */
    if (cur != SFX_NONE && id != SFX_CRASH && id != SFX_FALL &&
        (cur == SFX_CRASH || cur == SFX_FALL))
        return;
    cur = id;
    step = 0;
    switch (id) {
    case SFX_JUMP:   ctr = 10; TONE(1, 0x1c0); ATT(1, 4); break;
    case SFX_LAND:   ctr = 6;  TONE(1, 0x300); ATT(1, 6); break;
    case SFX_FINISH: ctr = 30; TONE(1, 0x1a0); ATT(1, 2); break;
    case SFX_CRASH:
        ctr = 28;
        PSG_PORT = 0xE7;              /* noise: white, lowest rate */
        ATT(3, 0);
        break;
    case SFX_FALL:
        ctr = 34;
        PSG_PORT = 0xE6;              /* noise: white, mid rate */
        ATT(3, 3);
        break;
    default:
        cur = SFX_NONE;
        break;
    }
}

void sfx_frame(void)
{
    if (cur == SFX_NONE) return;
    if (ctr == 0) {
        ATT(1, 15);
        ATT(3, 15);
        cur = SFX_NONE;
        return;
    }
    ctr--;
    step++;
    switch (cur) {
    case SFX_JUMP:                    /* quick upward chirp */
        TONE(1, (unsigned int)(0x1c0 - (unsigned int)step * 0x18));
        ATT(1, (unsigned char)(4 + (step >> 1)));
        break;
    case SFX_LAND:
        TONE(1, (unsigned int)(0x300 + (unsigned int)step * 0x20));
        ATT(1, (unsigned char)(6 + step));
        break;
    case SFX_FINISH: {                /* three-note rising arpeggio */
        static const unsigned int arp[3] = { 0x1a0, 0x14c, 0x116 };
        TONE(1, arp[(step / 10) % 3]);
        ATT(1, (unsigned char)(2 + (step >> 3)));
        break;
    }
    case SFX_CRASH:
        ATT(3, (unsigned char)(step >> 1));
        break;
    case SFX_FALL:                    /* descending whistle + noise wash */
        TONE(1, (unsigned int)(0x120 + (unsigned int)step * 0x18));
        ATT(1, (unsigned char)(4 + (step >> 2)));
        ATT(3, (unsigned char)(3 + (step >> 2)));
        break;
    default:
        break;
    }
}
