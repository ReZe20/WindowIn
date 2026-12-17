// WASAPI shared-mode audio sink implementation. Keep comments ASCII.
#include "audio/audio_sink.h"
#include "native_stats.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wrl/client.h>

#include <chrono>
#include <cstring>

namespace wdy {

using Microsoft::WRL::ComPtr;

// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT {00000003-0000-0010-8000-00aa00389b71}
static const GUID kIeeeFloat = {
    0x00000003, 0x0000, 0x0010, {0x80,0x00,0x00,0xaa,0x00,0x38,0x9b,0x71}
};

struct AudioSink::Impl {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    UINT buffer_frames = 0;
};

static WAVEFORMATEXTENSIBLE make_format(uint32_t rate, uint32_t channels) {
    WAVEFORMATEXTENSIBLE f{};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nSamplesPerSec = rate;
    f.Format.nChannels = (WORD)channels;
    f.Format.wBitsPerSample = 32;
    f.Format.nBlockAlign = (WORD)(channels * 4);
    f.Format.nAvgBytesPerSec = rate * channels * 4;
    f.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    f.Samples.wValidBitsPerSample = 32;
    f.dwChannelMask = channels == 2 ? (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT) : SPEAKER_FRONT_CENTER;
    f.SubFormat = kIeeeFloat;
    return f;
}

std::unique_ptr<AudioSink> AudioSink::create(uint32_t rate, uint32_t channels) {
    // COM for this thread (kept initialized; sink lives for the process).
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    auto sink = std::unique_ptr<AudioSink>(new AudioSink());
    sink->rate_ = rate; sink->channels_ = channels;
    sink->impl_ = std::make_unique<Impl>();

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  IID_PPV_ARGS(&enumerator));
    if (FAILED(hr)) throw AudioSinkError("CoCreateInstance(MMDeviceEnumerator) failed");
    ComPtr<IMMDevice> device;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device);
    if (FAILED(hr)) throw AudioSinkError("no default WASAPI render device");
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &sink->impl_->client);
    if (FAILED(hr)) throw AudioSinkError("IAudioClient activate failed");

    WAVEFORMATEXTENSIBLE fmt = make_format(rate, channels);
    hr = sink->impl_->client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0,
                                         1000000, // 100ms buffer (100ns units)
                                         0, &fmt.Format, nullptr);
    if (FAILED(hr)) throw AudioSinkError("IAudioClient::Initialize(F32) failed");

    UINT frames = 0;
    sink->impl_->client->GetBufferSize(&frames);
    sink->impl_->buffer_frames = frames;
    hr = sink->impl_->client->GetService(IID_PPV_ARGS(&sink->impl_->render));
    if (FAILED(hr)) throw AudioSinkError("IAudioRenderClient GetService failed");
    sink->impl_->client->Start();
    sink->thread_ = std::thread(&AudioSink::render_loop, sink.get());
    stats().sinks.fetch_add(1);
    return sink;
}

void AudioSink::render_loop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (!stop_.load()) {
        UINT padding = 0;
        if (FAILED(impl_->client->GetCurrentPadding(&padding))) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); continue; }
        UINT available = impl_->buffer_frames > padding ? impl_->buffer_frames - padding : 0;
        if (available == 0) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
        BYTE* data = nullptr;
        if (FAILED(impl_->render->GetBuffer(available, &data))) continue;
        float* out = reinterpret_cast<float*>(data);
        size_t needed = (size_t)available * channels_;
        size_t written = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!paused_.load()) {
                float gain = *reinterpret_cast<const float*>(&gain_bits_);
                while (written < needed && !buffer_.empty()) {
                    out[written++] = buffer_.front() * gain;
                    buffer_.pop_front();
                }
            }
        }
        if (written < needed) std::memset(out + written, 0, (needed - written) * sizeof(float));
        impl_->render->ReleaseBuffer(available, 0);
        played_frames_.fetch_add(available);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    impl_->client->Stop();
    CoUninitialize();
}

void AudioSink::push(const float* samples, size_t count) {
    std::lock_guard<std::mutex> lk(mu_);
    buffer_.insert(buffer_.end(), samples, samples + count);
}
void AudioSink::clear() { std::lock_guard<std::mutex> lk(mu_); buffer_.clear(); }
void AudioSink::reset_clock() {
    std::lock_guard<std::mutex> lk(mu_);
    buffer_.clear();
    played_frames_.store(0);
    // Do NOT unpause here: a seek can happen while paused (review note).
}
void AudioSink::set_paused(bool p) { paused_.store(p); }
void AudioSink::set_volume(double v) {
    if (v < 0) v = 0; if (v > 100) v = 100;
    float gain = (float)(v / 100.0);
    gain_bits_.store(*reinterpret_cast<const uint32_t*>(&gain));
}
double AudioSink::played_seconds() const {
    return (double)played_frames_.load() / rate_;
}
double AudioSink::buffered_seconds() const {
    std::lock_guard<std::mutex> lk(const_cast<std::mutex&>(mu_));
    return (double)buffer_.size() / channels_ / rate_;
}
AudioSink::~AudioSink() {
    stop_.store(true);
    if (thread_.joinable()) thread_.join();
    stats().sinks.fetch_sub(1);
}

} // namespace wdy
