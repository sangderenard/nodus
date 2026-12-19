#pragma once

// The particle controller is also compiled into the standalone Slime demo.
#include <stdint.h>

#define SLIME_PARTICLE_COUNT 65536u

enum SlimeColumn {
    SL_X, SL_Y, SL_VX, SL_VY, SL_FILL, SL_SIZE, SL_LENGTH, SL_PX, SL_PY, SL_HELD, SL_DROP,
    SL_AX, SL_AY, SL_REFILL, SL_FLOOR, SL_BREAK, SL_DROP_RADIUS, SL_RESET_X, SL_RESET_Y,
    SL_RESET_VX, SL_RESET_VY, SL_MARGIN, SL_DROP_SCALE, SL_CARRY, SL_RESET_SCALE, SL_KICK,
    SL_RESET_FRACTION, SL_RESET_FILL, SL_DROP_VX, SL_DROP_VY, SL_COLUMNS
};

typedef struct SlimeParticleColumns {
    double *port[SL_COLUMNS];
    uint8_t *broken;
    unsigned count;
    unsigned cursor;
} SlimeParticleColumns;

static inline double slime_random(uint32_t *state) {
    *state = *state * 1664525u + 1013904223u;
    return (double)(*state >> 8) / 16777216.0;
}

static inline void slime_seed(SlimeParticleColumns *s, int preset) {
    double **p = s->port;
    uint32_t seed = 704599u + (uint32_t)preset;
    s->cursor = 0;
    for (unsigned i=0; i<s->count; ++i) {
        const double a = slime_random(&seed), b = slime_random(&seed), c = slime_random(&seed);
        const double side = (i % 2u) ? 1.0 : -1.0;
        const int drop = preset==2 || i>=3u*s->count/4u;
        p[SL_X][i] = preset==3 ? side*(100.0+126.0*a) : (a-.5)*(preset==2 ? 560.0 : 480.0);
        p[SL_Y][i] = preset==2 ? -18.0+205.0*b :
            preset==3 ? 132.0+118.0*b : 82.0+158.0*b+48.0*a;
        p[SL_VX][i] = preset==3 ? -side*(55.0+175.0*c) : (a-.5)*480.0;
        p[SL_VY][i] = preset==2 ? 110.0*c : -90.0+188.0*c;
        p[SL_FILL][i] = .25+.75*c;
        p[SL_SIZE][i] = 4.0+8.0*c;
        p[SL_LENGTH][i] = 98.0+190.0*b;
        p[SL_DROP][i] = drop ? 1.0 : 0.0;
        p[SL_MARGIN][i] = 150.0;
        p[SL_DROP_SCALE][i] = .86;
        p[SL_CARRY][i] = .5;
        p[SL_RESET_SCALE][i] = .45;
        p[SL_KICK][i] = -500.0;
        p[SL_RESET_FRACTION][i] = 0.0;
        s->broken[i] = 0;
    }
}

static inline void slime_force(SlimeParticleColumns *s, double x, double y, int held) {
    double **p = s->port;
    for (unsigned i=0; i<s->count; ++i) {
        const double dx = x-p[SL_X][i], dy = y-p[SL_Y][i];
        p[SL_PX][i] = x;
        p[SL_PY][i] = y;
        p[SL_HELD][i] = held && dx*dx+dy*dy<105.0*105.0 ? 1.0 : 0.0;
    }
}

static inline unsigned slime_finish_tick(SlimeParticleColumns *s, int break_mode, const double *fill_next) {
    double **p = s->port;
    unsigned events = 0;
    for (unsigned i=0; i<s->count; ++i) {
        s->broken[i] = 0;
        if (p[SL_DROP][i]) {
            if (!p[SL_HELD][i] && p[SL_Y][i]+p[SL_SIZE][i]>=330.0) {
                p[SL_Y][i] = -12.0-60.0*p[SL_FILL][i];
                p[SL_X][i] *= .92;
                p[SL_VX][i] = 0;
                p[SL_VY][i] = 0;
            }
            continue;
        }
        if (p[SL_Y][i]<p[SL_FLOOR][i]) p[SL_Y][i]=p[SL_FLOOR][i];
        const double x=p[SL_X][i], y=p[SL_Y][i], limit=p[SL_BREAK][i];
        if (break_mode && x*x+y*y>limit*limit) {
            s->broken[i] = 1;
            ++events;
        } else {
            const double refill = fill_next[i];
            p[SL_FILL][i] = refill<1.0 ? refill : 1.0;
        }
    }
    return events;
}

static inline void slime_apply_events(SlimeParticleColumns *s, int break_mode) {
    double **p = s->port;
    const unsigned first_drop = 3u*s->count/4u;
    for (unsigned i=0; i<s->count; ++i) {
        if (!s->broken[i]) continue;
        if (break_mode==2) {
            const unsigned slot=first_drop+s->cursor;
            s->cursor=(s->cursor+1)%(s->count-first_drop);
            p[SL_X][slot]=p[SL_X][i];
            p[SL_Y][slot]=p[SL_Y][i];
            p[SL_VX][slot]=p[SL_DROP_VX][i];
            p[SL_VY][slot]=p[SL_DROP_VY][i];
            p[SL_SIZE][slot]=p[SL_DROP_RADIUS][i];
        }
        p[SL_X][i]=p[SL_RESET_X][i];
        p[SL_Y][i]=p[SL_RESET_Y][i];
        p[SL_VX][i]=p[SL_RESET_VX][0];
        p[SL_VY][i]=p[SL_RESET_VY][i];
        p[SL_FILL][i]=p[SL_RESET_FILL][i];
    }
}
