// RASSOL: CYBER BRINE RUNNER — прототип неонового платформера.
// Банка рассола бегает по крышам киберпанк-города и кидается овощами в зверьков.
// SDL2 only: вся графика — векторные примитивы + аддитивное свечение,
// вся музыка и звуки синтезируются в аудио-колбэке.
#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>
#include <time.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#ifdef __SSE__
#include <xmmintrin.h>
#endif

#include <algorithm>
#include <cctype>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

static constexpr int SW = 1280, SH = 720;
static constexpr float TS = 40.f;
static constexpr float PI = 3.14159265f;

static SDL_Color C(int r, int g, int b, int a = 255) { return SDL_Color{(Uint8)r, (Uint8)g, (Uint8)b, (Uint8)a}; }
static float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static float lerpf(float a, float b, float t) { return a + (b - a) * t; }

static std::mt19937 gen(1337);
static float frand(float a, float b) { return std::uniform_real_distribution<float>(a, b)(gen); }
static int irand(int a, int b) { return std::uniform_int_distribution<int>(a, b)(gen); }
static SDL_Color hue(float h) {  // fully saturated rainbow color, h in turns
    h = (h - floorf(h)) * 6.f;
    float x = 1.f - fabsf(fmodf(h, 2.f) - 1.f);
    float r = h < 1 ? 1 : h < 2 ? x : h < 4 ? 0 : h < 5 ? x : 1, g = h < 1 ? x : h < 3 ? 1 : h < 4 ? x : 0, b = h < 2 ? 0 : h < 3 ? x : h < 5 ? 1 : x;
    return SDL_Color{(Uint8)(r * 255), (Uint8)(g * 255), (Uint8)(b * 255), 255};
}

// ============================================================================
// AUDIO: процедурная нагнетающая музыка (D minor, 132 BPM) + синт-звуки
// ============================================================================
namespace snd {
constexpr int SR = 48000;
constexpr float BPM = 132.f;
std::atomic<float> intensity{0.3f};
std::atomic<bool> musicOn{true};
std::atomic<float> ult{0.f};  // 1 while OVERDRIVE is active: lead synth, driven bass, extra drums
SDL_AudioDeviceID dev = 0;

struct Voice { bool on = false; float t = 0, dur = 0, delay = 0, f = 0, fmul = 1, noise = 0, vol = 0, ph = 0; int wave = 0; };
Voice voices[48];
// SFX requests go through a lock-free single-producer/single-consumer ring,
// so the game thread never blocks on SDL_LockAudioDevice while the callback runs.
constexpr unsigned QN = 64;
Voice queue[QN];
std::atomic<unsigned> qHead{0}, qTail{0};

static uint32_t rs = 0x9E3779B9u;
inline float nrand() { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return (float)(rs & 0xFFFFFF) / 8388608.f - 1.f; }
inline float mtof(float m) { return 440.f * powf(2.f, (m - 69.f) / 12.f); }
// Phases are kept wrapped to [0,1): cheap, and no precision loss in long sessions.
inline void adv(float& ph, float inc) { ph += inc; if (ph >= 1.f) ph -= 1.f; }
// sin(2*pi*x) for x in [0,1): refined parabola, error about 0.1%.
inline float fsin(float x) {
    float y = x < 0.5f ? 16.f * x * (0.5f - x) : -16.f * (x - 0.5f) * (1.f - x);
    return y * (0.775f + 0.225f * fabsf(y));
}
// tanh-like soft clip (Pade), exact limits at +-3.
inline float softclip(float x) { x = clampf(x, -3.f, 3.f); float q = x * x; return x * (27.f + q) / (27.f + 9.f * q); }
inline float svfCoef(float fc) { return 2.f * sinf(PI * clampf(fc, 20.f, SR * 0.15f) / SR); }
inline float decay(float rate) { return expf(-rate / SR); }

struct SVF {
    float lo = 0, bp = 0, hp = 0, f = 0.1f;
    void run(float in, float q) { hp = in - lo - q * bp; bp += f * hp; lo += f * bp; }
};

// One song per level: tempo, chord roots, chord thirds, arp order and overdrive lead.
// The game sets `song`; the music switches at the next loop boundary so it stays on beat.
struct Song { float bpm; int roots[4], thirds[4], arp[8], mel[16]; };
static const Song SONGS[] = {
    {132, {38, 34, 31, 33}, {3, 3, 3, 4}, {0, 1, 2, 3, 4, 2, 3, 1}, {12, -1, 15, 12, 19, -1, 17, 15, 12, -1, 10, 12, 15, 17, 19, 22}},
    {138, {40, 36, 38, 35}, {3, 4, 4, 4}, {0, 2, 1, 3, 2, 4, 3, 1}, {19, -1, 19, 17, 15, -1, 12, -1, 14, 15, -1, 17, 19, -1, 22, 24}},
    {126, {33, 29, 36, 31}, {3, 4, 4, 4}, {4, 3, 2, 1, 0, 1, 2, 3}, {12, 12, -1, 15, -1, 17, 15, 12, 10, -1, 12, -1, 7, -1, 10, 12}},
    {144, {30, 26, 33, 28}, {3, 4, 4, 4}, {0, 2, 4, 2, 1, 3, 4, 3}, {24, -1, 22, -1, 19, -1, 17, 19, 15, -1, 17, -1, 19, 22, 19, 17}},
    {120, {36, 32, 34, 31}, {3, 4, 4, 4}, {0, 0, 2, 1, 3, 3, 4, 2}, {7, 10, 12, -1, 15, 12, 10, -1, 7, 10, 12, 15, 17, -1, 15, 12}},
    {150, {31, 31, 34, 29}, {3, 3, 4, 4}, {0, 3, 1, 4, 2, 3, 0, 4}, {12, -1, 12, 15, -1, 12, 19, -1, 17, -1, 15, 17, -1, 15, 12, 10}},
    {136, {35, 31, 33, 30}, {3, 4, 4, 4}, {0, 1, 3, 2, 4, 3, 1, 2}, {19, 17, 15, 12, -1, 12, 15, -1, 17, 15, 12, 10, -1, 10, 12, -1}},
    {128, {39, 35, 37, 34}, {3, 4, 4, 4}, {2, 0, 3, 1, 4, 2, 3, 0}, {12, -1, -1, 15, 17, -1, 19, -1, 22, -1, 19, 17, 15, -1, 12, -1}},
    {155, {37, 33, 35, 32}, {3, 4, 4, 4}, {0, 4, 1, 3, 2, 4, 1, 3}, {24, 22, 19, 22, 24, -1, 27, -1, 24, 22, 19, 17, 19, -1, 15, -1}},
    {160, {38, 38, 34, 33}, {3, 3, 4, 4}, {0, 1, 2, 4, 3, 2, 1, 4}, {12, 15, 19, 24, -1, 22, 19, -1, 15, 17, 19, 22, 24, 27, 24, 19}},
};
constexpr int NSONGS = sizeof SONGS / sizeof *SONGS;
std::atomic<int> song{0};

struct Music {
    int SPS = (int)(SR * 60.f / BPM / 4.f), cur = 0;
    static constexpr int CTL = 16;  // filter cutoffs / LFOs update every CTL samples
    long stepCount = -1; int sampleInStep = 0, ctl = 0;
    int step = 0, bar = 0;
    float Is = 0.3f;
    float hatVol = 0, arpGain = 0;
    // Envelopes decay by a constant factor per sample instead of calling expf().
    float kA = 0, kP = 0, kD = 0, bA = 0, bS = 0, sA = 0, sT = 0, hA = 0, hK = 0.999f, aF = 0, aA = 0;
    int kickN = 1 << 20;  // samples since the last kick
    const float dkA = decay(6.5f), dkP = decay(32), dkD = decay(9), dbA = decay(10), dbS = decay(5),
                dsA = decay(15), dsT = decay(35), daF = decay(8), daA = decay(13);
    float kickPh = 0, bassPh = 0, subPh = 0, snPh = 0, arpPh = 0, padPh[6] = {}, dronePh = 0;
    float lfo = 0, vib = 0, trem = 0, droneInc = 0, droneAmp = 0, rise = 0;
    float bassF = 50, arpF = 400, padF[3] = {100, 120, 150}, droneF = 300;
    // OVERDRIVE layer
    float Us = 0, uG = 0, lA = 0, lF = 0, leadF = 440, leadPh[3] = {};
    const float dlA = decay(5.f), dlF = decay(10.f);
    SVF bassFl, snFl, hatFl, arpFl, padFl, riserFl, leadFl;
    float dL[SR] = {}, dR[SR] = {}; int dpos = 0;

    Music() { snFl.f = svfCoef(1900.f); hatFl.f = svfCoef(7000.f); }

    void onStep() {
        stepCount++;
        step = (int)(stepCount % 16);
        bar = (int)((stepCount / 16) % 4);
        int want = song.load();
        if (step == 0 && bar == 0 && want != cur && want >= 0 && want < NSONGS) { cur = want; SPS = (int)(SR * 60.f / SONGS[cur].bpm / 4.f); }
        const Song& sg = SONGS[cur];
        bool U = Us > 0.5f;
        int root = sg.roots[bar] + (U ? 2 : 0);  // overdrive lifts the key a whole tone
        int third = sg.thirds[bar];
        if (step % 4 == 0 || (U && (step == 10 || (step == 14 && bar % 2)))) { kA = kP = kD = 1; kickN = 0; kickPh = 0; }
        else { bA = bS = 1; bassF = mtof((float)root + ((step % 4 == 2) ? 12.f : 0.f)); }
        if ((step == 4 || step == 12) && Is > 0.2f) { sA = sT = 1; snPh = 0; }
        if (step == 15 && bar == 3 && Is > 0.6f) { sA = sT = 1; snPh = 0; }  // fill
        if (U && bar == 3 && step >= 12) { sA = sT = 1; snPh = 0; }      // snare roll
        if (U) {
            int m = sg.mel[(step + bar * 4) % 16];
            if (m >= 0) { if (third == 4 && m % 12 == 3) m++; lA = lF = 1; leadF = mtof((float)(root + 36 + m)); }
        }
        bool hat16 = Is > 0.55f;
        if (hat16 || step % 2 == 0) {
            hA = 1;
            hK = decay((step % 4 == 2) ? 14.f : 70.f);
            hatVol = (step % 4 == 2) ? 0.8f : (step % 2 ? 0.35f : 0.5f);
        }
        int notes[5] = {0, third, 7, 12, third + 12};
        aF = aA = 1; arpF = mtof((float)(root + 24 + notes[sg.arp[step % 8]]));
        if (step == 0) {
            padF[0] = mtof((float)root + 12); padF[1] = mtof((float)(root + 12 + third)); padF[2] = mtof((float)root + 19);
            droneF = mtof((float)root + 36);
        }
    }

    void control(float I) {
        const float ct = (float)CTL / SR;
        Is += (I - Is) * 0.00003f * CTL;
        Us += (ult.load() - Us) * 0.0003f * CTL;
        uG += ((Us > 0.5f ? 1.f : 0.f) - uG) * 0.0002f * CTL;
        leadFl.f = svfCoef(900.f + 4200.f * lF);
        arpGain += ((Is > 0.45f ? 1.f : 0.f) - arpGain) * 0.00005f * CTL;
        adv(lfo, 0.13f * ct); adv(vib, 5.f * ct); adv(trem, 0.25f * ct);
        bassFl.f = svfCoef(110.f + (250.f + 1700.f * Is) * bA);
        arpFl.f = svfCoef(900.f + 3000.f * Is * aF);
        padFl.f = svfCoef(600.f + 400.f * fsin(lfo) + 600.f * Is);
        droneInc = droneF * (1.f + 0.004f * fsin(vib)) / SR;
        droneAmp = 0.035f * (0.4f + Is) * (0.6f + 0.4f * fsin(trem));
        rise = 0;
        if (bar == 3) {
            float p = (step + (float)sampleInStep / SPS) / 16.f;
            riserFl.f = svfCoef(400.f + 6500.f * p);
            rise = p * p * 0.25f * (0.3f + Is);
        }
    }

    void render(float I, float& L, float& R) {
        const float dt = 1.f / SR;
        if (sampleInStep == 0) onStep();
        if (ctl == 0) control(I);
        if (++ctl == CTL) ctl = 0;
        if (++sampleInStep == SPS) sampleInStep = 0;

        // kick
        kA *= dkA; kP *= dkP; kD *= dkD; kickN++;
        adv(kickPh, (44.f + 130.f * kP) * dt);
        float kick = kickN < SR * 6 / 10 ? fsin(kickPh) * kA : 0.f;
        if (kickN < SR / 250) kick += nrand() * 0.4f;
        float duck = 1.f - 0.8f * kD;

        // rolling bass
        bA *= dbA; bS *= dbS;
        adv(bassPh, bassF * dt); adv(subPh, bassF * 0.5f * dt);
        bassFl.run(2.f * bassPh - 1.f, 0.35f);
        float bass = bassFl.lo * bA + fsin(subPh) * 0.5f * bS;
        if (uG > 0.01f) bass = lerpf(bass, softclip(bass * 3.f) * 0.6f, uG);

        // overdrive lead: three detuned saws through a plucky filter
        float lead = 0;
        if (uG > 0.001f) {
            lA *= dlA; lF *= dlF;
            adv(leadPh[0], leadF * dt); adv(leadPh[1], leadF * 1.006f * dt); adv(leadPh[2], leadF * 0.502f * dt);
            leadFl.run(leadPh[0] + leadPh[1] + leadPh[2] - 1.5f, 0.45f);
            lead = leadFl.lo * lA * uG;
        }

        // snare
        sA *= dsA; sT *= dsT; adv(snPh, 185.f * dt);
        snFl.run(nrand(), 0.7f);
        float snare = (snFl.bp * 1.2f + fsin(snPh) * 0.5f * sT) * sA;

        // hats
        hA *= hK;
        hatFl.run(nrand(), 0.5f);
        float hat = hatFl.hp * hA * hatVol;

        // arp
        aF *= daF; aA *= daA;
        adv(arpPh, arpF * dt);
        arpFl.run(arpPh < 0.5f ? 1.f : -1.f, 0.5f);
        float arp = arpFl.lo * aA * arpGain;

        // pad (detuned saws)
        float padIn = -6.f;
        for (int k = 0; k < 3; k++) {
            adv(padPh[k * 2], padF[k] * 1.003f * dt); adv(padPh[k * 2 + 1], padF[k] * 0.997f * dt);
            padIn += 2.f * (padPh[k * 2] + padPh[k * 2 + 1]);
        }
        padFl.run(padIn * 0.15f, 0.8f);
        float pad = padFl.lo;

        // eerie drone
        adv(dronePh, droneInc);
        float drone = fsin(dronePh) * droneAmp;

        // riser on the last bar of the loop
        float riser = 0;
        if (bar == 3) { riserFl.run(nrand(), 0.6f); riser = riserFl.bp * rise; }

        float send = arp * 0.5f + snare * 0.25f + lead * 0.4f;
        int rp = dpos - 3 * SPS; if (rp < 0) rp += SR;
        float rl = dL[rp], rr = dR[rp];
        dL[dpos] = send + rr * 0.45f; dR[dpos] = rl * 0.45f;
        if (++dpos == SR) dpos = 0;

        float core = kick * 0.85f + (bass * 0.42f + pad * 0.55f + drone) * duck + snare * 0.32f + riser;
        L = core + hat * 0.10f + arp * 0.13f + rl * 0.35f + lead * 0.16f;
        R = core + hat * 0.14f + arp * 0.10f + rr * 0.35f + lead * 0.16f;
    }
};
Music* M = nullptr;

void callback(void*, Uint8* stream, int len) {
#ifdef __SSE__
    _mm_setcsr(_mm_getcsr() | 0x8040);  // flush denormals: decaying envelopes would crawl
#endif
    float* out = (float*)stream;
    int n = len / (int)(sizeof(float) * 2);
    float I = intensity.load();
    bool mOn = musicOn.load();
    const float dt = 1.f / SR;
    unsigned qt = qTail.load(std::memory_order_relaxed), qh = qHead.load(std::memory_order_acquire);
    for (; qt != qh; qt++) {
        for (auto& v : voices) if (!v.on) { v = queue[qt % QN]; break; }
    }
    qTail.store(qt, std::memory_order_release);
    for (int i = 0; i < n; i++) {
        float L = 0, R = 0;
        M->render(I, L, R);
        if (!mOn) { L = R = 0; }
        float s = 0;
        for (auto& v : voices) {
            if (!v.on) continue;
            if (v.delay > 0) { v.delay -= dt; continue; }
            float p = v.t / v.dur;
            if (p >= 1.f) { v.on = false; continue; }
            v.ph += v.f * dt;
            v.f *= v.fmul;
            v.ph -= (float)(int)v.ph;
            float o;
            if (v.wave == 0) o = fsin(v.ph);
            else if (v.wave == 1) o = v.ph < 0.5f ? 1.f : -1.f;
            else o = 2.f * v.ph - 1.f;
            o = o * (1.f - v.noise) + nrand() * v.noise;
            float env = (1.f - p) * (1.f - p) * std::min(1.f, v.t * 300.f);
            s += o * env * v.vol;
            v.t += dt;
        }
        L += s; R += s;
        out[i * 2] = softclip(L * 1.1f) * 0.8f;
        out[i * 2 + 1] = softclip(R * 1.1f) * 0.8f;
    }
}

void play(float f0, float f1, float dur, int wave, float noise, float vol, float delay = 0) {
    if (!dev) return;
    unsigned h = qHead.load(std::memory_order_relaxed);
    if (h - qTail.load(std::memory_order_acquire) >= QN) return;  // queue full: drop
    queue[h % QN] = Voice{true, 0, dur, delay, f0, powf(f1 / f0, 1.f / (dur * SR)), noise, vol, 0, wave};
    qHead.store(h + 1, std::memory_order_release);
}

void init() {
    M = new Music();
    SDL_AudioSpec want{}, have{};
    want.freq = SR; want.format = AUDIO_F32SYS; want.channels = 2; want.samples = 1024; want.callback = callback;
    dev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (!dev) { fprintf(stderr, "audio: %s\n", SDL_GetError()); return; }
    SDL_PauseAudioDevice(dev, 0);
}
}  // namespace snd

static void sfxThrow() { snd::play(900, 280, 0.12f, 1, 0.25f, 0.18f); }
static void sfxJump() { snd::play(260, 720, 0.14f, 0, 0.05f, 0.25f); }
static void sfxHit() { snd::play(320, 80, 0.12f, 1, 0.55f, 0.25f); }
static void sfxKill() { snd::play(700, 60, 0.32f, 2, 0.35f, 0.3f); snd::play(1400, 400, 0.12f, 1, 0.f, 0.1f, 0.03f); }
static void sfxHurt() { snd::play(160, 40, 0.45f, 2, 0.5f, 0.4f); }
static void sfxBoom() { snd::play(140, 25, 0.6f, 0, 0.85f, 0.55f); }
static void sfxBounce() { snd::play(500, 900, 0.06f, 0, 0.f, 0.12f); }
static void sfxLand() { snd::play(120, 60, 0.07f, 0, 0.6f, 0.12f); }
static void sfxSwitch() { snd::play(1200, 1600, 0.05f, 1, 0.f, 0.08f); }
static void sfxUpgrade() { for (int i = 0; i < 4; i++) snd::play(snd::mtof(74.f + i * 5), snd::mtof(74.f + i * 5), 0.18f, 1, 0.f, 0.12f, i * 0.05f); }
static void sfxPickup() { snd::play(600, 1800, 0.25f, 0, 0.f, 0.2f); snd::play(900, 2400, 0.2f, 1, 0.f, 0.08f, 0.06f); }
static void sfxOverdrive() { snd::play(120, 2400, 0.7f, 2, 0.3f, 0.35f); snd::play(60, 30, 0.8f, 0, 0.7f, 0.4f, 0.1f); }
static void sfxWin() {
    float n[6] = {62, 65, 69, 74, 77, 81};
    for (int i = 0; i < 6; i++) snd::play(snd::mtof(n[i]), snd::mtof(n[i]), 0.35f, 1, 0.f, 0.14f, i * 0.09f);
}

// ============================================================================
// RENDER HELPERS
// ============================================================================
static SDL_Renderer* R = nullptr;
static SDL_Texture *texAtlas = nullptr, *texOverlay = nullptr;
static SDL_Texture* texLayer[3] = {};
static SDL_Texture *texSky = nullptr, *texScreen = nullptr;
static int layerH[3] = {SH, SH, SH};
static float camX = 0, camY = 0, shakeX = 0, shakeY = 0, camLook = 0;

// Every shape goes into one vertex batch sampling one atlas (white texel, glow, bar,
// tile). With premultiplied alpha an additive vertex is simply one with alpha 0, so
// normal and additive shapes share a blend mode and a frame is a handful of draw
// calls instead of several hundred. Renderers without custom blend modes (software)
// fall back to straight alpha and flush on every blend change.
static constexpr float ATW = 512, ATH = 128;
static bool premul = false, addMode = false;
static SDL_BlendMode blendPM = SDL_BLENDMODE_BLEND;
static std::vector<SDL_Vertex> bv;
static std::vector<int> bi;
static const SDL_FPoint UVW{184 / ATW, 44 / ATH};

static void flush() {
    if (bi.empty()) return;
    SDL_SetTextureBlendMode(texAtlas, premul ? blendPM : addMode ? SDL_BLENDMODE_ADD : SDL_BLENDMODE_BLEND);
    SDL_RenderGeometry(R, texAtlas, bv.data(), (int)bv.size(), bi.data(), (int)bi.size());
    bv.clear(); bi.clear();
}
static void blend(SDL_BlendMode m) {
    bool add = m == SDL_BLENDMODE_ADD;
    if (add != addMode) { if (!premul) flush(); addMode = add; }
}
static SDL_Color vcol(SDL_Color c, bool add) {
    if (!premul) return c;
    return C(c.r * c.a / 255, c.g * c.a / 255, c.b * c.a / 255, add ? 0 : c.a);
}
static void quad(SDL_FPoint a, SDL_FPoint b, SDL_FPoint c, SDL_FPoint d, SDL_Color col) {
    int n = (int)bv.size();
    col = vcol(col, addMode);
    bv.push_back({a, col, UVW}); bv.push_back({b, col, UVW}); bv.push_back({c, col, UVW}); bv.push_back({d, col, UVW});
    for (int k : {0, 1, 2, 0, 2, 3}) bi.push_back(n + k);
}
// Atlas sprite given by its four corners and a pixel rect in the atlas.
static void sprite(SDL_FPoint a, SDL_FPoint b, SDL_FPoint c, SDL_FPoint d, float ux, float uy, float uw, float uh, SDL_Color col, bool add) {
    bool keep = addMode;
    blend(add ? SDL_BLENDMODE_ADD : SDL_BLENDMODE_BLEND);
    int n = (int)bv.size();
    col = vcol(col, add);
    float u0 = ux / ATW, v0 = uy / ATH, u1 = (ux + uw) / ATW, v1 = (uy + uh) / ATH;
    bv.push_back({a, col, {u0, v0}}); bv.push_back({b, col, {u1, v0}}); bv.push_back({c, col, {u1, v1}}); bv.push_back({d, col, {u0, v1}});
    for (int k : {0, 1, 2, 0, 2, 3}) bi.push_back(n + k);
    blend(keep ? SDL_BLENDMODE_ADD : SDL_BLENDMODE_BLEND);
}
// Small fixed-capacity point list: shapes are built every frame without touching the heap.
struct Pts {
    static constexpr int CAP = 48;
    int n = 0;
    SDL_FPoint p[CAP];
    Pts() {}
    Pts(std::initializer_list<SDL_FPoint> l) { for (auto& q : l) push_back(q); }
    void push_back(SDL_FPoint q) { if (n < CAP) p[n++] = q; }
    int size() const { return n; }
    const SDL_FPoint& operator[](int i) const { return p[i]; }
    const SDL_FPoint& back() const { return p[n - 1]; }
};
static void fillPoly(const Pts& p, SDL_Color c) {
    if (p.n < 3) return;
    int b = (int)bv.size();
    c = vcol(c, addMode);
    for (int i = 0; i < p.n; i++) bv.push_back({p.p[i], c, UVW});
    for (int i = 1; i + 1 < p.n; i++) { bi.push_back(b); bi.push_back(b + i); bi.push_back(b + i + 1); }
}
static void line(float x1, float y1, float x2, float y2, float w, SDL_Color c) {
    float dx = x2 - x1, dy = y2 - y1, l = sqrtf(dx * dx + dy * dy);
    if (l < 1e-4f) return;
    float nx = -dy / l * w * 0.5f, ny = dx / l * w * 0.5f;
    quad({x1 + nx, y1 + ny}, {x2 + nx, y2 + ny}, {x2 - nx, y2 - ny}, {x1 - nx, y1 - ny}, c);
}
static void stroke(const Pts& p, float w, SDL_Color c, bool closed = true) {
    for (int i = 0; i + 1 < p.n; i++) line(p[i].x, p[i].y, p[i + 1].x, p[i + 1].y, w, c);
    if (closed && p.n > 2) line(p.back().x, p.back().y, p[0].x, p[0].y, w, c);
}
static void rect(float x, float y, float w, float h, SDL_Color c) { quad({x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}, c); }
static void glow(float x, float y, float rad, SDL_Color c, float k) {
    if (x + rad < 0 || x - rad > SW || y + rad < 0 || y - rad > SH) return;
    c.a = (Uint8)clampf(k * 255.f, 0, 255);
    sprite({x - rad, y - rad}, {x + rad, y - rad}, {x + rad, y + rad}, {x - rad, y + rad}, 0, 0, 128, 128, c, true);
}
static void glowLine(float x1, float y1, float x2, float y2, float th, SDL_Color c, float k) {
    float dx = x2 - x1, dy = y2 - y1, len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-4f) return;
    c.a = (Uint8)clampf(k * 255.f, 0, 255);
    float ux = dx / len * th, uy = dy / len * th;  // along the line; (-uy, ux) is across
    sprite({x1 - ux + uy, y1 - uy - ux}, {x2 + ux + uy, y2 + uy - ux}, {x2 + ux - uy, y2 + uy + ux}, {x1 - ux - uy, y1 - uy + ux}, 130, 0, 128, 32, c, true);
}
static void neonLine(float x1, float y1, float x2, float y2, SDL_Color c, float w = 2.f, float g = 0.6f) {
    blend(SDL_BLENDMODE_ADD);
    glowLine(x1, y1, x2, y2, 12, c, g);
    line(x1, y1, x2, y2, w, c);
    line(x1, y1, x2, y2, w * 0.4f, C(255, 255, 255, 140));
    blend(SDL_BLENDMODE_BLEND);
}

