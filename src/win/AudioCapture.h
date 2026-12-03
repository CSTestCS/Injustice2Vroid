// Captures what the PC is playing (WASAPI loopback on the default output
// device) on a background thread, mixed down to mono, for lip sync.
#pragma once
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

namespace i2v {

class AudioCapture {
public:
    ~AudioCapture() { stop(); }
    bool start();
    void stop();
    bool running() const { return running_; }
    int sampleRate() const { return sampleRate_; }
    // Moves captured mono samples into `out` (appends). Thread-safe.
    void drain(std::vector<float>& out);

private:
    void run();
    std::thread thread_;
    std::atomic<bool> running_{false}, quit_{false};
    std::atomic<int> sampleRate_{48000};
    std::mutex mutex_;
    std::vector<float> buffer_;
};

}  // namespace i2v
