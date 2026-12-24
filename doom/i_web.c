// The platform layer for linuxdoom-1.10, in place of its i_main.c, i_system.c,
// i_video.c, i_net.c and i_sound.c. Every other DOOM file is the 1997 release,
// unmodified.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <unistd.h>

#include "doomdef.h"
#include "doomstat.h"
#include "d_main.h"
#include "d_net.h"
#include "d_event.h"
#include "g_game.h"
#include "i_system.h"
#include "i_video.h"
#include "i_sound.h"
#include "i_net.h"
#include "m_argv.h"
#include "m_menu.h"
#include "m_misc.h"
#include "s_sound.h"
#include "v_video.h"
#include "w_wad.h"
#include "z_zone.h"
#include "sounds.h"

#ifdef __tabcc__
#define EXPORT __attribute__((tabcc_export))
#else
#define EXPORT
#endif

// What the host supplies.
void js_present(byte *screen, byte *palette);   // one finished frame
void js_ready(void);                            // unwinds out of main()

// ---------------------------------------------------------------- system
// One presented frame is one tic. The host calls doom_frame() 35 times a
// second, and time stands still in between, which makes runs repeatable.
static int now, polls;
int mb_used = 8;

void I_Tactile(int on, int off, int total) {}
ticcmd_t emptycmd;
ticcmd_t *I_BaseTiccmd(void) { return &emptycmd; }
int I_GetHeapSize(void) { return mb_used * 1024 * 1024; }
byte *I_ZoneBase(int *size) { *size = mb_used * 1024 * 1024; return malloc(*size); }
int I_GetTime(void) {
  if (++polls > 10000) { polls = 0; now++; }    // never let a busy-wait hang
  return now;
}
void I_Init(void) { I_InitSound(); }
void I_Quit(void) {
  D_QuitNetGame();
  I_ShutdownSound();
  I_ShutdownMusic();
  M_SaveDefaults();
  I_ShutdownGraphics();
  exit(0);
}
void I_WaitVBL(int count) {}
void I_BeginRead(void) {}
void I_EndRead(void) {}
byte *I_AllocLow(int length) { return calloc(1, length); }
void I_Error(char *error, ...) {
  va_list ap;
  va_start(ap, error);
  fprintf(stderr, "Error: ");
  vfprintf(stderr, error, ap);
  fprintf(stderr, "\n");
  va_end(ap);
  if (demorecording) G_CheckDemoStatus();
  exit(1);
}

// ---------------------------------------------------------------- video
static byte palette[768];
void I_InitGraphics(void) { js_ready(); }
void I_ShutdownGraphics(void) {}
void I_StartFrame(void) {}
void I_StartTic(void) {}
void I_UpdateNoBlit(void) {}
void I_FinishUpdate(void) { js_present(screens[0], palette); now++; polls = 0; }
void I_ReadScreen(byte *scr) { memcpy(scr, screens[0], SCREENWIDTH * SCREENHEIGHT); }
void I_SetPalette(byte *p) { for (int i = 0; i < 768; i++) palette[i] = gammatable[usegamma][p[i]]; }

EXPORT void doom_key(int down, int key) {
  event_t e;
  e.type = down ? ev_keydown : ev_keyup;
  e.data1 = key;
  D_PostEvent(&e);
}
EXPORT void doom_mouse(int buttons, int dx, int dy) {
  event_t e;
  e.type = ev_mouse;
  e.data1 = buttons; e.data2 = dx; e.data3 = dy;
  D_PostEvent(&e);
}

// ---------------------------------------------------------------- network
void I_InitNetwork(void) {
  doomcom = calloc(1, sizeof *doomcom);
  doomcom->ticdup = 1;
  doomcom->id = DOOMCOM_ID;
  doomcom->numplayers = doomcom->numnodes = 1;
  doomcom->deathmatch = false;
  doomcom->consoleplayer = 0;
  netgame = false;
}
void I_NetCmd(void) { I_Error("network play is not available"); }

// ---------------------------------------------------------------- effects
#define VOICES 16
typedef struct { byte *data; int len, handle, id; float at, step, left, right; } voice_t;
static voice_t voices[VOICES];
static int next_handle = 1;
static float rate = 44100;

