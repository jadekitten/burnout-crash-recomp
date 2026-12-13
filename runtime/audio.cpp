// Audio: the title's XAudio render driver client mixes 256-sample frames of 6-channel
// 48 kHz float audio and submits them with XAudioSubmitRenderDriverFrame. The frames are
// downmixed to stereo into a ring buffer that a WASAPI shared-mode stream plays. The client
// callback is paced by that buffer: it runs whenever less than kTargetFrames are queued, so
// the host audio clock drives the title's mixer (without an audio device it falls back to
// a 5.333 ms timer). XMA decoding is in xma.cpp.
#include "kernel.h"
#include <algorithm>
#include <audioclient.h>
#include <chrono>
#include <cmath>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <thread>
#include <functiondiscoverykeys_devpkey.h>
#include <string>
#include "settings.h"
#include "achievements.h"
#include <mutex>
#include <vector>
#include <windows.h>

void XmaLogContexts();
void XmaPump();

void AudioNextDevice();

namespace
{
    struct Client
    {
        uint32_t callback = 0, context = 0, contextCell = 0;   // callback gets r3 = &cell (cell holds context)
        std::atomic<bool> active{ false };
    };
    Client g_clients[8];
    std::atomic<uint64_t> g_framesSubmitted{ 0 };

    // Stereo mix ring, in samples (pairs of floats). The title registers several render
    // clients and the console sums their frames, so each client adds its frames into the ring
    // at its own write position; the render thread plays up to the slowest client's position
    // and clears what it played.
    constexpr uint32_t kFrameSamples = 256, kRingSamples = 1 << 14, kTargetFrames = 4;
    float g_ring[kRingSamples * 2];
    std::atomic<uint64_t> g_clientWritten[8];
    std::atomic<bool> g_clientLive[8];                  // has submitted, still registered
    std::atomic<uint64_t> g_read{ 0 }, g_underruns{ 0 };
    std::atomic<bool> g_outputActive{ false };
    std::atomic<float> g_peak{ 0.0f };   // since the last stats line
    FILE* g_dump = nullptr;              // BURNOUT_AUDIO_DUMP: raw 48 kHz stereo float of the mix

    // Samples every live client has written and the device has not played yet.
    uint32_t Mixed()
    {
        uint64_t r = g_read.load(), w = ~0ull;
        for (int c = 0; c < 8; c++)
            if (g_clientLive[c]) w = std::min(w, g_clientWritten[c].load());
        return w == ~0ull || w < r ? 0 : uint32_t(w - r);
    }
    uint32_t Queued(int c) { return uint32_t(g_clientWritten[c].load() - g_read.load()); }