struct Xf {
    float x, y, sx, sy, c, s;
    Xf(float x_, float y_, float sx_ = 1, float sy_ = 1, float rot = 0) : x(x_), y(y_), sx(sx_), sy(sy_), c(1), s(0) {
        if (rot != 0) { c = cosf(rot); s = sinf(rot); }
    }
    SDL_FPoint operator()(float lx, float ly) const {
        lx *= sx; ly *= sy;
        return SDL_FPoint{x + lx * c - ly * s, y + lx * s + ly * c};
    }
};
static Pts ell(const Xf& xf, float lx, float ly, float rx, float ry, float r = 0, int seg = 18) {
    Pts p;
    seg = std::min(seg, (int)Pts::CAP);
    float c = 1, s = 0;
    if (r != 0) { c = cosf(r); s = sinf(r); }
    float da = 2 * PI / seg, cd = cosf(da), sd = sinf(da), ca = 1, sa = 0;  // rotate incrementally
    for (int i = 0; i < seg; i++) {
        float ex = rx * ca, ey = ry * sa;
        p.push_back(xf(lx + ex * c - ey * s, ly + ex * s + ey * c));
        float t = ca * cd - sa * sd; sa = sa * cd + ca * sd; ca = t;
    }
    return p;
}
static void circle(float x, float y, float r, SDL_Color c) { fillPoly(ell(Xf{x, y}, 0, 0, r, r, 0, std::max(8, (int)(r * 1.5f))), c); }
static void tri(const Xf& xf, float ax, float ay, float bx, float by, float cx, float cy, SDL_Color c) { fillPoly({xf(ax, ay), xf(bx, by), xf(cx, cy)}, c); }
static Pts roundRect(const Xf& xf, float x, float y, float w, float h, float r) {
    Pts p;
    struct Cn { float cx, cy, a0; } cs[4] = {{x + w - r, y + h - r, 0}, {x + r, y + h - r, PI * 0.5f}, {x + r, y + r, PI}, {x + w - r, y + r, PI * 1.5f}};
    for (auto& cn : cs)
        for (int i = 0; i <= 4; i++) { float a = cn.a0 + PI * 0.5f * i / 4; p.push_back(xf(cn.cx + r * cosf(a), cn.cy + r * sinf(a))); }
    return p;
}

// ---------- 5x7 bitmap font ----------
static const char* FONT_CH = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ:-!/.+";
static const uint8_t FONT[][7] = {
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E},{0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},{0x0E,0x11,0x01,0x02,0x04,0x08,0x1F},
    {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E},{0x02,0x06,0x0A,0x12,0x1F,0x02,0x02},{0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E},{0x1F,0x01,0x02,0x04,0x08,0x08,0x08},{0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E},
    {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},{0x0E,0x11,0x11,0x1F,0x11,0x11,0x11},{0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E},
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E},{0x1C,0x12,0x11,0x11,0x11,0x12,0x1C},{0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F},
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10},{0x0E,0x11,0x10,0x17,0x11,0x11,0x0F},{0x11,0x11,0x11,0x1F,0x11,0x11,0x11},
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E},{0x07,0x02,0x02,0x02,0x02,0x12,0x0C},{0x11,0x12,0x14,0x18,0x14,0x12,0x11},
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F},{0x11,0x1B,0x15,0x15,0x11,0x11,0x11},{0x11,0x11,0x19,0x15,0x13,0x11,0x11},
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E},{0x1E,0x11,0x11,0x1E,0x10,0x10,0x10},{0x0E,0x11,0x11,0x11,0x15,0x12,0x0D},
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11},{0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E},{0x1F,0x04,0x04,0x04,0x04,0x04,0x04},
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E},{0x11,0x11,0x11,0x11,0x11,0x0A,0x04},{0x11,0x11,0x11,0x15,0x15,0x15,0x0A},
    {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11},{0x11,0x11,0x11,0x0A,0x04,0x04,0x04},{0x1F,0x01,0x02,0x04,0x08,0x10,0x1F},
    {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00},{0x00,0x00,0x00,0x1F,0x00,0x00,0x00},{0x04,0x04,0x04,0x04,0x04,0x00,0x04},
    {0x01,0x01,0x02,0x04,0x08,0x10,0x10},{0x00,0x00,0x00,0x00,0x00,0x0C,0x0C},{0x00,0x04,0x04,0x1F,0x04,0x04,0x00},
};
static float textW(const std::string& s, float sc) { return s.size() * 6 * sc - sc; }
static void text(const std::string& s, float x, float y, float sc, SDL_Color c, bool center = false, float g = 0.f) {
    if (center) x -= textW(s, sc) * 0.5f;
    if (g > 0) {
        blend(SDL_BLENDMODE_ADD);
        for (size_t i = 0; i < s.size(); i++)
            if (s[i] != ' ') glow(x + i * 6 * sc + 2.5f * sc, y + 3.5f * sc, 6.f * sc, c, g);
    }
    blend(SDL_BLENDMODE_BLEND);
    for (size_t i = 0; i < s.size(); i++) {
        const char* f = strchr(FONT_CH, toupper((unsigned char)s[i]));
        if (!f || s[i] == 0) continue;
        const uint8_t* gl = FONT[f - FONT_CH];
        for (int ry = 0; ry < 7; ry++)
            for (int rx = 0; rx < 5;) {
                if (!(gl[ry] & (0x10 >> rx))) { rx++; continue; }
                int r0 = rx;
                while (rx < 5 && (gl[ry] & (0x10 >> rx))) rx++;
                rect(x + i * 6 * sc + r0 * sc, y + ry * sc, (rx - r0) * sc, sc, c);
            }
    }
}

// ---------- generated textures ----------
template <class F>
static SDL_Texture* makeTex(int w, int h, F fn, SDL_BlendMode bm) {
    std::vector<Uint8> px(w * h * 4);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            SDL_Color c = fn(x, y);
            Uint8* p = &px[(y * w + x) * 4];
            p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = c.a;
        }
    SDL_Texture* t = SDL_CreateTexture(R, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    SDL_UpdateTexture(t, nullptr, px.data(), w * 4);
    SDL_SetTextureBlendMode(t, bm);
    return t;
}

// Parallax building layer. Texture is cropped to the building band (no wasted
// transparent fill) and the atmospheric haze is baked into the colors, which is
// mathematically the same as the fullscreen haze rects we used to draw per frame.
static SDL_Color hazeCol(SDL_Color c, int passes) {
    const float a = 28.f / 255.f;
    for (int i = 0; i < passes; i++) {
        c.r = (Uint8)(c.r + (60 - c.r) * a); c.g = (Uint8)(c.g + (10 - c.g) * a); c.b = (Uint8)(c.b + (80 - c.b) * a);
    }
    return c;
}
static SDL_Texture* makeLayer(int idx) {
    const int LWpx = 1600;
    float minH = idx == 0 ? 260.f : idx == 1 ? 190.f : 130.f, maxH = idx == 0 ? 540.f : idx == 1 ? 430.f : 330.f;
    const int Ht = (int)maxH + 50;
    layerH[idx] = Ht;
    const int hz = 2 - idx;
    SDL_Texture* t = SDL_CreateTexture(R, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, LWpx, Ht);
    SDL_SetTextureBlendMode(t, premul ? blendPM : SDL_BLENDMODE_BLEND);
    SDL_SetRenderTarget(R, t);
    SDL_SetRenderDrawColor(R, 0, 0, 0, 0);
    SDL_RenderClear(R);
    std::mt19937 g(100 + idx);
    auto fr = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(g); };
    auto hrect = [&](float x, float y, float w, float h, SDL_Color c) { rect(x, y, w, h, hazeCol(c, hz)); };
    SDL_Color base = idx == 0 ? C(30, 14, 60) : idx == 1 ? C(17, 9, 40) : C(9, 5, 22);
    SDL_Color pal[4] = {C(0, 240, 255), C(255, 40, 200), C(255, 220, 60), C(140, 80, 255)};
    float lit = idx == 0 ? 0.12f : idx == 1 ? 0.2f : 0.28f;
    float x = 0;
    blend(SDL_BLENDMODE_BLEND);
    while (x < LWpx) {
        float bw = fr(60, 170) * (idx == 2 ? 1.3f : 1.f);
        if (x + bw > LWpx) bw = LWpx - x;
        float bh = fr(minH, maxH), top = Ht - bh;
        hrect(x, top, bw, bh, base);
        hrect(x, top, bw, 2, C(pal[idx].r, pal[idx].g, pal[idx].b, 70));
        float ws = idx == 0 ? 0.7f : idx == 1 ? 0.85f : 1.f;
        for (float wy = top + 12; wy < Ht - 10; wy += 14 * ws)
            for (float wx = x + 6; wx < x + bw - 8; wx += 10 * ws)
                if (fr(0, 1) < lit) {
                    SDL_Color c = pal[(int)fr(0, 3.99f)];
                    c.a = (Uint8)fr(60, 200);
                    hrect(wx, wy, 4 * ws, 6 * ws, c);
                }
        if (fr(0, 1) < 0.35f && bw > 50) {
            SDL_Color c = pal[(int)fr(0, 3.99f)];
            float sx = x + fr(10, bw - 30), sy = top + fr(20, 120), sh2 = fr(40, 110);
            hrect(sx - 6, sy - 6, 22, sh2 + 12, C(c.r, c.g, c.b, 40));
            hrect(sx - 3, sy - 3, 16, sh2 + 6, C(c.r, c.g, c.b, 70));
            hrect(sx, sy, 10, sh2, C(c.r, c.g, c.b, 230));
            hrect(sx + 3, sy + 3, 4, sh2 - 6, C(255, 255, 255, 180));
        }
        if (fr(0, 1) < 0.4f) {
            float ax = x + bw * fr(0.2f, 0.8f);
            hrect(ax, top - 40, 2, 40, base);
            hrect(ax - 2, top - 44, 6, 4, C(255, 30, 60, 220));
        }
        x += bw + fr(0, 25);
    }
    flush();
    SDL_SetRenderTarget(R, nullptr);
    return t;
}

// ============================================================================
// WORLD
// ============================================================================
static int LW = 240;
static constexpr int LH = 18;
static std::vector<uint8_t> tiles;  // 0 empty, 1 solid, 2 one-way platform
static int tileAt(int tx, int ty) {
    if (tx < 0 || tx >= LW) return 1;
    if (ty < 0 || ty >= LH) return 0;
    return tiles[ty * LW + tx];
}
static bool solid(int tx, int ty) { return tileAt(tx, ty) == 1; }
static int groundTop(int tx) {
    if (tx < 0 || tx >= LW) return -1;
    for (int ty = 0; ty < LH; ty++) if (tiles[ty * LW + tx] == 1) return ty;
    return -1;
}

static void moveBody(float& x, float& y, float w, float h, float& vx, float& vy, bool& onGround, bool& hitWall, bool drop, float dt) {
    hitWall = false;
    x += vx * dt;
    int ty0 = (int)floorf(y / TS), ty1 = (int)floorf((y + h - 0.01f) / TS);
    if (vx > 0) {
        int tx = (int)floorf((x + w) / TS);
        for (int ty = ty0; ty <= ty1; ty++) if (solid(tx, ty)) { x = tx * TS - w - 0.001f; vx = 0; hitWall = true; break; }
    } else if (vx < 0) {
        int tx = (int)floorf(x / TS);
        for (int ty = ty0; ty <= ty1; ty++) if (solid(tx, ty)) { x = (tx + 1) * TS + 0.001f; vx = 0; hitWall = true; break; }
    }
    float prevBottom = y + h;
    y += vy * dt;
    onGround = false;
    int tx0 = (int)floorf(x / TS), tx1 = (int)floorf((x + w - 0.01f) / TS);
    if (vy >= 0) {
        int ty = (int)floorf((y + h) / TS);
        for (int tx = tx0; tx <= tx1; tx++) {
            int t = tileAt(tx, ty);
            if (t == 1 || (t == 2 && !drop && prevBottom <= ty * TS + 1.f)) { y = ty * TS - h; vy = 0; onGround = true; break; }
        }
    } else {
        int ty = (int)floorf(y / TS);
        for (int tx = tx0; tx <= tx1; tx++) if (solid(tx, ty)) { y = (ty + 1) * TS; vy = 0; break; }
    }
}

enum Veg { CUCUMBER, TOMATO, CARROT, GARLIC, VEG_N };
struct VegInfo { const char* name; SDL_Color col; float speed, grav, cooldown; int dmg; };
static const VegInfo VEG[VEG_N] = {
    {"CUCUMBER", C(80, 255, 120), 1150, 500, 0.15f, 1},
    {"TOMATO", C(255, 60, 70), 760, 1500, 0.45f, 2},
    {"CARROT", C(255, 150, 30), 1350, 250, 0.32f, 2},
    {"GARLIC", C(220, 200, 255), 820, 1600, 0.26f, 1},
};

// The first four also roam the levels; the rest exist only as bosses.
enum EType { RAT, PIGEON, RACCOON, CAT, HEDGEHOG, TOAD, BAT, MOLE, SPIDER, BEAR };
// One unique boss per level. w/h are unscaled, hover is the height above the floor.
struct BossInfo { EType t; const char* name; float w, h, sc, hover; int hp; };
static const BossInfo BOSSES[] = {
    {RAT, "RAT KING", 34, 20, 2.8f, 0, 40},          {PIGEON, "PIGEON LORD", 30, 24, 2.8f, 220, 50},
    {CAT, "NEON TOMCAT", 36, 26, 2.8f, 0, 60},       {RACCOON, "TRASH BANDIT", 40, 34, 2.8f, 0, 70},
    {HEDGEHOG, "SPIKE ROLLER", 32, 24, 2.8f, 0, 80}, {TOAD, "TOXIC TOAD", 38, 26, 3.0f, 0, 90},
    {BAT, "SONIC BAT", 30, 24, 2.6f, 240, 100},      {MOLE, "DRILL MOLE", 36, 28, 2.7f, 0, 110},
    {SPIDER, "WEB WIDOW", 38, 24, 2.7f, 420, 120},   {BEAR, "URSA PRIME", 46, 38, 3.4f, 0, 170},
};
static SDL_Color enemyCol(EType t) {
    switch (t) {
        case RAT: return C(255, 60, 200);
        case PIGEON: return C(60, 220, 255);
        case RACCOON: return C(255, 140, 40);
        case CAT: return C(255, 230, 60);
        case HEDGEHOG: return C(120, 150, 255);
        case TOAD: return C(150, 255, 40);
        case BAT: return C(190, 80, 255);
        case MOLE: return C(255, 170, 100);
        case SPIDER: return C(255, 50, 80);
        case BEAR: return C(90, 230, 255);
    }
    return C(255, 255, 255);
}
struct Enemy {
    int id; EType t; float x, y, w, h, vx = 0, vy = 0; int hp; float flash = 0, anim = 0, timer = 0, homeX = 0, baseY = 0, dash = 0;
    int dir = -1; bool onGround = false, hitWall = false, dead = false;
    bool boss = false, wasAir = false, hidden = false; int mode = 0, combo = 0; float sq = 1, tongue = 0; float sc = 1, atkT = 2, modeT = 0, maxHp = 1;
};
// Boss projectiles
enum EKind { EGG, SHOCK, TRASH, SPIKE, ACID, PUDDLE, RING, ROCK, WEB, METEOR };
struct EProj { float x, y, vx, vy, grav, r; int kind; float life, delay = 0; bool dead = false; };
struct Proj { float x, y, vx, vy, rot, vr; int type; float life; int pierce, bounces; int hit[4]; int nhit; int dmg; float sc; bool dead = false; };
struct Particle { float x, y, vx, vy, life, maxLife, size, grav, drag; SDL_Color c; int kind; };
struct Popup { float x, y, life; std::string s; SDL_Color c; };
struct Drop { float x, y, z, vz, speed, len; };
enum PKind { PK_UPGRADE, PK_CELL };
struct Pickup { float x, y, vy, t; int kind; bool dead = false, onGround = false, hitWall = false; };

struct Player {
    float x = 0, y = 0, vx = 0, vy = 0, w = 28, h = 44;
    bool onGround = false, hitWall = false, jumpHeld = false;
    int hp = 5, facing = 1, veg = 0, ammo = 0;
    float jarT = 0, refillFx = 0;
    float invuln = 0, slowT = 0, coyote = 0, jumpBuf = 0, dropT = 0;
    float squash = 0, squashV = 0, slosh = 0, sloshV = 0, prevVx = 0;
    float cooldown = 0, blink = 3, run = 0, dripT = 0;
};

enum State { TITLE, PLAY, DEAD, WIN, VICTORY };
static State state = TITLE;
static Player P;
static std::vector<Enemy> enemies;
static std::vector<Proj> projs;
static std::vector<Particle> parts;
static std::vector<Popup> popups;
static std::vector<Drop> rain;
static int level = 1, score = 0, nextId = 1, combo = 0;
static float comboT = 0, hitstop = 0, trauma = 0, stateT = 0, gameT = 0, goalX = 0, hintT = 8;
static float aimX = 1, aimY = 0, mouseX = SW / 2, mouseY = SH / 2;
static bool mouseFire = false, keyFire = false;
// Aim source: the mouse takes over when it moves, I/K take over when pressed.
static bool useMouseAim = false;
static float aimAngle = 0.18f;  // keyboard aim elevation, radians, up is positive
static bool paused = false, quitGame = false;
static int menuSel = 0;
static float uiT = 0;  // runs while paused too
static constexpr int MAX_LEVEL = 10;
static std::vector<EProj> eprojs;
static std::vector<Enemy> spawnQ;  // minions spawned mid-update, appended after the enemy loop
static int arenaTx = 0, levelStartScore = 0;
static bool arenaLocked = false, bossDead = false;
static float bossIntroT = 0;
static const char* bossName = "";
static bool bossRaged = false;
static std::vector<Pickup> pickups;

// Upgrades: picking one up opens a 4-way choice, one per direction.
enum UpgKind { U_ATK, U_SPD, U_SPC, U_FUN, U_N };  // left, right, up, down
static const char* UPG_NAME[U_N] = {"ATTACK", "SPEED", "SPECIAL", "FUN"};
static const SDL_Color UPG_COL[U_N] = {C(255, 70, 90), C(0, 240, 255), C(190, 110, 255), C(255, 220, 60)};
struct Upg { int lv[U_N] = {}; };
static Upg upg, upgAtStart;
static bool choosing = false;
static float chooseT = 0;
static int chooseSel = -1;

// OVERDRIVE ultimate: charged by taking and dealing damage. After it ends it goes on
// cooldown; a boss fight, a boss enraging or an ULT CELL pickup breaks the cooldown.
static constexpr float ULT_DUR = 9.f, ULT_CD = 30.f;
static float ultCharge = 0, ultT = 0, ultCd = 0, ultBannerT = 0, ultAtStart = 0;
static bool ultReady() { return ultCharge >= 100.f && ultCd <= 0 && ultT <= 0; }

static void spawnP(float x, float y, float vx, float vy, float life, float size, SDL_Color c, int kind = 1, float grav = 600, float drag = 1.5f) {
    if (parts.size() > 2500) return;
    parts.push_back(Particle{x, y, vx, vy, life, life, size, grav, drag, c, kind});
}
static void burst(float x, float y, int n, SDL_Color c, float spd, int kind, float life = 0.6f, float size = 3, float grav = 600) {
    for (int i = 0; i < n; i++) {
        float a = frand(0, 2 * PI), s = frand(0.3f, 1.f) * spd;
        spawnP(x, y, cosf(a) * s, sinf(a) * s, life * frand(0.6f, 1.2f), size * frand(0.6f, 1.4f), c, kind, grav);
    }
}
static void popup(float x, float y, const std::string& s, SDL_Color c) { popups.push_back(Popup{x, y, 1.f, s, c}); }

static void genLevel(int lvl) {
    gen.seed(777 + lvl * 31);
    LW = 220 + lvl * 30;
    tiles.assign(LW * LH, 0);
    auto setT = [&](int tx, int ty, int v) { if (tx >= 0 && tx < LW && ty >= 0 && ty < LH) tiles[ty * LW + tx] = (uint8_t)v; };
    int x = 0, h = 3;
    while (x < LW - 16) {
        int len = (x < 12) ? 16 : irand(5, 12);
        int start = x;
        for (int i = 0; i < len && x < LW; i++, x++)
            for (int ty = LH - h; ty < LH; ty++) setT(x, ty, 1);
        if (x > 18 && frand(0, 1) < 0.65f) {
            int pl = irand(3, 6), px = start + irand(0, std::max(0, len - pl)), py = LH - h - irand(2, 3);
            for (int i = 0; i < pl; i++) setT(px + i, py, 2);
            if (frand(0, 1) < 0.4f && py - 3 > 3) {
                int px2 = px + irand(-2, 3), py2 = py - 3;
                for (int i = 0; i < irand(3, 5); i++) setT(px2 + i, py2, 2);
            }
        }
        if (x > 18 && frand(0, 1) < 0.15f) {  // neon pillar
            int px = start + len / 2;
            for (int i = 1; i <= 2; i++) setT(px, LH - h - i, 1);
        }
        if (x > 18) {
            if (frand(0, 1) < 0.55f) {
                int gap = irand(2, 3 + (lvl > 1 ? 1 : 0));
                if (gap >= 4) for (int i = 1; i < gap - 1; i++) setT(x + i, LH - h - 1, 2);
                x += gap;
            }
            h = std::clamp(h + irand(-2, 2), 2, 7);
        }
    }
    // Boss arena: flat floor, two dodge platforms, exit portal at the far wall.
    arenaTx = LW - 30;
    for (int tx = arenaTx - 4; tx < LW; tx++)
        for (int ty = 0; ty < LH; ty++) setT(tx, ty, ty >= LH - 3 ? 1 : 0);
    for (int i = 0; i < 5; i++) { setT(arenaTx + 6 + i, LH - 6, 2); setT(arenaTx + 19 + i, LH - 6, 2); }
    goalX = (LW - 3) * TS;

    enemies.clear(); projs.clear(); parts.clear(); popups.clear(); eprojs.clear(); spawnQ.clear();
    float density = std::min(0.22f + lvl * 0.05f, 0.5f);
    for (int tx = 24; tx < arenaTx - 6; tx++) {
        if (frand(0, 1) > density / 1.0f * 0.5f) continue;
        int gt = groundTop(tx);
        if (gt < 0 || groundTop(tx - 1) != gt || groundTop(tx + 1) != gt) continue;
        float r = frand(0, 1);
        EType t = r < 0.38f ? RAT : r < 0.6f ? PIGEON : r < 0.8f ? CAT : RACCOON;
        Enemy e{};
        e.id = nextId++; e.t = t; e.dir = frand(0, 1) < 0.5f ? -1 : 1;
        switch (t) {
            case RAT: e.w = 34; e.h = 20; e.hp = 2; break;
            case PIGEON: e.w = 30; e.h = 24; e.hp = 1; break;
            case CAT: e.w = 36; e.h = 26; e.hp = 3; break;
            default: e.w = 40; e.h = 34; e.hp = 4 + lvl / 2; break;
        }
        e.x = tx * TS + TS * 0.5f - e.w * 0.5f;
        e.y = gt * TS - e.h - (t == PIGEON ? frand(120, 200) : 0.f);
        e.homeX = e.x; e.baseY = e.y; e.timer = frand(0, 3);
        enemies.push_back(e);
        tx += irand(4, 8);
    }
    {
        Enemy b{};
        b.id = nextId++; b.boss = true;
        static_assert(sizeof BOSSES / sizeof *BOSSES == MAX_LEVEL, "one boss per level");
        const BossInfo& bi = BOSSES[std::clamp(lvl, 1, MAX_LEVEL) - 1];
        b.t = bi.t; bossName = bi.name; b.sc = bi.sc;
        b.w = bi.w * bi.sc; b.h = bi.h * bi.sc;
        b.hp = bi.hp; b.maxHp = (float)b.hp;
        b.x = (arenaTx + 20) * TS; b.y = (LH - 3) * TS - b.h - bi.hover;
        b.homeX = b.x; b.baseY = b.y; b.atkT = 1.5f;
        enemies.push_back(b);
    }
    pickups.clear();
    auto place = [&](int tx, int kind) {
        for (int t = tx; t < tx + 30 && t < arenaTx - 6; t++) {
            int gt = groundTop(t);
            if (gt < 0) continue;
            pickups.push_back(Pickup{t * TS + TS / 2 - 13, gt * TS - 90.f, 0, frand(0, 6), kind});
            return;
        }
    };
    for (int k = 1; k <= 3; k++) place(arenaTx * k / 4, PK_UPGRADE);
    place(arenaTx * 3 / 5, PK_CELL);
    arenaLocked = false; bossDead = false; bossIntroT = 0; bossRaged = false;
}

