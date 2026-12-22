/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The game's sound to the speakers on Windows: the Darwin file (husk-tl-audio.c) with
 * waveOut in place of AudioQueue. The ring, the pacing and the resampling to 48 kHz are
 * the same code; a feeder thread here plays the part of AudioQueue's callback, refilling
 * each buffer the device hands back.
 *
 * waveOut and not WASAPI: measured with a loopback capture on Windows 11, a sound reaches the
 * system's mixer just as soon through either at the same buffer size, and waveOut follows the
 * player's choice of output device by itself.
 */
#include "husk-tl-audio.h"

#include <windows.h>
#include <mmsystem.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "husk-tl-bionic.h"
#include "husk-tl-cocos.h"

/* husk-tl-opensles.c keeps these for the periodic log line, as on the Mac. */
extern atomic_int tl_opensl_q_high;
extern atomic_int tl_opensl_buf_frames, tl_opensl_buf_rate;

/* Four buffers at first; an output that keeps running dry gets one more at a time, up to eight. */
#define NBUF_START 4
#define NBUF_MAX 8

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    HWAVEOUT q;
    WAVEHDR hdr[NBUF_MAX];
    int16_t *bufs[NBUF_MAX];
    int nbuf;                     /* the buffers in use; only the feeder changes it once it runs */
    HANDLE event;
    int rate, channels;
    int buf_frames, ring_frames;  /* sized in open_queue from the rate, so the time they hold is fixed */
    int underruns;                /* refills that found the ring short since the last audio log line */
    int dry;                      /* times every buffer was already played: the feeder came too late */
    bool started;                 /* a full buffer has played: short refills before that are start-up priming */
    ULONGLONG last_log, last_dry;
    int16_t *ring;
    size_t head, count;           /* frames */
    bool paused, failed;
    bool stalled;
} A = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

/* A buffer the device is done with: refilled from the ring (silence when it is empty) and queued again. */
static void refill(WAVEHDR *h)
{
    int16_t *out = (int16_t *)h->lpData;
    size_t want = (size_t)A.buf_frames, ch = (size_t)A.channels;
    pthread_mutex_lock(&A.mu);
    size_t take = A.paused ? 0 : (A.count < want ? A.count : want);
    for (size_t i = 0; i < take; i++)
        for (size_t c = 0; c < ch; c++) out[i * ch + c] = A.ring[((A.head + i) % (size_t)A.ring_frames) * ch + c];
    A.head = (A.head + take) % (size_t)A.ring_frames;
    A.count -= take;
    A.stalled = false;
    if (take == want) A.started = true;
    else if (A.started && !A.paused) A.underruns++;
    pthread_cond_broadcast(&A.cv);
    pthread_mutex_unlock(&A.mu);
    if (take < want) memset(out + take * ch, 0, (want - take) * ch * sizeof(int16_t));
    h->dwBufferLength = (DWORD)(want * ch * sizeof(int16_t));
    h->dwFlags &= ~WHDR_DONE;
    waveOutWrite(A.q, h, sizeof(*h));
}

/* Every five seconds while sound plays: how much is buffered and how often it came up short, so a run's
 * log shows the latency and the risk of dropouts instead of leaving them to be guessed. */
static void check_buffered(void)
{
    ULONGLONG now = GetTickCount64();
    pthread_mutex_lock(&A.mu);
    if (!A.started || A.paused || now - A.last_log < 5000) { pthread_mutex_unlock(&A.mu); return; }
    int queued = 0;
    for (int i = 0; i < A.nbuf; i++) if (!(A.hdr[i].dwFlags & WHDR_DONE)) queued += A.buf_frames;
    int ring_ms = (int)(A.count * 1000 / (size_t)A.rate), queue_ms = queued * 1000 / A.rate;
    int underruns = A.underruns, dry = A.dry;
    A.underruns = A.dry = 0;
    A.last_log = now;
    pthread_mutex_unlock(&A.mu);
    int high = atomic_exchange(&tl_opensl_q_high, 0), frames = atomic_load(&tl_opensl_buf_frames), rate = atomic_load(&tl_opensl_buf_rate);
    tl_log_line("audio: buffered %d ms (ring %d ms + queue %d ms at %d Hz), underruns %d and output ran dry %d times since the last line, opensl queue high-water %d of %d-frame buffers at %d Hz (%d ms)",
                ring_ms + queue_ms, ring_ms, queue_ms, A.rate, underruns, dry, high, frames, rate, rate > 0 ? high * frames * 1000 / rate : 0);
}