    // settings.ini audio_device: the first active output whose name contains it (any case).
    // Lists the device names in the log either way, so players can see what to type.
    IMMDevice* PickDevice(IMMDeviceEnumerator* en, bool log)
    {
        std::string want = Settings::Get("audio_device");
        for (char& c : want) c = char(tolower((unsigned char)c));
        IMMDeviceCollection* list = nullptr;
        IMMDevice* found = nullptr;
        if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &list))) return nullptr;
        UINT count = 0;
        list->GetCount(&count);
        for (UINT i = 0; i < count; i++)
        {
            IMMDevice* d = nullptr;
            IPropertyStore* props = nullptr;
            if (FAILED(list->Item(i, &d))) continue;
            std::string name;
            if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &props)))
            {
                PROPVARIANT v;
                PropVariantInit(&v);
                if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
                {
                    int n = WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, nullptr, 0, nullptr, nullptr);
                    name.resize(n > 0 ? n - 1 : 0);
                    WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, name.data(), n, nullptr, nullptr);
                }
                PropVariantClear(&v);
                props->Release();
            }
            if (log) LOG("audio: output device \"%s\"\n", name.c_str());
            std::string lower = name;
            for (char& c : lower) c = char(tolower((unsigned char)c));
            if (!found && !want.empty() && lower.find(want) != std::string::npos) found = d;
            else d->Release();
        }
        list->Release();
        if (log && !want.empty()) LOG(found ? "audio: using the device matching \"%s\"\n" : "audio: no device matches \"%s\"; using the default\n", want.c_str());
        return found;
    }

    std::string DeviceName(IMMDevice* d)
    {
        std::string name;
        IPropertyStore* props = nullptr;
        if (d && SUCCEEDED(d->OpenPropertyStore(STGM_READ, &props)))
        {
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
            {
                int n = WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, nullptr, 0, nullptr, nullptr);
                name.resize(n > 0 ? n - 1 : 0);
                WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, name.data(), n, nullptr, nullptr);
            }
            PropVariantClear(&v);
            props->Release();
        }
        return name;
    }

    // Set when Windows changes the default output (headphones plugged in or connected, a
    // device switched in the sound settings): the stream moves to the new default.
    std::atomic<bool> g_defaultChanged{ false };
    std::atomic<bool> g_nextDevice{ false };    // F8: switch to the next output device
    struct DeviceWatch : IMMNotificationClient
    {
        ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
        ULONG STDMETHODCALLTYPE Release() override { return 1; }
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** p) override
        {
            if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) { *p = this; return S_OK; }
            *p = nullptr;
            return E_NOINTERFACE;
        }
        HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
        {
            if (flow == eRender && role == eConsole) g_defaultChanged = true;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
    } g_deviceWatch;

    struct Output
    {
        IMMDevice* dev = nullptr;
        IAudioClient* client = nullptr;
        IAudioRenderClient* render = nullptr;
        IAudioMeterInformation* meter = nullptr;   // what Windows plays from this stream
        UINT32 frames = 0;
        bool chosen = false;   // picked by audio_device rather than the default
        void Close()
        {
            if (client) client->Stop();
            if (meter) meter->Release();
            if (render) render->Release();
            if (client) client->Release();
            if (dev) dev->Release();
            *this = {};
        }
    };

    // Opens a shared-mode 48 kHz stereo float stream on the audio_device match or the default
    // output. Logs the device, and its mute and volume state, which a silent game is most often
    // down to (the per-program volume in the Windows mixer is kept between runs).
    bool Open(IMMDeviceEnumerator* en, HANDLE ev, Output& o, bool quiet)
    {
        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        fmt.nChannels = 2;
        fmt.nSamplesPerSec = 48000;
        fmt.wBitsPerSample = 32;
        fmt.nBlockAlign = 8;
        fmt.nAvgBytesPerSec = 48000 * 8;
        HRESULT hr = S_OK;
        o.dev = PickDevice(en, !quiet);
        o.chosen = o.dev != nullptr;
        if (!o.dev) hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &o.dev);
        if (SUCCEEDED(hr)) hr = o.dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&o.client);
        // AUTOCONVERTPCM lets Windows resample and remap from 48 kHz stereo float to the mix format.
        if (SUCCEEDED(hr))
            hr = o.client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                400000 /* 40 ms */, 0, &fmt, nullptr);
        if (SUCCEEDED(hr)) hr = o.client->SetEventHandle(ev);
        if (SUCCEEDED(hr)) hr = o.client->GetService(IID_PPV_ARGS(&o.render));
        if (SUCCEEDED(hr)) hr = o.client->GetBufferSize(&o.frames);
        if (SUCCEEDED(hr)) hr = o.client->Start();
        if (FAILED(hr))
        {
            if (!quiet) LOG("audio: could not open an output device (%08lX); retrying every second\n", (unsigned long)hr);
            o.Close();
            return false;
        }
        std::string name = DeviceName(o.dev);
        LOG("audio: playing on \"%s\"%s, 48 kHz stereo, %u-sample buffer\n", name.c_str(),
            o.chosen ? " (audio_device)" : " (the Windows default)", o.frames);
        ISimpleAudioVolume* session = nullptr;
        if (SUCCEEDED(o.client->GetService(IID_PPV_ARGS(&session))))
        {
            float v = 1.0f;
            BOOL m = FALSE;
            session->GetMasterVolume(&v);
            session->GetMute(&m);
            if (m || v < 0.05f)
                LOG("audio: WARNING: this program is %s in the Windows volume mixer (Settings > System > Sound > "
                    "Volume mixer)\n", m ? "muted" : "turned down to 0");
            session->Release();
        }
        IAudioSessionControl* control = nullptr;
        if (SUCCEEDED(o.client->GetService(IID_PPV_ARGS(&control))))
        {
            control->QueryInterface(IID_PPV_ARGS(&o.meter));
            control->Release();
        }
        IAudioEndpointVolume* endpoint = nullptr;
        if (SUCCEEDED(o.dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)&endpoint)))
        {
            float v = 1.0f;
            BOOL m = FALSE;
            endpoint->GetMasterVolumeLevelScalar(&v);
            endpoint->GetMute(&m);
            if (m || v < 0.05f) LOG("audio: WARNING: the device \"%s\" is %s\n", name.c_str(), m ? "muted" : "at volume 0");
            endpoint->Release();
        }
        return true;
    }

    void RenderThread()
    {
        SetThreadDescription(GetCurrentThread(), L"Audio output");
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IMMDeviceEnumerator* en = nullptr;
        HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))))
        {
            LOG("audio: no audio device enumerator; audio is discarded\n");
            return;
        }
        en->RegisterEndpointNotificationCallback(&g_deviceWatch);
        if (const char* d = getenv("BURNOUT_AUDIO_DUMP")) g_dump = fopen(d, "wb");
        Output o;
        bool firstOpen = true;
        // Until a device opens, the clients run on their own timer (g_outputActive false).
        while (!Open(en, ev, o, !firstOpen))
        {
            firstOpen = false;
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        g_outputActive = true;
        auto stats = std::chrono::steady_clock::now();
        uint64_t lastSubs = 0, padSum = 0, padSamples = 0;
        for (;;)
        {
            // Reopen when the device goes away (unplugged, Bluetooth disconnected, format
            // changed) or, unless audio_device picked one, when the Windows default changes.
            bool reopen = g_defaultChanged.exchange(false) && !o.chosen;
            if (reopen) LOG("audio: the default output device changed\n");
            if (g_nextDevice.exchange(false))
            {
                // The Windows default, then each active output in turn; the choice is saved as
                // audio_device in settings.ini.
                std::vector<std::string> names{ "" };
                IMMDeviceCollection* list = nullptr;
                if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &list)))
                {
                    UINT count = 0;
                    list->GetCount(&count);
                    for (UINT i = 0; i < count; i++)
                    {
                        IMMDevice* d = nullptr;
                        if (SUCCEEDED(list->Item(i, &d))) { names.push_back(DeviceName(d)); d->Release(); }
                    }
                    list->Release();
                }
                std::string current = o.chosen ? DeviceName(o.dev) : "";
                size_t at = 0;
                for (size_t i = 0; i < names.size(); i++)
                    if (names[i] == current) at = i;
                std::string next = names[(at + 1) % names.size()];
                Settings::Set("audio_device", next);
                std::string shown = next;
                if (next.empty())
                {
                    IMMDevice* d = nullptr;
                    shown = "Windows default";
                    if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &d))) { shown += " (" + DeviceName(d) + ")"; d->Release(); }
                }
                LOG("audio: switching to %s\n", shown.c_str());
                std::u16string text(MultiByteToWideChar(CP_UTF8, 0, shown.c_str(), -1, nullptr, 0), u'\0');
                MultiByteToWideChar(CP_UTF8, 0, shown.c_str(), -1, (wchar_t*)text.data(), int(text.size()));
                if (!text.empty()) text.pop_back();
                Overlay::Toast(u"Sound output  (F8: next device)", text, {});
                reopen = true;
            }
            UINT32 padding = 0;
            HRESULT hr = reopen ? S_OK : o.client->GetCurrentPadding(&padding);
            if (FAILED(hr)) LOG("audio: the output device stopped working (%08lX)\n", (unsigned long)hr);
            if (reopen || FAILED(hr))
            {
                o.Close();
                g_outputActive = false;
                while (!Open(en, ev, o, true)) std::this_thread::sleep_for(std::chrono::seconds(1));
                g_outputActive = true;
                continue;
            }
            if (std::chrono::steady_clock::now() - stats > std::chrono::seconds(10))
            {
                stats = std::chrono::steady_clock::now();
                // Latency from submit to speaker: what the clients have queued in the ring plus
                // what the device holds (padding, averaged since the last line) plus its own latency.
                REFERENCE_TIME lat = 0;
                o.client->GetStreamLatency(&lat);
                uint64_t subs = g_framesSubmitted.load();
                float played = -1;
                if (o.meter) o.meter->GetPeakValue(&played);
                LOG("audio: %llu frames submitted (%.1f/s), %llu underruns, peak %.3f (Windows meter %.3f), latency ring %.1f + device %.1f + stream %.1f ms\n",
                    (unsigned long long)subs, (subs - lastSubs) / 10.0, (unsigned long long)g_underruns.load(), g_peak.exchange(0.0f), played,
                    Mixed() / 48.0, padSamples ? padSum / double(padSamples) / 48.0 : 0.0, lat / 10000.0);
                lastSubs = subs; padSum = 0; padSamples = 0;
                if (getenv("BURNOUT_XMA_LOG")) XmaLogContexts();
            }
            padSum += padding; padSamples++;
            UINT32 n = o.frames - padding;
            if (!n) { WaitForSingleObject(ev, 100); continue; }
            BYTE* out = nullptr;
            if (FAILED(o.render->GetBuffer(n, &out))) { WaitForSingleObject(ev, 100); continue; }
            float* f = (float*)out;
            uint32_t have = std::min<uint32_t>(Mixed(), n);
            static const float volume = std::clamp(Settings::GetInt("volume", 100), 0, 100) / 100.0f;
            uint64_t r = g_read.load();
            for (uint32_t i = 0; i < have; i++)
            {
                uint32_t k = uint32_t((r + i) % kRingSamples);
                f[i * 2] = std::clamp(g_ring[k * 2] * volume, -1.0f, 1.0f);
                f[i * 2 + 1] = std::clamp(g_ring[k * 2 + 1] * volume, -1.0f, 1.0f);
                g_ring[k * 2] = g_ring[k * 2 + 1] = 0.0f;
            }
            if (g_dump && have) fwrite(f, 8, have, g_dump);
            g_read = r + have;
            if (have < n)
            {
                memset(f + have * 2, 0, (n - have) * 8);
                if (g_framesSubmitted) g_underruns++;
            }
            // mute = 1 (or BURNOUT_MUTE=1): everything runs and dumps as usual, but the device plays silence.
            static const bool muted = Settings::GetBool("mute", false);
            o.render->ReleaseBuffer(n, muted ? AUDCLNT_BUFFERFLAGS_SILENT : 0);
            WaitForSingleObject(ev, 100);
        }
    }

    void ClientThread(int index)
    {
        SetThreadDescription(GetCurrentThread(), L"XAudio client");
        Kernel::AdoptHostThread(nullptr);
        PPCContext& ctx = *CurrentGuestContext();
        // Give the title time to finish setting up the client before the
        // first callback (the console's driver also starts asynchronously).
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        uint32_t c = g_clients[index].context;
        LOG("audio: client %d first callback, context %08X -> %08X\n", index, c, c ? Load32(c) : 0);
        auto next = std::chrono::steady_clock::now();
        while (g_clients[index].active)
        {
            if (g_outputActive)
            {
                // Keep kTargetFrames frames (about 21 ms) queued ahead of the device.
                while (g_clientLive[index] && Queued(index) >= kTargetFrames * kFrameSamples && g_clients[index].active)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            else
            {
                next += std::chrono::microseconds(5333);   // 256 samples @ 48 kHz
                std::this_thread::sleep_until(next);
            }
            XmaPump();
            ctx.r3.u64 = g_clients[index].contextCell;
            GuestCall(ctx, g_clients[index].callback);
        }
    }
}