static void respawnNear(float wx) {
    int tx = (int)(wx / TS);
    for (int t = tx; t > 1; t--) {
        int g = groundTop(t);
        if (g >= 0 && groundTop(t - 1) == g && groundTop(t + 1) == g) {
            P.x = t * TS + TS / 2 - P.w / 2; P.y = g * TS - P.h - 2; P.vx = P.vy = 0;
            return;
        }
    }
    P.x = 3 * TS; P.y = 5 * TS;
}

static void initJar();
static void startLevel(bool fresh) {
    if (fresh) { level = 1; score = 0; upg = Upg{}; ultCharge = 0; }
    levelStartScore = score; upgAtStart = upg; ultAtStart = ultCharge;
    ultT = ultCd = ultBannerT = 0; choosing = false;
    genLevel(level);
    P = Player{};
    P.hp = 5;
    initJar();
    respawnNear(4 * TS);
    camX = 0;
    state = PLAY; stateT = 0; hintT = level == 1 ? 9.f : 3.f;
}

static void retryLevel() { score = levelStartScore; upg = upgAtStart; ultCharge = ultAtStart; startLevel(false); }

// ============================================================================
// GAMEPLAY
// ============================================================================
static void addTrauma(float t) { trauma = std::min(1.f, trauma + t); }

static void addUlt(float v) { if (ultCd <= 0 && ultT <= 0) ultCharge = std::min(100.f, ultCharge + v); }
static void activateUlt() {
    if (!ultReady() || state != PLAY) return;
    ultT = ULT_DUR; ultCharge = 0; ultBannerT = 1.6f;
    float cx = P.x + P.w / 2, cy = P.y + P.h / 2;
    burst(cx, cy, 60, C(255, 60, 200), 700, 0, 0.7f, 3, 0);
    burst(cx, cy, 40, C(255, 215, 60), 500, 1, 0.9f, 4, 200);
    for (int i = 0; i < 6; i++) spawnP(cx, cy, 0, 0, 0.5f, 40 + i * 14, C(255, 80, 220), 4, 0, 0);
    P.invuln = 0; addTrauma(0.6f); hitstop = 0.08f;
    sfxOverdrive();
}
static void breakUltCd(float x, float y, const char* why) {
    bool was = ultCd > 0;
    ultCd = 0;
    if (ultT <= 0) ultCharge = std::min(100.f, ultCharge + 30.f);
    if (was) popup(x, y, std::string("COOLDOWN BROKEN ") + why, C(255, 80, 220));
}
static float throwCooldown(int veg) { return VEG[veg].cooldown * powf(0.84f, (float)upg.lv[U_SPD]) * (ultT > 0 ? 0.4f : 1.f); }
static int extraShots() { return std::min(upg.lv[U_SPC], 4); }
static int extraPierce() { return std::max(0, upg.lv[U_SPC] - 4) + (ultT > 0 ? 2 : 0); }
static float vegScale() { return 1.f + 0.2f * std::min(upg.lv[U_FUN], 5); }
static std::string upgDesc(int k) {
    int n = upg.lv[k] + 1;  // the level this pick would reach
    switch (k) {
        case U_ATK: return "DAMAGE +1";
        case U_SPD: return "THROW FASTER";
        case U_SPC: return n <= 4 ? "MULTISHOT +1" : "PIERCE +1";
        default: return n == 1 ? "RAINBOW BIG VEG" : n == 2 ? "CONFETTI KILLS" : n == 3 ? "PICKLE BOMBS" : "EVEN BIGGER VEG";
    }
}
static void applyUpgrade(int k) {
    upg.lv[k]++;
    choosing = false;
    popup(P.x + P.w / 2, P.y - 30, std::string(UPG_NAME[k]) + " UP", UPG_COL[k]);
    burst(P.x + P.w / 2, P.y + P.h / 2, 40, UPG_COL[k], 500, 0, 0.6f, 3, 0);
    mouseFire = keyFire = false;
    sfxUpgrade();
}

static void hurtPlayer(float fromX) {
    if (P.invuln > 0 || state != PLAY || ultT > 0) return;
    P.hp--;
    addUlt(34);
    P.invuln = 1.3f;
    float dir = (P.x + P.w / 2 < fromX) ? -1.f : 1.f;
    P.vx = dir * 380; P.vy = -480;
    addTrauma(0.55f);
    hitstop = 0.05f;
    sfxHurt();
    float cx = P.x + P.w / 2, cy = P.y + P.h / 2;
    burst(cx, cy, 14, C(200, 250, 255), 420, 2, 0.6f, 4, 900);
    burst(cx, cy, 18, C(80, 230, 90), 300, 1, 0.7f, 3, 900);
    combo = 0;
    if (P.hp == 1 && ultReady()) activateUlt();  // in danger: overdrive kicks in by itself
    if (P.hp <= 0) {
        state = DEAD; stateT = 0;
        burst(cx, cy, 40, C(200, 250, 255), 600, 2, 1.0f, 5, 1000);
        burst(cx, cy, 60, C(80, 230, 90), 500, 1, 1.2f, 4, 1000);
        burst(cx, cy, 8, C(40, 140, 40), 350, 3, 1.5f, 6, 1100);
        sfxBoom();
        addTrauma(1.f);
    }
}

static void damageEnemy(Enemy& e, int dmg, float kx);
static void dropPickup(float x, float y, int kind) { pickups.push_back(Pickup{x - 13, y - 13, -420, 0, kind}); }
static void killEnemy(Enemy& e) {
    if (e.boss) {
        dropPickup(e.x + e.w / 2 - 30, e.y + e.h / 2, PK_UPGRADE);
        dropPickup(e.x + e.w / 2 + 30, e.y + e.h / 2, PK_CELL);
        e.dead = true; bossDead = true;
        int pts = 2000 * level;
        score += pts;
        float cx = e.x + e.w / 2, cy = e.y + e.h / 2;
        burst(cx, cy, 80, C(255, 215, 60), 800, 0, 0.9f, 4, 300);
        burst(cx, cy, 60, C(255, 60, 200), 500, 1, 1.2f, 6, 700);
        for (int i = 0; i < 10; i++) spawnP(cx + frand(-60, 60), cy + frand(-40, 40), 0, 0, 0.6f, 50 + i * 8, C(255, 120, 60), 4, 0, 0);
        popup(cx, e.y - 20, "BOSS DOWN +" + std::to_string(pts), C(255, 215, 60));
        for (auto& o : enemies)
            if (!o.dead && !o.boss && o.x > arenaTx * TS) { o.dead = true; burst(o.x + o.w / 2, o.y + o.h / 2, 16, C(255, 215, 60), 400, 0, 0.5f, 3, 300); }
        eprojs.clear();
        trauma = 1.f; hitstop = 0.12f;
        sfxBoom(); sfxWin();
        return;
    }
    e.dead = true;
    combo++; comboT = 2.5f;
    int pts = (e.t == RACCOON ? 300 : e.t == CAT ? 200 : 100) * std::min(combo, 8);
    score += pts;
    SDL_Color c = enemyCol(e.t);
    float cx = e.x + e.w / 2, cy = e.y + e.h / 2;
    burst(cx, cy, 26, c, 520, 0, 0.5f, 3, 300);
    burst(cx, cy, 14, c, 260, 1, 0.8f, 4, 800);
    popup(cx, e.y - 10, "+" + std::to_string(pts) + (combo > 1 ? " X" + std::to_string(std::min(combo, 8)) : ""), c);
    addTrauma(0.22f);
    sfxKill();
    addUlt(3);
    float r = frand(0, 1);
    if (r < 0.07f) dropPickup(cx, cy, PK_UPGRADE);
    else if (r < 0.10f) dropPickup(cx, cy, PK_CELL);
    if (upg.lv[U_FUN] >= 2)  // confetti
        for (int i = 0; i < 24; i++) { float a = frand(0, 2 * PI), sp = frand(150, 520); spawnP(cx, cy, cosf(a) * sp, sinf(a) * sp - 200, frand(0.7f, 1.3f), 3, hue(frand(0, 1)), 2, 700, 1.f); }
    if (upg.lv[U_FUN] >= 3) {  // pickle bomb: pickles fly out and pop the critters around
        burst(cx, cy, 5, C(40, 140, 40), 380, 3, 1.2f, 6, 1100);
        for (int i = 0; i < 8; i++) spawnP(cx, cy, 0, 0, 0.3f, 20 + i * 6, C(80, 255, 110), 4, 0, 0);
        for (auto& o : enemies) {
            if (o.dead || o.boss || &o == &e) continue;
            float dx = o.x + o.w / 2 - cx, dy = o.y + o.h / 2 - cy;
            if (dx * dx + dy * dy < 110 * 110) damageEnemy(o, 1, dx > 0 ? 1.f : -1.f);
        }
    }
}

static void damageEnemy(Enemy& e, int dmg, float kx) {
    if (e.dead || e.hidden) return;
    bool wasRage = e.hp * 2 < e.maxHp;
    e.hp -= dmg; e.flash = 0.1f;
    addUlt(dmg * 1.5f);
    if (e.boss && !wasRage && e.hp * 2 < e.maxHp && e.hp > 0 && !bossRaged) { bossRaged = true; breakUltCd(P.x + P.w / 2, P.y - 50, "- RAGE"); }
    if (e.t != PIGEON && !e.boss) { e.vx += kx * 160; if (e.onGround) e.vy = -180; }
    sfxHit();
    if (e.hp <= 0) killEnemy(e);
}

static void explode(float x, float y, int dmg, float sc) {
    float rad = 80 * sc;
    for (auto& e : enemies) {
        if (e.dead) continue;
        float dx = clampf(x, e.x, e.x + e.w) - x, dy = clampf(y, e.y, e.y + e.h) - y;
        if (dx * dx + dy * dy < rad * rad) damageEnemy(e, dmg, e.x + e.w / 2 > x ? 1.f : -1.f);
    }
    burst(x, y, 40, C(255, 50, 60), 480, 1, 0.7f, 4, 900);
    burst(x, y, 20, C(255, 180, 120), 600, 0, 0.35f, 3, 200);
    for (int i = 0; i < 8; i++) spawnP(x, y, frand(-60, 60), frand(-60, 60), 0.35f, 30 + i * 4, C(255, 40, 60), 4, 0, 4);
    addTrauma(0.4f);
    sfxBoom();
}

// The player never picks a veggie. The jar holds a few throws of one veggie and is
// refilled from a shuffle bag (every veggie once per bag, never the same twice in a
// row), with the next two shown in the HUD so you can plan around them. Unused brine
// sours after JAR_TIME and is swapped anyway; the last throw of a jar is a big one.
static constexpr int VEG_AMMO[VEG_N] = {14, 5, 7, 8};
static constexpr float JAR_TIME = 8.f;
static std::vector<int> vegBag;
static int vegNext[2] = {0, 1};
static int drawFromBag(int avoid) {
    if (vegBag.empty()) { for (int i = 0; i < VEG_N; i++) vegBag.push_back(i); std::shuffle(vegBag.begin(), vegBag.end(), gen); }
    int k = (int)vegBag.size() - 1;
    if (vegBag[k] == avoid && k > 0) std::swap(vegBag[k], vegBag[0]);
    int v = vegBag.back(); vegBag.pop_back();
    return v;
}
static void refillJar(const char* why) {
    int v = vegNext[0];
    vegNext[0] = vegNext[1];
    vegNext[1] = drawFromBag(vegNext[0]);
    P.veg = v; P.ammo = VEG_AMMO[v]; P.jarT = JAR_TIME; P.refillFx = 1;
    P.sloshV += 140 * (frand(0, 1) < 0.5f ? 1 : -1);  // brine splashes
    burst(P.x + P.w / 2, P.y + 6, 14, VEG[v].col, 260, 1, 0.45f, 2.5f, 800);
    if (why) popup(P.x + P.w / 2, P.y - 24, std::string(why) + " " + VEG[v].name, VEG[v].col);
    snd::play(300, 900, 0.18f, 0, 0.3f, 0.18f);  // glug
}
static void initJar() {
    vegBag.clear();
    vegNext[0] = drawFromBag(-1); vegNext[1] = drawFromBag(vegNext[0]);
    refillJar(nullptr);
}

static void throwVeg() {
    // OVERDRIVE: salad mode, every throw is the next veggie and nothing runs out.
    if (ultT > 0) P.veg = (P.veg + 1) % VEG_N;
    const VegInfo& vi = VEG[P.veg];
    bool last = ultT <= 0 && P.ammo == 1;
    float cx = P.x + P.w / 2, cy = P.y + 10;
    float dx = aimX;
    int n = 1 + extraShots();
    for (int i = 0; i < n; i++) {
        float a = atan2f(aimY, aimX) + (i - (n - 1) * 0.5f) * 0.13f, ux = cosf(a), uy = sinf(a);
        Proj p{};
        p.x = cx + ux * 12; p.y = cy + uy * 12;
        p.vx = ux * vi.speed + P.vx * 0.3f;
        p.vy = uy * vi.speed + std::min(0.f, P.vy * 0.3f);
        p.type = P.veg; p.life = 3.f;
        p.rot = a;
        p.vr = P.veg == CUCUMBER ? 18.f * (ux >= 0 ? 1 : -1) : P.veg == CARROT ? 0.f : frand(-12, 12);
        p.pierce = (P.veg == CARROT ? 3 : 0) + extraPierce();
        p.bounces = P.veg == GARLIC ? 4 : 0;
        p.dmg = (vi.dmg + upg.lv[U_ATK] + (last ? 2 : 0)) * (ultT > 0 ? 2 : 1);
        p.sc = vegScale() * (last ? 1.7f : 1.f);
        projs.push_back(p);
    }
    P.cooldown = throwCooldown(P.veg);
    P.vx -= dx * 40;
    P.sloshV -= dx * 120;
    P.squash = -0.08f;
    if (dx != 0) P.facing = dx > 0 ? 1 : -1;
    burst(cx + aimX * 12, cy + aimY * 12, last ? 20 : 6, vi.col, last ? 400 : 220, 0, 0.18f, 2, 0);
    sfxThrow();
    if (last) { addTrauma(0.15f); snd::play(200, 70, 0.2f, 2, 0.4f, 0.2f); }
    if (ultT <= 0 && --P.ammo <= 0) { refillJar("REFILL"); P.cooldown += 0.25f; }
}

static void updatePlayer(float dt, const Uint8* ks) {
    bool left = ks[SDL_SCANCODE_A] || ks[SDL_SCANCODE_LEFT];
    bool right = ks[SDL_SCANCODE_D] || ks[SDL_SCANCODE_RIGHT];
    bool down = ks[SDL_SCANCODE_S] || ks[SDL_SCANCODE_DOWN];
    float in = (right ? 1.f : 0.f) - (left ? 1.f : 0.f);
    P.slowT -= dt;
    const float maxV = P.slowT > 0 ? 170 : ultT > 0 ? 470 : 390, accG = 4200, accA = 2800, dec = 3600;
    float acc = P.onGround ? accG : accA;
    if (in != 0) {
        if (P.vx * in < 0) acc *= 1.6f;  // fast turnaround
        P.vx += in * acc * dt;
        if (fabsf(P.vx) > maxV) P.vx = lerpf(P.vx, in * maxV, std::min(1.f, 12 * dt));
        if (!useMouseAim) P.facing = in > 0 ? 1 : -1;
    } else {
        float d = (P.onGround ? dec : dec * 0.35f) * dt;
        if (fabsf(P.vx) <= d) P.vx = 0; else P.vx -= d * (P.vx > 0 ? 1 : -1);
    }

    P.coyote = P.onGround ? 0.1f : P.coyote - dt;
    P.jumpBuf -= dt;
    P.dropT -= dt;
    if (P.jumpBuf > 0 && P.coyote > 0) {
        if (down && P.onGround && tileAt((int)((P.x + P.w / 2) / TS), (int)((P.y + P.h + 2) / TS)) == 2) {
            P.dropT = 0.2f;
        } else {
            P.vy = P.slowT > 0 ? -640 : -860; P.squash = 0.25f; sfxJump();
            burst(P.x + P.w / 2, P.y + P.h, 8, C(120, 255, 160), 160, 1, 0.35f, 2.5f, 300);
        }
        P.jumpBuf = 0; P.coyote = 0;
    }
    float g = 2400;
    if (P.jumpHeld && fabsf(P.vy) < 90) g *= 0.55f;  // apex hang
    if (P.vy > 0) g *= 1.15f;
    P.vy = std::min(P.vy + g * dt, 1250.f);

    bool was = P.onGround;
    float prevVy = P.vy;
    moveBody(P.x, P.y, P.w, P.h, P.vx, P.vy, P.onGround, P.hitWall, P.dropT > 0 || (down && P.jumpHeld), dt);
    if (!was && P.onGround && prevVy > 200) {
        P.squash = -std::min(0.32f, prevVy / 3500.f);
        if (prevVy > 500) { sfxLand(); burst(P.x + P.w / 2, P.y + P.h, 10, C(150, 120, 255), 200, 1, 0.3f, 2.5f, 200); }
    }

    // squash spring & brine slosh spring
    P.squashV += (-320 * P.squash - 16 * P.squashV) * dt;
    P.squash += P.squashV * dt;
    float ax = (P.vx - P.prevVx) / dt;
    P.prevVx = P.vx;
    P.sloshV += (-170 * P.slosh - 6 * P.sloshV - ax * 0.32f) * dt;
    P.slosh = clampf(P.slosh + P.sloshV * dt, -9, 9);

    P.invuln -= dt;
    P.cooldown -= dt;
    P.refillFx -= dt * 2;
    if (ultT <= 0) { P.jarT -= dt; if (P.jarT <= 0) refillJar("SOUR -"); }
    if (P.onGround && fabsf(P.vx) > 50) P.run += dt * fabsf(P.vx) * 0.03f;
}

static void updateEnemy(Enemy& e, float dt) {
    float pcx = P.x + P.w / 2, pcy = P.y + P.h / 2;
    float ecx = e.x + e.w / 2, ecy = e.y + e.h / 2;
    float dxp = pcx - ecx;
    e.timer += dt; e.anim += dt; e.flash -= dt;
    switch (e.t) {
        case RAT: {
            float target = e.dir * 150.f;
            e.vx = lerpf(e.vx, target, std::min(1.f, 6 * dt));
            break;
        }
        case CAT: {
            if (e.dash > 0) { e.dash -= dt; e.vx = e.dir * 520.f; }
            else {
                e.vx = lerpf(e.vx, e.dir * 60.f, std::min(1.f, 5 * dt));
                if (e.timer > 1.2f && fabsf(dxp) < 420 && fabsf(pcy - ecy) < 110) {
                    e.dir = dxp > 0 ? 1 : -1; e.dash = 0.55f; e.timer = 0; e.vy = -200;
                    snd::play(500, 1100, 0.15f, 2, 0.2f, 0.1f);
                }
            }
            break;
        }
        case RACCOON: {
            if (e.onGround) {
                e.vx = lerpf(e.vx, 0, std::min(1.f, 10 * dt));
                if (e.timer > 1.4f) {
                    e.timer = frand(0, 0.5f);
                    if (fabsf(dxp) < 600) e.dir = dxp > 0 ? 1 : -1;
                    e.vx = e.dir * 240.f; e.vy = -680;
                }
            }
            break;
        }
        case PIGEON: {
            float ty = e.baseY + sinf(e.timer * 3.f) * 25.f;
            if (fabsf(dxp) < 380) { ty = pcy - e.h / 2; e.dir = dxp > 0 ? 1 : -1; e.vx = lerpf(e.vx, e.dir * 210.f, std::min(1.f, 2 * dt)); }
            else {
                e.vx = lerpf(e.vx, e.dir * 110.f, std::min(1.f, 2 * dt));
                if ((e.x > e.homeX + 220 && e.dir > 0) || (e.x < e.homeX - 220 && e.dir < 0)) e.dir = -e.dir;
            }
            e.vy = (ty - e.y) * 2.2f;
            e.x += e.vx * dt; e.y += e.vy * dt;
            return;
        }
        default: break;
    }
    e.vy = std::min(e.vy + 2200 * dt, 1200.f);
    moveBody(e.x, e.y, e.w, e.h, e.vx, e.vy, e.onGround, e.hitWall, false, dt);
    if (e.t == RAT || (e.t == CAT && e.dash <= 0)) {
        float fx = e.dir > 0 ? e.x + e.w + 2 : e.x - 2;
        int t = tileAt((int)floorf(fx / TS), (int)floorf((e.y + e.h + 4) / TS));
        if (e.hitWall || (e.onGround && t == 0)) e.dir = -e.dir;
    } else if (e.t == CAT && e.hitWall) e.dir = -e.dir;
    if (e.y > LH * TS + 200) e.dead = true;
}

static void updateProj(Proj& p, float dt) {
    const VegInfo& vi = VEG[p.type];
    float px = p.x, py = p.y;
    p.vy += vi.grav * dt;
    p.x += p.vx * dt; p.y += p.vy * dt;
    p.life -= dt;
    if (p.type == CARROT) p.rot = atan2f(p.vy, p.vx); else p.rot += p.vr * dt;
    if (p.life <= 0 || p.y > LH * TS + 100) { p.dead = true; return; }
    if (solid((int)floorf(p.x / TS), (int)floorf(p.y / TS))) {
        if (p.type == GARLIC && p.bounces > 0) {
            p.bounces--;
            if (solid((int)floorf(px / TS), (int)floorf(p.y / TS))) { p.vx = -p.vx * 0.75f; p.x = px; }
            else { p.vy = -p.vy * 0.65f; p.y = py; p.vx *= 0.85f; }
            sfxBounce();
            burst(p.x, p.y, 4, vi.col, 150, 0, 0.2f, 2, 0);
        } else if (p.type == TOMATO) { explode(p.x, p.y, p.dmg, p.sc); p.dead = true; return; }
        else {
            burst(px, py, 10, vi.col, 260, 1, 0.4f, 2.5f, 700);
            snd::play(300, 120, 0.06f, 0, 0.7f, 0.1f);
            p.dead = true; return;
        }
    }
    for (auto& e : enemies) {
        if (e.dead || e.hidden) continue;
        float hr = 8 * p.sc;
        if (p.x + hr < e.x || p.x - hr > e.x + e.w || p.y + hr < e.y || p.y - hr > e.y + e.h) continue;
        bool already = false;
        for (int i = 0; i < p.nhit; i++) if (p.hit[i] == e.id) already = true;
        if (already) continue;
        float kx = p.vx > 0 ? 1.f : -1.f;
        burst(p.x, p.y, 8, vi.col, 300, 0, 0.25f, 2.5f, 200);
        if (p.type == TOMATO) { explode(p.x, p.y, p.dmg, p.sc); p.dead = true; return; }
        damageEnemy(e, p.dmg, kx);
        if (p.pierce > 0 && p.nhit < 4) { p.pierce--; p.hit[p.nhit++] = e.id; continue; }
        if (p.type == GARLIC && p.bounces > 0 && p.nhit < 4) { p.hit[p.nhit++] = e.id; p.vy = -420; p.vx *= -0.5f; p.bounces--; return; }
        p.dead = true; return;
    }
}

