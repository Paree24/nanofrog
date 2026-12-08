#pragma once
#include <cmath>
#include <random>
#include <array>

// Band-limited osc core: PolyBLEP saw/square, naive tri/sine,
// 128 original digital single-cycle waves, white noise.
// All original content; no sampled or copied wavetables.
// User waves are stored as a mipmap: level k holds at most 1024 >> k
// harmonics, in a table 4x that long (64 .. 2048 samples). The oscillator
// reads the level whose top harmonic stays under Nyquist, so imported waves
// don't alias as they go up the keyboard.
namespace UserMip
{
    static constexpr int kLevels = 10;
    constexpr int len (int k) { return (4 * (1024 >> k)) > 2048 ? 2048 : ((4 * (1024 >> k)) < 64 ? 64 : 4 * (1024 >> k)); }
    constexpr int offset (int k) { return k <= 0 ? 0 : offset (k - 1) + len (k - 1); }
    static constexpr int kTotal = offset (kLevels);
}

class OscCore
{
public:
    enum Wave { Saw = 0, Square = 1, Triangle = 2, Sine = 3, Digital = 4, Noise = 5, User = 6 };
    static constexpr int kUserLen = 2048;
    static constexpr int kMipLevels = UserMip::kLevels;
    static constexpr int mipLen (int k) { return UserMip::len (k); }
    static constexpr int mipOffset (int k) { return UserMip::offset (k); }
    static constexpr int kMipTotal = UserMip::kTotal;

    void setSampleRate (double sr) { sampleRate = sr; phase = 0.0; noiseGen.seed (12345u); }
    void setUserTable (const float* t) { userTable = t; }

    // freq in Hz, shape 0..1 (morph/brightness), pwm 0..1 (pulse width),
    // xmod 0..1 (extra harmonic drive for digital/saw), digitalIndex 0..127
    float render (int wave, double freq, float shape, float pwm, float xmod, int digitalIndex)
    {
        if (freq < 0.1) freq = 0.1;
        if (freq > sampleRate * 0.45) freq = sampleRate * 0.45;
        const double inc = freq / sampleRate;
        float out = 0.0f;
        switch (wave)
        {
            case Saw:      out = polyBlepSaw (inc, shape, xmod); break;
            case Square:   out = polyBlepSquare (inc, pwm); break;
            case Triangle: out = naiveTri (inc, shape); break;
            case Sine:     out = naiveSine (inc, shape); break;
            case Digital:  out = digitalWave (inc, digitalIndex, shape, pwm, xmod); break;
            case Noise:    out = whiteNoise(); advancePhase (inc); break;
            case User:     out = renderUser (inc, userTable); break;
            default:       out = polyBlepSaw (inc, shape, xmod); break;
        }
        return out;
    }

    void resetPhase() { phase = 0.0; }
    void setPhase (double p) { phase = p - std::floor (p); }
    double getPhase() const { return phase; }
    void advancePhase (double inc) { phase += inc; if (phase >= 1.0) phase -= 1.0; }

    // Exposed for sync handling
    double phase = 0.0;

    // Square with explicit duty cycle 0..0.5 (hardware: C1 0 -> 50%, 127 -> 0%).
    float squarePw (double freq, double duty);

    // Triangle with CONTROL 1 as wave folding (hardware: the triangle is
    // reshaped, not retuned): 0 = plain triangle, max = folded three times.
    float triFold (double freq, float amount);

    // Sine with CONTROL 1 as cross-modulation depth: OSC2's last output
    // phase-modulates the sine (0 = pure sine).
    float sineXmod (double freq, float depth, float mod);

    // Saw morphing toward an octave-up saw (hardware SAW Control 1:
    // 0 = conventional saw, max = one octave higher).
    float sawMorph (double freq, float morph);

private:
    double sampleRate = 44100.0;
    std::mt19937 noiseGen { 42 };
    std::uniform_real_distribution<float> uni { -1.0f, 1.0f };
    float holdRandom = 0.0f;
    const float* userTable = nullptr;

    static float polyBlep (double t, double dt)
    {
        if (t < dt) { t /= dt; return t + t - t * t - 1.0f; }
        if (t > 1.0 - dt) { t = (t - 1.0) / dt; return t * t + t + t + 1.0f; }
        return 0.0f;
    }
    // gain for a sine partial at pf cycles/sample: fades out over the last 10%
    // below Nyquist, silent above (it would alias)
    static float partialGain (double pf)
    {
        if (pf >= 0.5) return 0.0f;
        return pf > 0.45 ? float ((0.5 - pf) / 0.05) : 1.0f;
    }