void AudioInit()
{
    static bool started = false;
    if (started || getenv("BURNOUT_NO_AUDIO")) return;
    started = true;
    std::thread(RenderThread).detach();
}

GUEST_EXPORT(XAudioRegisterRenderDriverClient)
{
    uint32_t info = ARG(0), pDriver = ARG(1);
    for (int i = 0; i < 8; i++)
    {
        if (g_clients[i].active) continue;
        g_clients[i].callback = Load32(info);
        g_clients[i].context = Load32(info + 4);
        if (!g_clients[i].contextCell) g_clients[i].contextCell = Memory::AllocKernel(4, 4);
        Store32(g_clients[i].contextCell, g_clients[i].context);
        g_clients[i].active = true;
        Store32(pDriver, 0x41550000 | i);
        LOG("audio: client %d callback %08X\n", i, g_clients[i].callback);
        std::thread(ClientThread, i).detach();
        RETURN(STATUS_SUCCESS);
    }
    RETURN(STATUS_UNSUCCESSFUL);
}

GUEST_EXPORT(XAudioUnregisterRenderDriverClient)
{
    uint32_t i = ARG(0) & 0xFF;
    if (i < 8) { g_clients[i].active = false; g_clientLive[i] = false; }
    RETURN(STATUS_SUCCESS);
}