static void eshoot(float x, float y, float vx, float vy, float grav, float r, int kind, float life = 4.f, float delay = 0) {
    eprojs.push_back(EProj{x, y, vx, vy, grav, r, kind, life, delay});
}
static void shockwaves(float x, float spd) {
    float gy = (LH - 3) * TS - 14;
    eshoot(x, gy, -spd, 0, 0, 14, 1, 2.5f);
    eshoot(x, gy, spd, 0, 0, 14, 1, 2.5f);
    addTrauma(0.45f);
    sfxBoom();
}

// Each boss: telegraphed attacks on timers; below half HP it enrages
// (faster, shorter cooldowns, extra shockwaves/projectiles).
static void updateBoss(Enemy& e, float dt) {
    e.anim += dt; e.flash -= dt; e.timer += dt;
    if (bossIntroT > 0.8f) return;  // wait for the WARNING banner
    float pcx = P.x + P.w / 2, ecx = e.x + e.w / 2, dxp = pcx - ecx;
    bool rage = e.hp * 2 < e.maxHp;
    float sp = (1.f + 0.05f * (level - 1)) * (rage ? 1.25f : 1.f);
    float cd = rage ? 0.6f : 1.f;
    int face = dxp > 0 ? 1 : -1;
    e.modeT -= dt;
    auto telegraph = [&]() { if (fmodf(e.modeT, 0.16f) < 0.08f) e.flash = 0.03f; };
    switch (e.t) {
        case RAT: {
            if (e.mode == 0) {
                e.dir = face;
                e.vx = lerpf(e.vx, face * 90.f * sp, std::min(1.f, 4 * dt));
                e.atkT -= dt;
                if (e.atkT <= 0) {
                    int minions = 0;
                    for (auto& o : enemies) minions += !o.dead && !o.boss && o.x > arenaTx * TS;
                    if (minions < 4 && frand(0, 1) < 0.4f) {
                        for (int i = 0; i < 2; i++) {
                            Enemy m{}; m.id = nextId++; m.t = RAT; m.w = 34; m.h = 20; m.hp = 2; m.dir = i ? 1 : -1;
                            m.x = ecx - 17 + m.dir * 30; m.y = e.y + e.h - 30; m.vy = -420; m.vx = m.dir * 150.f;
                            spawnQ.push_back(m);
                        }
                        snd::play(900, 300, 0.25f, 2, 0.3f, 0.2f);
                        e.atkT = 2.f * cd;
                    } else { e.mode = 1; e.modeT = 0.55f; snd::play(200, 600, 0.5f, 2, 0.2f, 0.18f); }
                }
            } else if (e.mode == 1) { e.vx = 0; e.dir = face; telegraph(); if (e.modeT <= 0) { e.mode = 2; e.modeT = 1.6f; } }
            else if (e.mode == 2) {
                e.vx = e.dir * 640.f * sp;
                if (e.hitWall || e.modeT <= 0) {
                    e.mode = 3; e.modeT = 0.7f; addTrauma(0.5f); sfxBoom();
                    if (rage) shockwaves(ecx, 380);
                }
            } else { e.vx = 0; if (e.modeT <= 0) { e.mode = 0; e.atkT = 1.6f * cd; } }
            break;
        }
        case CAT: {
            if (e.mode == 0) {
                e.dir = face;
                e.vx = lerpf(e.vx, face * 120.f * sp, std::min(1.f, 4 * dt));
                e.atkT -= dt;
                if (e.atkT <= 0 && e.onGround) {
                    if (frand(0, 1) < 0.5f) { e.mode = 1; e.modeT = 0.35f; }
                    else {
                        e.mode = 4; e.vy = -950; e.vx = clampf(dxp / 0.85f, -650, 650); e.wasAir = false;
                        snd::play(400, 1200, 0.2f, 2, 0.2f, 0.15f);
                    }
                }
            } else if (e.mode == 1) {
                e.vx = 0; e.dir = face; telegraph();
                if (e.modeT <= 0) { e.mode = 2; e.modeT = 0.9f; snd::play(500, 1100, 0.15f, 2, 0.2f, 0.15f); }
            } else if (e.mode == 2) {
                e.vx = e.dir * 700.f * sp;
                if (e.hitWall || e.modeT <= 0) { e.mode = 0; e.atkT = 1.3f * cd; }
            } else if (e.mode == 4) {
                if (!e.onGround) e.wasAir = true;
                else if (e.wasAir) {
                    e.mode = 0; e.atkT = 1.2f * cd; e.vx = 0; addTrauma(0.3f);
                    if (rage) shockwaves(ecx, 420); else sfxLand();
                }
            }
            break;
        }
        case RACCOON: {
            if (e.mode == 0) {
                e.dir = face;
                e.vx = lerpf(e.vx, 0, std::min(1.f, 6 * dt));
                if (e.timer > (rage ? 1.1f : 2.2f)) {
                    e.timer = 0;
                    eshoot(ecx, e.y + 10, clampf(dxp, -520, 520), -650, 1300, 13, 2);
                    snd::play(300, 150, 0.15f, 2, 0.4f, 0.15f);
                }
                e.atkT -= dt;
                if (e.atkT <= 0 && e.onGround) { e.mode = 1; e.modeT = 0.4f; }
            } else if (e.mode == 1) {
                telegraph(); e.vx = 0;
                if (e.modeT <= 0) { e.mode = 4; e.vy = -1050; e.vx = clampf(dxp, -480, 480) * sp; e.wasAir = false; }
            } else if (e.mode == 4) {
                if (!e.onGround) e.wasAir = true;
                else if (e.wasAir) { e.mode = 0; e.atkT = 1.6f * cd; e.vx = 0; shockwaves(ecx, 430 * sp); }
            }
            break;
        }
        case PIGEON: {
            float minX = (arenaTx + 1) * TS, maxX = LW * TS - TS - e.w, groundY = (LH - 3) * TS;
            if (e.mode == 0) {
                float tx = clampf(pcx - e.w / 2 + sinf(e.timer * 0.8f) * 200, minX, maxX);
                e.vx = lerpf(e.vx, clampf((tx - e.x) * 2, -260 * sp, 260 * sp), std::min(1.f, 3 * dt));
                if (fabsf(e.vx) > 5) e.dir = e.vx > 0 ? 1 : -1;
                e.vy = (e.baseY + sinf(e.timer * 2.f) * 30 - e.y) * 3;
                e.dash -= dt;
                if (e.dash <= 0) {
                    e.dash = 0.9f * cd;
                    eshoot(ecx, e.y + e.h * 0.8f, e.vx * 0.3f, 50, 900, 9, 0);
                    if (rage) { eshoot(ecx, e.y + e.h * 0.8f, -180, -100, 900, 9, 0); eshoot(ecx, e.y + e.h * 0.8f, 180, -100, 900, 9, 0); }
                    snd::play(700, 400, 0.08f, 0, 0.1f, 0.1f);
                }
                e.atkT -= dt;
                if (e.atkT <= 0) { e.mode = 1; e.modeT = 0.5f; snd::play(300, 900, 0.45f, 2, 0.3f, 0.15f); }
            } else if (e.mode == 1) {
                e.vx *= 0.9f; e.vy = -60; telegraph();
                if (e.modeT <= 0) { e.mode = 2; e.modeT = 1.4f; e.homeX = pcx; }
            } else if (e.mode == 2) {
                float dx = e.homeX - e.w / 2 - e.x, dy = groundY - e.h - 6 - e.y, l = sqrtf(dx * dx + dy * dy) + 1;
                e.vx = dx / l * 620 * sp; e.vy = dy / l * 620 * sp;
                e.dir = dx > 0 ? 1 : -1;
                if (l < 20 || e.modeT <= 0) { e.mode = 3; e.modeT = 0.f; addTrauma(0.3f); }
            } else {
                e.vx *= 0.95f; e.vy = (e.baseY - e.y) * 2.5f;
                if (fabsf(e.y - e.baseY) < 15 || e.modeT < -1.5f) { e.mode = 0; e.atkT = 4.f * cd; }
            }
            e.x = clampf(e.x + e.vx * dt, minX, maxX);
            e.y += e.vy * dt;
            return;
        }
        case HEDGEHOG: {  // rolls up and bounces around the arena, or fires a fan of spikes
            if (e.mode == 0) {
                e.dir = face;
                e.vx = lerpf(e.vx, face * 80.f * sp, std::min(1.f, 4 * dt));
                e.atkT -= dt;
                if (e.atkT <= 0 && e.onGround) {
                    e.mode = ++e.combo % 2 ? 1 : 4; e.modeT = 0.5f; e.vx = 0;
                    snd::play(250, 900, 0.45f, 2, 0.2f, 0.15f);
                }
            } else if (e.mode == 1) { e.vx = 0; e.dir = face; telegraph(); if (e.modeT <= 0) { e.mode = 2; e.modeT = rage ? 4.2f : 3.f; } }
            else if (e.mode == 2) {
                if (e.hitWall) { e.dir = -e.dir; addTrauma(0.25f); sfxLand(); }
                e.vx = e.dir * 470.f * sp;
                if (e.onGround) e.vy = -760;  // high enough to run under
                if (e.modeT <= 0) { e.mode = 3; e.modeT = 1.2f; }
            } else if (e.mode == 3) { e.vx = lerpf(e.vx, 0, std::min(1.f, 8 * dt)); if (e.modeT <= 0) { e.mode = 0; e.atkT = 1.f * cd; } }
            else {
                telegraph(); e.vx = 0;
                if (e.modeT <= 0) {
                    int n = rage ? 11 : 7;
                    for (int i = 0; i < n; i++) {
                        float a = -PI * (0.1f + 0.8f * i / (n - 1));
                        eshoot(ecx, e.y + 10, cosf(a) * 620, sinf(a) * 620, 700, 8, SPIKE);
                    }
                    snd::play(1200, 300, 0.2f, 2, 0.4f, 0.25f);
                    e.mode = 0; e.atkT = 1.2f * cd;
                }
            }
            break;
        }
        case TOAD: {  // hops, spits acid that leaves puddles, lashes with its tongue
            float my = e.y + e.h * 0.5f;
            if (e.mode == 0) {
                e.dir = face;
                e.vx = e.onGround ? 0 : e.vx;
                if (e.onGround) e.atkT -= dt;
                if (e.atkT <= 0 && e.onGround) {
                    if (++e.combo % 3 == 0) { e.mode = 1; e.modeT = 0.45f; }
                    else if (fabsf(dxp) < 430 && e.combo % 3 == 2) { e.mode = 2; e.modeT = 0.4f; }
                    else { e.vy = -640; e.vx = face * 280.f * sp; e.atkT = 0.45f * cd; snd::play(160, 320, 0.15f, 0, 0.1f, 0.25f); }
                }
            } else if (e.mode == 1) {
                telegraph();
                if (e.modeT <= 0) {
                    for (int i = -1; i <= 1; i++) eshoot(ecx, e.y + 6, clampf(dxp + i * 150, -620, 620), -700, 1400, 11, ACID);
                    snd::play(400, 120, 0.25f, 2, 0.5f, 0.25f);
                    e.mode = 0; e.atkT = 0.8f * cd;
                }
            } else if (e.mode == 2) { e.dir = face; telegraph(); if (e.modeT <= 0) { e.mode = 3; e.modeT = 0.4f; snd::play(900, 200, 0.2f, 1, 0.2f, 0.2f); } }
            else {
                e.tongue = 400 * sinf(PI * clampf(1 - e.modeT / 0.4f, 0, 1));
                float m0 = ecx + e.dir * e.w * 0.4f, m1 = m0 + e.dir * e.tongue;
                if (P.x + P.w > std::min(m0, m1) && P.x < std::max(m0, m1) && P.y < my + 12 && P.y + P.h > my - 12) hurtPlayer(ecx);
                if (e.modeT <= 0) { e.tongue = 0; e.mode = 0; e.atkT = 0.7f * cd; }
            }
            break;
        }
        case BAT: {  // hovers in figure eights, fires sonic rings, sweeps the arena in a U
            float minX = (arenaTx + 1) * TS + 10, maxX = LW * TS - 20 - e.w, gy = (LH - 3) * TS;
            if (e.mode == 0) {
                float tx = (minX + maxX) / 2 + sinf(e.timer * 0.9f) * 380, ty = e.baseY + sinf(e.timer * 1.8f) * 60;
                e.vx = (tx - e.x) * 2.5f; e.vy = (ty - e.y) * 3;
                e.dir = face;
                e.dash -= dt;
                if (e.dash <= 0 && e.combo > 0) {  // rest of the volley
                    e.combo--; e.dash = e.combo ? 0.18f : 1.5f * cd;
                    float dx = dxp, dy = P.y + P.h / 2 - (e.y + e.h / 2), l = sqrtf(dx * dx + dy * dy) + 1;
                    eshoot(ecx, e.y + e.h / 2, dx / l * 380 * sp, dy / l * 380 * sp, 0, 10, RING, 3.f);
                    snd::play(1800, 900, 0.12f, 0, 0.f, 0.15f);
                } else if (e.dash <= 0) e.combo = rage ? 5 : 3;
                e.atkT -= dt;
                if (e.atkT <= 0) { e.mode = 1; e.modeT = 1.f; e.homeX = e.x < (minX + maxX) / 2 ? minX : maxX; }
            } else if (e.mode == 1) {
                telegraph();
                e.vx = (e.homeX - e.x) * 6; e.vy = (e.baseY - e.y) * 4;
                e.dir = e.homeX == minX ? 1 : -1;
                if (e.modeT <= 0) { e.mode = 2; e.modeT = 1.5f / sp; snd::play(700, 250, 0.8f, 2, 0.3f, 0.15f); }
            } else {
                float k = clampf(1 - e.modeT * sp / 1.5f, 0, 1), to = e.homeX == minX ? maxX : minX;
                e.x = lerpf(e.homeX, to, k);
                e.y = lerpf(e.baseY, gy - e.h - 8, sinf(PI * k));
                e.vx = e.vy = 0;
                if (k >= 1) { e.mode = 0; e.atkT = 4.f * cd; e.timer = to == maxX ? 1.7f : 5.2f; }
            }
            e.x = clampf(e.x + e.vx * dt, minX, maxX);
            e.y += e.vy * dt;
            return;
        }
        case MOLE: {  // lobs rocks, digs in (untouchable), erupts under the player
            float minX = (arenaTx + 1) * TS + 4, maxX = LW * TS - 4 - e.w;
            if (e.mode == 0) {
                e.dir = face; e.vx = 0;
                e.dash -= dt; e.atkT -= dt;
                if (e.dash <= 0) {
                    e.dash = 0.8f * cd;
                    for (int i = 0; i < (rage ? 2 : 1); i++) eshoot(ecx, e.y, clampf(dxp + (i ? frand(-200, 200) : 0), -650, 650), -680, 1360, 12, ROCK);
                    snd::play(220, 110, 0.12f, 2, 0.5f, 0.18f);
                }
                if (e.atkT <= 0 && e.onGround) { e.mode = 1; e.modeT = 0.45f; snd::play(120, 400, 0.45f, 2, 0.6f, 0.2f); }
            } else if (e.mode == 1) {
                e.vx = 0; e.sq = clampf(e.modeT / 0.45f, 0.02f, 1);
                if (e.modeT <= 0) { e.mode = 2; e.modeT = 1.6f; e.hidden = true; }
            } else if (e.mode == 2) {
                e.vx = clampf(dxp * 5, -420 * sp, 420 * sp);
                e.x = clampf(e.x, minX, maxX);
                if (frand(0, 1) < dt * 40) spawnP(ecx + frand(-30, 30), (LH - 3) * TS - 3, frand(-60, 60), frand(-220, -80), 0.5f, 3.5f, enemyCol(MOLE), 1, 700);
                if (e.modeT <= 0) { e.mode = 3; e.modeT = 0.5f; e.vx = 0; }
            } else if (e.mode == 3) {
                e.vx = 0;
                addTrauma(dt * 3);
                if (frand(0, 1) < dt * 120) spawnP(ecx + frand(-40, 40), (LH - 3) * TS - 3, frand(-40, 40), frand(-420, -160), 0.5f, 4, C(255, 80, 60), 1, 700);
                if (e.modeT <= 0) {
                    e.mode = 4; e.hidden = false; e.sq = 1; e.vy = -820; e.wasAir = false;
                    addTrauma(0.4f); sfxBoom();
                    for (int i = -2; i <= 2; i++) if (rage && i) eshoot(ecx, e.y, i * 160.f, -620, 1300, 10, ROCK);
                }
            } else {
                if (!e.onGround) e.wasAir = true;
                else if (e.wasAir) { e.mode = 0; e.atkT = 2.6f * cd; e.dash = 0.4f; addTrauma(0.25f); sfxLand(); }
            }
            break;
        }
        case SPIDER: {  // hangs on a thread, snares with webs, drops on the player, climbs back
            float minX = (arenaTx + 1) * TS + 10, maxX = LW * TS - 20 - e.w, floorY = (LH - 3) * TS - e.h;
            e.dir = face;
            if (e.mode == 0) {
                e.vx = lerpf(e.vx, clampf(dxp * 2, -260 * sp, 260 * sp), std::min(1.f, 4 * dt));
                e.vy = (e.baseY + sinf(e.timer * 2.5f) * 14 - e.y) * 4;
                e.dash -= dt; e.atkT -= dt;
                if (e.dash <= 0) {
                    e.dash = 1.4f * cd;
                    float dx = dxp, dy = P.y + P.h / 2 - (e.y + e.h);
                    for (int i = rage ? -1 : 0; i <= (rage ? 1 : 0); i++) {
                        float a = atan2f(dy, dx) + i * 0.3f;
                        eshoot(ecx, e.y + e.h * 0.8f, cosf(a) * 470, sinf(a) * 470, 0, 13, WEB);
                    }
                    snd::play(600, 1500, 0.15f, 0, 0.3f, 0.12f);
                }
                if (e.atkT <= 0 && fabsf(dxp) < 70) { e.mode = 1; e.modeT = 0.4f; }
            } else if (e.mode == 1) { e.vx = 0; e.vy = -40; telegraph(); if (e.modeT <= 0) { e.mode = 2; e.vy = 300; } }
            else if (e.mode == 2) {
                e.vx = 0; e.vy = std::min(e.vy + 3600 * dt, 1250.f);
                if (e.y >= floorY) {
                    e.y = floorY; e.vy = 0; e.mode = 3; e.modeT = rage ? 0.9f : 1.4f;
                    addTrauma(0.5f); sfxBoom();
                    for (int i = -1; i <= 1; i += 2) { eshoot(ecx, floorY, i * 260.f, -420, 900, 8, SPIKE); eshoot(ecx, floorY, i * 430.f, -300, 900, 8, SPIKE); }
                }
            } else if (e.mode == 3) { e.vx = e.vy = 0; if (e.modeT <= 0) e.mode = 4; }
            else { e.vx = 0; e.vy = -430 * sp; if (e.y <= e.baseY) { e.mode = 0; e.atkT = 2.f * cd; } }
            e.x = clampf(e.x + e.vx * dt, minX, maxX);
            e.y = std::min(e.y + e.vy * dt, floorY);
            return;
        }
        case BEAR: {  // final boss: charge with a rockfall, double slam, meteor roar, claw volley
            float groundY = (LH - 3) * TS, ax0 = (arenaTx + 1) * TS + 30, ax1 = LW * TS - 30;
            if (e.mode == 0) {
                e.dir = face;
                e.vx = lerpf(e.vx, face * 110.f * sp, std::min(1.f, 4 * dt));
                e.atkT -= dt;
                if (e.atkT <= 0 && e.onGround) {
                    e.mode = 1 + e.combo++ % 4; e.modeT = 0.55f; e.vx = 0;  // 1 charge 2 slam 3 roar 4 claws
                    snd::play(110, 60, 0.5f, 2, 0.5f, 0.35f);
                }
            } else if (e.mode <= 4) {
                e.vx = 0; telegraph();
                if (e.mode == 1) e.dir = face;
                if (e.modeT > 0) break;
                if (e.mode == 1) { e.mode = 5; e.modeT = 2.f; e.hitWall = false; }
                else if (e.mode == 2) { e.mode = 6; e.vy = -900; e.vx = clampf(dxp, -420, 420); e.wasAir = false; }
                else if (e.mode == 3) {
                    int n = rage ? 10 : 7;
                    for (int i = 0; i < n; i++) {
                        float mx = i % 3 == 0 ? pcx + frand(-30, 30) : frand(ax0, ax1);
                        eshoot(clampf(mx, ax0, ax1), 10, 0, 420, 700, 14, METEOR, 6.f, 0.7f + i * 0.16f);
                    }
                    addTrauma(0.6f); sfxBoom();
                    e.mode = 7; e.modeT = 1.2f;
                } else {
                    for (int i = 0; i < (rage ? 5 : 3); i++) eshoot(ecx + e.dir * e.w * 0.5f, groundY - 26 - i * 46, e.dir * (430.f + i * 70) * sp, 0, 0, 9, SPIKE, 4.f);
                    snd::play(1000, 200, 0.25f, 2, 0.5f, 0.25f);
                    e.mode = 7; e.modeT = 0.7f;
                }
            } else if (e.mode == 5) {
                if (e.hitWall || e.modeT <= 0) {
                    e.mode = 7; e.modeT = 1.2f; e.vx = 0; addTrauma(0.8f); sfxBoom();
                    for (int i = 0; i < (rage ? 8 : 5); i++) eshoot(frand(ax0, ax1), 10, 0, 100, 1200, 12, ROCK, 5.f, 0.5f + i * 0.12f);
                } else e.vx = e.dir * 600.f * sp;
            } else if (e.mode == 6) {
                if (!e.onGround) e.wasAir = true;
                else if (e.wasAir) {
                    e.vx = 0; shockwaves(ecx, 320);
                    if (rage) shockwaves(ecx, 560);
                    e.mode = 7; e.modeT = 0.8f;
                }
            } else { e.vx = lerpf(e.vx, 0, std::min(1.f, 8 * dt)); if (e.modeT <= 0) { e.mode = 0; e.atkT = 0.9f * cd; } }
            break;
        }
    }
    e.vy = std::min(e.vy + 2200 * dt, 1400.f);
    moveBody(e.x, e.y, e.w, e.h, e.vx, e.vy, e.onGround, e.hitWall, true, dt);
}

static SDL_Color eprojCol(int kind) {
    switch (kind) {
        case EGG: return C(255, 240, 180);
        case SHOCK: return C(255, 40, 200);
        case TRASH: return C(0, 240, 255);
        case SPIKE: return C(140, 170, 255);
        case ACID: case PUDDLE: return C(150, 255, 40);
        case RING: return C(200, 110, 255);
        case ROCK: return C(255, 170, 100);
        case WEB: return C(230, 230, 255);
        default: return C(255, 110, 40);
    }
}
static void updateEProjs(float dt) {
    static std::vector<EProj> born;
    born.clear();
    for (auto& q : eprojs) {
        if (q.dead) continue;
        if (q.delay > 0) { q.delay -= dt; continue; }  // telegraphed: not live yet
        q.vy += q.grav * dt;
        q.x += q.vx * dt; q.y += q.vy * dt;
        q.life -= dt;
        if (q.kind == RING) q.r += 12 * dt;
        float fx = q.kind == SHOCK ? q.x + (q.vx > 0 ? q.r : -q.r) : q.x;
        bool hit = q.kind != PUDDLE && q.kind != RING && solid((int)floorf(fx / TS), (int)floorf(q.y / TS));
        if (q.life <= 0 || hit) {
            q.dead = true;
            if (q.kind == ACID && hit && q.vy > 0 && !solid((int)floorf(q.x / TS), (int)floorf(q.y / TS) - 1)) born.push_back(EProj{q.x, floorf(q.y / TS) * TS - 6, 0, 0, 0, 26, PUDDLE, 3.2f});
            if (q.kind != PUDDLE && q.kind != RING) burst(q.x, q.y, q.kind == METEOR ? 24 : 12, eprojCol(q.kind), 260, 1, 0.4f, 2.5f, 700);
            if (q.kind == METEOR) { addTrauma(0.15f); snd::play(140, 40, 0.3f, 0, 0.8f, 0.25f); }
            continue;
        }
        float hy = q.kind == PUDDLE ? 6 : q.r;
        if (q.x + q.r > P.x + 3 && q.x - q.r < P.x + P.w - 3 && q.y + hy > P.y + 3 && q.y - hy < P.y + P.h) {
            if (q.kind == WEB) {  // a web does not hurt, it slows
                P.slowT = 1.6f; q.dead = true;
                burst(q.x, q.y, 16, eprojCol(WEB), 160, 2, 0.6f, 4, 200);
                continue;
            }
            hurtPlayer(q.x);
            if (q.kind != SHOCK && q.kind != PUDDLE) q.dead = true;
        }
    }
    eprojs.insert(eprojs.end(), born.begin(), born.end());
    eprojs.erase(std::remove_if(eprojs.begin(), eprojs.end(), [](const EProj& q) { return q.dead; }), eprojs.end());
}

