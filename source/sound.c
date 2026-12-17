#include "sound.h"
#include <3ds.h>
#include <math.h>
#include <string.h>

#define SND_RATE 22050
#define SND_OK_N1 2205
#define SND_OK_N2 3528
#define SND_OK_LEN (SND_OK_N1 + SND_OK_N2)
#define SND_ERR_LEN 4851

static bool s_ready = false;
static s16 *s_okBuf = NULL, *s_errBuf = NULL;
static ndspWaveBuf s_wb;

static void fill_tone(s16* dst, u32 n, float freq, float vol) {
    for(u32 i = 0; i < n; i++) {
        float t = (float)i / (float)SND_RATE;
        float env = (i < 160) ? ((float)i / 160.0f) : (1.0f - (float)i / (float)n);
        dst[i] = (s16)(sinf(6.2831853f * freq * t) * 32767.0f * vol * env);
    }
}
void sound_init(void) {
    if(s_ready || R_FAILED(ndspInit())) return;
    s_okBuf = (s16*)linearAlloc(SND_OK_LEN * sizeof(s16));
    s_errBuf = (s16*)linearAlloc(SND_ERR_LEN * sizeof(s16));
    if(!s_okBuf || !s_errBuf) { sound_exit(); ndspExit(); return; }
    fill_tone(s_okBuf, SND_OK_N1, 880.0f, 0.45f);
    fill_tone(s_okBuf + SND_OK_N1, SND_OK_N2, 1318.5f, 0.45f);
    fill_tone(s_errBuf, SND_ERR_LEN, 330.0f, 0.50f);
    DSP_FlushDataCache(s_okBuf, SND_OK_LEN * sizeof(s16));
    DSP_FlushDataCache(s_errBuf, SND_ERR_LEN * sizeof(s16));
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
    ndspChnSetRate(0, (float)SND_RATE);
    ndspChnSetFormat(0, NDSP_FORMAT_MONO_PCM16);
    float mix[12] = {0.8f, 0.8f};
    ndspChnSetMix(0, mix);
    s_ready = true;
}
static void play_buf(s16* buf, u32 n) {
    if(!s_ready || !buf) return;
    ndspChnWaveBufClear(0);
    memset(&s_wb, 0, sizeof(s_wb));
    s_wb.data_vaddr = buf; s_wb.nsamples = n;
    ndspChnWaveBufAdd(0, &s_wb);
}
void sound_play_ok(void) { play_buf(s_okBuf, SND_OK_LEN); }
void sound_play_err(void) { play_buf(s_errBuf, SND_ERR_LEN); }
void sound_exit(void) {
    if(s_ready) { ndspChnWaveBufClear(0); ndspExit(); s_ready = false; }
    if(s_okBuf) { linearFree(s_okBuf); s_okBuf = NULL; }
    if(s_errBuf) { linearFree(s_errBuf); s_errBuf = NULL; }
}