GUEST_EXPORT(XAudioSubmitRenderDriverFrame)
{
    // ARG(1): 6 channels of 256 big-endian float samples, one channel after another
    // (front left, front right, centre, LFE, surround left, surround right).
    g_framesSubmitted++;
    uint32_t c = ARG(0) & 0xFF, src = ARG(1);
    if (!g_outputActive || !src || c >= 8) RETURN(STATUS_SUCCESS);
    if (!g_clientLive[c])
    {
        g_clientWritten[c] = g_read.load();   // join the mix at the play position
        g_clientLive[c] = true;
    }
    if (Queued(c) + kFrameSamples > kRingSamples) RETURN(STATUS_SUCCESS);   // device stalled: drop
    uint64_t w = g_clientWritten[c].load();
    constexpr float kSide = 0.7071f;
    for (uint32_t i = 0; i < kFrameSamples; i++)
    {
        float ch[6];
        for (uint32_t c = 0; c < 6; c++) ch[c] = LoadF32(src + (c * kFrameSamples + i) * 4);
        float l = ch[0] + kSide * (ch[2] + ch[4]), r = ch[1] + kSide * (ch[2] + ch[5]);
        uint32_t k = uint32_t((w + i) % kRingSamples);
        float m = std::max(std::fabs(l), std::fabs(r));
        if (m > g_peak.load()) g_peak = m;
        g_ring[k * 2] += l;
        g_ring[k * 2 + 1] += r;
    }
    g_clientWritten[c] = w + kFrameSamples;
    RETURN(STATUS_SUCCESS);
}

GUEST_EXPORT(XAudioGetSpeakerConfig) { Store32(ARG(0), 0x00010001); RETURN(STATUS_SUCCESS); }
GUEST_EXPORT(XAudioGetVoiceCategoryVolume) { StoreF32(ARG(1), 1.0f); RETURN(STATUS_SUCCESS); }

// F8 (keys.ini audio_device): play on the next output device.
void AudioNextDevice() { g_nextDevice = true; }
