/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _DARWIN_C_SOURCE
#include "husk-tl-audio.h"

#include <AudioToolbox/AudioToolbox.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "husk-tl-bionic.h"
#include "husk-tl-cocos.h"

/* The deepest the OpenSL player's queue has been since the periodic line below last reported it
 * (husk-tl-opensles.c keeps it, so a run's log shows how much the game parks ahead of us). */
extern atomic_int tl_opensl_q_high;
extern atomic_int tl_opensl_buf_frames, tl_opensl_buf_rate;

#define NBUF 3

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    AudioQueueRef q;
    AudioQueueBufferRef bufs[NBUF];
    int rate, channels;
    int buf_frames, ring_frames;  /* sized in open_queue from the rate, so the time they hold is fixed */
    int buf_used[NBUF];           /* frames queued in each AudioQueue buffer (the silence at start counts) */
    int underruns;                /* callbacks that found the ring short since the last audio log line */
    bool started;                 /* a full buffer has played: short callbacks before that are start-up priming */
    struct timespec last_log;
    int16_t *ring;
    size_t head, count;           /* frames */
    bool paused, failed;
    bool stalled;                 /* the ring stopped draining: the output was stopped under us */
} A ={ .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

/* The audio thread asks for samples; an empty ring is silence, never a wait. Every five seconds while
 * sound plays, log how much is buffered and how often the ring came up short, so a run's log shows the
 * latency and the underrun risk instead of leaving them to be guessed. */
static void on_buffer(void *user, AudioQueueRef q, AudioQueueBufferRef b)
{
    (void)user;
    int16_t *out = b->mAudioData;
    size_t want = (size_t)A.buf_frames, ch = (size_t)A.channels;
    int idx = -1;
    for (int i = 0; i < NBUF; i++) if (A.bufs[i] == b) idx = i;
    bool log_due = false;
    int log_ring_ms = 0, log_queue_ms = 0, log_underruns = 0, log_high = 0;
    pthread_mutex_lock(&A.mu);
    if (idx >= 0) A.buf_used[idx] = 0;
    size_t take = A.paused ? 0 : (A.count < want ? A.count : want);
    for (size_t i = 0; i < take; i++)
        for (size_t c = 0; c < ch; c++) out[i * ch + c] = A.ring[((A.head + i) % (size_t)A.ring_frames) * ch + c];
    A.head = (A.head + take) % (size_t)A.ring_frames;
    A.count -= take;
    A.stalled = false;
    if (!A.paused) {
        if (take == want) A.started = true;
        else if (A.started) A.underruns++;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        double since = (double)(now.tv_sec - A.last_log.tv_sec) + (double)(now.tv_nsec - A.last_log.tv_nsec) / 1e9;
        if (A.started && since >= 5.0) {
            int queued = (int)want;   /* this buffer, about to be queued again */
            for (int i = 0; i < NBUF; i++) queued += A.buf_used[i];
            log_ring_ms = (int)(A.count * 1000 / (size_t)A.rate);
            log_queue_ms = (int)((size_t)queued * 1000 / (size_t)A.rate);
            log_underruns = A.underruns;
            A.underruns = 0;
            log_high = atomic_exchange(&tl_opensl_q_high, 0);
            A.last_log = now;
            log_due = true;
        }
    }
    if (idx >= 0) A.buf_used[idx] = (int)want;
    pthread_cond_broadcast(&A.cv);
    pthread_mutex_unlock(&A.mu);
    if (log_due)
        tl_log_line("audio: buffered %d ms (ring %d ms + queue %d ms at %d Hz), underruns %d since the last line, opensl queue high-water %d of %d-frame buffers at %d Hz (%d ms)",
                    log_ring_ms + log_queue_ms, log_ring_ms, log_queue_ms, A.rate, log_underruns, log_high,
                    atomic_load(&tl_opensl_buf_frames), atomic_load(&tl_opensl_buf_rate),
                    atomic_load(&tl_opensl_buf_rate) > 0 ? log_high * atomic_load(&tl_opensl_buf_frames) * 1000 / atomic_load(&tl_opensl_buf_rate) : 0);
    if (take < want) memset(out + take * ch, 0, (want - take) * ch * sizeof(int16_t));
    b->mAudioDataByteSize = (UInt32)(want * ch * sizeof(int16_t));
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

static bool open_queue(int rate, int channels)
{
    AudioStreamBasicDescription f = { 0 };
    f.mSampleRate = rate; f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    f.mBitsPerChannel = 16; f.mChannelsPerFrame = (UInt32)channels; f.mFramesPerPacket = 1;
    f.mBytesPerFrame = f.mBytesPerPacket = (UInt32)(channels * 2);
    OSStatus st = AudioQueueNewOutput(&f, on_buffer, NULL, NULL, NULL, 0, &A.q);
    if (st != noErr) { tl_log_line("audio: AudioQueueNewOutput failed (%d)", (int)st); return false; }
    /* Sized from the rate so the time held is the same at any rate: three buffers of about 11 ms and a
     * ring of four of them, about 75 ms between the game handing samples over and the speakers. Fixed
     * frame counts held over 350 ms at 32 kHz, which is most of the reported sound delay. */
    A.buf_frames = rate * 512 / 48000;
    if (A.buf_frames < 128) A.buf_frames = 128;
    if (A.buf_frames > 1024) A.buf_frames = 1024;
    A.ring_frames = A.buf_frames * 4;
    A.ring = calloc((size_t)A.ring_frames * (size_t)channels, sizeof(int16_t));
    A.rate = rate; A.channels = channels;
    clock_gettime(CLOCK_MONOTONIC, &A.last_log);
    for (int i = 0; i < NBUF; i++) {
        AudioQueueAllocateBuffer(A.q, (UInt32)A.buf_frames * (UInt32)channels * 2, &A.bufs[i]);
        memset(A.bufs[i]->mAudioData, 0, (size_t)A.buf_frames * (size_t)channels * 2);
        A.bufs[i]->mAudioDataByteSize = (UInt32)A.buf_frames * (UInt32)channels * 2;
        A.buf_used[i] = A.buf_frames;
        AudioQueueEnqueueBuffer(A.q, A.bufs[i], 0, NULL);
    }
    st = AudioQueueStart(A.q, NULL);
    if (st != noErr) { tl_log_line("audio: AudioQueueStart failed (%d)", (int)st); return false; }
    tl_log_line("audio: output running, %d Hz, %d channel(s)", rate, channels);
    return true;
}

static void sleep_for(int frames, int rate)
{
    struct timespec ts = { 0, (long)((double)frames * 1e9 / rate) };
    nanosleep(&ts, NULL);
}

static void ring_write(const int16_t *samples, int frames, int channels, int rate);

/*
 * The mixer's write. A game mixing at a low rate (Unity's FMOD runs at 24 kHz) is played at twice that: each frame, then the
 * point halfway to the next. The iPhone played Subway Surfers' 24 kHz output high-pitched and broken while the same samples
 * were right on a Mac, and every game that sounds right there runs at 44.1 or 48 kHz -- so the queue is only ever opened
 * at one of those.
 */
static void host_write(const int16_t *samples, int frames, int channels, int rate)
{
    if (rate > 0 && rate * 2 <= 48000 && channels > 0 && channels <= 2 && frames > 0) {
        static int16_t prev[2];
        static bool have_prev;
        int16_t *up = malloc((size_t)frames * 2 * (size_t)channels * sizeof(int16_t));
        if (up) {
            for (int f = 0; f < frames; f++)
                for (int c = 0; c < channels; c++) {
                    int16_t cur = samples[(size_t)f * channels + c];
                    int16_t before = f > 0 ? samples[(size_t)(f - 1) * channels + c] : (have_prev ? prev[c] : cur);
                    up[(size_t)(2 * f) * channels + c] = (int16_t)(((int)before + cur) / 2);
                    up[(size_t)(2 * f + 1) * channels + c] = cur;
                }
            for (int c = 0; c < channels; c++) prev[c] = samples[(size_t)(frames - 1) * channels + c];
            have_prev = true;
            ring_write(up, frames * 2, channels, rate * 2);
            free(up);
            return;
        }
    }
    /* Rates the 2x path does not reach are played at 48 kHz by linear interpolation, so the queue never
     * opens at a low rate and stretches every frame-sized buffer (32 kHz held 1.5x the time of 48 kHz).
     * The next output position carries from one call to the next, like the 2x path's prev frame. */
    if (rate > 0 && rate != 48000 && channels > 0 && channels <= 2 && frames > 0) {
        static int16_t rs_prev[2];
        static bool rs_have_prev;
        static double rs_next;
        double step = (double)rate / 48000.0;
        int seq_len = frames + (rs_have_prev ? 1 : 0);
        size_t cap = (size_t)(frames * (48000.0 / rate)) + 4;
        int16_t *out = malloc(cap * (size_t)channels * sizeof(int16_t));
        if (out) {
            double q = rs_have_prev ? rs_next : 0.0;
            int done = 0;
            while (q < (double)(seq_len - 1)) {
                int i = (int)q;
                double t = q - i;
                for (int c = 0; c < channels; c++) {
                    int16_t a = (rs_have_prev && i == 0) ? rs_prev[c] : samples[(size_t)(i - (rs_have_prev ? 1 : 0)) * channels + c];
                    int16_t b = samples[(size_t)(i + 1 - (rs_have_prev ? 1 : 0)) * channels + c];
                    out[(size_t)done * channels + c] = (int16_t)(a + (b - a) * t);
                }
                done++;
                q += step;
            }
            for (int c = 0; c < channels; c++) rs_prev[c] = samples[(size_t)(frames - 1) * channels + c];
            rs_have_prev = true;
            rs_next = q - (double)(seq_len - 1);
            ring_write(out, done, channels, 48000);
            free(out);
            return;
        }
    }
    ring_write(samples, frames, channels, rate);
}

/*
 * Copy into the ring, blocking while it is full (that is the pacing).
 *
 * The wait is never unbounded. While the output is paused (the app is going
 * away) or stalled (the system stopped the queue: a lock, a call), the samples
 * are dropped and the writer is paced by the clock instead. The writer is the
 * game's audio thread, and the game stops that thread on its way out
 * (Native_NotifyAudioLostFocus, its resign handler): a writer parked here
 * forever is a join that never returns, and on the iPad that held the guest's
 * background handler until the app came back -- the lifecycle request timed
 * out, and the game's sound effects stayed off after the trip.
 */
static void ring_write(const int16_t *samples, int frames, int channels, int rate)
{
    pthread_mutex_lock(&A.mu);
    if (!A.q && !A.failed) { if (!open_queue(rate, channels)) A.failed = true; }
    if (A.failed || channels != A.channels) { pthread_mutex_unlock(&A.mu); sleep_for(frames, rate); return; }
    int done = 0;
    while (done < frames) {
        if (A.count >= (size_t)A.ring_frames && !A.paused && !A.stalled) {
            /* The ring drains in ring_frames / rate seconds; twice that, and the output has stopped. The
             * 200 ms floor keeps a brief scheduling hiccup from being read as a stopped output now that
             * the ring holds only about 45 ms. */
            struct timespec dl;
            clock_gettime(CLOCK_REALTIME, &dl);
            long ns = (long)(2.0 * A.ring_frames * 1e9 / (rate > 0 ? rate : 48000));
            if (ns < 200000000L) ns = 200000000L;
            dl.tv_sec += (dl.tv_nsec + ns) / 1000000000L;
            dl.tv_nsec = (dl.tv_nsec + ns) % 1000000000L;
            while (A.count >= (size_t)A.ring_frames && !A.paused)
                if (pthread_cond_timedwait(&A.cv, &A.mu, &dl) != 0) {
                    A.stalled = true;
                    tl_log_line("audio: the output stopped draining; the samples are dropped until it runs again");
                    break;
                }
        }
        if (A.paused || A.count >= (size_t)A.ring_frames) {
            pthread_mutex_unlock(&A.mu);
            sleep_for(frames - done, rate);
            return;
        }
        size_t room = (size_t)A.ring_frames - A.count, n = (size_t)(frames - done) < room ? (size_t)(frames - done) : room;
        size_t tail = (A.head + A.count) % (size_t)A.ring_frames;
        for (size_t i = 0; i < n; i++)
            memcpy(&A.ring[((tail + i) % (size_t)A.ring_frames) * (size_t)channels], &samples[(size_t)(done + (int)i) * (size_t)channels], (size_t)channels * sizeof(int16_t));
        A.count += n;
        done += (int)n;
    }
    pthread_mutex_unlock(&A.mu);
}

/* TL_AUDIO_MUTE: pace like a device but make no sound (for test runs on a Mac). TL_AUDIO_STATS=1 also logs, about once a second,
 * how loud the game's output was, so a silent run still shows whether the game is making sound. */
static void muted_write(const int16_t *samples, int frames, int channels, int rate)
{
    static int stats = -1, seen, peak;
    static long loud, total;
    if (stats < 0) stats = getenv("TL_AUDIO_STATS") != NULL;
    if (stats) {
        for (int i = 0; i < frames * channels; i++) {
            int v = samples[i] < 0 ? -samples[i] : samples[i];
            if (v > peak) peak = v;
            if (v > 64) loud++;
        }
        total += frames * channels;
        if ((seen += frames) >= rate) {
            tl_log_line("audio: %d Hz x %d, peak %d, %.0f%% of samples audible", rate, channels, peak, 100.0 * loud / (total ? total : 1));
            seen = 0; peak = 0; loud = 0; total = 0;
        }
    }
    sleep_for(frames, rate);
}

void tl_audio_install(void) { tl_cocos_audio_hook = getenv("TL_AUDIO_MUTE") ? muted_write : host_write; }

/* The output is started again: after an interruption (a call, the app
 * switcher) the system stops the queue, and the game is silent until it is
 * started again. */
void tl_audio_restart(void)
{
    pthread_mutex_lock(&A.mu);
    if (A.q) {
        A.count = 0;              /* whatever sat in the ring through the interruption is stale */
        A.stalled = false;
        pthread_cond_broadcast(&A.cv);
        AudioQueueStart(A.q, NULL);
        tl_log_line("audio: the output is started again");
    }
    pthread_mutex_unlock(&A.mu);
}

void tl_audio_set_paused(bool paused)
{
    pthread_mutex_lock(&A.mu);
    A.paused = paused;
    if (paused) A.count = 0;     /* what was mixed before the pause is stale when the app comes back */
    if (A.q) { if (paused) AudioQueuePause(A.q); else AudioQueueStart(A.q, NULL); }
    pthread_cond_broadcast(&A.cv);
    pthread_mutex_unlock(&A.mu);
}