    float polyBlepSaw (double inc, float shape, float xmod)
    {
        double t = phase;
        float v = float (2.0 * t - 1.0) - float (polyBlep (t, inc));
        // shape adds a mild second-harmonic fold for brightness control (original waveshaping)
        // (the 2x / 3x sine partials are band-limited: they used to alias above ~7 kHz fundamentals)
        float shaped = v + xmod * 0.35f * partialGain (2.0 * inc) * std::sin (float (6.2831853 * t * 2.0));
        float bright = shape * 0.25f * partialGain (3.0 * inc) * std::sin (float (6.2831853 * t * 3.0));
        advancePhase (inc);
        return v * 0.85f + (shaped - v) * 0.5f + bright * 0.3f;
    }

    float polyBlepSquare (double inc, float pwm)
    {
        double pw = 0.05 + 0.90 * pwm; // 5%..95%
        return squarePwDuty (inc, pw);
    }

    // Square with explicit duty cycle 0..0.5 (hardware: C1 0 -> 50%, 127 -> 0%).
    // Duty below ~0.4% renders silence (matches "no sound" at extreme).
    float squarePwDuty (double inc, double duty)
    {
        if (duty < 0.004) { advancePhase (inc); return 0.0f; }
        if (duty > 0.5) duty = 0.5;
        double t = phase;
        float v = (t < duty ? 1.0f : -1.0f);
        v += float (polyBlep (t, inc));
        double t2 = t - duty; if (t2 < 0.0) t2 += 1.0;
        v -= float (polyBlep (t2, inc));
        advancePhase (inc);
        return v * 0.7f;
    }

    float naiveTri (double inc, float shape)
    {
        double t = phase;
        // morph triangle -> sine-ish -> ramp-ish with shape
        float tri = float (t < 0.5 ? 4.0 * t - 1.0 : 3.0 - 4.0 * t);
        float sine = std::sin (float (6.2831853 * t));
        advancePhase (inc);
        // crude antialias: attenuate harmonics at high freq
        return tri * (1.0f - 0.5f * shape) + sine * (0.5f * shape);
    }

    float naiveSine (double inc, float shape)
    {
        double t = phase;
        float s = std::sin (float (6.2831853 * t));
        float s3 = std::sin (float (6.2831853 * t * 3.0));
        advancePhase (inc);
        return s * 0.9f + s3 * 0.25f * shape; // shape adds 3rd harmonic (cross-like timbre)
    }