static void updatePickups(float dt) {
    for (auto& k : pickups) {
        if (k.dead) continue;
        k.t += dt;
        float vx = 0;
        k.vy = std::min(k.vy + 1400 * dt, 900.f);
        moveBody(k.x, k.y, 26, 26, vx, k.vy, k.onGround, k.hitWall, false, dt);
        if (k.y > LH * TS + 100) { k.dead = true; continue; }
        if (P.x < k.x + 26 + 6 && P.x + P.w > k.x - 6 && P.y < k.y + 26 + 6 && P.y + P.h > k.y - 6) {
            k.dead = true;
            float cx = k.x + 13, cy = k.y + 13;
            if (k.kind == PK_CELL) {
                ultCharge = 100; ultCd = 0;
                popup(cx, cy - 20, "ULT CELL - OVERDRIVE READY", C(255, 80, 220));
                burst(cx, cy, 40, C(255, 80, 220), 500, 0, 0.6f, 3, 0);
                sfxPickup();
            } else {
                choosing = true; chooseT = 0; chooseSel = -1;
                mouseFire = keyFire = P.jumpHeld = false; P.jumpBuf = 0;
                burst(cx, cy, 40, C(255, 215, 60), 500, 0, 0.6f, 3, 0);
                sfxPickup();
                return;  // the choice overlay freezes the game from here
            }
        }
    }
    pickups.erase(std::remove_if(pickups.begin(), pickups.end(), [](const Pickup& k) { return k.dead; }), pickups.end());
}

static void updateParticles(float dt) {
    for (auto& q : parts) {
        float py = q.y;
        q.vy += q.grav * dt;
        float k = expf(-q.drag * dt);
        q.vx *= k; q.vy *= k;
        q.x += q.vx * dt; q.y += q.vy * dt;
        if (q.kind != 0 && q.kind != 4 && solid((int)floorf(q.x / TS), (int)floorf(q.y / TS))) { q.y = py; q.vy *= -0.3f; q.vx *= 0.6f; }
        q.life -= dt;
    }
    parts.erase(std::remove_if(parts.begin(), parts.end(), [](const Particle& q) { return q.life <= 0; }), parts.end());
}

static void stepGame(float dt, const Uint8* ks) {
    if (state == PLAY) {
        updatePlayer(dt, ks);
        if (ultT > 0) { ultT -= dt; if (ultT <= 0) { ultT = 0; ultCd = ULT_CD; } }
        else if (ultCd > 0) ultCd -= dt;
        if ((mouseFire || keyFire) && P.cooldown <= 0) throwVeg();
        if (!arenaLocked && P.x > (arenaTx + 2) * TS) {
            // Seal the arena behind the player: no way out until the boss is dead.
            arenaLocked = true; bossIntroT = 2.6f;
            for (int ty = 0; ty < LH - 3; ty++) tiles[ty * LW + arenaTx] = 1;
            for (int ty = 0; ty < LH - 3; ty++) burst(arenaTx * TS + TS / 2, ty * TS + TS / 2, 3, C(255, 40, 60), 200, 0, 0.4f, 3, 0);
            addTrauma(0.6f); sfxBoom();
            breakUltCd(P.x + P.w / 2, P.y - 50, "- BOSS");
        }
        for (auto& e : enemies) {
            if (e.dead) continue;
            if (e.boss) { if (!arenaLocked) continue; updateBoss(e, dt); }
            else { if (fabsf(e.x - P.x) > 1300) continue; updateEnemy(e, dt); }
            if (!e.dead && !e.hidden && P.x < e.x + e.w - 4 && P.x + P.w > e.x + 4 && P.y < e.y + e.h - 4 && P.y + P.h > e.y + 4)
                hurtPlayer(e.x + e.w / 2);
        }
        for (auto& m : spawnQ) enemies.push_back(m);
        spawnQ.clear();
        for (auto& p : projs) if (!p.dead) updateProj(p, dt);
        updateEProjs(dt);
        if (!choosing) updatePickups(dt);
        if (P.y > LH * TS + 80 && state == PLAY) {
            hurtPlayer(P.x);
            if (state == PLAY) { respawnNear(P.x); P.invuln = 1.5f; }
        }
        if (P.x + P.w / 2 > goalX && state == PLAY && bossDead) {
            state = level >= MAX_LEVEL ? VICTORY : WIN; stateT = 0; score += 1000 * level + P.hp * 250; sfxWin();
            burst(goalX, P.y, 80, C(0, 240, 255), 700, 0, 0.9f, 3, 100);
        }
    }
    updateParticles(dt);
}

// ============================================================================
// MENU: title screen and pause (Esc)
// ============================================================================
static bool menuOpen() { return state == TITLE || paused; }
static std::vector<const char*> menuItems() {
    if (state == TITLE) return {"PLAY", "QUIT"};
    return {"CONTINUE", "RESTART LEVEL", "MAIN MENU", "QUIT"};
}
static float menuItemY(int i) { return state == TITLE ? 530 + i * 42.f : 300 + i * 56.f; }
static void setPaused(bool on) {
    paused = on; menuSel = 0;
    mouseFire = keyFire = P.jumpHeld = false;
    P.jumpBuf = 0;
    sfxSwitch();
}
static void menuActivate() {
    std::string it = menuItems()[menuSel];
    if (it == "QUIT") { quitGame = true; return; }
    if (it == "PLAY") startLevel(true);
    else if (it == "RESTART LEVEL") retryLevel();
    else if (it == "MAIN MENU") {
        state = TITLE; level = 1; score = 0;
        genLevel(1);
        P = Player{};
        camX = camLook = trauma = hitstop = 0;
    }
    setPaused(false);
}
static void menuMove(int d) {
    int n = (int)menuItems().size();
    menuSel = (menuSel + d + n) % n;
    sfxSwitch();
}
static int menuHit(float mx, float my) {
    for (int i = 0; i < (int)menuItems().size(); i++)
        if (fabsf(mx - SW / 2) < 220 && my > menuItemY(i) - 8 && my < menuItemY(i) + 34) return i;
    return -1;
}

// ============================================================================
// DRAWING
// ============================================================================
static void drawSky() {
    SDL_Color top = C(6, 3, 20), mid = C(40, 8, 60), bot = C(90, 20, 90);
    std::vector<SDL_Vertex> v = {
        {{0, 0}, top, {0, 0}}, {{SW, 0}, top, {0, 0}}, {{SW, SH * 0.55f}, mid, {0, 0}}, {{0, SH * 0.55f}, mid, {0, 0}},
        {{0, SH}, bot, {0, 0}}, {{SW, SH}, bot, {0, 0}}};
    int idx[] = {0, 1, 2, 0, 2, 3, 3, 2, 5, 3, 5, 4};
    SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_NONE);
    SDL_RenderGeometry(R, nullptr, v.data(), 6, idx, 12);
    blend(SDL_BLENDMODE_BLEND);

    // synthwave sun
    float sx = 880, sy = 300, sr = 150;
    blend(SDL_BLENDMODE_ADD);
    glow(sx, sy, sr * 2.6f, C(255, 40, 160), 0.35f);
    blend(SDL_BLENDMODE_BLEND);
    std::vector<SDL_Vertex> sv; std::vector<int> si;
    sv.push_back({{sx, sy}, C(255, 120, 120), {0, 0}});
    for (int i = 0; i <= 48; i++) {
        float a = 2 * PI * i / 48, y = sy + sinf(a) * sr;
        float t = (y - (sy - sr)) / (2 * sr);
        sv.push_back({{sx + cosf(a) * sr, y}, C(255, (int)lerpf(230, 30, t), (int)lerpf(90, 150, t)), {0, 0}});
        if (i > 0) { si.push_back(0); si.push_back(i); si.push_back(i + 1); }
    }
    flush();
    SDL_RenderGeometry(R, nullptr, sv.data(), (int)sv.size(), si.data(), (int)si.size());
    for (int i = 0; i < 7; i++) {
        float y = sy + 10 + i * i * 3.2f + i * 8, hgt = 2 + i * 1.6f;
        float t = clampf(y / SH, 0, 1);
        SDL_Color c = t < 0.55f ? C((int)lerpf(6, 40, t / 0.55f), (int)lerpf(3, 8, t / 0.55f), (int)lerpf(20, 60, t / 0.55f))
                                : C((int)lerpf(40, 90, (t - 0.55f) / 0.45f), (int)lerpf(8, 20, (t - 0.55f) / 0.45f), (int)lerpf(60, 90, (t - 0.55f) / 0.45f));
        rect(sx - sr - 2, y, sr * 2 + 4, hgt, c);
    }
}

static SDL_Texture* makeSky() {
    SDL_Texture* t = SDL_CreateTexture(R, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, SW, SH);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
    SDL_SetRenderTarget(R, t);
    drawSky();
    rect(0, 0, SW, SH, C(60, 10, 80, 28));
    rect(0, 0, SW, SH, C(60, 10, 80, 28));
    flush();
    SDL_SetRenderTarget(R, nullptr);
    return t;
}

// Screen-space columns of background that are actually visible: solid ground hides
// everything behind it, so sky and city layers are only filled down to its top edge.
struct BgRun { float x0, x1, yb; };
static std::vector<BgRun> bgRuns;
static void findBgRuns() {
    bgRuns.clear();
    float ox = -camX + shakeX, oy = -camY + shakeY;
    int tx0 = (int)floorf(-ox / TS), tx1 = (int)floorf((SW - ox) / TS);
    for (int tx = tx0; tx <= tx1; tx++) {
        int top = LH;
        if (tx >= 0 && tx < LW) while (top > 0 && tiles[(top - 1) * LW + tx] == 1) top--;
        float yb = top == LH ? (float)SH : clampf(top * TS + oy + 2, 0, SH);
        float x0 = std::max(0.f, tx * TS + ox), x1 = std::min((float)SW, (tx + 1) * TS + ox);
        if (x1 <= x0) continue;
        if (!bgRuns.empty() && bgRuns.back().yb == yb) bgRuns.back().x1 = x1;
        else bgRuns.push_back({x0, x1, yb});
    }
}
static void bgTexture(SDL_Texture* t, float off, float y, float w, float h, int copies) {
    static std::vector<SDL_Vertex> v; static std::vector<int> ix;
    v.clear(); ix.clear();
    for (int k = 0; k < copies; k++) {
        float dx = off + k * w;
        for (auto& r : bgRuns) {
            float x0 = std::max(dx, r.x0), x1 = std::min(dx + w, r.x1), y0 = std::max(0.f, y), y1 = std::min(y + h, r.yb);
            if (x1 <= x0 || y1 <= y0) continue;
            float u0 = (x0 - dx) / w, u1 = (x1 - dx) / w, v0 = (y0 - y) / h, v1 = (y1 - y) / h;
            int n = (int)v.size();
            SDL_Color c = C(255, 255, 255);
            v.push_back({{x0, y0}, c, {u0, v0}}); v.push_back({{x1, y0}, c, {u1, v0}}); v.push_back({{x1, y1}, c, {u1, v1}}); v.push_back({{x0, y1}, c, {u0, v1}});
            for (int q : {0, 1, 2, 0, 2, 3}) ix.push_back(n + q);
        }
    }
    flush();
    if (!ix.empty()) SDL_RenderGeometry(R, t, v.data(), (int)v.size(), ix.data(), (int)ix.size());
}

static void drawLayers() {
    const float fac[3] = {0.08f, 0.22f, 0.42f};
    const float yoff[3] = {-10, 60, 150};
    for (int i = 0; i < 3; i++) {
        float off = -fmodf(camX * fac[i] + shakeX * 0.2f, 1600.f);
        if (off > 0) off -= 1600.f;
        bgTexture(texLayer[i], off, yoff[i] + SH - layerH[i], 1600.f, (float)layerH[i], 2);
    }
    // ground fog
    blend(SDL_BLENDMODE_ADD);
    for (auto& r : bgRuns) {
        float y0 = SH * 0.6f;
        if (r.yb <= y0) continue;
        quad({r.x0, y0}, {r.x1, y0}, {r.x1, r.yb}, {r.x0, r.yb}, C(255, 40, 200, 0));
        SDL_Color c = vcol(C(120, 30, 200, (int)(70 * (r.yb - y0) / (SH - y0))), true);
        bv[bv.size() - 2].color = bv[bv.size() - 1].color = c;
    }
    blend(SDL_BLENDMODE_BLEND);
}

static SDL_Color zoneCol(int tx) {
    int z = (tx / 30) % 3;
    return z == 0 ? C(0, 240, 255) : z == 1 ? C(255, 40, 200) : C(150, 90, 255);
}

static void drawTiles() {
    int tx0 = std::max(0, (int)floorf(camX / TS) - 1), tx1 = std::min(LW - 1, tx0 + SW / (int)TS + 3);
    float ox = -camX + shakeX, oy = -camY + shakeY;
    // bodies
    for (int ty = 0; ty <= LH; ty++)  // one extra row so screen shake never shows a gap below
        for (int tx = tx0; tx <= tx1; tx++) {
            int t = tiles[std::min(ty, LH - 1) * LW + tx];
            float x = tx * TS + ox, y = ty * TS + oy;
            if (t == 1) {
                sprite({x, y}, {x + TS, y}, {x + TS, y + TS}, {x, y + TS}, 131, 41, TS, TS, C(255, 255, 255), false);
                uint32_t hsh = (uint32_t)(tx * 73856093u ^ ty * 19349663u);
                if (hsh % 7 == 0) {
                    SDL_Color c = zoneCol(tx);
                    rect(x + 10 + hsh % 15, y + 12 + (hsh >> 4) % 15, 4, 3, C(c.r, c.g, c.b, 150));
                }
                if (!solid(tx, ty - 1)) rect(x, y, TS, 6, C(30, 20, 60));
            } else if (t == 2) {
                rect(x, y, TS, 10, C(25, 12, 50));
                rect(x + 6, y + 10, 3, 8, C(60, 40, 90, 160));
                rect(x + TS - 9, y + 10, 3, 8, C(60, 40, 90, 160));
            }
        }
    // edges (merged runs)
    for (int ty = 0; ty < LH; ty++) {
        int run = -1, runT = 0;
        for (int tx = tx0; tx <= tx1 + 1; tx++) {
            int t = tx <= tx1 ? tiles[ty * LW + tx] : 0;
            bool edge = (t == 1 && !solid(tx, ty - 1)) || t == 2;
            if (edge && run >= 0 && (t != runT || (t == 1 && tx % 30 == 0))) {
                SDL_Color c = runT == 2 ? C(255, 220, 60) : zoneCol(run);
                neonLine(run * TS + ox, ty * TS + oy + 1, tx * TS + ox, ty * TS + oy + 1, c, runT == 2 ? 2.5f : 3.f);
                run = -1;
            }
            if (edge && run < 0) { run = tx; runT = t; }
            else if (!edge && run >= 0) {
                SDL_Color c = runT == 2 ? C(255, 220, 60) : zoneCol(run);
                neonLine(run * TS + ox, ty * TS + oy + 1, tx * TS + ox, ty * TS + oy + 1, c, runT == 2 ? 2.5f : 3.f);
                run = -1;
            }
        }
    }
    for (int tx = tx0; tx <= tx1; tx++) {
        for (int side = -1; side <= 1; side += 2) {
            int run = -1;
            for (int ty = 0; ty <= LH; ty++) {
                bool edge = ty < LH && solid(tx, ty) && !solid(tx + side, ty);
                if (edge && run < 0) run = ty;
                if (!edge && run >= 0) {
                    float x = (side < 0 ? tx * TS : (tx + 1) * TS) + ox;
                    SDL_Color c = zoneCol(tx);
                    c.r /= 2; c.g /= 2; c.b /= 2;
                    neonLine(x, run * TS + oy, x, std::min(ty, run + 3) * TS + oy, c, 2.f, 0.35f);
                    run = -1;
                }
            }
        }
    }
}

static void drawPortal() {
    float x = goalX - camX + shakeX, y = (LH - 3) * TS - camY + shakeY;
    if (x < -250 || x > SW + 250) return;
    float t = gameT;
    SDL_Color a = bossDead ? C(0, 240, 255) : C(255, 40, 60), b = bossDead ? C(255, 40, 200) : C(140, 20, 50);
    float spin = bossDead ? 1.f : 0.15f;
    blend(SDL_BLENDMODE_ADD);
    glowLine(x, y, x, 0, 40, a, (bossDead ? 0.25f : 0.08f) + 0.1f * sinf(t * 4));
    glow(x, y - 70, 140, a, bossDead ? 0.5f : 0.25f);
    for (int i = 0; i < 3; i++) {
        float r = 50 + i * 14 + sinf(t * 3 + i) * 4;
        auto pts = ell(Xf{x, y - 70}, 0, 0, r * 0.55f, r, t * spin * (i % 2 ? -1.5f : 1.f) * 0.3f, 32);
        stroke(pts, 3, i == 1 ? b : a);
    }
    if (!bossDead) { line(x - 35, y - 130, x + 35, y - 10, 4, a); line(x + 35, y - 130, x - 35, y - 10, 4, a); }
    blend(SDL_BLENDMODE_BLEND);
    text(bossDead ? "EXIT" : "LOCKED", x, y - 175, 3, bossDead ? C(200, 255, 255) : C(255, 120, 120), true, 0.4f);
}

static void drawVeg(int type, float x, float y, float rot, float sc) {
    Xf xf{x, y, sc, sc, rot};
    SDL_Color c = VEG[type].col;
    blend(SDL_BLENDMODE_ADD);
    glow(x, y, 26 * sc, c, 0.55f);
    blend(SDL_BLENDMODE_BLEND);
    switch (type) {
        case CUCUMBER: {
            auto b = ell(xf, 0, 0, 12, 5);
            fillPoly(b, C(30, 140, 50));
            stroke(b, 1.5f, C(130, 255, 130));
            for (int i = -1; i <= 1; i++) circle(xf(i * 6.f, -1).x, xf(i * 6.f, -1).y, 1.2f * sc, C(200, 255, 200));
            break;
        }
        case TOMATO: {
            auto b = ell(xf, 0, 0, 8, 7.5f);
            fillPoly(b, C(220, 30, 45));
            stroke(b, 1.5f, C(255, 130, 130));
            for (int i = 0; i < 5; i++) {
                float a = i * 2 * PI / 5;
                tri(xf, 0, -6, cosf(a) * 5, -6 + sinf(a) * 2.5f - 1, cosf(a + 0.6f) * 2, -6 + sinf(a + 0.6f), C(60, 220, 80));
            }
            circle(xf(-3, -3).x, xf(-3, -3).y, 1.8f * sc, C(255, 220, 220, 200));
            break;
        }
        case CARROT: {
            Pts b = {xf(15, 0), xf(-9, -5), xf(-9, 5)};
            fillPoly(b, C(240, 120, 20));
            stroke(b, 1.5f, C(255, 200, 100));
            for (int i = -1; i <= 1; i++) { auto a = xf(-9, i * 2.f), e = xf(-16, i * 5.f); line(a.x, a.y, e.x, e.y, 2 * sc, C(80, 230, 90)); }
            for (int i = 0; i < 2; i++) { auto a = xf(-2.f + i * 6, -3), e = xf(-2.f + i * 6, 0); line(a.x, a.y, e.x, e.y, 1, C(160, 70, 10)); }
            break;
        }
        case GARLIC: {
            auto b = ell(xf, 0, 1, 8, 7);
            fillPoly(b, C(235, 225, 250));
            stroke(b, 1.5f, C(190, 140, 255));
            tri(xf, -2.5f, -5, 2.5f, -5, 0, -12, C(220, 210, 240));
            for (int i = -1; i <= 1; i += 2) { auto a = xf(i * 3.f, -4), e = xf(i * 4.f, 6); line(a.x, a.y, e.x, e.y, 1, C(160, 130, 200)); }
            break;
        }
    }
}

static void drawPlayerAt(float cx, float by, float t, float aimx, float aimy) {
    float sy = 1 + P.squash, sx = 1 - P.squash * 0.6f;
    float tilt = clampf(P.vx / 390.f, -1, 1) * 0.08f;
    Xf xf{cx, by, sx, sy, tilt};
    const float W = 30, H = 40;
    blend(SDL_BLENDMODE_ADD);
    glow(cx, by - 22, 70, VEG[P.veg].col, 0.35f);
    if (ultT > 0 && state == PLAY) {
        float pu = 0.5f + 0.5f * sinf(t * 14);
        glow(cx, by - 22, 110 + 20 * pu, C(255, 60, 200), 0.45f + 0.2f * pu);
        glow(cx, by - 22, 70, C(255, 215, 60), 0.35f);
    }
    blend(SDL_BLENDMODE_BLEND);

    // glass body
    auto glass = roundRect(xf, -W / 2, -H, W, H, 7);
    fillPoly(glass, C(140, 220, 255, 45));

    // brine with slosh
    float lvl = -H * 0.74f + sinf(t * 2.3f) * 0.8f, s = P.slosh;
    float l = -W / 2 + 3, r = W / 2 - 3, b = -3, rr = 5;
    Pts liq = {xf(l, lvl - s), xf(r, lvl + s)};
    for (int i = 0; i <= 4; i++) { float a = PI * 0.5f * i / 4; liq.push_back(xf(r - rr + rr * cosf(a), b - rr + rr * sinf(a))); }
    for (int i = 0; i <= 4; i++) { float a = PI * 0.5f + PI * 0.5f * i / 4; liq.push_back(xf(l + rr + rr * cosf(a), b - rr + rr * sinf(a))); }
    // The brine and what floats in it follow the selected veggie.
    static const SDL_Color brine[VEG_N] = {C(70, 200, 60, 190), C(210, 60, 50, 190), C(235, 140, 40, 190), C(215, 205, 170, 170)};
    static const SDL_Color surf[VEG_N] = {C(160, 255, 140), C(255, 150, 130), C(255, 200, 110), C(240, 230, 255)};
    int vg = P.veg;
    bool od = ultT > 0 && state == PLAY;
    SDL_Color bc = brine[vg];
    if (od) { SDL_Color h = hue(t * 0.8f); bc = C((bc.r + h.r) / 2, (bc.g + h.g) / 2, (bc.b + h.b) / 2, 210); }
    fillPoly(liq, bc);
    float bob = sinf(t * 3.f) * 1.2f;
    switch (vg) {
        case CUCUMBER: {
            auto p1 = ell(xf, -6, -13 + bob, 4.2f, 10, 0.25f + s * 0.02f, 14);
            auto p2 = ell(xf, 6, -15 - bob, 4.2f, 10, -0.2f + s * 0.02f, 14);
            fillPoly(p1, C(35, 110, 30)); stroke(p1, 1.2f, C(140, 230, 90));
            fillPoly(p2, C(40, 125, 35)); stroke(p2, 1.2f, C(140, 230, 90));
            auto a = xf(0, -6), e = xf(2, -24); line(a.x, a.y, e.x, e.y, 1.2f, C(120, 200, 80));  // dill
            break;
        }
        case TOMATO: {
            const float tp[3][3] = {{-6, -9, 5.5f}, {6, -10, 5.2f}, {-1, -19, 5.f}};
            for (int i = 0; i < 3; i++) {
                float ty = tp[i][1] + (i % 2 ? -bob : bob), tx = tp[i][0] + s * 0.15f * (i - 1);
                auto b = ell(xf, tx, ty, tp[i][2], tp[i][2] * 0.92f, 0, 14);
                fillPoly(b, C(205, 25, 40)); stroke(b, 1.2f, C(255, 130, 120));
                tri(xf, tx - 2.5f, ty - tp[i][2] + 1, tx + 2.5f, ty - tp[i][2] + 1, tx, ty - tp[i][2] - 2.5f, C(70, 210, 80));
                auto hl = xf(tx - 2, ty - 2); circle(hl.x, hl.y, 1.1f, C(255, 210, 210, 200));
            }
            break;
        }
        case CARROT: {
            for (int i = 0; i < 2; i++) {
                float d = i ? 1.f : -1.f, x0 = d * 6.f, y0 = (i ? -bob : bob) - 4, lean = d * 2.f + s * 0.2f;
                Pts c = {xf(x0 - 4 + lean, y0 - 21), xf(x0 + 4 + lean, y0 - 21), xf(x0, y0)};
                fillPoly(c, C(235, 115, 20)); stroke(c, 1.2f, C(255, 200, 100));
                for (int k = 1; k <= 3; k++) { auto a = xf(x0 - 3.f + k * 0.6f + lean, y0 - 21 + k * 5.f), e = xf(x0 - 0.5f + lean * 0.8f, y0 - 20 + k * 5.f); line(a.x, a.y, e.x, e.y, 1, C(150, 60, 10)); }
                for (int k = -1; k <= 1; k++) { auto a = xf(x0 + lean, y0 - 21), e = xf(x0 + lean + k * 3.f, y0 - 26); line(a.x, a.y, e.x, e.y, 1.5f, C(90, 230, 90)); }
            }
            break;
        }
        default: {  // garlic
            const float gp[2][3] = {{-5, -9, 6.f}, {6, -15, 5.5f}};
            for (int i = 0; i < 2; i++) {
                float gx = gp[i][0] + s * 0.15f * (i ? 1 : -1), gy = gp[i][1] + (i ? -bob : bob), r0 = gp[i][2];
                auto b = ell(xf, gx, gy, r0, r0 * 0.9f, 0, 14);
                fillPoly(b, C(240, 232, 250)); stroke(b, 1.2f, C(190, 150, 255));
                tri(xf, gx - 2, gy - r0 + 1, gx + 2, gy - r0 + 1, gx, gy - r0 - 4, C(225, 215, 245));
                for (int k = -1; k <= 1; k += 2) { auto a = xf(gx + k * 2.f, gy - r0 + 2), e = xf(gx + k * 3.f, gy + r0 - 2); line(a.x, a.y, e.x, e.y, 0.8f, C(170, 140, 210)); }
            }
            break;
        }
    }
    for (int i = 0; i < 4; i++) {  // bubbles
        float bh = fmodf(t * (18 + i * 5) + i * 13, 24.f);
        auto q = xf(-9.f + i * 6, -4 - bh);
        SDL_Color sc2 = surf[vg]; sc2.a = 160;
        circle(q.x, q.y, 1.4f, sc2);
    }
    { auto a = xf(l, lvl - s), e = xf(r, lvl + s); blend(SDL_BLENDMODE_ADD); line(a.x, a.y, e.x, e.y, 2, od ? hue(t) : surf[vg]); blend(SDL_BLENDMODE_BLEND); }

    // eyes
    float el = sqrtf(aimx * aimx + aimy * aimy) + 1e-4f;
    float ex = aimx / el * 2.f, ey = aimy / el * 2.f;
    bool blinking = fmodf(t, 3.7f) < 0.12f;
    for (int i = -1; i <= 1; i += 2) {
        auto q = xf(i * 6.f, -27);
        if (blinking) line(q.x - 4, q.y, q.x + 4, q.y, 2, C(20, 30, 20));
        else { circle(q.x, q.y, 4.8f, C(245, 255, 245)); circle(q.x + ex * sx, q.y + ey, 2.3f, C(10, 20, 10)); }
    }
    // glass outline + highlight
    blend(SDL_BLENDMODE_ADD);
    stroke(glass, 2, C(170, 240, 255, 230));
    { auto a = xf(-W / 2 + 5, -H + 9), e = xf(-W / 2 + 5, -12); line(a.x, a.y, e.x, e.y, 2, C(255, 255, 255, 120)); }
    blend(SDL_BLENDMODE_BLEND);
    // lid
    auto lid = roundRect(xf, -W / 2 - 2, -H - 8, W + 4, 9, 3);
    fillPoly(lid, C(70, 20, 80));
    blend(SDL_BLENDMODE_ADD);
    stroke(lid, 2, C(255, 60, 220));
    { auto a = xf(-W / 2, -H - 4), e = xf(W / 2, -H - 4); line(a.x, a.y, e.x, e.y, 1, C(255, 180, 240, 160)); }
    auto lc = xf(0, -H - 4);
    glow(lc.x, lc.y, 26, C(255, 60, 220), 0.4f);
    blend(SDL_BLENDMODE_BLEND);
}

