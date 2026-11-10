/*
 * The ES8311 speaker and the microphone, through esp_codec_dev.
 *
 * Both run at the I2S pace: a read or write of N frames takes N / rate
 * seconds, so the voice loop, recorder and music player keep their real
 * timing. The mic hears the panel's "Mic level" (a voice-like tone plus
 * noise), or silence. The speaker is muted by default: what's written is only
 * metered (the panel shows its level). Turning "Speaker out" on in the panel
 * plays it on the Mac at the codec's volume.
 */
#include <AudioToolbox/AudioToolbox.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "esp_codec_dev.h"
#include "esp_log.h"
#include "sim.h"

struct sim_codec_dev {
    bool out;
    bool open;
    int rate, ch, bits;
    int volume;
    float gain_db;
    int64_t next_us;   /* when the I2S clock gets to the next frame */
    double phase;
};

static struct sim_codec_dev s_spk = { .out = true, .volume = 70 }, s_mic = { .out = false };

esp_codec_dev_handle_t sim_codec_speaker(void) { return &s_spk; }
esp_codec_dev_handle_t sim_codec_mic(void) { return &s_mic; }

esp_codec_dev_handle_t esp_codec_dev_new(const esp_codec_dev_cfg_t *cfg)
{
    return cfg && cfg->dev_type == ESP_CODEC_DEV_TYPE_IN ? &s_mic : &s_spk;
}

int esp_codec_dev_delete(esp_codec_dev_handle_t d) { (void)d; return ESP_CODEC_DEV_OK; }

int esp_codec_dev_open(esp_codec_dev_handle_t d, const esp_codec_dev_sample_info_t *fs)
{
    d->rate = fs->sample_rate ? (int)fs->sample_rate : 16000;
    d->ch = fs->channel ? fs->channel : 1;
    d->bits = fs->bits_per_sample ? fs->bits_per_sample : 16;
    d->open = true;
    d->next_us = 0;
    return ESP_CODEC_DEV_OK;
}

int esp_codec_dev_close(esp_codec_dev_handle_t d)
{
    d->open = false;
    if (d->out) g_sim.speaker_level = 0;
    return ESP_CODEC_DEV_OK;
}

/* Waits out the I2S time of `bytes`, as the DMA would. */
static void pace(struct sim_codec_dev *d, int bytes)
{
    int frame = d->ch * d->bits / 8;
    int64_t us = (int64_t)bytes / (frame ? frame : 2) * 1000000 / (d->rate ? d->rate : 16000);
    int64_t now = sim_uptime_us();
    if (d->next_us < now - 50000) d->next_us = now;   /* fell behind (a pause): start over */
    d->next_us += us;
    if (d->next_us > now) sim_sleep_us(d->next_us - now);
}

/* ---- the Mac's speaker, only when the panel turns it on ---- */

#define SPK_RING (48000 * 2)
static int16_t s_ring[SPK_RING];
static int s_rh, s_rt;
static pthread_mutex_t s_rlock = PTHREAD_MUTEX_INITIALIZER;
static AudioQueueRef s_aq;
static int s_aq_rate;

