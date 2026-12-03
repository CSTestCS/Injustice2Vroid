#include "AudioCapture.h"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>

#include <cstring>

#include "Util.h"

namespace i2v {

namespace {
const CLSID kMMDeviceEnumerator = __uuidof(MMDeviceEnumerator);
const IID kIMMDeviceEnumerator = __uuidof(IMMDeviceEnumerator);
const IID kIAudioClient = __uuidof(IAudioClient);
const IID kIAudioCaptureClient = __uuidof(IAudioCaptureClient);
// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
const GUID kSubtypeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
}  // namespace

bool AudioCapture::start() {
    if (running_) return true;
    quit_ = false;
    running_ = true;
    thread_ = std::thread([this] { run(); });
    return true;
}

void AudioCapture::stop() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    running_ = false;
}

void AudioCapture::drain(std::vector<float>& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    out.insert(out.end(), buffer_.begin(), buffer_.end());
    buffer_.clear();
}

void AudioCapture::run() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* client = nullptr;
    IAudioCaptureClient* cap = nullptr;
    WAVEFORMATEX* fmt = nullptr;
    do {
        if (FAILED(CoCreateInstance(kMMDeviceEnumerator, nullptr, CLSCTX_ALL, kIMMDeviceEnumerator, reinterpret_cast<void**>(&en)))) {
            logf("audio: no device enumerator");
            break;
        }
        if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) { logf("audio: no default output device"); break; }
        if (FAILED(dev->Activate(kIAudioClient, CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client)))) { logf("audio: activate failed"); break; }
        if (FAILED(client->GetMixFormat(&fmt))) break;
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 200 * 10000, 0, fmt, nullptr))) {
            logf("audio: loopback initialise failed");
            break;
        }
        if (FAILED(client->GetService(kIAudioCaptureClient, reinterpret_cast<void**>(&cap)))) break;
        bool isFloat = fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                       (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->wBitsPerSample == 32 &&
                        std::memcmp(&reinterpret_cast<WAVEFORMATEXTENSIBLE*>(fmt)->SubFormat, &kSubtypeFloat, sizeof(GUID)) == 0);
        int channels = fmt->nChannels, bits = fmt->wBitsPerSample;
        sampleRate_ = int(fmt->nSamplesPerSec);
        logf("audio: loopback capture %d Hz, %d ch, %d-bit %s", int(fmt->nSamplesPerSec), channels, bits, isFloat ? "float" : "pcm");
        client->Start();
        std::vector<float> mono;
        while (!quit_) {
            Sleep(10);
            UINT32 packet = 0;
            while (SUCCEEDED(cap->GetNextPacketSize(&packet)) && packet > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
                mono.assign(frames, 0.0f);
                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
                    for (UINT32 f = 0; f < frames; ++f) {
                        float s = 0;
                        for (int c = 0; c < channels; ++c) {
                            size_t i = size_t(f) * size_t(channels) + size_t(c);
                            if (isFloat) s += reinterpret_cast<const float*>(data)[i];
                            else if (bits == 16) s += reinterpret_cast<const int16_t*>(data)[i] / 32768.0f;
                            else if (bits == 32) s += float(reinterpret_cast<const int32_t*>(data)[i] / 2147483648.0);
                        }
                        mono[f] = s / float(channels);
                    }
                }
                cap->ReleaseBuffer(frames);
                std::lock_guard<std::mutex> lock(mutex_);
                buffer_.insert(buffer_.end(), mono.begin(), mono.end());
                if (buffer_.size() > size_t(sampleRate_)) buffer_.erase(buffer_.begin(), buffer_.end() - sampleRate_ / 2);
            }
        }
        client->Stop();
    } while (false);
    if (cap) cap->Release();
    if (fmt) CoTaskMemFree(fmt);
    if (client) client->Release();
    if (dev) dev->Release();
    if (en) en->Release();
    CoUninitialize();
    running_ = false;
}

}  // namespace i2v
