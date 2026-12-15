// speaker.cc — platform audio playback for the usermedia_ffi shim.
//
// Interleaved PCM16 output on the default render device:
//   Windows: WASAPI shared mode (AUTOCONVERTPCM resamples to the mix format)
//   Android: AAudio output stream
//   Linux:   ALSA "default" PCM
// um_speaker_write is non-blocking: it copies as many whole frames as fit in
// the device buffer and returns the bytes accepted, so callers can drive it
// from any thread/isolate and drop audio rather than stall.

#include "usermedia_ffi.h"

#include <string.h>

#if defined(_WIN32)

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <windows.h>

#pragma comment(lib, "ole32.lib")

namespace {

template <class T>
void SafeRelease(T** pp) {
  if (*pp) {
    (*pp)->Release();
    *pp = nullptr;
  }
}

}  // namespace

struct um_speaker {
  IAudioClient* client = nullptr;
  IAudioRenderClient* render = nullptr;
  UINT32 bufferFrames = 0;
  int32_t sampleRate = 0;
  int32_t channels = 0;
};

extern "C" {

um_speaker* um_speaker_open(int32_t sample_rate, int32_t channels) {
  // COM is per-thread; callers may be on any Dart isolate thread. A thread
  // already initialised in another mode returns RPC_E_CHANGED_MODE, which is
  // fine — COM is usable either way.
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (sample_rate <= 0) sample_rate = 48000;
  if (channels <= 0) channels = 1;

  IMMDeviceEnumerator* en = nullptr;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                              CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                              reinterpret_cast<void**>(&en))) ||
      !en) {
    return nullptr;
  }
  IMMDevice* device = nullptr;
  en->GetDefaultAudioEndpoint(eRender, eConsole, &device);
  SafeRelease(&en);
  if (!device) return nullptr;

  IAudioClient* client = nullptr;
  HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(&client));
  SafeRelease(&device);
  if (FAILED(hr) || !client) return nullptr;

  WAVEFORMATEX wfx{};
  wfx.wFormatTag = WAVE_FORMAT_PCM;
  wfx.nChannels = static_cast<WORD>(channels);
  wfx.nSamplesPerSec = static_cast<DWORD>(sample_rate);
  wfx.wBitsPerSample = 16;
  wfx.nBlockAlign = static_cast<WORD>(channels * 2);
  wfx.nAvgBytesPerSec = static_cast<DWORD>(sample_rate) * wfx.nBlockAlign;

  const REFERENCE_TIME bufferDuration = 2000000;  // 200 ms in 100-ns units
  const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                      AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
  hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufferDuration, 0,
                          &wfx, nullptr);
  if (FAILED(hr)) {
    SafeRelease(&client);
    return nullptr;
  }

  UINT32 bufferFrames = 0;
  IAudioRenderClient* render = nullptr;
  if (FAILED(client->GetBufferSize(&bufferFrames)) ||
      FAILED(client->GetService(__uuidof(IAudioRenderClient),
                                reinterpret_cast<void**>(&render))) ||
      !render || FAILED(client->Start())) {
    SafeRelease(&render);
    SafeRelease(&client);
    return nullptr;
  }

  auto* spk = new um_speaker();
  spk->client = client;
  spk->render = render;
  spk->bufferFrames = bufferFrames;
  spk->sampleRate = sample_rate;
  spk->channels = channels;
  return spk;
}

int32_t um_speaker_write(um_speaker* spk, const uint8_t* pcm, int32_t len) {
  if (!spk || !spk->render || !pcm || len < 0) return -1;
  const int32_t frameBytes = spk->channels * 2;
  UINT32 padding = 0;
  if (FAILED(spk->client->GetCurrentPadding(&padding))) return -1;
  UINT32 frames = spk->bufferFrames - padding;
  const UINT32 wanted = static_cast<UINT32>(len / frameBytes);
  if (frames > wanted) frames = wanted;
  if (frames == 0) return 0;

  BYTE* dst = nullptr;
  if (FAILED(spk->render->GetBuffer(frames, &dst)) || !dst) return -1;
  memcpy(dst, pcm, static_cast<size_t>(frames) * frameBytes);
  spk->render->ReleaseBuffer(frames, 0);
  return static_cast<int32_t>(frames) * frameBytes;
}

int32_t um_speaker_buffered(um_speaker* spk) {
  if (!spk || !spk->client) return -1;
  UINT32 padding = 0;
  if (FAILED(spk->client->GetCurrentPadding(&padding))) return -1;
  return static_cast<int32_t>(padding);
}

void um_speaker_close(um_speaker* spk) {
  if (!spk) return;
  if (spk->client) spk->client->Stop();
  SafeRelease(&spk->render);
  SafeRelease(&spk->client);
  delete spk;
}

}  // extern "C"

#elif defined(__ANDROID__)  // --- AAudio output -------------------------------
// Android also defines __linux__, so this branch must precede the ALSA one.

#include <aaudio/AAudio.h>

struct um_speaker {
  AAudioStream* stream = nullptr;
  int32_t channels = 0;
};