static int lump_of(sfxinfo_t *s) {
  char name[16];
  if (s->link) s = s->link;
  sprintf(name, "ds%s", s->name);
  int n = W_CheckNumForName(name);
  return n < 0 ? W_GetNumForName("dspistol") : n;
}
void I_InitSound(void) { for (int i = 1; i < NUMSFX; i++) S_sfx[i].data = &S_sfx[i]; }  // anything but NULL: s_sound.c checks
void I_ShutdownSound(void) {}
void I_SetChannels(void) {}
void I_UpdateSound(void) {}
void I_SubmitSound(void) {}
int I_GetSfxLumpNum(sfxinfo_t *s) { return lump_of(s); }

static void place(voice_t *v, int vol, int sep, int pitch) {
  float g = vol / 15.0f, p = sep / 255.0f;       // this release passes 0 to 15
  v->left = g * (1 - p * p);
  v->right = g * (1 - (1 - p) * (1 - p));
  v->step = (v->data[2] | v->data[3] << 8) * pow(2, (pitch - 128) / 64.0) / rate;
}
int I_StartSound(int id, int vol, int sep, int pitch, int priority) {
  voice_t *v = NULL, *old = &voices[0];
  for (int i = 0; i < VOICES; i++) {
    if (!voices[i].data) { v = &voices[i]; break; }
    if (voices[i].handle < old->handle) old = &voices[i];
  }
  if (!v) v = old;
  int lump = lump_of(&S_sfx[id]);
  v->data = W_CacheLumpNum(lump, PU_STATIC);
  v->len = W_LumpLength(lump) - 8;
  v->at = 0;
  v->id = id;
  v->handle = next_handle++;
  place(v, vol, sep, pitch);
  return v->handle;
}
static voice_t *by_handle(int h) {
  for (int i = 0; i < VOICES; i++) if (voices[i].data && voices[i].handle == h) return &voices[i];
  return NULL;
}
void I_StopSound(int h) { voice_t *v = by_handle(h); if (v) v->data = NULL; }
int I_SoundIsPlaying(int h) { return by_handle(h) != NULL; }
void I_UpdateSoundParams(int h, int vol, int sep, int pitch) { voice_t *v = by_handle(h); if (v) place(v, vol, sep, pitch); }

// ---------------------------------------------------------------- music
// Two-operator FM in the manner of the OPL2 chip, playing MUS lumps with the
// instruments in the WAD's own GENMIDI bank.
typedef struct { byte flags, ad, sr, wave, scale, level; } opdef_t;
typedef struct { opdef_t mod; byte feedback; opdef_t car; byte pad; byte off[2]; } patch_t_;
typedef struct { byte flags[2], fine, fixed; patch_t_ v[2]; } instr_t;

typedef struct {
  float phase, inc, att, level;    // attenuations in units of 0.1875 dB
  float ka, kd, kr, sus, out, last;
  int stage, wave, trem, vib, hold;
} oper_t;
typedef struct {
  oper_t m, c;
  int on, chan, key, vel, fm, age, note;
  float fb, bend, left, right;
  patch_t_ *p;
} fm_t;
#define FMVOICES 18
static fm_t fm[FMVOICES];
static int fm_age;
static struct { int instr, vol, pan; float bend; int vel; } chans[16];
static byte *mus, *mus_at, *mus_start; static int mus_loop, mus_on, mus_vol = 127;
static float mus_wait;
static byte *bank;
static float sines[1024], decibel[1024];
static float lfo_t;

static const byte volmap[128] = {
  0, 1, 3, 5, 6, 8, 10, 11, 13, 14, 16, 17, 19, 20, 22, 23, 25, 26, 27, 29, 30, 32, 33, 34, 36, 37, 39, 41, 43, 45, 47, 49,
  50, 52, 54, 55, 57, 59, 60, 61, 63, 64, 66, 67, 68, 69, 71, 72, 73, 74, 75, 76, 77, 79, 80, 81, 82, 83, 84, 84, 85, 86, 87, 88,
  89, 90, 91, 92, 92, 93, 94, 95, 96, 96, 97, 98, 99, 99, 100, 101, 101, 102, 103, 103, 104, 105, 105, 106, 107, 107, 108, 109, 109, 110, 110, 111,
  112, 112, 113, 113, 114, 114, 115, 115, 116, 117, 117, 118, 118, 119, 119, 120, 120, 121, 121, 122, 122, 123, 123, 123, 124, 124, 125, 125, 126, 126, 127, 127};