static void drawPlayer() {
    if (P.invuln > 0 && fmodf(P.invuln, 0.14f) < 0.07f) return;
    float cx = P.x + P.w / 2 - camX + shakeX, by = P.y + P.h - camY + shakeY;
    drawPlayerAt(cx, by, gameT, aimX, aimY);
    if (P.slowT > 0)
        for (int i = 0; i < 4; i++) line(cx - 16, by - 6 - i * 11, cx + 16, by - 14 - i * 9 + (i % 2) * 8, 1.5f, C(230, 230, 255, 190));
    // aim reticle: at the cursor, or at a fixed distance for keyboard aim
    if (state == PLAY) {
        float sx = cx, sy = P.y + 10 - camY + shakeY;
        float rx = useMouseAim ? mouseX : sx + aimX * 170, ry = useMouseAim ? mouseY : sy + aimY * 170;
        blend(SDL_BLENDMODE_ADD);
        SDL_Color c = VEG[P.veg].col;
        stroke(ell(Xf{rx, ry}, 0, 0, 10, 10, gameT * 2, 4), 2, c);
        glow(rx, ry, 20, c, 0.4f);
        for (int i = 1; i <= 5; i++) circle(lerpf(sx, rx, i / 6.f), lerpf(sy, ry, i / 6.f), 1.5f, C(c.r, c.g, c.b, 90));
        blend(SDL_BLENDMODE_BLEND);
    }
}

static void drawEnemy(const Enemy& e) {
    float cx = e.x + e.w / 2 - camX + shakeX, by = e.y + e.h - camY + shakeY;
    if (cx < -80 - e.w || cx > SW + 80 + e.w) return;
    if (e.hidden) return;
    float sc = e.sc, lw = e.boss ? 3.5f : 2.f;
    Xf xf{cx, by, (float)e.dir * sc, sc * e.sq, 0};
    bool fl = e.flash > 0;
    SDL_Color neon = enemyCol(e.t);
    SDL_Color body = fl ? C(255, 255, 255) : C(28, 10, 40);
    SDL_Color line2 = fl ? C(255, 255, 255) : neon;
    SDL_Color eye = C(255, 40, 60);
    float a = e.anim;
    blend(SDL_BLENDMODE_ADD);
    glow(cx, by - e.h / 2, e.w * 1.4f, neon, 0.3f);
    blend(SDL_BLENDMODE_BLEND);
    auto leg = [&](float lx, float ly, float ph) {
        auto p0 = xf(lx, ly), p1 = xf(lx + sinf(a * 14 + ph) * 4, 0);
        line(p0.x, p0.y, p1.x, p1.y, lw * 1.25f, line2);
    };
    auto eyeAt = [&](float lx, float ly, float r, SDL_Color c) {
        auto q = xf(lx, ly);
        blend(SDL_BLENDMODE_ADD); glow(q.x, q.y, r * 5 * sc, c, 0.7f); blend(SDL_BLENDMODE_BLEND);
        circle(q.x, q.y, r * sc, c);
    };
    switch (e.t) {
        case RAT: {
            Pts tail;
            for (int i = 0; i <= 8; i++) tail.push_back(xf(-14.f - i * 2.6f, -7 + sinf(a * 8 + i * 0.7f) * 3 - i * 0.6f));
            stroke(tail, lw, line2, false);
            leg(-7, -4, 0); leg(7, -4, PI);
            auto bd = ell(xf, 0, -9, 15, 8); fillPoly(bd, body); stroke(bd, lw, line2);
            auto hd = ell(xf, 13, -10, 7.5f, 6, 0.2f); fillPoly(hd, body); stroke(hd, lw, line2);
            auto ear = ell(xf, 9, -17, 4, 4.5f); fillPoly(ear, body); stroke(ear, lw, line2);
            eyeAt(16, -12, 1.8f, eye);
            break;
        }
        case PIGEON: {
            float flap = sinf(a * 16);
            tri(xf, -2, -14, -16, -14 - 12 * flap, 6, -13, fl ? body : C(40, 80, 120));
            auto bd = ell(xf, 0, -11, 13, 8.5f); fillPoly(bd, body); stroke(bd, lw, line2);
            auto hd = ell(xf, 11, -18, 6, 6); fillPoly(hd, body); stroke(hd, lw, line2);
            tri(xf, 16, -19, 23, -17, 16, -15, C(255, 210, 60));
            tri(xf, -12, -10, -20, -6, -18, -13, line2);
            eyeAt(13, -19, 1.6f, eye);
            break;
        }
        case CAT: {
            Pts tail;
            for (int i = 0; i <= 8; i++) tail.push_back(xf(-15.f - i * 1.6f, -11 - i * 2.4f + sinf(a * 4 + i * 0.5f) * 2));
            stroke(tail, lw * 1.5f, line2, false);
            float sp = e.dash > 0 ? 2.f : 1.f;
            leg(-9, -4, 0); leg(-4, -4, PI * sp); leg(5, -4, PI * 0.5f); leg(10, -4, PI * 1.5f);
            auto bd = ell(xf, 0, -11, 16, 8); fillPoly(bd, body); stroke(bd, lw, line2);
            tri(xf, 9, -23, 11, -32, 15, -25, line2);
            tri(xf, 16, -25, 20, -32, 21, -22, line2);
            auto hd = ell(xf, 15, -18, 8, 7); fillPoly(hd, body); stroke(hd, lw, line2);
            eyeAt(18, -19, 2.f, C(180, 255, 60));
            break;
        }
        case RACCOON: {
            for (int i = 0; i < 4; i++) {
                auto tp = ell(xf, -20.f - i * 5, -16.f - i * 4 + sinf(a * 5 + i) * 1.5f, 6, 4.5f, -0.6f);
                fillPoly(tp, fl ? body : (i % 2 ? C(30, 20, 20) : C(120, 90, 80))); stroke(tp, 1.5f, line2);
            }
            leg(-10, -5, 0); leg(10, -5, PI);
            auto bd = ell(xf, 0, -15, 19, 13); fillPoly(bd, body); stroke(bd, lw, line2);
            tri(xf, 10, -31, 12, -39, 17, -32, line2);
            tri(xf, 19, -32, 24, -38, 24, -29, line2);
            auto hd = ell(xf, 17, -24, 10, 9); fillPoly(hd, body); stroke(hd, lw, line2);
            auto mask = ell(xf, 19, -25, 8.5f, 3.5f); fillPoly(mask, C(5, 0, 10));
            eyeAt(17, -25, 1.8f, eye); eyeAt(22, -25, 1.8f, eye);
            circle(xf(27, -21).x, xf(27, -21).y, 2 * sc, C(20, 10, 20));
            break;
        }
        case HEDGEHOG: {
            if (e.mode == 2) {  // rolled into a ball
                Xf bx{cx, by - 12 * sc, sc, sc, a * 14 * e.dir};
                for (int i = 0; i < 14; i++) {
                    float t = 2 * PI * i / 14;
                    tri(bx, cosf(t - 0.2f) * 10, sinf(t - 0.2f) * 10, cosf(t) * 16, sinf(t) * 16, cosf(t + 0.2f) * 10, sinf(t + 0.2f) * 10, line2);
                }
                auto bd = ell(bx, 0, 0, 10.5f, 10.5f); fillPoly(bd, body); stroke(bd, lw, line2);
                auto sp = ell(bx, 3, 0, 4, 4); stroke(sp, lw * 0.7f, line2);
                return;
            }
            leg(-7, -4, 0); leg(6, -4, PI);
            for (int i = 0; i < 11; i++) {
                float t = -PI * (0.28f + 0.075f * i), wob = 1 + 0.06f * sinf(a * 6 + i);
                tri(xf, -2 + cosf(t - 0.13f) * 12, -10 + sinf(t - 0.13f) * 9, -2 + cosf(t) * 19 * wob, -10 + sinf(t) * 15 * wob, -2 + cosf(t + 0.13f) * 12, -10 + sinf(t + 0.13f) * 9, line2);
            }
            auto bd = ell(xf, -1, -10, 13, 9); fillPoly(bd, body); stroke(bd, lw, line2);
            Pts sn = {xf(9, -15), xf(19, -7), xf(9, -4)};
            fillPoly(sn, body); stroke(sn, lw, line2);
            circle(xf(19, -7).x, xf(19, -7).y, 2 * sc, C(255, 80, 160));
            eyeAt(10, -11, 1.7f, eye);
            break;
        }
        case TOAD: {
            for (int d = -1; d <= 1; d += 2) { auto lg = ell(xf, d * 13.f, -4, 8, 4.5f, d * 0.2f); fillPoly(lg, body); stroke(lg, lw, line2); }
            auto bd = ell(xf, 0, -10, 18, 10 + sinf(a * 4) * 0.8f); fillPoly(bd, body); stroke(bd, lw, line2);
            auto be = ell(xf, 4, -7, 9, 5); fillPoly(be, fl ? body : C(70, 120, 20, 160));
            for (int k2 = 0; k2 < 4; k2++) { auto q = xf(-12 + k2 * 5.f, -15 - (k2 % 2) * 2.f); circle(q.x, q.y, 1.5f * sc, line2); }
            for (float ex2 : {-1.f, 10.f}) {
                auto eb = ell(xf, ex2, -20, 4.8f, 4.8f); fillPoly(eb, body); stroke(eb, lw, line2);
                eyeAt(ex2 + 1, -20, 2, C(255, 220, 40));
            }
            auto m0 = xf(5, -12), m1 = xf(17, -10); line(m0.x, m0.y, m1.x, m1.y, lw, line2);
            if (e.tongue > 1) {
                float ty = by - e.h * 0.5f, x0 = cx + e.dir * e.w * 0.4f, x1 = x0 + e.dir * e.tongue;
                neonLine(x0, ty, x1, ty, C(255, 60, 140), 12, 0.9f);
                circle(x1, ty, 12, C(255, 120, 180));
            }
            break;
        }
        case BAT: {
            float flap = sinf(a * 11) * 9;
            for (int d = -1; d <= 1; d += 2) {
                Pts w = {xf(d * 5.f, -15), xf(d * 14.f, -24 + flap), xf(d * 30.f, -20 + flap * 1.5f), xf(d * 24.f, -11 + flap), xf(d * 17.f, -13 + flap * 0.6f), xf(d * 12.f, -6 + flap * 0.4f)};
                fillPoly(w, fl ? body : C(50, 15, 80)); stroke(w, lw * 0.8f, line2);
            }
            for (int d = -1; d <= 1; d += 2) tri(xf, d * 2.f, -20, d * 7.f, -29, d * 7.f, -18, line2);
            auto bd = ell(xf, 0, -13, 8, 9); fillPoly(bd, body); stroke(bd, lw, line2);
            for (int d = -1; d <= 1; d += 2) { eyeAt(d * 3.f, -16, 1.6f, eye); tri(xf, d * 1.f, -10, d * 4.f, -10, d * 2.5f, -5, C(255, 255, 255)); }
            break;
        }
        case MOLE: {
            leg(-9, -4, 0); leg(5, -4, PI);
            auto bd = ell(xf, -1, -13, 15, 12); fillPoly(bd, body); stroke(bd, lw, line2);
            for (int d = -1; d <= 1; d += 2) for (int k2 = 0; k2 < 3; k2++) { auto c0 = xf(d * 8.f + 2, -6), c1 = xf(d * 8.f + 6 + k2 * 2.5f, -2 - k2 * 2.f); line(c0.x, c0.y, c1.x, c1.y, lw, C(230, 230, 240)); }
            Pts dr = {xf(11, -19), xf(28, -12), xf(11, -6)};
            fillPoly(dr, C(60, 70, 90)); stroke(dr, lw, C(0, 240, 255));
            for (int k2 = 0; k2 < 3; k2++) { float u = fmodf(k2 / 3.f + a * 1.5f, 1), h = 6.5f * (1 - u); auto c0 = xf(11 + 17 * u, -12.5f - h), c1 = xf(13 + 15 * u, -12.5f + h); line(c0.x, c0.y, c1.x, c1.y, 2, C(0, 240, 255)); }
            Pts hat = {xf(-8, -21), xf(-5, -26), xf(5, -27), xf(10, -21)};
            fillPoly(hat, C(120, 90, 0)); stroke(hat, lw, C(255, 210, 40));
            eyeAt(11, -23, 2.2f, C(255, 255, 160)); eyeAt(5, -16, 1.5f, eye);
            break;
        }
        case SPIDER: {
            blend(SDL_BLENDMODE_ADD);
            line(xf(-4, -20).x, xf(-4, -20).y, xf(-4, -20).x, -20, 2, C(220, 220, 255, 150));
            blend(SDL_BLENDMODE_BLEND);
            for (int d = -1; d <= 1; d += 2)
                for (int k2 = 0; k2 < 4; k2++) {
                    float w = sinf(a * 7 + k2 * 1.6f + d) * 2.5f, kx = d * (12.f + k2 * 3), ky = -23.f + k2 * 5 + w;
                    Pts lg = {xf(d * 4.f, -12), xf(kx, ky), xf(kx + d * 5.f, ky + 12)};
                    stroke(lg, lw, line2, false);
                }
            auto ab = ell(xf, -6, -13, 11, 10); fillPoly(ab, body); stroke(ab, lw, line2);
            tri(xf, -9, -18, -3, -18, -6, -13, line2); tri(xf, -9, -8, -3, -8, -6, -13, line2);
            auto hd = ell(xf, 7, -10, 7, 6.5f); fillPoly(hd, body); stroke(hd, lw, line2);
            eyeAt(9, -12, 1.5f, eye); eyeAt(12, -11, 1.2f, eye); eyeAt(6, -13, 1.1f, eye); eyeAt(11, -8, 1, eye);
            break;
        }
        case BEAR: {
            for (float lx : {-14.f, -7.f, 8.f, 14.f}) { leg(lx, -8, lx); }
            auto bd = ell(xf, -2, -18, 20, 14); fillPoly(bd, body); stroke(bd, lw, line2);
            for (int k2 = 0; k2 < 3; k2++) {  // armor plates
                Pts pl = {xf(-17 + k2 * 9.f, -27 - (k2 == 1) * 2.f), xf(-10 + k2 * 9.f, -29 - (k2 == 1) * 1.f), xf(-9 + k2 * 9.f, -16), xf(-15 + k2 * 9.f, -15)};
                fillPoly(pl, fl ? body : C(25, 45, 75)); stroke(pl, lw * 0.6f, line2);
            }
            auto core = xf(-1, -13); blend(SDL_BLENDMODE_ADD); glow(core.x, core.y, (16 + 4 * sinf(a * 5)) * sc, C(255, 120, 40), 0.7f); blend(SDL_BLENDMODE_BLEND);
            circle(core.x, core.y, 3 * sc, C(255, 200, 120));
            for (float ex2 : {11.f, 21.f}) { auto er = ell(xf, ex2, -36, 3.8f, 3.8f); fillPoly(er, body); stroke(er, lw, line2); }
            auto hd = ell(xf, 16, -28, 10.5f, 9.5f); fillPoly(hd, body); stroke(hd, lw, line2);
            auto mz = ell(xf, 23, -25, 5, 4.2f); fillPoly(mz, body); stroke(mz, lw, line2);
            circle(xf(26, -27).x, xf(26, -27).y, 1.8f * sc, C(255, 255, 255));
            auto v0 = xf(11, -31), v1 = xf(22, -31);
            neonLine(v0.x, v0.y, v1.x, v1.y, eye, 7, 1.f);  // visor
            for (int k2 = 0; k2 < 3; k2++) tri(xf, 13 + k2 * 3.f, -3, 15 + k2 * 3.f, -3, 16 + k2 * 3.f, 1, C(255, 255, 255));
            break;
        }
    }
    if (e.boss) {
        static const SDL_FPoint crown[] = {{12, -16}, {11, -24}, {17, -34}, {15.5f, -26}, {6, -23}, {4.5f, -25}, {0, -22}, {1, -27}, {7, -17}, {16, -38}};  // by EType
        float hx = crown[e.t].x, hy = crown[e.t].y;
        SDL_Color g = C(255, 215, 60);
        fillPoly({xf(hx - 6, hy), xf(hx + 6, hy), xf(hx + 6, hy - 3), xf(hx - 6, hy - 3)}, g);
        tri(xf, hx - 6, hy - 3, hx - 2.5f, hy - 3, hx - 5.5f, hy - 8, g);
        tri(xf, hx - 2, hy - 3, hx + 2, hy - 3, hx, hy - 10, g);
        tri(xf, hx + 2.5f, hy - 3, hx + 6, hy - 3, hx + 5.5f, hy - 8, g);
        auto cp = xf(hx, hy - 5);
        blend(SDL_BLENDMODE_ADD);
        glow(cp.x, cp.y, 40, g, 0.5f);
        if (e.hp * 2 < e.maxHp) glow(cx, by - e.h / 2, e.w * 1.2f, C(255, 30, 50), 0.25f + 0.1f * sinf(gameT * 12));
        blend(SDL_BLENDMODE_BLEND);
    }
}
static void drawEProjs() {
    float ox = -camX + shakeX, oy = -camY + shakeY;
    for (auto& q : eprojs) {
        float x = q.x + ox, y = q.y + oy;
        SDL_Color c0 = eprojCol(q.kind);
        if (q.delay > 0) {  // warning beam where it is about to fall
            float gy = (LH - 3) * TS + oy, k = 0.5f + 0.5f * sinf(gameT * 24);
            blend(SDL_BLENDMODE_ADD);
            glowLine(x, 0, x, gy, 12, c0, 0.12f + 0.15f * k);
            stroke(ell(Xf{x, gy - 4}, 0, 0, 22, 5), 2, C(c0.r, c0.g, c0.b, (int)(110 + 120 * k)));
            blend(SDL_BLENDMODE_BLEND);
            continue;
        }
        if (q.kind == EGG) {
            blend(SDL_BLENDMODE_ADD); glow(x, y, 28, C(255, 230, 120), 0.5f); blend(SDL_BLENDMODE_BLEND);
            auto b = ell(Xf{x, y}, 0, 0, 7, 9);
            fillPoly(b, C(250, 245, 230)); stroke(b, 1.5f, C(255, 220, 100));
        } else if (q.kind == SHOCK) {
            float d = q.vx > 0 ? 1.f : -1.f, pulse = 1 + 0.15f * sinf(gameT * 30);
            blend(SDL_BLENDMODE_ADD);
            glow(x, y, 44 * pulse, C(255, 40, 200), 0.7f);
            fillPoly({{x + d * 12, y + 14}, {x - d * 10, y - 22 * pulse}, {x - d * 22, y + 14}}, C(255, 60, 220, 200));
            line(x - d * 10, y - 22 * pulse, x + d * 12, y + 14, 2, C(255, 220, 255));
            blend(SDL_BLENDMODE_BLEND);
        } else if (q.kind == SPIKE) {
            Xf xf{x, y, 1, 1, atan2f(q.vy, q.vx)};
            blend(SDL_BLENDMODE_ADD); glow(x, y, 26, c0, 0.5f); blend(SDL_BLENDMODE_BLEND);
            tri(xf, 16, 0, -10, -5, -10, 5, c0);
            auto a = xf(-8, 0), b = xf(14, 0); line(a.x, a.y, b.x, b.y, 1.5f, C(255, 255, 255));
        } else if (q.kind == ACID || q.kind == PUDDLE) {
            bool pd = q.kind == PUDDLE;
            float k = pd ? clampf(q.life * 2, 0, 1) : 1, w = pd ? 30 * k : 10, h = pd ? 6 * k : 10;
            blend(SDL_BLENDMODE_ADD); glow(x, y, pd ? 46 : 32, c0, 0.5f * k); blend(SDL_BLENDMODE_BLEND);
            auto b = ell(Xf{x, y + (pd ? 2 : 0)}, 0, 0, w, h);
            fillPoly(b, C(60, 130, 10, 220)); stroke(b, 2, c0);
            for (int i = 0; i < 3; i++) { float bt = fmodf(gameT * 1.4f + i * 0.33f, 1); circle(x + (i - 1) * w * 0.5f, y - bt * 12, 2.2f * (1 - bt), c0); }
        } else if (q.kind == RING) {
            blend(SDL_BLENDMODE_ADD);
            glow(x, y, q.r * 2.2f, c0, 0.35f);
            stroke(ell(Xf{x, y}, 0, 0, q.r, q.r, 0, 22), 3, c0);
            stroke(ell(Xf{x, y}, 0, 0, q.r * 0.55f, q.r * 0.55f), 1.5f, C(255, 220, 255));
            blend(SDL_BLENDMODE_BLEND);
        } else if (q.kind == ROCK) {
            auto b = ell(Xf{x, y, 1, 1, q.life * 6}, 0, 0, q.r, q.r * 0.85f, 0, 6);
            blend(SDL_BLENDMODE_ADD); glow(x, y, 28, c0, 0.35f); blend(SDL_BLENDMODE_BLEND);
            fillPoly(b, C(70, 45, 35)); stroke(b, 2, c0);
        } else if (q.kind == WEB) {
            Xf xf{x, y, 1, 1, gameT * 4};
            blend(SDL_BLENDMODE_ADD);
            glow(x, y, 30, c0, 0.35f);
            for (int i = 0; i < 3; i++) { float an = PI * i / 3; auto a = xf(cosf(an) * 14, sinf(an) * 14), b = xf(-cosf(an) * 14, -sinf(an) * 14); line(a.x, a.y, b.x, b.y, 1.5f, c0); }
            stroke(ell(xf, 0, 0, 12, 12, 0, 6), 1.5f, c0); stroke(ell(xf, 0, 0, 6, 6, 0, 6), 1.5f, c0);
            blend(SDL_BLENDMODE_BLEND);
        } else if (q.kind == METEOR) {
            blend(SDL_BLENDMODE_ADD);
            glowLine(x, y - 80, x, y, 18, c0, 0.8f); glow(x, y, 44, c0, 0.8f);
            blend(SDL_BLENDMODE_BLEND);
            auto b = ell(Xf{x, y}, 0, 0, 12, 14, 0, 7);
            fillPoly(b, C(120, 30, 10)); stroke(b, 2.5f, C(255, 200, 90));
        } else {
            blend(SDL_BLENDMODE_ADD); glow(x, y, 34, C(0, 240, 255), 0.4f); blend(SDL_BLENDMODE_BLEND);
            Xf xf{x, y, 1, 1, q.life * 9};
            auto b = roundRect(xf, -9, -12, 18, 24, 3);
            fillPoly(b, C(60, 60, 80)); stroke(b, 2, C(0, 240, 255));
            auto a = xf(-10, -8), c = xf(10, -8); line(a.x, a.y, c.x, c.y, 2, C(150, 255, 255));
        }
    }
}