    // 128 original digital waves: two banks of 64 (8 families x 8
    // variations). Bank 0 (0..63) is the classic set; bank 1 (64..127)
    // re-voices each family (sub weight, shifted formants, wider detune).
    // Recipes are procedural harmonic/inharmonic stacks (inspired by the
    // *character* range of classic digital-wave synths — hollow, bell,
    // metallic, vocal, bright — but fully original synthesis, no sampled
    // content). Variation morphs brightness/formants within each family.
    float digitalWave (double inc, int index, float shape, float pwm, float xmod)
    {
        if (index < 0) index = 0; if (index > 127) index = 127;
        int bank = (index >= 64) ? 1 : 0; // second bank re-voices the families
        float bs = (float) bank;
        int g = index % 8;         // family
        int v = (index / 8) % 8;   // variation
        float vf = v / 7.0f;
        double t = phase;
        const double TAU = 6.283185307179586;

        float ratio[16]; float level[16]; float ph[16];
        int nP = 0;
        auto add = [&] (double r, float lv, float pha)
        {
            if (nP < 16 && lv > 0.001f)
            {
                ratio[nP] = (float) r; level[nP] = lv; ph[nP] = pha; ++nP;
            }
        };
        switch (g)
        {
            case 0: // analog stack: saw -> square morph (even harmonics fade with v)
                for (int k = 1; k <= 12; ++k)
                {
                    bool odd = (k & 1) != 0;
                    float lv = odd ? 1.0f / k : (1.0f / k) * (1.0f - vf * 0.85f);
                    add ((double) k, lv, 0.0f);
                }
                add (0.5, 0.40f * bs, 0.0f); // bank 1: sub-octave weight
                break;
            case 1: // hollow reed: odd harmonics + breath shimmer grows with v
                add (1.0, 1.0f, 0.0f);
                add (3.0, 0.55f, 0.4f);
                add (5.0, 0.35f, 1.1f);
                add (7.0, 0.20f, 2.0f);
                add (9.0, 0.05f + vf * 0.25f, 2.6f);
                add (11.0, 0.03f + vf * 0.20f, 0.7f);
                add (13.0, vf * 0.15f, 1.9f);
                add (15.0, bs * 0.18f, 0.3f); // bank 1: air partial
                break;
            case 2: // glass bell: harmonic -> inharmonic with v
            {
                float bend = vf * 0.35f;
                add (1.0, 1.0f, 0.0f);
                add (2.0 + bend * 0.4, 0.55f, 0.9f);
                add (2.76 + bend, 0.40f, 2.2f);
                add (3.9 + bend * 1.4, 0.28f, 1.4f);
                add (5.1 + bend * 1.8, 0.18f, 0.3f);
                add (6.8 + bend * 2.2, 0.10f, 2.8f);
                add (8.9 + bend * 2.6, bs * 0.12f, 1.1f); // bank 1: extra clang
                break;
            }
            case 3: // metallic FM-ish: fixed odd sidebands, level = mod index
            {
                float m = 0.15f + vf * 0.65f;
                add (1.0, 1.0f, 0.0f);
                add (1.49, 0.55f * m + 0.05f, 1.2f);
                add (2.0, 0.40f, 2.4f);
                add (2.51, 0.45f * m + 0.03f, 0.5f);
                add (3.0, 0.25f, 1.7f);
                add (3.49, 0.30f * m, 2.9f);
                add (4.51, bs * 0.25f * m, 0.9f); // bank 1: upper sideband
                break;
            }
            case 4: // vocal formant: two bumps sliding with v (vowel morph)
            {
                float c1 = 2.5f + vf * 2.0f + bs * 1.5f, c2 = 6.0f + vf * 3.0f + bs * 2.0f;
                for (int k = 1; k <= 10; ++k)
                {
                    float d1 = (k - c1) * (k - c1) / 2.5f;
                    float d2 = (k - c2) * (k - c2) / 4.0f;
                    add ((double) k, 0.12f + 0.75f * std::exp (-d1) + 0.55f * std::exp (-d2),
                         k * 0.35f);
                }
                break;
            }
            case 5: // bright edge: saw core + top-octave bite grows with v
                for (int k = 1; k <= 7; ++k) add ((double) k, 1.0f / k, 0.0f);
                for (int k = 8; k <= 12; ++k) add ((double) k, (0.10f + vf * 0.55f) / (1 + (k - 8) * 0.3f), k * 0.5f);
                add (13.0, bs * 0.20f, 0.4f); // bank 1: extra bite
                add (14.0, bs * 0.15f, 1.2f);
                break;
            case 6: // mellow wood: fundamental + soft low partials, warmth with v
                add (1.0, 1.0f, 0.0f);
                add (2.0, 0.25f + vf * 0.45f, 0.6f);
                add (3.0, 0.12f + vf * 0.18f, 1.8f);
                add (4.0, 0.05f, 0.9f);
                add (5.0, bs * 0.10f, 1.2f); // bank 1: airy top
                add (6.0, bs * 0.06f, 2.2f);
                break;
            default: // detuned texture: close pairs spread with v + shimmer
            {
                float sp = 1.0f + vf * 0.012f + bs * 0.008f; // bank 1: wider spread
                add (1.0, 0.60f, 0.0f);
                add (sp, 0.60f, 1.0f);
                add (2.0, 0.35f, 0.4f);
                add (2.0 * sp, 0.35f, 2.1f);
                add (3.0, 0.20f, 1.3f);
                add (4.02, 0.12f + vf * 0.15f, 2.7f);
                add (6.0, 0.05f + vf * 0.12f, 0.8f);
                add (8.0, bs * 0.08f, 1.5f);
                break;
            }
        }
        // Band-limit: partials at/above Nyquist would alias (up to 15x the
        // fundamental here). Fade them out over the last 10% below Nyquist so
        // pitch sweeps never pop as a partial crosses the limit.
        float s = 0.0f;
        for (int k = 0; k < nP; ++k)
        {
            double pf = ratio[k] * inc; // partial frequency, cycles/sample
            if (pf >= 0.5) continue;
            float bl = pf > 0.45 ? float ((0.5 - pf) / 0.05) : 1.0f;
            s += bl * level[k] * std::sin (float (TAU * t * ratio[k] + ph[k]));
        }
        // band-limited (polyBLEP) pulse: a naive square aliased
        const double tp = std::fmod (t + pwm * 0.5, 1.0);
        float pulse = (tp < 0.5 ? 1.0f : -1.0f);
        if (shape > 0.0f)
        {
            pulse += polyBlep (tp, inc);
            double tp2 = tp + 0.5; if (tp2 >= 1.0) tp2 -= 1.0;
            pulse -= polyBlep (tp2, inc);
        }
        // XMOD drives a tanh fold; at 0 the wave plays as designed (it used
        // to go through tanh regardless, which squashed every digital wave)
        float folded = xmod > 0.001f ? std::tanh (s * (1.0f + xmod * 2.0f)) : s * 0.8f;
        float out = folded * (1.0f - shape * 0.45f) + pulse * (shape * 0.25f);
        advancePhase (inc);
        return out * 0.55f;
    }