static float op_wave(oper_t *o, float ph) {
  int i = (int)floorf(ph * 1024) & 1023;
  float s = sines[i];
  switch (o->wave) {
  case 1: return i < 512 ? s : 0;
  case 2: return s < 0 ? -s : s;
  case 3: return i & 256 ? 0 : s < 0 ? -s : s;
  }
  return s;
}
static float op_run(oper_t *o, float mod, float trem) {
  switch (o->stage) {
  case 1: o->att -= (o->att + 1) * o->ka; if (o->att <= 0) { o->att = 0; o->stage = 2; } break;
  case 2: o->att += o->kd; if (o->att >= o->sus) { o->att = o->sus; o->stage = 3; } break;
  case 3: if (!o->hold) o->att += o->kr; break;
  case 4: o->att += o->kr; break;
  }
  if (o->att >= 511) { o->att = 511; if (o->stage != 1) return 0; }
  int a = (int)(o->att + o->level + (o->trem ? trem : 0));
  return a > 1023 ? 0 : op_wave(o, o->phase + mod) * decibel[a];
}
static void op_start(oper_t *o, opdef_t *d, float hz) {
  static const float mult[16] = {.5f, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 10, 12, 12, 15, 15};
  static const byte rom[16] = {0, 32, 40, 45, 48, 51, 53, 55, 56, 58, 59, 60, 61, 62, 63, 64}, shift[4] = {8, 1, 2, 0};
  int block = 0;
  float f = hz * 1048576 / 49716;
  while (f >= 1024 && block < 7) { f /= 2; block++; }
  int fnum = f > 1023 ? 1023 : (int)f, code = block * 2 + (fnum >> 9);
  int ksr = d->flags & 16 ? code : code >> 2;
  int ksl = rom[fnum >> 6] * 4 - (8 - block) * 32;
  int ar = d->ad >> 4, dr = d->ad & 15, sl = d->sr >> 4, rr = d->sr & 15;
  o->inc = mult[d->flags & 15] / rate;
  o->level = (d->level & 63) * 4 + (ksl > 0 ? ksl >> shift[d->scale >> 6] : 0);
  o->wave = d->wave & 3;
  o->trem = d->flags & 128; o->vib = d->flags & 64; o->hold = d->flags & 32;
  o->sus = sl == 15 ? 511 : sl * 16;
#define RATE(r) ((r) ? pow(2, ((((r) * 4 + ksr > 60 ? 60 : (r) * 4 + ksr)) >> 2) - 1) * (4 + ((r) * 4 + ksr > 60 ? 0 : ((r) * 4 + ksr) & 3)) / 4.0 : 0)
  o->ka = ar == 15 ? 1 : 6.24 / 2.826 * RATE(ar) / rate;
  o->kd = 512 / 39.28 * RATE(dr) / rate;
  o->kr = 512 / 39.28 * RATE(rr) / rate;
  o->phase = o->out = o->last = 0;
  o->att = 511;
  o->stage = 1;
}
static void fm_volume(fm_t *v) {
  int cv = chans[v->chan].vol * mus_vol / 127;
  int full = volmap[v->vel & 127] * 2 * (volmap[cv & 127] + 1) >> 9;
  int tl = 63 - full;
  v->c.level = tl * 4;
  if (v->p->feedback & 1) { int m = v->p->mod.level & 63; if (m != 63) v->m.level = (m > tl ? m : tl) * 4; }
  float pan = chans[v->chan].pan / 127.0f;
  v->left = pan > .66f ? .35f : 1;
  v->right = pan < .34f ? .35f : 1;
}
static void note_off(int ch, int key) {
  for (int i = 0; i < FMVOICES; i++)
    if (fm[i].on && fm[i].chan == ch && (key < 0 || fm[i].key == key)) { fm[i].on = 0; fm[i].m.stage = fm[i].c.stage = 4; }
}
static void note_on(int ch, int key, int vel) {
  int n = ch == 15 ? 128 + key - 35 : chans[ch].instr;
  if (!bank || n < 0 || n > 174) return;
  instr_t *in = (instr_t *)(bank + 8 + n * 36);
  for (int k = 0; k < (in->flags[0] & 4 ? 2 : 1); k++) {
    fm_t *v = NULL;
    for (int i = 0; i < FMVOICES; i++) {   // silent, else released, else oldest
      fm_t *w = &fm[i];
      if (!v) { v = w; continue; }
      int a = w->c.stage == 0 || w->c.att >= 500 ? 2 : !w->on, b = v->c.stage == 0 || v->c.att >= 500 ? 2 : !v->on;
      if (a > b || (a == b && w->age < v->age)) v = w;
    }
    v->p = &in->v[k];
    v->on = 1; v->chan = ch; v->key = key; v->vel = vel; v->age = ++fm_age;
    int note = (in->flags[0] & 1 ? in->fixed : key) + (short)(v->p->off[0] | v->p->off[1] << 8);
    while (note < 0) note += 12;
    while (note > 95) note -= 12;
    v->note = note;
    v->bend = k ? (in->fine - 128) / 64.0f : 0;
    float hz = 440 * pow(2, (note - 69) / 12.0);
    op_start(&v->m, &v->p->mod, hz);
    op_start(&v->c, &v->p->car, hz);
    int fb = v->p->feedback >> 1 & 7;
    v->fb = fb ? pow(2, fb - 8) * 2 : 0;
    v->fm = !(v->p->feedback & 1);
    fm_volume(v);
  }
}
static void mus_event(void) {             // runs until the next delay
  for (;;) {
    if (!mus_at) return;
    int e = *mus_at++, ch = e & 15, a, b;
    switch (e >> 4 & 7) {
    case 0: note_off(ch, *mus_at++ & 127); break;
    case 1:
      a = *mus_at++;
      if (a & 128) chans[ch].vel = *mus_at++ & 127;
      note_on(ch, a & 127, chans[ch].vel);
      break;
    case 2: chans[ch].bend = (*mus_at++ - 128) / 64.0f; break;
    case 3: a = *mus_at++; if (a == 10 || a == 11) note_off(ch, -1); break;
    case 4:
      a = *mus_at++; b = *mus_at++;
      if (a == 0) chans[ch].instr = b;
      if (a == 3) { chans[ch].vol = b & 127; for (int i = 0; i < FMVOICES; i++) if (fm[i].on && fm[i].chan == ch) fm_volume(&fm[i]); }
      if (a == 4) chans[ch].pan = b & 127;
      break;
    case 6:
      if (!mus_loop) { mus_at = NULL; note_off(0, -1); return; }
      mus_at = mus_start;
      mus_wait += rate / 140;
      return;
    }
    if (e & 128) {
      int d = 0;
      do { a = *mus_at++; d = d << 7 | (a & 127); } while (a & 128);
      mus_wait += d * rate / 140;
      if (d) return;
    }
  }
}
static void music_mix(float *out, int n) {
  while (n) {
    int k = n;
    if (mus_on && mus_at) {
      while (mus_wait < 1 && mus_at) mus_event();
      if (mus_at && mus_wait < k) k = (int)mus_wait;
      mus_wait -= k;
    }
    lfo_t += k / rate;
    if (lfo_t > 1000) lfo_t -= 1000;
    float trem = (1 + sinf(lfo_t * 23.25f)) * 2.7f, vib = 1 + sinf(lfo_t * 38.1f) * .004f;
    for (int i = 0; i < FMVOICES; i++) {
      fm_t *v = &fm[i];
      if (!v->c.stage || (!mus_on)) continue;
      float hz = 440 * pow(2, (v->note + v->bend + chans[v->chan].bend - 69) / 12.0);
      float im = hz * v->m.inc * (v->m.vib ? vib : 1), ic = hz * v->c.inc * (v->c.vib ? vib : 1);
      float *o = out;
      for (int j = 0; j < k; j++) {
        float m = op_run(&v->m, (v->m.out + v->m.last) * v->fb * 2, trem);
        v->m.last = v->m.out;
        v->m.out = m;
        float c = op_run(&v->c, v->fm ? m * 4 : 0, trem);
        if (!v->fm) c += m;
        v->m.phase += im; v->c.phase += ic;
        c *= .6f;
        *o++ += c * v->left;
        *o++ += c * v->right;
      }
      v->m.phase -= floorf(v->m.phase);
      v->c.phase -= floorf(v->c.phase);
      if (v->c.att >= 511 && v->c.stage > 1) v->c.stage = 0;
    }
    out += k * 2;
    n -= k;
  }
}
void I_InitMusic(void) {}
void I_ShutdownMusic(void) {}
void I_SetMusicVolume(int v) { mus_vol = (v > 15 ? 15 : v) * 127 / 15; for (int i = 0; i < FMVOICES; i++) if (fm[i].on) fm_volume(&fm[i]); }
void I_PauseSong(int h) { mus_on = 0; }
void I_ResumeSong(int h) { mus_on = 1; }
int I_RegisterSong(void *data) { mus = data; return 1; }
void I_PlaySong(int h, int looping) {
  if (!sines[1]) {
    for (int i = 0; i < 1024; i++) { sines[i] = sin((i + .5) * 6.283185307179586 / 1024); decibel[i] = pow(10, -i * .1875 / 20); }
    int l = W_CheckNumForName("GENMIDI");
    if (l >= 0) bank = W_CacheLumpNum(l, PU_STATIC);
  }
  memset(fm, 0, sizeof fm);
  for (int i = 0; i < 16; i++) { chans[i].instr = 0; chans[i].vol = 100; chans[i].pan = 64; chans[i].bend = 0; chans[i].vel = 100; }
  mus_at = mus_start = !memcmp(mus, "MUS", 3) ? mus + (mus[6] | mus[7] << 8) : NULL;
  mus_loop = looping;
  mus_wait = 0;
  mus_on = 1;
}
void I_StopSong(int h) { mus_at = NULL; note_off(-1, -1); for (int i = 0; i < FMVOICES; i++) { fm[i].on = 0; if (fm[i].c.stage) fm[i].c.stage = fm[i].m.stage = 4; } }
void I_UnRegisterSong(int h) { mus_at = NULL; }