/* Every buffer was already played when the feeder woke: a gap in the sound. The second one within a second
 * gets the output another buffer at once, because an output that takes sound in larger pieces than we hold
 * (Steam's streaming speakers want 60 ms, and Windows moves the sound there while the game runs) breaks up
 * on every piece until it has enough. One stall while a level loads does not cost anyone the delay. */
static void ran_dry(void)
{
    ULONGLONG now = GetTickCount64();
    pthread_mutex_lock(&A.mu);
    bool counts = A.started && !A.paused, again = counts && A.last_dry && now - A.last_dry < 1000;
    if (counts) { A.dry++; A.last_dry = now; }
    pthread_mutex_unlock(&A.mu);
    if (!again || A.nbuf >= NBUF_MAX) return;
    refill(&A.hdr[A.nbuf++]);
    tl_log_line("audio: the output keeps running dry; it now holds %d ms", A.nbuf * A.buf_frames * 1000 / A.rate);
}

static DWORD WINAPI feeder(void *arg)
{
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    for (;;) {
        WaitForSingleObject(A.event, INFINITE);
        int done = 0;
        for (int i = 0; i < A.nbuf; i++) if (A.hdr[i].dwFlags & WHDR_DONE) done++;
        bool dry = done == A.nbuf;
        for (int i = 0; i < A.nbuf; i++) if (A.hdr[i].dwFlags & WHDR_DONE) refill(&A.hdr[i]);
        if (dry) ran_dry();
        check_buffered();
    }
    return 0;
}

static bool open_queue(int rate, int channels)
{
    WAVEFORMATEX f = { 0 };
    f.wFormatTag = WAVE_FORMAT_PCM; f.nChannels = (WORD)channels; f.nSamplesPerSec = (DWORD)rate;
    f.wBitsPerSample = 16; f.nBlockAlign = (WORD)(channels * 2); f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
    A.event = CreateEventA(NULL, FALSE, FALSE, NULL);
    MMRESULT r = waveOutOpen(&A.q, WAVE_MAPPER, &f, (DWORD_PTR)A.event, 0, CALLBACK_EVENT);
    if (r != MMSYSERR_NOERROR) { tl_log_line("audio: waveOutOpen failed (%u)", (unsigned)r); A.q = NULL; return false; }
    /* Sized from the rate so the time held is the same at any rate: four buffers of 10 ms, the period
     * Windows mixes in, and a ring of four more, about 80 ms in all. The fixed frame counts before held
     * 256 ms at 48 kHz and 384 ms at 32 kHz, which is most of the reported sound delay. */
    A.buf_frames = rate / 100;
    if (A.buf_frames < 128) A.buf_frames = 128;
    A.ring_frames = A.buf_frames * 4;
    A.nbuf = NBUF_START;
    A.ring = calloc((size_t)A.ring_frames * (size_t)channels, sizeof(int16_t));
    A.rate = rate; A.channels = channels;
    A.last_log = GetTickCount64();
    for (int i = 0; i < NBUF_MAX; i++) {
        A.bufs[i] = calloc((size_t)A.buf_frames * (size_t)channels, sizeof(int16_t));
        memset(&A.hdr[i], 0, sizeof(A.hdr[i]));
        A.hdr[i].lpData = (LPSTR)A.bufs[i];
        A.hdr[i].dwBufferLength = (DWORD)A.buf_frames * (DWORD)channels * 2;
        waveOutPrepareHeader(A.q, &A.hdr[i], sizeof(A.hdr[i]));
        if (i < A.nbuf) waveOutWrite(A.q, &A.hdr[i], sizeof(A.hdr[i]));
    }
    CloseHandle(CreateThread(NULL, 0, feeder, NULL, 0, NULL));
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
             * the ring holds only about 40 ms. */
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

void tl_audio_restart(void)
{
    pthread_mutex_lock(&A.mu);
    if (A.q) {
        A.count = 0;
        A.stalled = false;
        pthread_cond_broadcast(&A.cv);
        waveOutRestart(A.q);
        tl_log_line("audio: the output is started again");
    }
    pthread_mutex_unlock(&A.mu);
}

void tl_audio_set_paused(bool paused)
{
    pthread_mutex_lock(&A.mu);
    A.paused = paused;
    if (paused) A.count = 0;
    pthread_cond_broadcast(&A.cv);
    pthread_mutex_unlock(&A.mu);
}