    float whiteNoise()
    {
        return uni (noiseGen) * 0.8f;
    }

    // Imported single-cycle wave (mipmapped, see kMipLevels; zero-mean,
    // peak-normalised by the importer). Null table falls back to sine so
    // "User" is never silent.
    float renderUser (double inc, const float* table)
    {
        double t = phase;
        float out;
        if (table != nullptr)
        {
            // first level whose top harmonic is under ~0.45 x the sample rate
            const double maxH = 0.45 / (inc > 1.0e-9 ? inc : 1.0e-9);
            int k = 0;
            while (k < kMipLevels - 1 && (double) (1024 >> k) > maxH) ++k;
            const float* lv = table + mipOffset (k);
            const int len = mipLen (k);
            double pos = t * len;
            int i0 = (int) pos % len;
            int i1 = (i0 + 1) % len;
            float fr = float (pos - std::floor (pos));
            out = lv[i0] * (1.0f - fr) + lv[i1] * fr;
        }
        else
        {
            out = std::sin (float (6.2831853 * t));
        }
        advancePhase (inc);
        return out;
    }
};

inline float OscCore::squarePw (double freq, double duty)
{
    if (freq < 0.1) freq = 0.1;
    if (freq > sampleRate * 0.45) freq = sampleRate * 0.45;
    return squarePwDuty (freq / sampleRate, duty);
}

inline float OscCore::triFold (double freq, float amount)
{
    if (freq < 0.1) freq = 0.1;
    if (freq > sampleRate * 0.45) freq = sampleRate * 0.45;
    if (amount < 0.0f) amount = 0.0f; if (amount > 1.0f) amount = 1.0f;
    const double inc = freq / sampleRate;
    auto fold = [amount] (double t)
    {
        float x = float (t < 0.5 ? 4.0 * t - 1.0 : 3.0 - 4.0 * t) * (1.0f + 3.0f * amount);
        // triangle wave folder: reflect back into -1..1
        x = std::fmod (x + 1.0f, 4.0f); if (x < 0.0f) x += 4.0f;
        return x < 2.0f ? x - 1.0f : 3.0f - x;
    };
    float x;
    if (amount <= 0.01f) x = fold (phase);
    else
    {
        // folding adds sharp corners that alias: average 4 points across the
        // sample period (box-filtered supersampling)
        x = 0.0f;
        for (int k = 0; k < 4; ++k)
        {
            double tk = phase - inc * (0.375 - 0.25 * k);
            if (tk < 0.0) tk += 1.0; else if (tk >= 1.0) tk -= 1.0;
            x += fold (tk);
        }
        x *= 0.25f;
    }
    advancePhase (inc);
    return x;
}

inline float OscCore::sineXmod (double freq, float depth, float mod)
{
    if (freq < 0.1) freq = 0.1;
    if (freq > sampleRate * 0.45) freq = sampleRate * 0.45;
    const double t = phase;
    float s = std::sin (float (6.2831853 * t) + depth * 4.0f * mod);
    advancePhase (freq / sampleRate);
    return s * 0.9f;
}

inline float OscCore::sawMorph (double freq, float morph)
{
    if (freq < 0.1) freq = 0.1;
    if (freq > sampleRate * 0.45) freq = sampleRate * 0.45;
    if (morph < 0.0f) morph = 0.0f; if (morph > 1.0f) morph = 1.0f;
    double inc = freq / sampleRate;
    double t = phase;
    float s1 = float (2.0 * t - 1.0) - float (polyBlep (t, inc));
    float out = s1;
    if (morph > 0.001f)
    {
        double t2 = t + t; if (t2 >= 1.0) t2 -= 1.0;
        double inc2 = inc * 2.0 > 0.4 ? 0.4 : inc * 2.0;
        // The octave-up saw wraps at t2 = 0 (t = 0 and t = 0.5): one BLEP in
        // its own phase/increment corrects both edges.
        float s2 = float (2.0 * t2 - 1.0) - float (polyBlep (t2, inc2));
        out = s1 * (1.0f - morph) + s2 * morph * 0.9f;
    }
    advancePhase (inc);
    return out;
}