static void drawPickups() {
    float ox = -camX + shakeX, oy = -camY + shakeY;
    for (auto& k : pickups) {
        float x = k.x + 13 + ox, y = k.y + 13 + oy - 6 - 5 * sinf(k.t * 3);
        if (x < -60 || x > SW + 60) continue;
        if (k.kind == PK_UPGRADE) {
            SDL_Color c = hue(k.t * 0.3f);
            blend(SDL_BLENDMODE_ADD);
            glow(x, y, 60, c, 0.55f);
            glowLine(x, y + 20, x, y - 200, 10, c, 0.12f);
            blend(SDL_BLENDMODE_BLEND);
            Xf xf{x, y, 1, 1, k.t * 1.5f};
            Pts d = {xf(0, -15), xf(15, 0), xf(0, 15), xf(-15, 0)};
            fillPoly(d, C(30, 15, 50, 230));
            blend(SDL_BLENDMODE_ADD);
            stroke(d, 2.5f, c);
            for (int i = 0; i < 4; i++) {  // four arrows: one per upgrade direction
                Xf a{x, y, 1, 1, i * PI / 2};
                tri(a, 5, -3, 5, 3, 10, 0, UPG_COL[i == 0 ? U_SPD : i == 1 ? U_FUN : i == 2 ? U_ATK : U_SPC]);
            }
            blend(SDL_BLENDMODE_BLEND);
            text("UP", x, y - 34, 2, C(255, 255, 255, 220), true, 0.3f);
        } else {
            SDL_Color c = C(255, 80, 220);
            blend(SDL_BLENDMODE_ADD); glow(x, y, 56, c, 0.5f + 0.2f * sinf(k.t * 8)); blend(SDL_BLENDMODE_BLEND);
            Xf xf{x, y, 1, 1, sinf(k.t * 2) * 0.2f};
            auto b = roundRect(xf, -9, -14, 18, 28, 3);
            fillPoly(b, C(40, 10, 40, 230));
            fillPoly({xf(-3, -17), xf(3, -17), xf(3, -14), xf(-3, -14)}, c);
            blend(SDL_BLENDMODE_ADD);
            stroke(b, 2, c);
            fillPoly({xf(2, -10), xf(-5, 2), xf(0, 2), xf(-2, 10), xf(5, -2), xf(0, -2)}, C(255, 215, 60));
            blend(SDL_BLENDMODE_BLEND);
            text("ULT", x, y - 34, 2, C(255, 160, 240, 220), true, 0.3f);
        }
    }
}

// Upgrade choice: four cards around the screen center, one per direction.
static void cardRect(int k, float& x, float& y) {
    float cx = SW / 2.f, cy = 390;
    x = cx + (k == U_ATK ? -360.f : k == U_SPD ? 360.f : 0.f);
    y = cy + (k == U_SPC ? -150.f : k == U_FUN ? 150.f : 0.f);
}
static constexpr float CARD_W = 340, CARD_H = 112;
static int cardHit(float mx, float my) {
    for (int k = 0; k < U_N; k++) {
        float x, y; cardRect(k, x, y);
        if (fabsf(mx - x) < CARD_W / 2 && fabsf(my - y) < CARD_H / 2) return k;
    }
    return -1;
}
static void drawUpgradeChoice() {
    float in = clampf(chooseT * 4, 0, 1);
    rect(0, 0, SW, SH, C(5, 0, 15, (int)(200 * in)));
    text("UPGRADE", SW / 2, 70, 8, hue(uiT * 0.2f), true, 0.5f);
    text("PICK A DIRECTION", SW / 2, 150, 2, C(200, 190, 255), true);
    static const char* keys[U_N] = {"A / LEFT", "D / RIGHT", "W / UP", "S / DOWN"};
    for (int k = 0; k < U_N; k++) {
        float x, y; cardRect(k, x, y);
        bool sel = k == chooseSel;
        float pop = sel ? 1.f + 0.03f * sinf(uiT * 10) : 1.f;
        float w = CARD_W * pop * in, h = CARD_H * pop * in, x0 = x - w / 2, y0 = y - h / 2;
        SDL_Color c = UPG_COL[k];
        rect(x0, y0, w, h, C(15, 6, 35, 235));
        neonLine(x0, y0, x0 + w, y0, c, sel ? 3 : 2); neonLine(x0, y0 + h, x0 + w, y0 + h, c, sel ? 3 : 2);
        neonLine(x0, y0, x0, y0 + h, c, sel ? 3 : 2); neonLine(x0 + w, y0, x0 + w, y0 + h, c, sel ? 3 : 2);
        if (in < 1) continue;
        text(UPG_NAME[k], x, y0 + 14, 4, c, true, 0.4f);
        text(upgDesc(k), x, y0 + 52, 2, C(230, 230, 255), true);
        text(keys[k] + std::string("   LV ") + std::to_string(upg.lv[k]) + " - " + std::to_string(upg.lv[k] + 1), x, y0 + 82, 2, C(150, 140, 200), true);
    }
    // arrow cross in the middle points at the cards
    float cx = SW / 2.f, cy = 390, b = 4 * sinf(uiT * 6);
    for (int k = 0; k < U_N; k++) {
        float rot = k == U_SPD ? 0 : k == U_FUN ? PI / 2 : k == U_ATK ? PI : -PI / 2;
        Xf a{cx, cy, 1, 1, rot};
        blend(SDL_BLENDMODE_ADD);
        tri(a, 26 + b, -16, 26 + b, 16, 52 + b, 0, UPG_COL[k]);
        blend(SDL_BLENDMODE_BLEND);
    }
    P.squash = sinf(uiT * 4) * 0.05f;
    drawPlayerAt(cx, cy + 22, uiT, 0, -1);
}

static void drawParticles() {
    blend(SDL_BLENDMODE_ADD);
    float ox = -camX + shakeX, oy = -camY + shakeY;
    for (auto& q : parts) {
        float k = clampf(q.life / q.maxLife, 0, 1);
        SDL_Color c = q.c; c.a = (Uint8)(255 * k);
        float x = q.x + ox, y = q.y + oy;
        switch (q.kind) {
            case 0: line(x, y, x - q.vx * 0.03f, y - q.vy * 0.03f, q.size * 0.7f, c); glow(x, y, q.size * 3, q.c, 0.3f * k); break;
            case 1: circle(x, y, q.size * sqrtf(k), c); glow(x, y, q.size * 4, q.c, 0.25f * k); break;
            case 2: { float a = q.life * 20; line(x - cosf(a) * q.size, y - sinf(a) * q.size, x + cosf(a) * q.size, y + sinf(a) * q.size, 1.5f, c); break; }
            case 3: {
                blend(SDL_BLENDMODE_BLEND);
                auto pk = ell(Xf{x, y}, 0, 0, q.size * 0.6f, q.size * 1.4f, q.life * 6, 12);
                fillPoly(pk, C(40, 130, 35, c.a)); stroke(pk, 1.2f, C(140, 230, 90, c.a));
                blend(SDL_BLENDMODE_ADD);
                break;
            }
            case 4: glow(x, y, q.size * (2 - k), q.c, 0.5f * k); break;
        }
    }
    blend(SDL_BLENDMODE_BLEND);
}

static void drawRain(bool front) {
    blend(SDL_BLENDMODE_ADD);
    for (auto& d : rain) {
        if ((d.z > 0.6f) != front) continue;
        float x = fmodf(d.x - camX * d.z, (float)SW + 100);
        if (x < -50) x += SW + 100;
        Uint8 a = (Uint8)(30 + 80 * d.z);
        line(x, d.y, x - d.len * 0.25f, d.y + d.len, 1.f + d.z, C(120, 160, 255, a));
    }
    blend(SDL_BLENDMODE_BLEND);
}

static void drawHeart(float x, float y, float s, bool full) {
    Xf xf{x, y, s, s};
    SDL_Color c = full ? C(255, 50, 120) : C(80, 30, 60);
    if (full) { blend(SDL_BLENDMODE_ADD); glow(x, y, 22 * s, c, 0.45f); blend(SDL_BLENDMODE_BLEND); }
    fillPoly(ell(xf, -4, -2, 5, 5), c);
    fillPoly(ell(xf, 4, -2, 5, 5), c);
    fillPoly({xf(-8.6f, 0), xf(8.6f, 0), xf(0, 10)}, c);
}

static void drawHUD() {
    for (int i = 0; i < 5; i++) drawHeart(34 + i * 34.f, 34, 1.2f, i < P.hp);
    text("LVL " + std::to_string(level) + "/" + std::to_string(MAX_LEVEL), 22, 58, 3, C(150, 120, 255), false, 0.25f);
    {   // upgrade levels and the OVERDRIVE meter
        static const char* ab[U_N] = {"ATK", "SPD", "SPC", "FUN"};
        for (int k = 0; k < U_N; k++) text(ab[k] + std::string(" ") + std::to_string(upg.lv[k]), 22 + k * 72.f, 86, 2, UPG_COL[k]);
        float bx = 22, by2 = 108, bw = 270;
        rect(bx - 2, by2 - 2, bw + 4, 14, C(30, 10, 40, 220));
        float k = ultT > 0 ? ultT / ULT_DUR : ultCd > 0 ? 1 - ultCd / ULT_CD : ultCharge / 100.f;
        SDL_Color c = ultT > 0 ? hue(gameT * 1.5f) : ultCd > 0 ? C(110, 90, 140) : ultReady() ? C(255, 80, 220) : C(200, 60, 170);
        rect(bx, by2, bw * clampf(k, 0, 1), 10, c);
        if (ultReady() || ultT > 0) { blend(SDL_BLENDMODE_ADD); glow(bx + bw * k, by2 + 5, 30, c, 0.8f); blend(SDL_BLENDMODE_BLEND); }
        char ub[48];
        if (ultT > 0) snprintf(ub, sizeof ub, "OVERDRIVE %d", (int)ceilf(ultT));
        else if (ultCd > 0) snprintf(ub, sizeof ub, "OVERDRIVE COOLDOWN %d", (int)ceilf(ultCd));
        else if (ultReady()) snprintf(ub, sizeof ub, "OVERDRIVE READY - X / RMB");
        else snprintf(ub, sizeof ub, "OVERDRIVE %d", (int)ultCharge);
        if (!ultReady() || fmodf(gameT, 0.6f) < 0.4f) text(ub, bx, by2 + 16, 2, c, false, ultReady() ? 0.4f : 0.f);
    }
    char buf[32]; snprintf(buf, sizeof buf, "%07d", score);
    text(buf, SW / 2, 18, 5, C(0, 240, 255), true, 0.35f);
    if (combo > 1 && comboT > 0) text("COMBO X" + std::to_string(std::min(combo, 8)), SW / 2, 62, 3, C(255, 220, 60), true, 0.4f);

    {   // current jar: veggie, throws left, souring timer; then the NEXT queue
        bool salad = ultT > 0;
        float x = SW - 290, y = 14, sz = 70 * (1 + 0.15f * std::max(0.f, P.refillFx));
        SDL_Color c = salad ? hue(gameT * 2) : VEG[P.veg].col;
        float bx = x + 35 - sz / 2, byy = y + 35 - sz / 2;
        rect(bx, byy, sz, sz, C(10, 5, 25, 210));
        neonLine(bx, byy, bx + sz, byy, c, 2); neonLine(bx, byy + sz, bx + sz, byy + sz, c, 2);
        neonLine(bx, byy, bx, byy + sz, c, 2); neonLine(bx + sz, byy, bx + sz, byy + sz, c, 2);
        drawVeg(P.veg, x + 35, y + 37, P.veg == CARROT ? -0.6f : 0.3f, 1.9f);
        float cd = clampf(P.cooldown / std::max(0.05f, throwCooldown(P.veg)), 0, 1);
        rect(x, y + 74, 70 * (1 - cd), 3, c);
        if (salad) text("SALAD", x + 35, y + 84, 2, c, true, 0.4f);
        else {
            int mx = VEG_AMMO[P.veg];
            float pw = std::min(9.f, 70.f / mx);
            for (int i = 0; i < mx; i++) {
                bool full = i < P.ammo, lastPip = i == 0 && P.ammo == 1;
                rect(x + i * pw, y + 82, pw - 2, 8, full ? (lastPip && fmodf(gameT, 0.3f) < 0.15f ? C(255, 255, 255) : c) : C(50, 40, 70));
            }
            float k = clampf(P.jarT / JAR_TIME, 0, 1);  // souring: bar drains, turns sickly
            SDL_Color sc = k < 0.3f ? C(170, 200, 40) : C(120, 110, 160);
            rect(x, y + 94, 70 * k, 3, sc);
        }
        text("NEXT", x + 120, y + 2, 2, C(150, 140, 200), true);
        for (int i = 0; i < 2; i++) {
            float nx = x + 92 + i * 62, ny = y + 20, ns = i ? 44.f : 54.f;
            SDL_Color nc = VEG[vegNext[i]].col;
            rect(nx, ny, ns, ns, C(10, 5, 25, 180));
            stroke({{nx, ny}, {nx + ns, ny}, {nx + ns, ny + ns}, {nx, ny + ns}}, 1.5f, C(nc.r / 2, nc.g / 2, nc.b / 2));
            drawVeg(vegNext[i], nx + ns / 2, ny + ns / 2 + 1, vegNext[i] == CARROT ? -0.6f : 0.3f, i ? 1.1f : 1.3f);
        }
        text(salad ? "SALAD MODE" : VEG[P.veg].name, x + 35, y + 104, 2, c, true, 0.3f);
    }

    for (auto& e : enemies) {
        if (!e.boss || e.dead || !arenaLocked) continue;
        float bw = 560, bx = SW / 2 - bw / 2;
        bool rage = e.hp * 2 < e.maxHp;
        text(bossName, SW / 2, 90, 2, rage ? C(255, 60, 60) : C(255, 120, 200), true, 0.35f);
        rect(bx - 2, 106, bw + 4, 14, C(40, 10, 30, 230));
        float k = clampf(e.hp / e.maxHp, 0, 1);
        SDL_Color c = rage ? C(255, 40, 60) : C(255, 100, 200);
        rect(bx, 108, bw * k, 10, c);
        blend(SDL_BLENDMODE_ADD); glow(bx + bw * k, 113, 24, c, 0.8f); blend(SDL_BLENDMODE_BLEND);
    }
    if (bossIntroT > 0) {
        Uint8 al = (Uint8)(255 * clampf(bossIntroT, 0, 1));
        if (fmodf(gameT, 0.4f) < 0.26f) text("WARNING", SW / 2, 230, 9, C(255, 40, 60, al), true, 0.5f);
        text(bossName, SW / 2, 320, 6, C(255, 215, 60, al), true, 0.5f);
    }
    if (arenaLocked) return;
    // progress bar
    float px0 = 200, px1 = SW - 200, py = SH - 22;
    rect(px0, py, px1 - px0, 3, C(60, 40, 90, 200));
    float k = clampf((P.x) / goalX, 0, 1);
    rect(px0, py, (px1 - px0) * k, 3, C(80, 255, 120));
    blend(SDL_BLENDMODE_ADD);
    glow(lerpf(px0, px1, k), py + 1, 14, C(80, 255, 120), 0.8f);
    glow(px1, py + 1, 16, C(0, 240, 255), 0.8f);
    blend(SDL_BLENDMODE_BLEND);

    if (hintT > 0) {
        Uint8 a = (Uint8)(255 * clampf(hintT, 0, 1));
        text("A/D MOVE   SPACE JUMP   S+SPACE DROP", SW / 2, SH - 90, 2, C(200, 220, 255, a), true);
        text("J OR LMB THROW   I/K OR MOUSE AIM   THE JAR REFILLS ITSELF   ESC MENU", SW / 2, SH - 66, 2, C(200, 220, 255, a), true);
        text("X OR RMB OVERDRIVE WHEN THE BAR IS FULL   GRAB UP ITEMS FOR UPGRADES", SW / 2, SH - 42, 2, C(255, 160, 240, a), true);
    }
}

static void drawMenu() {
    auto items = menuItems();
    if (state != TITLE) {
        rect(0, 0, SW, SH, C(5, 0, 15, 190));
        text("PAUSE", SW / 2, 180, 10, C(255, 50, 200), true, 0.5f);
    }
    for (int i = 0; i < (int)items.size(); i++) {
        bool sel = i == menuSel;
        float y = menuItemY(i), hw = textW(items[i], 4) / 2 + 30;
        text(items[i], SW / 2, y, 4, sel ? C(90, 255, 120) : C(130, 120, 180), true, sel ? 0.5f : 0.f);
        if (!sel) continue;
        float b = 4 * sinf(uiT * 6);
        for (int d = -1; d <= 1; d += 2)
            tri(Xf{SW / 2.f + d * (hw + b), y + 14, (float)-d}, 0, -10, 14, 0, 0, 10, C(90, 255, 120));
    }
    if (state != TITLE) text("ESC: CONTINUE", SW / 2, 560, 2, C(150, 140, 200), true);
}

static void drawOverlayScreen() {
    if (state == TITLE) {
        rect(0, 0, SW, SH, C(5, 0, 15, 120));
        float p = sinf(gameT * 3) * 0.1f;
        text("RASSOL", SW / 2, 150, 16, C(90, 255, 120), true, 0.5f + p);
        text("CYBER BRINE RUNNER", SW / 2, 290, 5, C(255, 50, 200), true, 0.45f);
        P.squash = sinf(gameT * 4) * 0.06f;
        drawPlayerAt(SW / 2, 480, gameT, cosf(gameT), sinf(gameT * 0.7f));
        text("THROW VEGGIES AT THE CITY CRITTERS. REACH THE EXIT.", SW / 2, 635, 2, C(200, 190, 255), true);
        text("W/S ENTER: SELECT  M: MUSIC  F: FULLSCREEN", SW / 2, 662, 2, C(150, 140, 200), true);
    } else if (state == DEAD) {
        rect(0, 0, SW, SH, C(20, 0, 10, (int)std::min(170.f, stateT * 200)));
        text("JAR BROKEN", SW / 2, 230, 12, C(255, 40, 80), true, 0.55f);
        text("SCORE " + std::to_string(score), SW / 2, 370, 5, C(0, 240, 255), true, 0.4f);
        if (stateT > 1 && fmodf(gameT, 1.f) < 0.65f) text("PRESS R TO RETRY", SW / 2, 450, 4, C(255, 220, 60), true, 0.4f);
    } else if (state == VICTORY) {
        rect(0, 0, SW, SH, C(0, 10, 20, (int)std::min(150.f, stateT * 200)));
        text("BRINE CHAMPION", SW / 2, 190, 10, C(90, 255, 120), true, 0.6f);
        text("ALL 10 LEVELS AND BOSSES CLEARED", SW / 2, 300, 3, C(0, 240, 255), true, 0.4f);
        text("SCORE " + std::to_string(score), SW / 2, 360, 5, C(255, 215, 60), true, 0.4f);
        if (stateT > 1.5f && fmodf(gameT, 1.f) < 0.65f) text("PRESS ENTER", SW / 2, 450, 4, C(255, 220, 60), true, 0.4f);
    } else if (state == WIN) {
        rect(0, 0, SW, SH, C(0, 10, 20, (int)std::min(150.f, stateT * 200)));
        text("LEVEL CLEAR", SW / 2, 220, 11, C(0, 240, 255), true, 0.55f);
        text("SCORE " + std::to_string(score), SW / 2, 360, 5, C(90, 255, 120), true, 0.4f);
        if (stateT > 1 && fmodf(gameT, 1.f) < 0.65f) text("LEVEL " + std::to_string(level + 1) + "/10 NEXT - PRESS ENTER", SW / 2, 440, 4, C(255, 220, 60), true, 0.4f);
    }
}

static void render() {
    findBgRuns();
    bgTexture(texSky, 0, 0, SW, SH, 1);
    drawLayers();
    drawRain(false);
    drawTiles();
    drawPortal();
    drawPickups();
    for (auto& e : enemies) if (!e.dead) drawEnemy(e);
    drawEProjs();
    for (auto& p : projs) {
        if (p.dead) continue;
        drawVeg(p.type, p.x - camX + shakeX, p.y - camY + shakeY, p.rot, p.sc);
    }
    if (state == PLAY || state == WIN || state == VICTORY) drawPlayer();
    drawParticles();
    drawRain(true);
    for (auto& pp : popups) {
        SDL_Color c = pp.c; c.a = (Uint8)(255 * clampf(pp.life * 1.5f, 0, 1));
        text(pp.s, pp.x - camX + shakeX, pp.y - camY + shakeY, 2, c, true, 0.3f * pp.life);
    }
    flush();
    if (ultT > 0 && state == PLAY) {  // OVERDRIVE: pulsing neon frame pumping on the beat
        float beat = 1 - fmodf(gameT * snd::SONGS[(level - 1) % snd::NSONGS].bpm / 60.f, 1.f);
        SDL_Color c = hue(gameT * 0.5f);
        float k = 0.25f + 0.35f * beat * beat;
        blend(SDL_BLENDMODE_ADD);
        glowLine(0, 0, SW, 0, 70, c, k); glowLine(0, SH, SW, SH, 70, c, k);
        glowLine(0, 0, 0, SH, 70, c, k); glowLine(SW, 0, SW, SH, 70, c, k);
        rect(0, 0, SW, SH, C(255, 40, 160, (int)(14 * beat)));
        blend(SDL_BLENDMODE_BLEND);
    }
    SDL_FRect full{0, 0, (float)SW, (float)SH};
    SDL_RenderCopyF(R, texOverlay, nullptr, &full);
    if (state != TITLE) drawHUD();
    if (ultBannerT > 0 && state == PLAY) {
        float a = clampf(ultBannerT, 0, 1), sc = 7 + 3 * clampf(ultBannerT - 1.2f, 0, 1);
        text("OVERDRIVE", SW / 2, 440, sc, C(255, 80, 220, (int)(255 * a)), true, 0.6f * a);
    }
    if (choosing && state == PLAY) drawUpgradeChoice();
    drawOverlayScreen();
    if (menuOpen()) drawMenu();
    flush();
}

