/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 swtdr34mz (RAND) */
/* RAND – der 8-Step-Sequencer und die Schnittstelle. Teil von rand_core.c */

void rnd_init(rnd_engine *e, float sample_rate)
{
    int i;
    char *z = (char *)e;
    for (i = 0; i < (int)sizeof *e; i++)
        z[i] = 0;
    e->sr = sample_rate;
    voice_init(&e->v, sample_rate);
    for (i = 0; i < RP_COUNT; i++)
        e->p[i] = RND_PARAMS[i].def;
    for (i = 0; i < RND_STEPS; i++) {
        e->steps[i].pitch = 0.5f;
        e->steps[i].vel = 0.8f;
        e->steps[i].on = 1;
    }
    e->cur = -1;
    e->clock_override = -1;
}

void rnd_set(rnd_engine *e, int id, float norm)
{
    if (id < 0 || id >= RP_COUNT)
        return;
    e->p[id] = rnd_clamp(norm, 0.0f, 1.0f);
    if (id < RP_TEMPO) {
        e->v.p[id] = e->p[id];
        e->v.dirty = 1;
    }
}

float rnd_get(const rnd_engine *e, int id) { return id >= 0 && id < RP_COUNT ? e->p[id] : 0.0f; }

float rnd_bpm(const rnd_engine *e)
{
    if (e->ext && e->ext_bpm > 0.0f)
        return e->ext_bpm;
    return 40.0f + e->p[RP_TEMPO] * 240.0f;
}

int rnd_clock_index(const rnd_engine *e)
{
    int i = (int)(e->p[RP_CLOCK] * (RND_NCLOCK - 1) + 0.5f);
    return i < 0 ? 0 : i >= RND_NCLOCK ? RND_NCLOCK - 1 : i;
}

int rnd_length(const rnd_engine *e)
{
    int l = 1 + (int)(e->p[RP_LENGTH] * (RND_STEPS - 1) + 0.5f);
    return l < 1 ? 1 : l > RND_STEPS ? RND_STEPS : l;
}

static float samples_per_step(const rnd_engine *e)
{
    int ci = e->clock_override >= 0 ? e->clock_override : rnd_clock_index(e);
    float sps = rnd_bpm(e) / 60.0f * 4.0f * RND_CLOCK_MULT[ci], s;
    if (e->v.mod_blk[RD_TEMPO] != 0.0f)  /* Kabel auf TEMPO: bis 2 Oktaven schneller / langsamer */
        sps *= rnd_exp2(rnd_clamp(e->v.mod_blk[RD_TEMPO], -1.0f, 1.0f) * 2.0f);
    s = e->sr / sps;
    return s < 4.0f ? 4.0f : s;
}

void rnd_start(rnd_engine *e)
{
    e->running = 1;
    e->cur = -1;
    e->to_next = 0.0f;
    e->wait_clock = 0;
    e->locked = 0;
}
void rnd_stop(rnd_engine *e)
{
    e->running = 0;
    e->wait_clock = 0;
    e->cur = -1;
}
void rnd_continue(rnd_engine *e) { e->running = 1; }
int rnd_running(const rnd_engine *e) { return e->running; }
int rnd_step_now(const rnd_engine *e) { return e->running ? e->cur : -1; }
void rnd_clock_override(rnd_engine *e, int idx) { e->clock_override = idx < RND_NCLOCK ? idx : RND_NCLOCK - 1; }
float rnd_level(const rnd_engine *e) { return e->v.eg_a.level; }

void rnd_trigger(rnd_engine *e, float pitch, float vel) { voice_trigger(&e->v, pitch, vel); }

/* 24 Pulse pro Viertel. Das Tempo aus dem Abstand (mit den Zeitstempeln genau), und die Phase: an jedem Impuls, auf den
 * ein Step fällt, wird der Step auf ihn gelegt (RND_SYNC_LAG später, damit er nie zu früh kommen muss). Zwischen den
 * Impulsen (CLOCK x8 und mehr) laufen die Steps im gemessenen Tempo weiter. */
static int clock_m4(const rnd_engine *e)  /* Steps pro Viertel (x1 = 4 Sechzehntel) mal ... ganzzahlig: Mult * 4 */
{
    int ci = e->clock_override >= 0 ? e->clock_override : rnd_clock_index(e);
    return (int)(RND_CLOCK_MULT[ci] * 4.0f + 0.5f);
}

void rnd_midi_clock(rnd_engine *e, float ago)
{
    float target = rnd_clamp(RND_SYNC_LAG - ago, 0.0f, RND_SYNC_LAG);
    if (ago < 0.0f)
        ago = 0.0f;
    if (e->last_clock) {
        float d = (float)(e->counter - e->last_clock) + e->last_ago - ago;
        if (d > 0.0f && d < e->sr) {
            float b = e->sr * 60.0f / (d * 24.0f);
            if (b >= 20.0f && b <= 400.0f)
                e->ext_bpm = e->ext_bpm <= 0.0f ? b : e->ext_bpm * 0.8f + b * 0.2f;
        }
    }
    e->last_clock = e->counter ? e->counter : 1u;
    e->last_ago = ago;
    e->ext = 1;
    if (!e->running)
        return;
    {
        uint32_t m4 = (uint32_t)clock_m4(e), g = 24u, b = m4;
        while (b) {                      /* ggT(24, m4): alle 24/g Impulse fällt ein Step genau auf einen Impuls */
            uint32_t t = g % b;
            g = b;
            b = t;
        }
        if (e->wait_clock) {             /* der erste Impuls nach START: Step 1 */
            e->wait_clock = 0;
            e->cur = -1;
            e->pulse = 0;
        } else if ((e->pulse * m4) % 24u != 0u) {
            e->pulse++;
            return;
        }
        /* ein Impuls mit Step: was dazwischen frei laufen sollte und noch nicht kam, wird still nachgeholt (die Reihe
         * bleibt an ihrer Stelle), dann kommt dieser Step genau RND_SYNC_LAG nach dem Impuls, und die eigene Uhr darf
         * bis zum nächsten Impuls-Step m4/g Steps spielen (diesen eingeschlossen) */
        if (e->locked)
            while (e->left > 0) {
                e->cur = (e->cur + 1) % rnd_length(e);
                e->left--;
            }
        e->to_next = target;
        e->left = (int)(m4 / g);
        e->locked = 1;
    }
    e->pulse++;
}