static void aq_cb(void *ud, AudioQueueRef q, AudioQueueBufferRef b)
{
    (void)ud;
    int16_t *out = b->mAudioData;
    int n = (int)(b->mAudioDataBytesCapacity / 2);
    pthread_mutex_lock(&s_rlock);
    for (int i = 0; i < n; i++) {
        if (s_rt != s_rh && g_sim.speaker_out) {
            out[i] = s_ring[s_rt];
            s_rt = (s_rt + 1) % SPK_RING;
        } else {
            out[i] = 0;
        }
    }
    pthread_mutex_unlock(&s_rlock);
    b->mAudioDataByteSize = (UInt32)(n * 2);
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

static void mac_out(const int16_t *pcm, int frames, int ch, int rate)
{
    if (!g_sim.speaker_out || g_sim.headless) return;
    if (!s_aq || s_aq_rate != rate) {
        if (s_aq) {
            AudioQueueDispose(s_aq, true);
            s_aq = NULL;
        }
        AudioStreamBasicDescription f = {
            .mSampleRate = rate, .mFormatID = kAudioFormatLinearPCM,
            .mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked,
            .mBytesPerPacket = 2, .mFramesPerPacket = 1, .mBytesPerFrame = 2, .mChannelsPerFrame = 1,
            .mBitsPerChannel = 16,
        };
        if (AudioQueueNewOutput(&f, aq_cb, NULL, NULL, NULL, 0, &s_aq) != noErr) return;
        for (int i = 0; i < 3; i++) {
            AudioQueueBufferRef b;
            AudioQueueAllocateBuffer(s_aq, (UInt32)(rate / 25 * 2), &b);
            memset(b->mAudioData, 0, b->mAudioDataBytesCapacity);
            b->mAudioDataByteSize = b->mAudioDataBytesCapacity;
            AudioQueueEnqueueBuffer(s_aq, b, 0, NULL);
        }
        AudioQueueStart(s_aq, NULL);
        s_aq_rate = rate;
    }
    float vol = s_spk.volume / 100.0f;
    pthread_mutex_lock(&s_rlock);
    for (int i = 0; i < frames; i++) {
        int next = (s_rh + 1) % SPK_RING;
        if (next == s_rt) break;
        int v = 0;
        for (int c = 0; c < ch; c++) v += pcm[i * ch + c];
        s_ring[s_rh] = (int16_t)(v / ch * vol);
        s_rh = next;
    }
    pthread_mutex_unlock(&s_rlock);
}

int esp_codec_dev_write(esp_codec_dev_handle_t d, const void *data, int size)
{
    if (!d->open) return ESP_CODEC_DEV_WRONG_STATE;
    const int16_t *pcm = data;
    int n = size / 2;
    double sum = 0;
    for (int i = 0; i < n; i++) sum += (double)pcm[i] * pcm[i];
    float rms = n ? (float)sqrt(sum / n) / 32768.0f : 0;
    g_sim.speaker_level = g_sim.speaker_level * 0.7f + rms * 3 * 0.3f;
    if (d->bits == 16) mac_out(pcm, n / d->ch, d->ch, d->rate);
    pace(d, size);
    return ESP_CODEC_DEV_OK;
}

int esp_codec_dev_read(esp_codec_dev_handle_t d, void *data, int size)
{
    if (!d->open) return ESP_CODEC_DEV_WRONG_STATE;
    pace(d, size);
    int16_t *pcm = data;
    int frames = size / 2 / d->ch;
    float level = g_sim.mic_level;
    double amp = level * 14000.0 * pow(10.0, (d->gain_db - 24) / 20.0);
    if (amp > 30000) amp = 30000;
    for (int i = 0; i < frames; i++) {
        /* A voice-ish buzz: a 160 Hz fundamental, a formant and some noise. */
        d->phase += 2 * M_PI * 160.0 / d->rate;
        double s = level > 0 ? amp * (0.6 * sin(d->phase) + 0.25 * sin(d->phase * 4.3) +
                                      0.15 * ((double)(arc4random() % 2001) / 1000.0 - 1)) : 0;
        s += ((double)(arc4random() % 61) - 30);   /* the ADC's floor */
        for (int c = 0; c < d->ch; c++) pcm[i * d->ch + c] = (int16_t)s;
    }
    return ESP_CODEC_DEV_OK;
}

int esp_codec_dev_set_in_gain(esp_codec_dev_handle_t d, float g) { d->gain_db = g; return ESP_CODEC_DEV_OK; }
int esp_codec_dev_set_in_channel_gain(esp_codec_dev_handle_t d, uint16_t m, float g) { (void)m; d->gain_db = g; return ESP_CODEC_DEV_OK; }
int esp_codec_dev_set_out_vol(esp_codec_dev_handle_t d, int v)
{
    d->volume = v;
    g_sim.volume = v;
    return ESP_CODEC_DEV_OK;
}
int esp_codec_dev_set_out_mute(esp_codec_dev_handle_t d, int m) { (void)d; (void)m; return ESP_CODEC_DEV_OK; }
int esp_codec_dev_set_in_mute(esp_codec_dev_handle_t d, int m) { (void)d; (void)m; return ESP_CODEC_DEV_OK; }
