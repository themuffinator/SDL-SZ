/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/
#include "SDL_internal.h"

// Output audio to nowhere...

#include "../SDL_sysaudio.h"
#include "SDL_dummyaudio.h"

#if defined(SDL_PLATFORM_EMSCRIPTEN)
#include <emscripten/emscripten.h>
#endif

static bool DUMMYAUDIO_WaitDevice(SDL_AudioDevice *device)
{
    Uint32 remaining = device->hidden->io_delay;
    if (remaining == 0 || SDL_GetAtomicInt(&device->shutdown)) {
        return true;
    }
    if (device->hidden->wait_sem) {
        while (remaining > 0 && !SDL_GetAtomicInt(&device->shutdown)) {
            const Sint32 chunk = (remaining > (Uint32)SDL_MAX_SINT32) ? SDL_MAX_SINT32 : (Sint32)remaining;
            if (SDL_WaitSemaphoreTimeout(device->hidden->wait_sem, chunk)) {
                break;
            }
            remaining -= (Uint32)chunk;
        }
    } else {
        while (remaining > 0 && !SDL_GetAtomicInt(&device->shutdown)) {
            const Uint32 chunk = (remaining > 10u) ? 10u : remaining;
            SDL_Delay(chunk);
            remaining -= chunk;
        }
    }
    return true;
}

static void DUMMYAUDIO_UnblockWaitDevice(SDL_AudioDevice *device)
{
    if (device->hidden && device->hidden->wait_sem) {
        SDL_SignalSemaphore(device->hidden->wait_sem);
    }
}

static bool DUMMYAUDIO_OpenDevice(SDL_AudioDevice *device)
{
    device->hidden = (struct SDL_PrivateAudioData *) SDL_calloc(1, sizeof(*device->hidden));
    if (!device->hidden) {
        return false;
    }

    device->hidden->wait_sem = SDL_CreateSemaphore(0);

    if (!device->recording) {
        device->hidden->mixbuf = (Uint8 *) SDL_malloc(device->buffer_size);
        if (!device->hidden->mixbuf) {
            return false;
        }
    }

    if (device->spec.freq <= 0 || device->sample_frames <= 0) {
        return SDL_SetError("Invalid dummy audio device format");
    }

    const Uint64 base_delay = ((Uint64)device->sample_frames * 1000ULL) / (Uint64)device->spec.freq;
    device->hidden->io_delay = (base_delay > (Uint64)SDL_MAX_UINT32) ? SDL_MAX_UINT32 : (Uint32)base_delay;

    const char *hint = SDL_GetHint(SDL_HINT_AUDIO_DUMMY_TIMESCALE);
    if (hint) {
        double scale = SDL_atof(hint);
        if (scale >= 0.0 && !SDL_isinf(scale)) {
            const double scaled = SDL_round((double)device->hidden->io_delay * scale);
            if (scaled >= (double)SDL_MAX_UINT32) {
                device->hidden->io_delay = SDL_MAX_UINT32;
            } else if (scaled <= 0.0) {
                device->hidden->io_delay = 0;
            } else {
                device->hidden->io_delay = (Uint32)scaled;
            }
        }
    }

    // on Emscripten, we just fire a repeating timer to consume audio.
    #if defined(SDL_PLATFORM_EMSCRIPTEN)
    MAIN_THREAD_EM_ASM({
        var a = Module['SDL3'].dummy_audio;
        if (a.timers[$0] !== undefined) { clearInterval(a.timers[$0]); }
        a.timers[$0] = setInterval(function() { dynCall('ip', $3, [$4]); }, ($1 / $2) * 1000);
    }, device->recording ? 1 : 0, device->sample_frames, device->spec.freq, device->recording ? SDL_RecordingAudioThreadIterate : SDL_PlaybackAudioThreadIterate, device);
    #endif

    return true; // we're good; don't change reported device format.
}

static void DUMMYAUDIO_CloseDevice(SDL_AudioDevice *device)
{
    if (device->hidden) {
        // on Emscripten, we just fire a repeating timer to consume audio.
        #if defined(SDL_PLATFORM_EMSCRIPTEN)
        MAIN_THREAD_EM_ASM({
            var a = Module['SDL3'].dummy_audio;
            if (a.timers[$0] !== undefined) { clearInterval(a.timers[$0]); }
            a.timers[$0] = undefined;
        }, device->recording ? 1 : 0);
        #endif
        SDL_DestroySemaphore(device->hidden->wait_sem);
        SDL_free(device->hidden->mixbuf);
        SDL_free(device->hidden);
        device->hidden = NULL;
    }
}

static Uint8 *DUMMYAUDIO_GetDeviceBuf(SDL_AudioDevice *device, int *buffer_size)
{
    return device->hidden->mixbuf;
}

static int DUMMYAUDIO_RecordDevice(SDL_AudioDevice *device, void *buffer, int buflen)
{
    // always return a full buffer of silence.
    SDL_memset(buffer, device->silence_value, buflen);
    return buflen;
}

static bool DUMMYAUDIO_Init(SDL_AudioDriverImpl *impl)
{
    impl->OpenDevice = DUMMYAUDIO_OpenDevice;
    impl->CloseDevice = DUMMYAUDIO_CloseDevice;
    impl->WaitDevice = DUMMYAUDIO_WaitDevice;
    impl->UnblockWaitDevice = DUMMYAUDIO_UnblockWaitDevice;
    impl->GetDeviceBuf = DUMMYAUDIO_GetDeviceBuf;
    impl->WaitRecordingDevice = DUMMYAUDIO_WaitDevice;
    impl->RecordDevice = DUMMYAUDIO_RecordDevice;

    impl->OnlyHasDefaultPlaybackDevice = true;
    impl->OnlyHasDefaultRecordingDevice = true;
    impl->HasRecordingSupport = true;

    // on Emscripten, we just fire a repeating timer to consume audio.
    #if defined(SDL_PLATFORM_EMSCRIPTEN)
    MAIN_THREAD_EM_ASM({
        Module['SDL3'].dummy_audio = {};
        Module['SDL3'].dummy_audio.timers = [];
        Module['SDL3'].dummy_audio.timers[0] = undefined;
        Module['SDL3'].dummy_audio.timers[1] = undefined;
    });
    impl->ProvidesOwnCallbackThread = true;
    #endif

    return true;
}

AudioBootStrap DUMMYAUDIO_bootstrap = {
    "dummy", "SDL dummy audio driver", DUMMYAUDIO_Init, true, false
};
