/* PC button prompts in the game's menus (prompts.c): the game's GameCube button pictures, drawn for the device in use. */
#ifndef MOHF_PROMPTS_H
#define MOHF_PROMPTS_H
#include <stdint.h>
enum { PK_NONE, PK_A, PK_B, PK_X, PK_Y, PK_DPAD, PK_DUP, PK_DDOWN, PK_DLEFT, PK_DRIGHT,      /* the pictures replaced */
       PK_HUP, PK_HDOWN, PK_HLEFT, PK_HRIGHT, PK_N };                                       /* (the D-pad's lit arrows, drawn over it) */
enum { PS_KEYS, PS_XBOX, PS_SONY, PS_NINTENDO, PS_GENERIC };                                        /* styles */
typedef struct {
    int style;
    int ph[4];               /* controller: the physical button (input_win32.c PH_*) bound to A, B, X, Y */
    char pad[4][12];         /* ... and its short name, for buttons that aren't face buttons ("LB", "R2") */
    char key[4][16];         /* keyboard: the key shown for A, B, X, Y */
} PromptInfo;
int prompts_match(const uint8_t *src, int n, int fmt, int w, int h);   /* renderer: is this texture a button picture? (PK_*) */
int prompts_version(void);                                             /* changes when the pictures change; 0: off */
const uint8_t *prompts_rgba(int kind, int *w, int *h);                 /* renderer thread: the picture now */
void prompts_set(const PromptInfo *pi);                                /* input: the style in use */
void prompts_get(PromptInfo *pi);
void prompts_set_player(int p, const PromptInfo *pi);                 /* split screen: player p's style (0-3) */
int prompts_pversion(int p);                                           /* changes when player p's pictures change; 0: off */
const uint8_t *prompts_rgba_p(int p, int kind, int *w, int *h);        /* renderer thread: player p's picture */
int prompts_name(int i, char *out, int n);
const uint8_t *prompts_hint_rgba(int *w, int *h, int *ver);
#define PK_PAGE 100                                                    /* a mission journal page (A / B baked into the picture) */
int prompts_page_match(const uint8_t *rgba, int w, int h);             /* renderer: is this decoded texture a journal page? */
void prompts_page_patch(uint8_t *rgba, int w, int h);                  /* ... draw the buttons in use over its A / B */
int prompts_page_seen(void);                                           /* counts journal page uses (host: is one shown?) */             /* the PC settings key (F1 / View...) as a picture */                             /* "Enter", "Cross"...: the button the game calls A/B/X/Y (0..3) */
#endif
