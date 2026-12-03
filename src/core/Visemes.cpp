#include "Visemes.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace i2v {

namespace {

constexpr int kFrame = 512;  // at ~16 kHz -> 32 ms
constexpr int kHop = 256;
constexpr float kPi = 3.14159265358979f;

struct Template { float f1, f2; };
// Vowel formant templates (Hz), averaged across adult speakers.
const Template kTemplates[VisCount] = {
    {750, 1250},  // aa  (father)
    {310, 2250},  // ih  (see)
    {340, 1050},  // ou  (boot)
    {500, 1850},  // ee  (bed)
    {520, 880},   // oh  (go)
};

void fft(std::vector<std::complex<float>>& a) {
    size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        float ang = -2 * kPi / float(len);
        std::complex<float> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1);
            for (size_t k = 0; k < len / 2; ++k) {
                auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

// Levinson-Durbin: autocorrelation r[0..p] -> LPC coefficients a[0..p] (a[0] = 1).
bool levinson(const std::vector<double>& r, int p, std::vector<double>& a) {
    a.assign(size_t(p + 1), 0.0);
    a[0] = 1.0;
    double err = r[0];
    if (err <= 1e-12) return false;
    for (int i = 1; i <= p; ++i) {
        double acc = r[size_t(i)];
        for (int j = 1; j < i; ++j) acc += a[size_t(j)] * r[size_t(i - j)];
        double k = -acc / err;
        std::vector<double> prev = a;
        for (int j = 1; j < i; ++j) a[size_t(j)] = prev[size_t(j)] + k * prev[size_t(i - j)];
        a[size_t(i)] = k;
        err *= (1 - k * k);
        if (err <= 1e-12) return false;
    }
    return true;
}

}  // namespace

const char* visemeExpression(int v) {
    static const char* names[VisCount] = {"aa", "ih", "ou", "ee", "oh"};
    return v >= 0 && v < VisCount ? names[v] : "";
}

VisemeAnalyzer::VisemeAnalyzer(int sr) : sampleRate_(sr) { setSampleRate(sr); }

void VisemeAnalyzer::setSampleRate(int sr) {
    sampleRate_ = sr > 0 ? sr : 48000;
    decim_ = std::max(1, int(std::lround(sampleRate_ / 16000.0)));
    buf16_.clear();
    decimAcc_ = 0;
    decimCount_ = 0;
}

void VisemeAnalyzer::push(const float* s, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        // Boxcar average acts as the anti-alias filter for decimation.
        decimAcc_ += s[i];
        if (++decimCount_ >= decim_) {
            buf16_.push_back(decimAcc_ / float(decimCount_));
            decimAcc_ = 0;
            decimCount_ = 0;
            if (buf16_.size() >= size_t(kFrame)) {
                processFrame();
                buf16_.erase(buf16_.begin(), buf16_.begin() + kHop);
            }
        }
    }
}

void VisemeAnalyzer::silence() {
    for (int v = 0; v < VisCount; ++v) {
        float& w = frame_.weights[size_t(v)];
        w += (0 - w) * settings.release;
        if (w < 1e-3f) w = 0;
    }
    frame_.loudness *= 1 - settings.release;
    frame_.voiced = false;
}

bool VisemeAnalyzer::estimateFormants(const std::vector<float>& x, float sampleRate, float& f1, float& f2) {
    f1 = f2 = 0;
    size_t n = x.size();
    if (n < 64) return false;
    const float fs = sampleRate;
    // Pre-emphasis + Hamming window.
    std::vector<double> w(n);
    for (size_t i = 0; i < n; ++i) {
        double pe = x[i] - (i ? 0.97 * x[i - 1] : 0.0);
        w[i] = pe * (0.54 - 0.46 * std::cos(2 * kPi * double(i) / double(n - 1)));
    }
    int p = std::min(16, int(fs / 1000.0f) + 2);
    std::vector<double> r(size_t(p + 1), 0.0);
    for (int k = 0; k <= p; ++k)
        for (size_t i = size_t(k); i < n; ++i) r[size_t(k)] += w[i] * w[i - size_t(k)];
    r[0] *= 1.0 + 1e-9;  // white-noise correction for stability
    std::vector<double> a;
    if (!levinson(r, p, a)) return false;

    // Evaluate the LPC envelope 1/|A(e^jw)| on a fine grid up to 4 kHz.
    const int bins = 400;
    const float fmax = std::min(4000.0f, fs * 0.5f);
    std::vector<float> env(static_cast<size_t>(bins));
    for (int b = 0; b < bins; ++b) {
        double om = 2 * kPi * (fmax * b / bins) / fs;
        std::complex<double> A(0, 0);
        for (int k = 0; k <= p; ++k) A += a[size_t(k)] * std::polar(1.0, -om * k);
        env[size_t(b)] = float(1.0 / std::max(1e-9, std::abs(A)));
    }
    std::vector<float> peaks;
    for (int b = 1; b + 1 < bins; ++b)
        if (env[size_t(b)] > env[size_t(b - 1)] && env[size_t(b)] >= env[size_t(b + 1)]) {
            // Parabolic interpolation for sub-bin accuracy.
            float y0 = std::log(env[size_t(b - 1)]), y1 = std::log(env[size_t(b)]), y2 = std::log(env[size_t(b + 1)]);
            float den = y0 - 2 * y1 + y2;
            float off = std::fabs(den) > 1e-9f ? 0.5f * (y0 - y2) / den : 0.0f;
            float f = fmax * (float(b) + off) / bins;
            if (f >= 180.0f) peaks.push_back(f);
        }
    if (peaks.empty()) return false;
    f1 = peaks[0];
    if (f1 > 1100.0f) { f1 = 0; return false; }
    for (size_t k = 1; k < peaks.size(); ++k)
        if (peaks[k] > f1 + 150.0f && peaks[k] < 3200.0f) { f2 = peaks[k]; break; }
    return true;
}

