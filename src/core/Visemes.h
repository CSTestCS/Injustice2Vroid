// Audio-driven lip sync. Converts a stream of audio samples into weights for
// the five VRM mouth expressions (aa, ih, ou, ee, oh).
//
// Per ~32 ms frame: downsample to ~16 kHz, measure loudness (mouth opening),
// estimate the first two formants with an LPC spectral envelope, and pick the
// vowel whose formant template is nearest (soft-assigned). A simple voice
// activity detector rejects frames that don't look like speech, and
// attack/release smoothing keeps the mouth from jittering.
#pragma once
#include <array>
#include <vector>

namespace i2v {

enum Viseme { VisAA = 0, VisIH, VisOU, VisEE, VisOH, VisCount };
const char* visemeExpression(int v);  // "aa", "ih", ...

struct VisemeFrame {
    std::array<float, VisCount> weights{};  // smoothed, 0..1
    float loudness = 0;   // 0..1 mouth opening before vowel split
    float f1 = 0, f2 = 0; // estimated formants (Hz), 0 if unvoiced
    bool voiced = false;
};

struct VisemeSettings {
    float gain = 1.0f;          // multiplies mouth opening
    float minDb = -50.0f;       // level mapped to closed mouth
    float maxDb = -18.0f;       // level mapped to fully open
    float attack = 0.35f;       // smoothing per frame toward bigger values (0..1)
    float release = 0.18f;      // smoothing per frame toward smaller values
    float voiceBandRatio = 0.45f;  // min fraction of energy in 250..3500 Hz to count as speech
};

class VisemeAnalyzer {
public:
    explicit VisemeAnalyzer(int sampleRate = 48000);
    void setSampleRate(int sr);
    VisemeSettings settings;

    // Feed mono samples (-1..1). Processes complete frames internally.
    void push(const float* samples, size_t count);
    // When the character isn't speaking, call this to let the mouth close.
    void silence();
    const VisemeFrame& current() const { return frame_; }

    // Exposed for tests: analyse one frame of 16 kHz audio (no smoothing).
    static bool estimateFormants(const std::vector<float>& frame, float sampleRate, float& f1, float& f2);
    static std::array<float, VisCount> classify(float f1, float f2);

private:
    void processFrame();

    int sampleRate_;
    int decim_ = 3;
    float decimAcc_ = 0;
    int decimCount_ = 0;
    float lpPrev_ = 0;
    std::vector<float> buf16_;
    VisemeFrame frame_;
};

}  // namespace i2v