void rnd_midi_start(rnd_engine *e)
{
    e->running = 1;
    e->cur = -1;
    e->pulse = 0;
    e->wait_clock = 1;
}

void rnd_midi_continue(rnd_engine *e)
{
    e->running = 1;
    e->wait_clock = 1;
}

static void advance(rnd_engine *e)
{
    const rnd_step *s;
    e->cur = (e->cur + 1) % rnd_length(e);
    s = &e->steps[e->cur];
    if (s->on && s->vel > 0.004f)       /* Velocity 0: der Step schweigt */
        voice_trigger(&e->v, s->pitch, s->vel);
}

void rnd_render(rnd_engine *e, float *l, float *r, int n)
{
    float *out = e->mono;
    int done = 0;
    if (n > 256)
        n = 256;
    e->v.lfo_inc = rnd_bpm(e) / 240.0f / e->sr;   /* LFO: ein Takt */
    while (done < n) {
        int chunk = n - done;
        if (e->running && !e->wait_clock) {
            int until;
            if (e->to_next <= 0.0f) {
                if (e->locked && e->left <= 0) {   /* eingerastet: der nächste Step wartet auf seinen Impuls */
                    e->to_next = 1e9f;
                } else {
                    advance(e);
                    e->left--;
                    e->to_next += samples_per_step(e);
                }
            }
            until = (int)e->to_next;
            if ((float)until < e->to_next)
                until++;
            if (until < chunk)
                chunk = until < 1 ? 1 : until;
        }
        voice_render(&e->v, out + done, chunk);
        if (e->running && !e->wait_clock)
            e->to_next -= (float)chunk;
        done += chunk;
    }
    fx_render(e, out, l, r, n);
    e->counter += (uint32_t)n;
    if (e->ext && (float)(e->counter - e->last_clock) > e->sr) {   /* eine Sekunde ohne Clock: wieder eigenes Tempo */
        e->ext = 0;
        if (e->locked && e->to_next > 1e8f)
            e->to_next = 0.0f;
        e->locked = 0;
    }
}

void rnd_randomize(rnd_engine *e, uint32_t seed)
{
    int i;
    uint32_t s = seed ? seed : 0x9E3779B9u;
    for (i = 0; i < RND_STEPS; i++) {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        e->steps[i].pitch = (float)(s & 1023u) / 1023.0f;
        e->steps[i].vel = 0.25f + 0.75f * (float)((s >> 10) & 1023u) / 1023.0f;
        if (((s >> 20) & 7u) == 0)       /* manchmal still */
            e->steps[i].vel = 0.0f;
        e->steps[i].on = 1;
    }
    if (e->steps[0].vel < 0.5f)
        e->steps[0].vel = 1.0f;
}

/* ---- die Patchbay ---- */
int rnd_patch_has(const rnd_engine *e, int src, int dst)
{
    int i;
    for (i = 0; i < e->v.ncab; i++)
        if (e->v.cab[i].src == src && e->v.cab[i].dst == dst)
            return 1;
    return 0;
}

int rnd_patch_toggle(rnd_engine *e, int src, int dst)
{
    rnd_voice *v = &e->v;
    int i;
    if (src < 0 || src >= RND_NSRC || dst < 0 || dst >= RND_NDST)
        return -1;
    for (i = 0; i < v->ncab; i++)
        if (v->cab[i].src == src && v->cab[i].dst == dst) {   /* gezogen */
            v->ncab--;
            for (; i < v->ncab; i++)
                v->cab[i] = v->cab[i + 1];
            return 0;
        }
    if (v->ncab >= RND_NCABLES)
        return -1;
    v->cab[v->ncab].src = (uint8_t)src;
    v->cab[v->ncab].dst = (uint8_t)dst;
    v->cab[v->ncab].amt = rnd_patch_get_amount(e, src);
    v->ncab++;
    return 1;
}

float rnd_patch_get_amount(const rnd_engine *e, int src)
{
    int i;
    for (i = 0; i < e->v.ncab; i++)
        if (e->v.cab[i].src == src)
            return e->v.cab[i].amt;
    return 0.5f;                         /* ein neues Kabel: halb */
}

void rnd_patch_amount(rnd_engine *e, int src, float amt)
{
    int i;
    for (i = 0; i < e->v.ncab; i++)
        if (e->v.cab[i].src == src)
            e->v.cab[i].amt = rnd_clamp(amt, -1.0f, 1.0f);
}

void rnd_patch_clear(rnd_engine *e, int src)
{
    rnd_voice *v = &e->v;
    int i, j = 0;
    for (i = 0; i < v->ncab; i++)
        if (src >= 0 && v->cab[i].src != src)
            v->cab[j++] = v->cab[i];
    v->ncab = j;
}
