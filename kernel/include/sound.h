#ifndef THREADOS_SOUND_H
#define THREADOS_SOUND_H

#include <stdint.h>
#include "hda.h"

/* Where the sound goes: the codec (kernel/hda.c), or headphones while
 * paired ones are connected (kernel/bt.c, A2DP). The sound calls, the
 * shell and the desktop ask here and not either of them, so a program
 * plays the same way to both and never knows which it is.
 *
 * The choice is made when a stream begins: one that began on the
 * speaker stays there to its end, and the next goes to the headphones.
 * The calls mean what hda.h says they mean; loudness is one setting
 * for both (hda.c keeps it), applied by the codec's amplifier on the
 * speaker and to the samples on their way to headphones.
 */

int sound_present(void);
int sound_begin(void);
int sound_owned(void);
int sound_write(const int16_t *samples, uint32_t frames);
int sound_end(void);
void sound_abort(int task_id);
int sound_who(void);
void sound_levels(uint8_t out[HDA_LEVELS]);
int sound_beep(uint32_t hz, uint32_t ms);
/* Where it is playing now, for a person: "speaker" or the headphones'
   name */
const char *sound_where(void);

#endif
