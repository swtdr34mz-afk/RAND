/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 swtdr34mz (RAND) */
/* RAND – prüft den MIDI-Sync: eine Clock von außen (z.B. Ableton), mit ihrem eigenen Tempo und etwas Zittern,
 * zehn Minuten lang. Gemessen wird, wie weit jeder Step von dem Zeitpunkt abliegt, an dem er laut Clock kommen soll
 * (plus der festen Verzögerung RND_SYNC_LAG). Ohne Einrasten driftet das weg; mit soll es bei wenigen Samples bleiben.
 *   cc -O2 -Idsp dsp/rand_core.c tools/synccheck.c -lm -o synccheck && ./synccheck */
#include "rand_core.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define SR 44100.0
#define BLOCK 128

static double run(double bpm, int clock_idx, double minutes, double jitter_ms, int *steps_out)
{
    static rnd_engine e;
    static float l[BLOCK], r[BLOCK];
    double pulse_len = SR * 60.0 / (bpm * 24.0), next_pulse = 1000.0, t = 0.0, worst = 0.0;
    double mult = RND_CLOCK_MULT[clock_idx], first_pulse_t = 0.0;
    long pulses = 0, steps = 0;
    int last_cur = -2;
    rnd_init(&e, (float)SR);
    rnd_set(&e, RP_CLOCK, (float)clock_idx / 10.0f);
    rnd_set(&e, RP_TEMPO, 0.5f);         /* die eigene Uhr absichtlich auf einem anderen Tempo (160) */
    rnd_midi_start(&e);
    srand(7);
    while (t < minutes * 60.0 * SR) {
        int k;
        /* die Impulse, die im letzten Block angekommen sind, jetzt (am Blockanfang) mit ihrem Alter */
        while (next_pulse < t) {
            double jit = ((double)rand() / RAND_MAX - 0.5) * 2.0 * jitter_ms * SR / 1000.0;
            double arr = next_pulse + jit;
            if (arr > t)
                arr = t;
            if (pulses == 0)
                first_pulse_t = next_pulse;
            rnd_midi_clock(&e, (float)(t - arr));
            pulses++;
            next_pulse += pulse_len;
        }
        for (k = 0; k < BLOCK; k++) {    /* Sample für Sample, damit jeder Step-Beginn genau sichtbar ist */
            int cur;
            rnd_render(&e, l, r, 1);
            cur = rnd_step_now(&e);
            if (cur != last_cur && cur >= 0) {
                double started = t + k;
                double ideal = first_pulse_t + (double)steps * (6.0 / mult) * pulse_len + RND_SYNC_LAG;
                double err = fabs(started - ideal);
                if (steps > 4 && err > worst)
                    worst = err;
                steps += 1;
            }
            last_cur = cur;
        }
        t += BLOCK;
    }
    *steps_out = (int)steps;
    return worst;
}

int main(void)
{
    static const int IDX[] = {1, 2, 3, 5};   /* /2, x1, x2, x4 */
    static const double BPM[] = {120.0, 127.3, 174.0};
    int i, j;
    for (j = 0; j < 3; j++)
        for (i = 0; i < 4; i++) {
            int steps;
            double w = run(BPM[j], IDX[i], 2.0, 1.0, &steps);
            printf("Clock %6.1f BPM, CLOCK %-4s: %6d Steps in 2 min, größte Abweichung %5.2f ms\n", BPM[j],
                   RND_CLOCK_NAME[IDX[i]], steps, w * 1000.0 / SR);
        }
    return 0;
}