extern "C" {

um_speaker* um_speaker_open(int32_t sample_rate, int32_t channels) {
  if (sample_rate <= 0) sample_rate = 48000;
  if (channels <= 0) channels = 1;
  AAudioStreamBuilder* builder = nullptr;
  if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || !builder) {
    return nullptr;
  }
  AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
  AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
  AAudioStreamBuilder_setChannelCount(builder, channels);
  AAudioStreamBuilder_setSampleRate(builder, sample_rate);
  AAudioStreamBuilder_setPerformanceMode(builder,
                                         AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
  AAudioStream* stream = nullptr;
  const aaudio_result_t rc = AAudioStreamBuilder_openStream(builder, &stream);
  AAudioStreamBuilder_delete(builder);
  if (rc != AAUDIO_OK || !stream) return nullptr;
  if (AAudioStream_requestStart(stream) != AAUDIO_OK) {
    AAudioStream_close(stream);
    return nullptr;
  }
  auto* spk = new um_speaker();
  spk->stream = stream;
  spk->channels = AAudioStream_getChannelCount(stream);
  return spk;
}

int32_t um_speaker_write(um_speaker* spk, const uint8_t* pcm, int32_t len) {
  if (!spk || !spk->stream || !pcm || len < 0) return -1;
  const int32_t frameBytes = spk->channels * 2;
  const int32_t frames = len / frameBytes;
  if (frames == 0) return 0;
  const aaudio_result_t n =
      AAudioStream_write(spk->stream, pcm, frames, 0 /* non-blocking */);
  if (n < 0) return -1;
  return n * frameBytes;
}

int32_t um_speaker_buffered(um_speaker* spk) {
  if (!spk || !spk->stream) return -1;
  const int64_t queued = AAudioStream_getFramesWritten(spk->stream) -
                         AAudioStream_getFramesRead(spk->stream);
  return queued < 0 ? 0 : static_cast<int32_t>(queued);
}

void um_speaker_close(um_speaker* spk) {
  if (!spk) return;
  if (spk->stream) {
    AAudioStream_requestStop(spk->stream);
    AAudioStream_close(spk->stream);
  }
  delete spk;
}

}  // extern "C"

#elif defined(__linux__)  // --- ALSA output -----------------------------------

#include <alsa/asoundlib.h>

struct um_speaker {
  snd_pcm_t* pcm = nullptr;
  int32_t channels = 0;
};

extern "C" {

um_speaker* um_speaker_open(int32_t sample_rate, int32_t channels) {
  if (sample_rate <= 0) sample_rate = 48000;
  if (channels <= 0) channels = 1;
  snd_pcm_t* pcm = nullptr;
  if (snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK,
                   SND_PCM_NONBLOCK) < 0) {
    return nullptr;
  }
  if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE,
                         SND_PCM_ACCESS_RW_INTERLEAVED,
                         static_cast<unsigned>(channels),
                         static_cast<unsigned>(sample_rate), 1,
                         200000) < 0) {  // 200 ms latency
    snd_pcm_close(pcm);
    return nullptr;
  }
  auto* spk = new um_speaker();
  spk->pcm = pcm;
  spk->channels = channels;
  return spk;
}

int32_t um_speaker_write(um_speaker* spk, const uint8_t* pcm, int32_t len) {
  if (!spk || !spk->pcm || !pcm || len < 0) return -1;
  const int32_t frameBytes = spk->channels * 2;
  snd_pcm_uframes_t frames = static_cast<snd_pcm_uframes_t>(len / frameBytes);
  if (frames == 0) return 0;
  snd_pcm_sframes_t n = snd_pcm_writei(spk->pcm, pcm, frames);
  if (n == -EAGAIN) return 0;
  if (n < 0) {
    // Underrun (-EPIPE) or suspend: recover and report nothing written.
    if (snd_pcm_recover(spk->pcm, static_cast<int>(n), 1) < 0) return -1;
    return 0;
  }
  return static_cast<int32_t>(n) * frameBytes;
}

int32_t um_speaker_buffered(um_speaker* spk) {
  if (!spk || !spk->pcm) return -1;
  snd_pcm_sframes_t delay = 0;
  if (snd_pcm_delay(spk->pcm, &delay) < 0) return 0;
  return delay < 0 ? 0 : static_cast<int32_t>(delay);
}

void um_speaker_close(um_speaker* spk) {
  if (!spk) return;
  if (spk->pcm) {
    snd_pcm_drop(spk->pcm);
    snd_pcm_close(spk->pcm);
  }
  delete spk;
}

}  // extern "C"

#else  // --- other platforms stub ---------------------------------------------

struct um_speaker {};

extern "C" {
um_speaker* um_speaker_open(int32_t, int32_t) { return nullptr; }
int32_t um_speaker_write(um_speaker*, const uint8_t*, int32_t) { return -1; }
int32_t um_speaker_buffered(um_speaker*) { return -1; }
void um_speaker_close(um_speaker*) {}
}  // extern "C"

#endif