// GPU frame time via GL timer queries (RASSOL_PERF only). Results are read a few
// frames later and only once ready, so measuring never stalls the pipeline.
struct GpuTimer {
    static constexpr int N = 8;
    GLuint q[N] = {}; bool pending[N] = {}; int cur = 0; bool ok = false, open = false;
    double sum = 0, mx = 0, gSum = 0; int cnt = 0, gCnt = 0;
    PFNGLGENQUERIESPROC gen = nullptr; PFNGLBEGINQUERYPROC beginQ = nullptr; PFNGLENDQUERYPROC endQ = nullptr;
    PFNGLGETQUERYOBJECTUIVPROC getI = nullptr; PFNGLGETQUERYOBJECTUI64VPROC get64 = nullptr;
    void init() {
        if (!SDL_GL_GetCurrentContext()) return;
        gen = (PFNGLGENQUERIESPROC)SDL_GL_GetProcAddress("glGenQueries");
        beginQ = (PFNGLBEGINQUERYPROC)SDL_GL_GetProcAddress("glBeginQuery");
        endQ = (PFNGLENDQUERYPROC)SDL_GL_GetProcAddress("glEndQuery");
        getI = (PFNGLGETQUERYOBJECTUIVPROC)SDL_GL_GetProcAddress("glGetQueryObjectuiv");
        get64 = (PFNGLGETQUERYOBJECTUI64VPROC)SDL_GL_GetProcAddress("glGetQueryObjectui64v");
        ok = gen && beginQ && endQ && getI && get64;
        if (ok) gen(N, q);
    }
    void begin() {
        if (!ok) return;
        if (pending[cur]) {
            GLuint ready = 0; getI(q[cur], GL_QUERY_RESULT_AVAILABLE, &ready);
            if (!ready) return;
            GLuint64 ns = 0; get64(q[cur], GL_QUERY_RESULT, &ns);
            double ms = ns / 1e6; sum += ms; mx = std::max(mx, ms); cnt++; gSum += ms; gCnt++;
            pending[cur] = false;
        }
        beginQ(GL_TIME_ELAPSED, q[cur]); open = true;
    }
    void end() {
        if (!open) return;
        SDL_RenderFlush(R); endQ(GL_TIME_ELAPSED);
        pending[cur] = true; open = false; cur = (cur + 1) % N;
    }
};
// Load governor: keeps the frame rate steady instead of letting it sag. It first halves
// the rate on high-refresh panels (never below 60), then lowers the internal resolution.
// On battery it starts at the halved rate. Recovery needs a lot of headroom for several
// seconds, so levels do not flip back and forth. RASSOL_FPS=N pins the rate instead.
struct Governor {
    static constexpr int NS = 4;
    const float scales[NS] = {1.f, 0.85f, 0.7f, 0.6f};
    float hz = 60; int pinned = 0;
    bool canHalve = false, half = false, battery = false;
    int si = 0, bad = 0, good = 0, n = 0;
    double work = 0, winT = 0, powT = 1e9;
    void init(float refresh) {
        hz = refresh;
        if (const char* f = getenv("RASSOL_FPS")) pinned = std::clamp(atoi(f), 30, 500);
        canHalve = !pinned && hz * 0.5f >= 59.f;
    }
    float period() const { return 1.f / (pinned ? (float)pinned : (half || (battery && canHalve)) ? hz * 0.5f : hz); }
    float scale() const { return scales[si]; }
    void frame(double workMs, double dt, double& gpuSum, int& gpuCnt) {
        powT += dt;
        if (powT > 2) { powT = 0; battery = SDL_GetPowerInfo(nullptr, nullptr) == SDL_POWERSTATE_ON_BATTERY; }
        work += workMs; n++; winT += dt;
        if (winT < 0.5) return;
        double p = period() * 1000, load = std::max(work / n, gpuCnt ? gpuSum / gpuCnt : 0.0) / p;
        work = 0; n = 0; winT = 0; gpuSum = 0; gpuCnt = 0;
        bad = load > 0.8 ? bad + 1 : 0;
        good = load < 0.3 ? good + 1 : 0;
        if (bad >= 2) {
            bad = 0;
            if (canHalve && !half && !battery) half = true;
            else if (si < NS - 1) si++;
        } else if (good >= 10) {
            good = 0;
            if (si > 0) si--; else half = false;
        }
    }
};
#ifdef _WIN32
// Windows: no absolute nanosleep. Sleep whole milliseconds, the caller spins the rest.
static void sleepNs(double ns) { if (ns > 1.5e6) SDL_Delay((Uint32)((ns - 1e6) / 1e6)); }
enum { CPU_PROC, CPU_THREAD, CPU_WALL };
static double cpuMs(int) { return SDL_GetPerformanceCounter() * 1000.0 / SDL_GetPerformanceFrequency(); }
#else
static void sleepNs(double ns) {
    if (ns <= 0) return;
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    long long at = t.tv_sec * 1000000000LL + t.tv_nsec + (long long)ns;
    t.tv_sec = at / 1000000000LL; t.tv_nsec = at % 1000000000LL;
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr);
}
enum { CPU_PROC = CLOCK_PROCESS_CPUTIME_ID, CPU_THREAD = CLOCK_THREAD_CPUTIME_ID, CPU_WALL = CLOCK_MONOTONIC };
static double cpuMs(int id) { timespec t; clock_gettime((clockid_t)id, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
#endif

// ============================================================================
// MAIN
// ============================================================================
int main(int argc, char** argv) {
    int smokeFrames = 0, cliLevel = 1; bool cliBoss = false, cliFull = false; const char* shotPath = nullptr;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--smoke") && i + 1 < argc) smokeFrames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--level") && i + 1 < argc) cliLevel = std::clamp(atoi(argv[++i]), 1, MAX_LEVEL);
        else if (!strcmp(argv[i], "--boss")) cliBoss = true;
        else if (!strcmp(argv[i], "--fullscreen")) cliFull = true;
        else if (!strcmp(argv[i], "--shot") && i + 1 < argc) shotPath = argv[++i];
    }
#ifdef __linux__
    prctl(PR_SET_TIMERSLACK, 1000UL);  // default 50us slack delays every wakeup
#endif
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS) != 0) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    SDL_Window* win = SDL_CreateWindow("RASSOL: Cyber Brine Runner", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, SW, SH,
                                       SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (cliFull) SDL_SetWindowFullscreen(win, SDL_WINDOW_FULLSCREEN_DESKTOP);
    const char* vs = getenv("RASSOL_VSYNC");
    bool useVsync = vs && vs[0] == '1';
    R = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | (useVsync ? SDL_RENDERER_PRESENTVSYNC : 0) | SDL_RENDERER_TARGETTEXTURE);
    if (!R) R = SDL_CreateRenderer(win, -1, SDL_RENDERER_TARGETTEXTURE);
    if (!R) { fprintf(stderr, "renderer: %s\n", SDL_GetError()); return 1; }
    bool perf = getenv("RASSOL_PERF") != nullptr;
    if (perf) { SDL_RendererInfo ri; SDL_GetRendererInfo(R, &ri); fprintf(stderr, "renderer: %s  video: %s\n", ri.name, SDL_GetCurrentVideoDriver()); }

    blendPM = SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD,
                                         SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD);
    premul = SDL_SetRenderDrawBlendMode(R, blendPM) == 0;
    SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
    bv.reserve(1 << 15); bi.reserve(1 << 16);
    texAtlas = makeTex((int)ATW, (int)ATH, [](int x, int y) {
        float a = 0;
        if (x < 128) {  // radial glow
            float dx = (x - 63.5f) / 64.f, dy = (y - 63.5f) / 64.f;
            a = clampf(1 - sqrtf(dx * dx + dy * dy), 0, 1); a = a * a * a;
        } else if (x >= 130 && x < 258 && y < 32) {  // neon bar
            float dy = (y - 15.5f) / 16.f, g = expf(-dy * dy * 5.f) - expf(-5.f);
            a = clampf(g, 0, 1) * clampf(std::min(x - 130, 257 - x) / 24.f, 0, 1);
        } else if (x >= 130 && x < 172 && y >= 40 && y < 82) {  // ground tile with a 1px gutter
            int tx = x - 131, ty = y - 41;
            return tx < 3 || ty < 3 || tx >= TS - 3 || ty >= TS - 3 ? C(13, 8, 30) : C(20, 12, 44);
        } else if (x >= 180 && x < 188 && y >= 40 && y < 48) a = 1;  // solid white
        int v = (int)(a * 255);
        return premul ? C(v, v, v, v) : C(255, 255, 255, v);
    }, SDL_BLENDMODE_BLEND);
    texOverlay = makeTex(SW, SH, [](int x, int y) {
        float dx = (x - SW / 2.f) / (SW / 2.f), dy = (y - SH / 2.f) / (SH / 2.f);
        float v = clampf(powf(sqrtf(dx * dx * 0.8f + dy * dy) / 1.3f, 2.4f), 0, 1) * 0.75f;
        float sl = (y % 3 == 0) ? 0.13f : 0.f;
        return C(0, 0, 5, (int)(clampf(v + sl, 0, 1) * 255));
    }, SDL_BLENDMODE_BLEND);
    for (int i = 0; i < 3; i++) texLayer[i] = makeLayer(i);
    texSky = makeSky();
    // Everything is drawn into a fixed 1280x720 buffer and upscaled once, so
    // fullscreen 1080p/1440p costs no extra overdraw on an integrated GPU.
    texScreen = SDL_CreateTexture(R, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, SW, SH);
    SDL_SetTextureBlendMode(texScreen, SDL_BLENDMODE_NONE);
    SDL_RenderSetLogicalSize(R, SW, SH);

    for (int i = 0; i < 220; i++)
        rain.push_back(Drop{frand(0, SW + 100.f), frand(0, SH), frand(0.1f, 1.f), 0, 0, 0});
    for (auto& d : rain) { d.speed = 700 + 900 * d.z; d.len = 8 + 18 * d.z; }

    GpuTimer gpuT;
    SDL_RenderFlush(R);
    gpuT.init();
    snd::init();
    genLevel(1);
    P.x = 4 * TS; P.y = 10 * TS;

    float vsyncDt = 1.f / 60.f;
    SDL_DisplayMode dm;
    if (SDL_GetCurrentDisplayMode(std::max(0, SDL_GetWindowDisplayIndex(win)), &dm) == 0 && dm.refresh_rate > 0) vsyncDt = 1.f / dm.refresh_rate;
    Governor gov;
    gov.init(1.f / vsyncDt);
    const float refreshDt = vsyncDt;
    float dtHist[4] = {vsyncDt, vsyncDt, vsyncDt, vsyncDt};
    unsigned dtIdx = 0;
    Uint64 freq = SDL_GetPerformanceFrequency(), last = SDL_GetPerformanceCounter();
    bool running = true;
    int frame = 0;
    float musicI = 0.3f;
    while (running && !quitGame) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
                case SDL_QUIT: running = false; break;
                case SDL_KEYDOWN: {
                    if (ev.key.repeat) break;
                    auto k = ev.key.keysym.scancode;  // physical key: works in any keyboard layout
                    bool enter = k == SDL_SCANCODE_RETURN || k == SDL_SCANCODE_KP_ENTER;
                    if (k == SDL_SCANCODE_ESCAPE) {
                        if (state == TITLE) { menuSel = (int)menuItems().size() - 1; sfxSwitch(); }
                        else setPaused(!paused);
                    } else if (k == SDL_SCANCODE_M) snd::musicOn = !snd::musicOn;
                    else if (k == SDL_SCANCODE_F || k == SDL_SCANCODE_F11) {
                        bool fs = SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN_DESKTOP;
                        SDL_SetWindowFullscreen(win, fs ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
                    } else if (menuOpen()) {
                        if (k == SDL_SCANCODE_W || k == SDL_SCANCODE_UP || k == SDL_SCANCODE_I) menuMove(-1);
                        else if (k == SDL_SCANCODE_S || k == SDL_SCANCODE_DOWN || k == SDL_SCANCODE_K) menuMove(1);
                        else if (enter || k == SDL_SCANCODE_SPACE) menuActivate();
                    } else if (choosing) {
                        if (chooseT < 0.35f) break;  // keys held during the pickup must not pick
                        if (k == SDL_SCANCODE_A || k == SDL_SCANCODE_LEFT || k == SDL_SCANCODE_J) applyUpgrade(U_ATK);
                        else if (k == SDL_SCANCODE_D || k == SDL_SCANCODE_RIGHT || k == SDL_SCANCODE_L) applyUpgrade(U_SPD);
                        else if (k == SDL_SCANCODE_W || k == SDL_SCANCODE_UP || k == SDL_SCANCODE_I) applyUpgrade(U_SPC);
                        else if (k == SDL_SCANCODE_S || k == SDL_SCANCODE_DOWN || k == SDL_SCANCODE_K) applyUpgrade(U_FUN);
                    } else if (state == DEAD && stateT > 0.6f && (k == SDL_SCANCODE_R || enter)) retryLevel();
                    else if (state == VICTORY && stateT > 1.5f && enter) { state = TITLE; level = 1; genLevel(1); menuSel = 0; }
                    else if (state == WIN && stateT > 0.6f && enter) { level++; startLevel(false); }
                    else if (state == PLAY) {
                        if (k == SDL_SCANCODE_SPACE || k == SDL_SCANCODE_W || k == SDL_SCANCODE_UP) { P.jumpBuf = 0.13f; P.jumpHeld = true; }
                        else if (k == SDL_SCANCODE_J) keyFire = true;
                        else if (k == SDL_SCANCODE_X || k == SDL_SCANCODE_LSHIFT) activateUlt();
                        else if ((k == SDL_SCANCODE_I || k == SDL_SCANCODE_K) && useMouseAim) {
                            useMouseAim = false;  // continue from where the mouse was aiming
                            aimAngle = asinf(clampf(-aimY, -1, 1));
                        }
                    }
                    break;
                }
                case SDL_KEYUP: {
                    auto k = ev.key.keysym.scancode;
                    if (k == SDL_SCANCODE_SPACE || k == SDL_SCANCODE_W || k == SDL_SCANCODE_UP) {
                        if (P.jumpHeld && P.vy < 0) P.vy *= 0.45f;  // variable jump height
                        P.jumpHeld = false;
                    }
                    if (k == SDL_SCANCODE_J) keyFire = false;
                    break;
                }
                case SDL_MOUSEBUTTONDOWN:
                    if (ev.button.button == SDL_BUTTON_RIGHT && state == PLAY && !paused && !choosing) activateUlt();
                    if (ev.button.button != SDL_BUTTON_LEFT) break;
                    mouseX = (float)ev.button.x; mouseY = (float)ev.button.y;
                    if (menuOpen()) { int h = menuHit(mouseX, mouseY); if (h >= 0) { menuSel = h; menuActivate(); } }
                    else if (choosing) { int h = cardHit(mouseX, mouseY); if (h >= 0 && chooseT > 0.35f) applyUpgrade(h); }
                    else { mouseFire = true; useMouseAim = true; }
                    break;
                case SDL_MOUSEBUTTONUP: if (ev.button.button == SDL_BUTTON_LEFT) mouseFire = false; break;
                case SDL_MOUSEMOTION:
                    mouseX = (float)ev.motion.x; mouseY = (float)ev.motion.y;
                    if (menuOpen()) { int h = menuHit(mouseX, mouseY); if (h >= 0) menuSel = h; }
                    else if (choosing) chooseSel = cardHit(mouseX, mouseY);
                    else if (abs(ev.motion.xrel) + abs(ev.motion.yrel) > 1) useMouseAim = true;
                    break;
            }
        }

        vsyncDt = useVsync ? refreshDt : gov.period();
        Uint64 now = SDL_GetPerformanceCounter();
        float rawDt = (float)((double)(now - last) / (double)freq);
        last = now;
        // Frame pacing: measured frame times jitter by about 1ms around the vsync
        // period, which shows up as micro-stutter. Snap to whole vsync periods and
        // average the last 4 frames so motion advances by an even step each frame;
        // a missed vblank is then caught up over several frames, not in one jump.
        float snapped = std::min(rawDt, 0.1f);
        for (int k = 1; k <= 6; k++)
            if (fabsf(snapped - k * vsyncDt) < 0.0015f) { snapped = k * vsyncDt; break; }
        dtHist[dtIdx++ & 3] = snapped;
        float dt = std::min((dtHist[0] + dtHist[1] + dtHist[2] + dtHist[3]) * 0.25f, 0.05f);
        if (smokeFrames && !perf) dt = 1.f / 60.f;
        uiT += dt;
        if (choosing) chooseT += dt;
        if (paused || choosing) dt = 0;  // freezes the whole simulation
        gameT += dt; stateT += dt; hintT -= dt; comboT -= dt; bossIntroT -= dt; ultBannerT -= dt;
        if (comboT <= 0) combo = 0;

        const Uint8* ks = SDL_GetKeyboardState(nullptr);

        // smoke-test autopilot: run right, jump, throw
        static Uint8 fakeKeys[SDL_NUM_SCANCODES];
        if (smokeFrames) {
            if (state == TITLE && frame > 5) {
                startLevel(true);
                if (cliLevel > 1) { level = cliLevel; startLevel(false); }
                if (cliBoss) { P.x = (arenaTx + 3) * TS; P.y = (LH - 3) * TS - P.h; camX = P.x - 300; P.hp = 999; }
            }
            memset(fakeKeys, 0, sizeof fakeKeys);
            fakeKeys[SDL_SCANCODE_D] = 1;
            ks = fakeKeys;
            if (frame % 40 == 0) { P.jumpBuf = 0.13f; P.jumpHeld = true; }
            if (frame % 40 == 25) P.jumpHeld = false;
            mouseFire = useMouseAim = true; mouseX = SW * 0.8f; mouseY = SH * 0.6f;
            if (choosing && chooseT > 0.5f) applyUpgrade(frame % U_N);
            if (ultReady()) activateUlt();
            if (state == DEAD && stateT > 1) startLevel(true);
            if (state == WIN && stateT > 1) { level++; startLevel(false); if (cliBoss) { P.x = (arenaTx + 3) * TS; P.y = (LH - 3) * TS - P.h; P.hp = 999; } }
            for (auto& e : enemies)
                if (e.boss && !e.dead && arenaLocked) { mouseX = e.x + e.w / 2 - camX; mouseY = e.y + e.h / 2 - camY; fakeKeys[SDL_SCANCODE_D] = 0; }
        }

        // aim
        if (useMouseAim) {
            float pcx = P.x + P.w / 2 - camX, pcy = P.y + 10 - camY;
            float dx = mouseX - pcx, dy = mouseY - pcy, l = sqrtf(dx * dx + dy * dy);
            if (l > 1) { aimX = dx / l; aimY = dy / l; }
            if (state == PLAY && fabsf(dx) > 4) P.facing = dx > 0 ? 1 : -1;
        } else {
            aimAngle += ((ks[SDL_SCANCODE_I] ? 1.f : 0.f) - (ks[SDL_SCANCODE_K] ? 1.f : 0.f)) * 2.4f * dt;
            aimAngle = clampf(aimAngle, -1.45f, 1.45f);
            aimX = P.facing * cosf(aimAngle); aimY = -sinf(aimAngle);
        }

        if (hitstop > 0) hitstop -= dt;
        else if (state != TITLE && !paused) {
            int n = (int)ceilf(dt / (1.f / 240.f));
            float h = dt / n;
            for (int i = 0; i < n && !choosing; i++) stepGame(h, ks);
        }
        projs.erase(std::remove_if(projs.begin(), projs.end(), [](const Proj& p) { return p.dead; }), projs.end());
        for (auto& pp : popups) { pp.y -= 50 * dt; pp.life -= dt; }
        popups.erase(std::remove_if(popups.begin(), popups.end(), [](const Popup& p) { return p.life <= 0; }), popups.end());

        // projectile trails + brine drips
        if (dt > 0) for (auto& p : projs) spawnP(p.x, p.y, 0, 0, 0.22f, 2.2f * p.sc, upg.lv[U_FUN] ? hue(gameT * 1.5f + p.x * 0.002f) : VEG[p.type].col, 1, 0, 0);
        if (dt > 0 && ultT > 0 && state == PLAY && frand(0, 1) < dt * 50) {
            float a = frand(0, 2 * PI);
            spawnP(P.x + P.w / 2 + cosf(a) * 26, P.y + P.h / 2 + sinf(a) * 30, cosf(a) * 60, -frand(80, 200), 0.5f, 2.5f, frand(0, 1) < 0.5f ? C(255, 80, 220) : C(255, 215, 60), 0, -100, 1);
        }
        if (state == PLAY && P.onGround && fabsf(P.vx) > 220) {
            P.dripT -= dt;
            if (P.dripT <= 0) { P.dripT = 0.06f; spawnP(P.x + P.w / 2 - P.facing * 10, P.y + P.h - 4, -P.vx * 0.2f + frand(-40, 40), frand(-160, -60), 0.5f, 2, C(100, 255, 110), 1, 900); }
        }

        // camera
        if (state == TITLE) camX += 90 * dt;
        else if (state == PLAY) {
            // Look-ahead eases on its own slow spring: flipping the aim across the
            // jar used to yank the camera 220px within a few frames.
            camLook += (P.facing * 110 + P.vx * 0.18f - camLook) * (1 - expf(-2.5f * dt));
            float target = clampf(P.x + P.w / 2 - SW / 2 + camLook, 0, LW * TS - SW);
            camX += (target - camX) * (1 - expf(-7.f * dt));
        }
        trauma = std::max(0.f, trauma - dt * 1.6f);
        float sh = trauma * trauma * 16;
        shakeX = sh * (sinf(gameT * 71) + 0.5f * sinf(gameT * 113)) / 1.5f;
        shakeY = sh * (sinf(gameT * 83 + 1) + 0.5f * sinf(gameT * 127)) / 1.5f;

        for (auto& d : rain) {
            d.y += d.speed * dt; d.x -= d.speed * 0.25f * dt;
            if (d.y > SH) { d.y = -20; d.x = frand(0, SW + 100.f); }
            if (d.x < -50) d.x += SW + 100;
        }

        // music tension
        float target = 0.25f;
        if (state == PLAY) {
            int nearby = 0;
            for (auto& e : enemies) if (!e.dead && fabsf(e.x - P.x) < 650) nearby++;
            target = 0.38f + nearby * 0.12f + (P.hp <= 2 ? 0.25f : 0.f);
            if ((arenaLocked && !bossDead) || ultT > 0) target = 1.f;
        } else if (state == DEAD) target = 0.1f;
        else if (state == WIN) target = 0.5f;
        if (paused) target = 0.15f;
        musicI += (clampf(target, 0, 1) - musicI) * std::min(1.f, (paused ? vsyncDt : dt) * 1.5f);
        snd::intensity = musicI;
        snd::song = state == TITLE ? 0 : (level - 1) % snd::NSONGS;
        snd::ult = ultT > 0 ? 1.f : 0.f;

        Uint64 tR0 = SDL_GetPerformanceCounter();
        gpuT.begin();
        int outW = SW, outH = SH;
        SDL_GetRendererOutputSize(R, &outW, &outH);
        float qs = gov.scale();
        if (outW == SW && outH == SH && qs == 1.f) render();  // 1:1 window: no need for the extra pass
        else {
            SDL_SetRenderTarget(R, texScreen);
            SDL_RenderSetScale(R, qs, qs);
            render();
            SDL_RenderSetScale(R, 1, 1);
            SDL_SetRenderTarget(R, nullptr);
            SDL_SetRenderDrawColor(R, 0, 0, 0, 255);
            SDL_RenderClear(R);
            SDL_Rect used{0, 0, (int)(SW * qs), (int)(SH * qs)};
            SDL_RenderCopy(R, texScreen, &used, nullptr);
        }
        gpuT.end();
        Uint64 tR1 = SDL_GetPerformanceCounter();
        frame++;
        if (smokeFrames && frame == smokeFrames - 1 && shotPath) {
            int w, h; SDL_GetRendererOutputSize(R, &w, &h);
            SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
            SDL_RenderReadPixels(R, nullptr, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch);
            SDL_SaveBMP(s, shotPath);
            SDL_FreeSurface(s);
        }
        SDL_RenderPresent(R);
        if (perf) {
            Uint64 tP = SDL_GetPerformanceCounter();
            auto ms = [&](Uint64 a, Uint64 b) { return (double)(b - a) * 1000.0 / freq; };
            static int slow = 0; static double sDt = 0, mDt = 0, sUp = 0, sRe = 0, mRe = 0, sPr = 0, mPr = 0; static int cnt = 0;
            double up = ms(now, tR0), re = ms(tR0, tR1), pr = ms(tR1, tP);
            slow += rawDt > 1.f / 60.f; sDt += dt * 1000; mDt = std::max(mDt, (double)rawDt * 1000); sUp += up; sRe += re; mRe = std::max(mRe, re); sPr += pr; mPr = std::max(mPr, pr);
            static double c0 = cpuMs(CPU_PROC), m0 = cpuMs(CPU_THREAD), w0 = cpuMs(CPU_WALL);
            if (++cnt == 120) {
                double wall = cpuMs(CPU_WALL);
                fprintf(stderr, "<60fps %d  dt %.2f rawmax %.2f  upd %.2f  rend %.2f/%.2f  present %.2f/%.2f  gpu %.2f/%.2f cpu %.0f%% (main %.0f%%) %.0fhz x%.2f parts %zu\n", slow, sDt / cnt, mDt, sUp / cnt, sRe / cnt, mRe, sPr / cnt, mPr,
                        gpuT.cnt ? gpuT.sum / gpuT.cnt : 0.0, gpuT.mx, 100 * (cpuMs(CPU_PROC) - c0) / (wall - w0), 100 * (cpuMs(CPU_THREAD) - m0) / (wall - w0), 1.f / vsyncDt, gov.scale(), parts.size());
                c0 = cpuMs(CPU_PROC); m0 = cpuMs(CPU_THREAD); w0 = wall;
                gpuT.sum = gpuT.mx = 0; gpuT.cnt = 0;
                slow = 0; sDt = mDt = sUp = sRe = mRe = sPr = mPr = 0; cnt = 0;
            }
        }
        gov.frame((double)(SDL_GetPerformanceCounter() - now) * 1000.0 / freq, rawDt, gpuT.gSum, gpuT.gCnt);
        if (smokeFrames && frame >= smokeFrames) running = false;
        if (!useVsync) {
            // Own frame pacing. An absolute high-resolution sleep wakes within ~0.1ms, so
            // only the last sliver is spun; spinning for milliseconds burned most of a core,
            // and on a laptop that comes out of the GPU's and compositor's power budget.
            static Uint64 next = 0;
            Uint64 period = (Uint64)(vsyncDt * freq), t = SDL_GetPerformanceCounter();
            if (next == 0 || t > next + period) next = t;
            next += period;
            t = SDL_GetPerformanceCounter();
            if (t < next) sleepNs((double)(next - t) / freq * 1e9 - 120000);
            while (SDL_GetPerformanceCounter() < next) {}
        }
    }
    if (snd::dev) SDL_CloseAudioDevice(snd::dev);
    SDL_DestroyRenderer(R);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