EXPORT float *doom_audio(int n, int hz) { // n stereo samples, interleaved
  static float buf[8192 * 2];
  if (n > 8192) n = 8192;
  rate = hz;
  memset(buf, 0, n * 2 * sizeof(float));
  music_mix(buf, n);
  for (int i = 0; i < VOICES; i++) {
    voice_t *v = &voices[i];
    if (!v->data) continue;
    for (int j = 0; j < n; j++) {
      int k = (int)v->at;
      if (k >= v->len - 1) { v->data = NULL; break; }
      float f = v->at - k, a = v->data[8 + k] - 128, b = v->data[9 + k] - 128;
      a = (a + (b - a) * f) * (1 / 170.0f);
      buf[j * 2] += a * v->left;
      buf[j * 2 + 1] += a * v->right;
      v->at += v->step;
    }
  }
  return buf;
}

// Settings that m_misc.c saves and this layer has no use for.
char *sndserver_filename = "", *mousedev = "", *mousetype = "";

// ---------------------------------------------------------------- main
extern boolean advancedemo;
void TryRunTics(void);
void D_Display(void);
void D_ProcessEvents(void);
void D_DoAdvanceDemo(void);
extern boolean singletics;

// The body of D_DoomLoop, which I_InitGraphics has left by way of js_ready().
EXPORT void doom_frame(void) {
  polls = 0;
  I_StartFrame();
  if (singletics) {
    I_StartTic();
    D_ProcessEvents();
    G_BuildTiccmd(&netcmds[consoleplayer][maketic % BACKUPTICS]);
    if (advancedemo) D_DoAdvanceDemo();
    M_Ticker();
    G_Ticker();
    gametic++;
    maketic++;
  } else TryRunTics();
  S_UpdateSounds(players[consoleplayer].mo);
  D_Display();
}

// Where the player is, so a rebuilt game can restart there: skill*100 + map.
EXPORT int doom_where(void) { return gamestate == GS_LEVEL && !demoplayback && usergame ? (gameskill + 1) * 100 + gamemap : 0; }

int main(int argc, char **argv) {
  myargc = argc;
  myargv = argv;
  D_DoomMain();
  return 0;
}