std::array<float, VisCount> VisemeAnalyzer::classify(float f1, float f2) {
    std::array<float, VisCount> w{};
    if (f1 <= 0) return w;
    float sum = 0;
    for (int v = 0; v < VisCount; ++v) {
        float d1 = std::log(f1 / kTemplates[v].f1) / 0.22f;
        float d2 = f2 > 0 ? std::log(f2 / kTemplates[v].f2) / 0.18f : 0.0f;
        // Without a separate F2 the formants merged: that only happens for back vowels.
        if (f2 <= 0 && (v == VisIH || v == VisEE)) d2 = 3.0f;
        w[size_t(v)] = std::exp(-0.5f * (d1 * d1 + d2 * d2));
        sum += w[size_t(v)];
    }
    if (sum < 1e-6f) {
        // Out of range of every template: pick the nearest one outright.
        int best = 0;
        float bd = 1e9f;
        for (int v = 0; v < VisCount; ++v) {
            float d = std::fabs(std::log(f1 / kTemplates[v].f1)) + (f2 > 0 ? std::fabs(std::log(f2 / kTemplates[v].f2)) : 0);
            if (d < bd) { bd = d; best = v; }
        }
        w.fill(0);
        w[size_t(best)] = 1;
        return w;
    }
    for (auto& x : w) x /= sum;
    return w;
}

void VisemeAnalyzer::processFrame() {
    const float fs = float(sampleRate_) / float(decim_);
    std::vector<float> x(buf16_.begin(), buf16_.begin() + kFrame);

    double e = 0;
    for (float v : x) e += double(v) * v;
    float rms = float(std::sqrt(e / kFrame));
    float db = 20.0f * std::log10(std::max(rms, 1e-7f));
    float open = std::clamp((db - settings.minDb) / (settings.maxDb - settings.minDb), 0.0f, 1.0f) * settings.gain;
    open = std::min(open, 1.0f);

    // Voice activity: most energy must sit in the speech band.
    std::vector<std::complex<float>> spec(static_cast<size_t>(kFrame));
    for (int i = 0; i < kFrame; ++i) spec[size_t(i)] = x[size_t(i)] * (0.5f - 0.5f * std::cos(2 * kPi * i / (kFrame - 1)));
    fft(spec);
    double total = 0, band = 0;
    float binHz = fs / kFrame;
    for (int k = 1; k < kFrame / 2; ++k) {
        double m = std::norm(spec[size_t(k)]);
        total += m;
        float f = k * binHz;
        if (f >= 250 && f <= 3500) band += m;
    }
    bool voiced = total > 0 && band / total >= settings.voiceBandRatio && open > 0.02f;

    float f1 = 0, f2 = 0;
    std::array<float, VisCount> target{};
    if (voiced && estimateFormants(x, fs, f1, f2)) {
        target = classify(f1, f2);
        for (auto& t : target) t *= open;
    } else {
        voiced = false;
    }
    frame_.f1 = f1;
    frame_.f2 = f2;
    frame_.voiced = voiced;
    frame_.loudness = open;
    for (int v = 0; v < VisCount; ++v) {
        float& w = frame_.weights[size_t(v)];
        float t = target[size_t(v)];
        w += (t - w) * (t > w ? settings.attack : settings.release);
        if (w < 1e-3f) w = 0;
    }
}

}  // namespace i2v
