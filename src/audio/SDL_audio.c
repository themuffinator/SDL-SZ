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

#include "SDL_audio_c.h"
#include "SDL_sysaudio.h"
#include "../core/SDL_xray_c.h"
#include "../thread/SDL_systhread.h"

// Available audio drivers
static const AudioBootStrap *const bootstrap[] = {
#ifdef SDL_AUDIO_DRIVER_PRIVATE
    &PRIVATEAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_PULSEAUDIO
#ifdef SDL_AUDIO_DRIVER_PIPEWIRE
    &PIPEWIRE_PREFERRED_bootstrap,
#endif
    &PULSEAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_PIPEWIRE
    &PIPEWIRE_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_ALSA
    &ALSA_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_SNDIO
    &SNDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_NETBSD
    &NETBSDAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_WASAPI
    &WASAPI_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_DSOUND
    &DSOUND_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_HAIKU
    &HAIKUAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_COREAUDIO
    &COREAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_AAUDIO
    &AAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_OPENSLES
    &OPENSLES_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_PS2
    &PS2AUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_PSP
    &PSPAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_VITA
    &VITAAUD_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_N3DS
    &N3DSAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_NGAGE
    &NGAGEAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_EMSCRIPTEN
    &EMSCRIPTENAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_JACK
    &JACK_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_OSS
    &DSP_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_QNX
    &QSAAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_DOS_SOUNDBLASTER
    &DOSSOUNDBLASTER_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_OHAUDIO
    &OHAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_DISK
    &DISKAUDIO_bootstrap,
#endif
#ifdef SDL_AUDIO_DRIVER_DUMMY
    &DUMMYAUDIO_bootstrap,
#endif
    NULL
};

static SDL_AudioDriver current_audio;

// Deduplicated list of audio bootstrap drivers.
static const AudioBootStrap *deduped_bootstrap[SDL_arraysize(bootstrap) - 1];

static const char *GetShortAudioFormatName(SDL_AudioFormat fmt)
{
    const char *fmtstr = SDL_GetAudioFormatName(fmt);
    if (fmtstr) {
        fmtstr += 10;  // skip "SDL_AUDIO_"
    }
    return fmtstr;
}

int SDL_GetNumAudioDrivers(void)
{
    static SDL_InitState init;
    static int num_drivers = 0;

    if (SDL_ShouldInit(&init)) {
        // Build a list of unique audio drivers.
        for (int i = 0; bootstrap[i] != NULL; ++i) {
            bool duplicate = false;
            for (int j = 0; j < i; ++j) {
                if (SDL_strcmp(bootstrap[i]->name, bootstrap[j]->name) == 0) {
                    duplicate = true;
                    break;
                }
            }

            if (!duplicate) {
                deduped_bootstrap[num_drivers++] = bootstrap[i];
            }
        }
        SDL_SetInitialized(&init, true);
    }

    return num_drivers;
}

const char *SDL_GetAudioDriver(int index)
{
    CHECK_PARAM(index < 0 || index >= SDL_GetNumAudioDrivers()) {
        SDL_InvalidParamError("index");
        return NULL;
    }
    return deduped_bootstrap[index]->name;
}

const char *SDL_GetCurrentAudioDriver(void)
{
    return current_audio.name;
}

int SDL_GetDefaultSampleFramesFromFreq(const int freq)
{
    const char *hint = SDL_GetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES);
    if (hint) {
        const int val = SDL_atoi(hint);
        if (val > 0) {
            const int max_frames = (int)(SDL_MAX_SINT32 / (sizeof(float) * SDL_MAX_CHANNELMAP_CHANNELS));
            return SDL_min(val, max_frames);
        }
    }

    if (freq <= 22050) {
        return 512;
    } else if (freq <= 48000) {
        return 1024;
    } else if (freq <= 96000) {
        return 2048;
    } else {
        return 4096;
    }
}

int *SDL_ChannelMapDup(const int *origchmap, int channels)
{
    int *chmap = NULL;
    if ((channels > 0) && origchmap) {
        const size_t chmaplen = sizeof (*origchmap) * channels;
        chmap = (int *)SDL_malloc(chmaplen);
        if (chmap) {
            SDL_memcpy(chmap, origchmap, chmaplen);
        }
    }
    return chmap;
}

void OnAudioStreamCreated(SDL_AudioStream *stream)
{
    SDL_assert(stream != NULL);

    // NOTE that you can create an audio stream without initializing the audio subsystem,
    //  but it will not be automatically destroyed during a later call to SDL_Quit!
    //  You must explicitly destroy it yourself!
    if (current_audio.subsystem_rwlock) {
        SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
        if (current_audio.existing_streams) {
            current_audio.existing_streams->prev = stream;
        }
        stream->prev = NULL;
        stream->next = current_audio.existing_streams;
        current_audio.existing_streams = stream;
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);
    }
}

void OnAudioStreamDestroy(SDL_AudioStream *stream)
{
    SDL_assert(stream != NULL);

    // NOTE that you can create an audio stream without initializing the audio subsystem,
    //  but it will not be automatically destroyed during a later call to SDL_Quit!
    //  You must explicitly destroy it yourself!
    if (current_audio.subsystem_rwlock) {
        SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
        if (stream->prev) {
            stream->prev->next = stream->next;
        }
        if (stream->next) {
            stream->next->prev = stream->prev;
        }
        if (stream == current_audio.existing_streams) {
            current_audio.existing_streams = stream->next;
        }
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);
    }
}

// SDL_AudioStream can't deal with more channels than this, so a device can't use more, either.
static bool IsSupportedDeviceChannelCount(const int channels)
{
    return ((channels >= 1) && (channels <= SDL_MAX_CHANNELMAP_CHANNELS));
}

// device should be locked when calling this.
static bool AudioDeviceCanUseSimpleCopy(SDL_AudioDevice *device)
{
    SDL_assert(device != NULL);
    return (
        device->logical_devices &&  // there's a logical device
        !device->logical_devices->next &&  // there's only _ONE_ logical device
        !device->logical_devices->postmix && // there isn't a postmix callback
        device->logical_devices->bound_streams &&  // there's a bound stream
        !device->logical_devices->bound_streams->next_binding  // there's only _ONE_ bound stream.
    );
}

// set the device's channel map on the device's end of a bound stream, unless the app has set its own there.
// should hold device->lock and stream->lock before calling, and the format of the stream should be up to date.
static void UpdateAudioStreamDeviceChannelMap(SDL_AudioDevice *device, SDL_AudioStream *stream)
{
    const int channels = device->spec.channels;
    const SDL_AudioSpec *streamspec = device->recording ? &stream->src_spec : &stream->dst_spec;
    int **streamchmap = device->recording ? &stream->src_chmap : &stream->dst_chmap;

    if (stream->device_channels != channels) {
        SDL_free(*streamchmap);  // this has the wrong size, or it's from before the stream was bound.
        *streamchmap = NULL;
    } else if (!SDL_AudioChannelMapsEqual(channels, *streamchmap, stream->device_chmap)) {
        return;
    }

    SetAudioStreamChannelMap(stream, streamspec, streamchmap, device->chmap, channels, -1);  // this should be fast for normal cases, though!

    stream->device_channels = channels;
    stream->device_chmap = NULL;
    if (*streamchmap) {
        stream->device_chmap = stream->device_chmap_storage;
        SDL_memcpy(stream->device_chmap, *streamchmap, sizeof (*stream->device_chmap) * channels);
    }
}

// should hold device->lock before calling.
static void UpdateAudioStreamFormatsPhysical(SDL_AudioDevice *device)
{
    if (!device) {
        return;
    }

    const bool recording = device->recording;
    SDL_AudioSpec spec;
    SDL_copyp(&spec, &device->spec);

    const SDL_AudioFormat devformat = spec.format;

    if (!recording) {
        // if an app's callback got us here, the audio thread still needs the current format for this buffer. It will update everything when it's done.
        if (!device->processing) {
            device->simple_copy = AudioDeviceCanUseSimpleCopy(device);
        }
        if (!device->simple_copy) {
            spec.format = SDL_AUDIO_F32;  // mixing and postbuf operates in float32 format.
        }
    }

    for (SDL_LogicalAudioDevice *logdev = device->logical_devices; logdev; logdev = logdev->next) {
        if (recording) {
            if (!device->processing) {
                logdev->records_float = (logdev->postmix || logdev->gain != 1.0f);
            }
            spec.format = logdev->records_float ? SDL_AUDIO_F32 : devformat;
        }

        for (SDL_AudioStream *stream = logdev->bound_streams; stream; stream = stream->next_binding) {
            // set the proper end of the stream to the device's format.
            // SDL_SetAudioStreamFormat does a ton of validation just to memcpy an audiospec.
            SDL_AudioSpec *streamspec = recording ? &stream->src_spec : &stream->dst_spec;
            SDL_LockMutex(stream->lock);
            SDL_copyp(streamspec, &spec);
            UpdateAudioStreamDeviceChannelMap(device, stream);
            SDL_UnlockMutex(stream->lock);
        }
    }
}

bool SDL_AudioSpecsEqual(const SDL_AudioSpec *a, const SDL_AudioSpec *b, const int *channel_map_a, const int *channel_map_b)
{
    if ((a->format != b->format) || (a->channels != b->channels) || (a->freq != b->freq) || ((channel_map_a != NULL) != (channel_map_b != NULL))) {
        return false;
    } else if (channel_map_a && (SDL_memcmp(channel_map_a, channel_map_b, sizeof (*channel_map_a) * a->channels) != 0)) {
        return false;
    }
    return true;
}

bool SDL_AudioChannelMapsEqual(int channels, const int *channel_map_a, const int *channel_map_b)
{
    if (channel_map_a == channel_map_b) {
        return true;
    } else if ((channel_map_a != NULL) != (channel_map_b != NULL)) {
        return false;
    } else if (channel_map_a && (SDL_memcmp(channel_map_a, channel_map_b, sizeof (*channel_map_a) * channels) != 0)) {
        return false;
    }
    return true;
}


// Zombie device implementation...

// These get used when a device is disconnected or fails, so audiostreams don't overflow with data that isn't being
// consumed and apps relying on audio callbacks don't stop making progress.
static bool ZombieWaitDevice(SDL_AudioDevice *device)
{
    if (!SDL_GetAtomicInt(&device->shutdown)) {
        const int frame_size = SDL_AUDIO_FRAMESIZE(device->spec);
        const int freq = device->spec.freq;
        if (frame_size > 0 && freq > 0 && device->buffer_size > 0) {
            const Uint64 frames = (Uint64)(device->buffer_size / frame_size);
            const Uint64 delay_ms = (frames * 1000ULL) / (Uint64)freq;
            Uint32 remaining = (Uint32)SDL_min(delay_ms, (Uint64)SDL_MAX_UINT32);
            while (remaining > 0 && !SDL_GetAtomicInt(&device->shutdown)) {
                const Uint32 chunk = (remaining > 10u) ? 10u : remaining;
                SDL_Delay(chunk);
                remaining -= chunk;
            }
        }
    }
    return true;
}

static bool ZombiePlayDevice(SDL_AudioDevice *device, const Uint8 *buffer, int buflen)
{
    return true;  // no-op, just throw the audio away.
}

static Uint8 *ZombieGetDeviceBuf(SDL_AudioDevice *device, int *buffer_size)
{
    return device->work_buffer;
}

static int ZombieRecordDevice(SDL_AudioDevice *device, void *buffer, int buflen)
{
    // return a full buffer of silence every time.
    SDL_memset(buffer, device->silence_value, buflen);
    return buflen;
}

static void ZombieFlushRecording(SDL_AudioDevice *device)
{
    // no-op, this is all imaginary.
}



// device management and hotplug...


/* SDL_AudioDevice, in SDL3, represents a piece of physical hardware, whether it is in use or not, so these objects exist as long as
   the system-level device is available.

   Physical devices get destroyed for three reasons:
    - They were lost to the system (a USB cable is kicked out, etc).
    - They failed for some other unlikely reason at the API level (which is _also_ probably a USB cable being kicked out).
    - We are shutting down, so all allocated resources are being freed.

   They are _not_ destroyed because we are done using them (when we "close" a playing device).
*/
static void ClosePhysicalAudioDevice(SDL_AudioDevice *device);
static void CloseProcessedAudioDevice(SDL_AudioDevice *device);
static void JoinAudioDeviceClosers(bool wait_for_all);


SDL_COMPILE_TIME_ASSERT(check_lowest_audio_default_value, SDL_AUDIO_DEVICE_DEFAULT_RECORDING < SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);

static SDL_AtomicInt last_device_instance_id;  // increments on each device add to provide unique instance IDs
static SDL_AudioDeviceID AssignAudioDeviceInstanceId(bool recording, bool islogical)
{
    /* Assign an instance id! Start at 2, in case there are things from the SDL2 era that still think 1 is a special value.
       Also, make sure we don't assign SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, etc. */

    // The bottom two bits of the instance id tells you if it's an playback device (1<<0), and if it's a physical device (1<<1).
    const SDL_AudioDeviceID flags = (recording ? 0 : (1<<0)) | (islogical ? 0 : (1<<1));

    const SDL_AudioDeviceID instance_id = (((SDL_AudioDeviceID) (SDL_AtomicIncRef(&last_device_instance_id) + 1)) << 2) | flags;
    SDL_assert( (instance_id >= 2) && (instance_id < SDL_AUDIO_DEVICE_DEFAULT_RECORDING) );
    return instance_id;
}

bool SDL_IsAudioDevicePhysical(SDL_AudioDeviceID devid)
{
    // bit #1 of devid is set for physical devices and unset for logical.
    return (devid & (1 << 1)) != 0;
}

static bool SDL_IsAudioDeviceLogical(SDL_AudioDeviceID devid)
{
    // bit #1 of devid is set for physical devices and unset for logical.
    return (devid & (1 << 1)) == 0;
}

bool SDL_IsAudioDevicePlayback(SDL_AudioDeviceID devid)
{
    // bit #0 of devid is set for playback devices and unset for recording.
    return (devid & (1 << 0)) != 0;
}

static bool SDL_IsAudioDeviceRecording(SDL_AudioDeviceID devid)
{
    // bit #0 of devid is set for playback devices and unset for recording.
    return (devid & (1 << 0)) == 0;
}

static void ObtainPhysicalAudioDeviceObj(SDL_AudioDevice *device) SDL_NO_THREAD_SAFETY_ANALYSIS  // !!! FIXMEL SDL_ACQUIRE
{
    if (device) {
        RefPhysicalAudioDevice(device);
        SDL_LockMutex(device->lock);
    }
}

static void ReleaseAudioDevice(SDL_AudioDevice *device) SDL_NO_THREAD_SAFETY_ANALYSIS  // !!! FIXME: SDL_RELEASE
{
    if (device) {
        SDL_UnlockMutex(device->lock);
        UnrefPhysicalAudioDevice(device);
    }
}

// If found, this locks _the physical device_ this logical device is associated with, before returning.
static SDL_LogicalAudioDevice *ObtainLogicalAudioDevice(SDL_AudioDeviceID devid, SDL_AudioDevice **_device) SDL_NO_THREAD_SAFETY_ANALYSIS    // !!! FIXME: SDL_ACQUIRE
{
    SDL_assert(_device != NULL);

    if (!SDL_GetCurrentAudioDriver()) {
        SDL_SetError("Audio subsystem is not initialized");
        *_device = NULL;
        return NULL;
    }

    SDL_AudioDevice *device = NULL;
    SDL_LogicalAudioDevice *logdev = NULL;

    if (SDL_IsAudioDeviceLogical(devid)) {  // don't bother looking if it's not a logical device id value.
        // we have to release the subsystem_rwlock before we take the device lock, to avoid deadlocks, so do a loop to look
        //  again when we have the lock. The logical device might have been closed while we waited, and we have to make sure
        //  the correct physical device gets locked, in case we're in a race with the default changing.
        while (true) {
            SDL_AudioDevice *locked_device = device;

            logdev = NULL;
            device = NULL;
            SDL_LockRWLockForReading(current_audio.subsystem_rwlock);
            SDL_FindInHashTable(current_audio.device_hash_logical, (const void *) (uintptr_t) devid, (const void **) &logdev);
            if (logdev) {
                SDL_assert(logdev->instance_id == devid);
                device = logdev->physical_device;
                SDL_assert(device != NULL);
                if (device != locked_device) {
                    RefPhysicalAudioDevice(device);  // reference it, in case the logical device migrates to a new default.
                }
            }
            SDL_UnlockRWLock(current_audio.subsystem_rwlock);

            if (device == locked_device) {
                break;  // this is the right one, and it's locked. Or there isn't one at all.
            }

            ReleaseAudioDevice(locked_device);
            if (device) {
                SDL_LockMutex(device->lock);
            }
        }
    }

    if (!logdev) {
        SDL_SetError("Invalid audio device instance ID");
    }

    *_device = device;
    return logdev;
}


// Take a reference to a device that you found, but have no reference to yet. This fails if the last reference is gone already, as another thread destroys the
//  device then, or did that before. The refcount can still be read in that case, see DestroyPhysicalAudioDevice.
static bool RefFoundPhysicalAudioDevice(SDL_AudioDevice *device)
{
    int refcount;
    do {
        refcount = SDL_GetAtomicInt(&device->refcount);
        if (refcount <= 0) {
            return false;
        }
    } while (!SDL_CompareAndSwapAtomicInt(&device->refcount, refcount, refcount + 1));
    return true;
}

/* this finds the physical device associated with `devid` and locks it for use.
   Note that a logical device instance id will return its associated physical device! */
static SDL_AudioDevice *ObtainPhysicalAudioDevice(SDL_AudioDeviceID devid) SDL_NO_THREAD_SAFETY_ANALYSIS  // !!! FIXME: SDL_ACQUIRE
{
    SDL_AudioDevice *device = NULL;

    if (SDL_IsAudioDeviceLogical(devid)) {
        ObtainLogicalAudioDevice(devid, &device);
    } else if (!SDL_GetCurrentAudioDriver()) {  // (the `islogical` path, above, checks this in ObtainLogicalAudioDevice.)
        SDL_SetError("Audio subsystem is not initialized");
    } else {
        SDL_LockRWLockForReading(current_audio.subsystem_rwlock);
        SDL_FindInHashTable(current_audio.device_hash_physical, (const void *) (uintptr_t) devid, (const void **) &device);
        SDL_assert(!device || (device->instance_id == devid));
        if (device && !RefFoundPhysicalAudioDevice(device)) {
            device = NULL;
        }
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);

        if (!device) {
            SDL_SetError("Invalid audio device instance ID");
        } else {
            SDL_LockMutex(device->lock);
        }
    }

    return device;
}

static SDL_AudioDevice *ObtainPhysicalAudioDeviceDefaultAllowed(SDL_AudioDeviceID devid)  // !!! FIXME: SDL_ACQUIRE
{
    const bool wants_default = ((devid == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) || (devid == SDL_AUDIO_DEVICE_DEFAULT_RECORDING));
    if (!wants_default) {
        return ObtainPhysicalAudioDevice(devid);
    }

    const SDL_AudioDeviceID orig_devid = devid;

    while (true) {
        SDL_LockRWLockForReading(current_audio.subsystem_rwlock);
        if (orig_devid == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) {
            devid = current_audio.default_playback_device_id;
        } else if (orig_devid == SDL_AUDIO_DEVICE_DEFAULT_RECORDING) {
            devid = current_audio.default_recording_device_id;
        }
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);

        if (devid == 0) {
            SDL_SetError("No default audio device available");
            break;
        }

        SDL_AudioDevice *device = ObtainPhysicalAudioDevice(devid);
        if (!device) {
            break;
        }

        // make sure the default didn't change while we were waiting for the lock...
        bool got_it = false;
        SDL_LockRWLockForReading(current_audio.subsystem_rwlock);
        if ((orig_devid == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) && (devid == current_audio.default_playback_device_id)) {
            got_it = true;
        } else if ((orig_devid == SDL_AUDIO_DEVICE_DEFAULT_RECORDING) && (devid == current_audio.default_recording_device_id)) {
            got_it = true;
        }
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);

        if (got_it) {
            return device;
        }

        ReleaseAudioDevice(device);  // let it go and try again.
    }

    return NULL;
}

SDL_AudioDeviceID SDL_GetPhysicalAudioDevice(SDL_AudioDeviceID devid)
{
    if (!SDL_GetCurrentAudioDriver()) {
        SDL_SetError("Audio subsystem is not initialized");
        return 0;
    }

    SDL_AudioDeviceID result = 0;
    SDL_AudioDevice *device = ObtainPhysicalAudioDeviceDefaultAllowed(devid);
    if (device) {
        result = device->instance_id;
        ReleaseAudioDevice(device);
    }
    return result;
}

// this assumes you hold the _physical_ device lock for this logical device! This will not unlock the lock or close the physical device!
//  It also will not unref the physical device, since we might be shutting down; SDL_CloseAudioDevice handles the unref.
static void DestroyLogicalAudioDevice(SDL_LogicalAudioDevice *logdev)
{
    // remove ourselves from the physical device's list of logical devices.
    if (logdev->next) {
        logdev->next->prev = logdev->prev;
    }
    if (logdev->prev) {
        logdev->prev->next = logdev->next;
    }
    if (logdev->physical_device->logical_devices == logdev) {
        logdev->physical_device->logical_devices = logdev->next;
    }

    // unbind any still-bound streams...
    logdev->next_stream = NULL;
    SDL_AudioStream *next;
    for (SDL_AudioStream *stream = logdev->bound_streams; stream; stream = next) {
        SDL_LockMutex(stream->lock);
        next = stream->next_binding;
        stream->next_binding = NULL;
        stream->prev_binding = NULL;
        stream->bound_device = NULL;
        SDL_UnlockMutex(stream->lock);
    }

    // Remove ourselves from the device_hash hashtable. Do this after unbinding the streams: if another thread destroys a stream that has its own device,
    //  it closes the device by its ID, and only waits for us if it can still find that.
    if (current_audio.device_hash_logical) {  // will be NULL while shutting down.
        SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
        SDL_RemoveFromHashTable(current_audio.device_hash_logical, (const void *) (uintptr_t) logdev->instance_id);
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);
    }

    UpdateAudioStreamFormatsPhysical(logdev->physical_device);

    if (logdev->props) {
        SDL_DestroyProperties(logdev->props);
    }

    if (logdev->physical_device->processing) {  // we hold the lock, so this is a callback in the audio thread, which still needs `logdev`.
        logdev->bound_streams = NULL;
        logdev->postmix = NULL;
        logdev->prev = logdev->physical_device->closed_logical_devices;
        logdev->physical_device->closed_logical_devices = logdev;
    } else {
        SDL_free(logdev);
    }
}

// the audio thread calls this, with the device lock held, when it doesn't use the logical devices anymore.
static void FreeClosedLogicalAudioDevices(SDL_AudioDevice *device)
{
    while (device->closed_logical_devices) {
        SDL_LogicalAudioDevice *logdev = device->closed_logical_devices;
        device->closed_logical_devices = logdev->prev;
        SDL_free(logdev);
    }
}

static void FreePhysicalAudioDeviceData(SDL_AudioDevice *device)
{
    if (device->props) {
        SDL_DestroyProperties(device->props);
        device->props = 0;
    }

    SDL_DestroyMutex(device->lock);
    device->lock = NULL;
    SDL_DestroyCondition(device->close_cond);
    device->close_cond = NULL;
    SDL_aligned_free(device->work_buffer);
    device->work_buffer = NULL;
    SDL_free(device->chmap);
    device->chmap = NULL;
    SDL_free(device->container_id);
    device->container_id = NULL;
    SDL_free(device->unique_id);
    device->unique_id = NULL;
    SDL_free(device->name);
    device->name = NULL;
}

static void FreePhysicalAudioDevice(SDL_AudioDevice *device)
{
    FreePhysicalAudioDeviceData(device);
    SDL_free(device);
}

// this must not be called while `device` is still in a device list, or while a device's audio thread is still running.
static void DestroyPhysicalAudioDevice(SDL_AudioDevice *device)
{
    if (!device) {
        return;
    }

    // Destroy any logical devices that still exist...
    SDL_LockMutex(device->lock);  // don't use ObtainPhysicalAudioDeviceObj because we don't want to change refcounts while destroying.
    while (device->logical_devices) {
        DestroyLogicalAudioDevice(device->logical_devices);
    }

    ClosePhysicalAudioDevice(device);

    current_audio.impl.FreeDeviceHandle(device);

    SDL_UnlockMutex(device->lock);  // don't use ReleaseAudioDevice because we don't want to change refcounts while destroying.

    FreePhysicalAudioDeviceData(device);

    // A thread of the backend might have found this device a moment ago, and be about to use it. It only has a pointer, so
    //  keep the struct with a refcount of zero until the backend has stopped.
    SDL_SetAtomicInt(&device->refcount, 0);
    SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
    device->next_destroyed = current_audio.destroyed_devices;
    current_audio.destroyed_devices = device;
    SDL_UnlockRWLock(current_audio.subsystem_rwlock);
}

// Don't hold the device lock when calling this, as we may destroy the device!
void UnrefPhysicalAudioDevice(SDL_AudioDevice *device)
{
    if (SDL_AtomicDecRef(&device->refcount)) {
        // take it out of the device list.
        SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
        if (SDL_RemoveFromHashTable(current_audio.device_hash_physical, (const void *) (uintptr_t) device->instance_id)) {
            SDL_AddAtomicInt(device->recording ? &current_audio.recording_device_count : &current_audio.playback_device_count, -1);
        }
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);
        DestroyPhysicalAudioDevice(device);  // ...and nuke it.
    }
}

void RefPhysicalAudioDevice(SDL_AudioDevice *device)
{
    RefFoundPhysicalAudioDevice(device);  // if this device is gone already, it stays gone, and UnrefPhysicalAudioDevice won't destroy it again.
}

static SDL_AudioDevice *CreatePhysicalAudioDevice(const char *name, const char *container_id, const char *unique_id, bool recording, const SDL_AudioSpec *spec, void *handle, SDL_AtomicInt *device_count)
{
    SDL_assert(name != NULL);

    SDL_LockRWLockForReading(current_audio.subsystem_rwlock);
    const int shutting_down = SDL_GetAtomicInt(&current_audio.shutting_down);
    SDL_UnlockRWLock(current_audio.subsystem_rwlock);
    if (shutting_down) {
        return NULL;  // we're shutting down, don't add any devices that are hotplugged at the last possible moment.
    }

    SDL_AudioDevice *device = (SDL_AudioDevice *)SDL_calloc(1, sizeof(*device));
    if (!device) {
        return NULL;
    }

    device->name = SDL_strdup(name);
    if (!device->name) {
        FreePhysicalAudioDevice(device);
        return NULL;
    }

    if (container_id) {
        device->container_id = SDL_strdup(container_id);
        if (!device->container_id) {
            FreePhysicalAudioDevice(device);
            return NULL;
        }
    }

    if (unique_id) {
        device->unique_id = SDL_strdup(unique_id);
        if (!device->unique_id) {
            FreePhysicalAudioDevice(device);
            return NULL;
        }
    }

    device->lock = SDL_CreateMutex();
    if (!device->lock) {
        FreePhysicalAudioDevice(device);
        return NULL;
    }

    device->close_cond = SDL_CreateCondition();
    if (!device->close_cond) {
        FreePhysicalAudioDevice(device);
        return NULL;
    }

    SDL_SetAtomicInt(&device->shutdown, 0);
    SDL_SetAtomicInt(&device->zombie, 0);
    device->recording = recording;
    SDL_copyp(&device->spec, spec);
    SDL_copyp(&device->default_spec, spec);
    device->sample_frames = SDL_GetDefaultSampleFramesFromFreq(device->spec.freq);
    device->silence_value = SDL_GetSilenceValueForFormat(device->spec.format);
    device->handle = handle;

    device->instance_id = AssignAudioDeviceInstanceId(recording, /*islogical=*/false);

    SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
    if (SDL_InsertIntoHashTable(current_audio.device_hash_physical, (const void *) (uintptr_t) device->instance_id, device, false)) {
        SDL_AddAtomicInt(device_count, 1);
        SDL_SetAtomicInt(&device->refcount, 1);  // unref'd on device disconnect.
    } else {
        FreePhysicalAudioDevice(device);
        device = NULL;
    }
    SDL_UnlockRWLock(current_audio.subsystem_rwlock);

    return device;
}

static SDL_AudioDevice *CreateAudioRecordingDevice(const char *name, const char *container_id, const char *unique_id, const SDL_AudioSpec *spec, void *handle)
{
    SDL_assert(current_audio.impl.HasRecordingSupport);
    return CreatePhysicalAudioDevice(name, container_id, unique_id, true, spec, handle, &current_audio.recording_device_count);
}

static SDL_AudioDevice *CreateAudioPlaybackDevice(const char *name, const char *container_id, const char *unique_id, const SDL_AudioSpec *spec, void *handle)
{
    return CreatePhysicalAudioDevice(name, container_id, unique_id, false, spec, handle, &current_audio.playback_device_count);
}

// The audio backends call this when a new device is plugged in.
SDL_AudioDevice *SDL_AddAudioDevice(bool recording, const char *name, const char *container_id, const char *unique_id, const SDL_AudioSpec *inspec, void *handle)
{
    // device handles MUST be unique! If the target reuses the same handle for hardware with both recording and playback interfaces, wrap it in a pointer you SDL_malloc'd!
    SDL_assert(SDL_FindPhysicalAudioDeviceByHandle(handle) == NULL);

    const SDL_AudioFormat default_format = recording ? DEFAULT_AUDIO_RECORDING_FORMAT : DEFAULT_AUDIO_PLAYBACK_FORMAT;
    const int default_channels = recording ? DEFAULT_AUDIO_RECORDING_CHANNELS : DEFAULT_AUDIO_PLAYBACK_CHANNELS;
    const int default_freq = recording ? DEFAULT_AUDIO_RECORDING_FREQUENCY : DEFAULT_AUDIO_PLAYBACK_FREQUENCY;

    SDL_AudioSpec spec;
    SDL_zero(spec);
    if (!inspec) {
        spec.format = default_format;
        spec.channels = default_channels;
        spec.freq = default_freq;
    } else {
        spec.format = (inspec->format != 0) ? inspec->format : default_format;
        spec.channels = (inspec->channels != 0) ? inspec->channels : default_channels;
        spec.freq = (inspec->freq != 0) ? inspec->freq : default_freq;
    }
    spec.channels = SDL_min(spec.channels, SDL_MAX_CHANNELMAP_CHANNELS);

    SDL_AudioDevice *device = recording ? CreateAudioRecordingDevice(name, container_id, unique_id, &spec, handle) : CreateAudioPlaybackDevice(name, container_id, unique_id, &spec, handle);

    // Add a device add event to the pending list, to be pushed when the event queue is pumped (away from any of our internal threads).
    if (device) {
        SDL_PendingAudioDeviceEvent *p = (SDL_PendingAudioDeviceEvent *) SDL_malloc(sizeof (SDL_PendingAudioDeviceEvent));
        if (p) {  // if allocation fails, you won't get an event, but we can't help that.
            p->type = SDL_EVENT_AUDIO_DEVICE_ADDED;
            p->devid = device->instance_id;
            p->next = NULL;
            SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
            SDL_assert(current_audio.pending_events_tail != NULL);
            SDL_assert(current_audio.pending_events_tail->next == NULL);
            current_audio.pending_events_tail->next = p;
            current_audio.pending_events_tail = p;
            SDL_UnlockRWLock(current_audio.subsystem_rwlock);
        }
    }

    return device;
}

// you must hold the device lock when calling this!
static void SetAudioDeviceZombieFunctions(SDL_AudioDevice *device)
{
    // Swap in "Zombie" versions of the usual platform interfaces, so the device will keep
    // making progress until the app closes it. Otherwise, streams might continue to
    // accumulate waste data that never drains, apps that depend on audio callbacks to
    // progress will freeze, etc.
    device->WaitDevice = ZombieWaitDevice;
    device->GetDeviceBuf = ZombieGetDeviceBuf;
    device->PlayDevice = ZombiePlayDevice;
    device->WaitRecordingDevice = ZombieWaitDevice;
    device->RecordDevice = ZombieRecordDevice;
    device->FlushRecording = ZombieFlushRecording;
}

// Called when a device is removed from the system, or it fails unexpectedly, from any thread, possibly even the audio device's thread.
static void SDLCALL SDL_AudioDeviceDisconnected_OnMainThread(void *userdata)
{
    const SDL_AudioDeviceID devid = (SDL_AudioDeviceID) (size_t) userdata;
    SDL_AudioDevice *device = ObtainPhysicalAudioDevice(devid);
    if (device == NULL) {
        return;  // apparently it went away already.
    }

    // Save off removal info in a list so we can send events for each, next
    //  time the event queue pumps, in case something tries to close a device
    //  from an event filter, as this would risk deadlocks and other disasters
    //  if done from the device thread.
    SDL_PendingAudioDeviceEvent pending;
    pending.next = NULL;
    SDL_PendingAudioDeviceEvent *pending_tail = &pending;

    SDL_LockRWLockForReading(current_audio.subsystem_rwlock);
    const bool is_default_device = ((devid == current_audio.default_playback_device_id) || (devid == current_audio.default_recording_device_id));
    SDL_UnlockRWLock(current_audio.subsystem_rwlock);

    // zombie==2 means "we've handled the disconnect events". 1=="we marked this as dead from a random thread but haven't done anything else"  0==we think we're still alive.
    const bool first_disconnect = SDL_CompareAndSwapAtomicInt(&device->zombie, 0, 2) || SDL_CompareAndSwapAtomicInt(&device->zombie, 1, 2);
    if (first_disconnect) {   // if already disconnected this device, don't do it twice.
        SetAudioDeviceZombieFunctions(device);  // in case we beat the device thread to this.

        // on default devices, dump any logical devices that explicitly opened this device. Things that opened the system default can stay.
        // on non-default devices, dump everything.
        // (by "dump" we mean send a REMOVED event; the zombie will keep consuming audio data for these logical devices until explicitly closed.)
        for (SDL_LogicalAudioDevice *logdev = device->logical_devices; logdev; logdev = logdev->next) {
            if (!is_default_device || !logdev->opened_as_default) {  // if opened as a default, leave it on the zombie device for later migration.
                SDL_PendingAudioDeviceEvent *p = (SDL_PendingAudioDeviceEvent *) SDL_malloc(sizeof (SDL_PendingAudioDeviceEvent));
                if (p) {  // if this failed, no event for you, but you have deeper problems anyhow.
                    p->type = SDL_EVENT_AUDIO_DEVICE_REMOVED;
                    p->devid = logdev->instance_id;
                    p->next = NULL;
                    pending_tail->next = p;
                    pending_tail = p;
                }
            }
        }

        SDL_PendingAudioDeviceEvent *p = (SDL_PendingAudioDeviceEvent *) SDL_malloc(sizeof (SDL_PendingAudioDeviceEvent));
        if (p) {  // if this failed, no event for you, but you have deeper problems anyhow.
            p->type = SDL_EVENT_AUDIO_DEVICE_REMOVED;
            p->devid = device->instance_id;
            p->next = NULL;
            pending_tail->next = p;
            pending_tail = p;
        }
    }

    ReleaseAudioDevice(device);

    if (first_disconnect) {
        if (pending.next) {  // NULL if event is disabled or disaster struck.  !!! FIXME: this isn't checking if the event is disabled atm.
            SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
            SDL_assert(current_audio.pending_events_tail != NULL);
            SDL_assert(current_audio.pending_events_tail->next == NULL);
            current_audio.pending_events_tail->next = pending.next;
            current_audio.pending_events_tail = pending_tail;
            SDL_UnlockRWLock(current_audio.subsystem_rwlock);
        }

        UnrefPhysicalAudioDevice(device);
    }

    // We always ref this in SDL_AudioDeviceDisconnected(), so if multiple attempts
    // to disconnect are queued, the pointer stays valid until the last one comes
    // through.
    UnrefPhysicalAudioDevice(device);
}

static void SDLCALL SDL_AudioDeviceGainChanged_OnMainThread(void *userdata)
{
    const SDL_AudioDeviceID devid = (SDL_AudioDeviceID)(uintptr_t)userdata;
    SDL_AudioDevice *device = ObtainPhysicalAudioDevice(devid);
    if (!device) {
        return;  // audio subsystem quit or device was already removed.
    }

    const bool is_zombie = (SDL_GetAtomicInt(&device->zombie) != 0);
    ReleaseAudioDevice(device);

    if (is_zombie) {
        return;
    }

    SDL_PendingAudioDeviceEvent *p = (SDL_PendingAudioDeviceEvent *)SDL_malloc(sizeof(SDL_PendingAudioDeviceEvent));
    if (p) {
        p->type = SDL_EVENT_AUDIO_DEVICE_GAIN_CHANGED;
        p->devid = devid;
        p->next = NULL;
        SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
        if (current_audio.pending_events_tail && !SDL_GetAtomicInt(&current_audio.shutting_down)) {
            SDL_assert(current_audio.pending_events_tail->next == NULL);
            current_audio.pending_events_tail->next = p;
            current_audio.pending_events_tail = p;
            p = NULL;
        }
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);
        SDL_free(p);
    }
}

void SDL_AudioDeviceGainChanged(SDL_AudioDevice *device)
{
    if (device) {
        const SDL_AudioDeviceID devid = device->instance_id;
        if (devid) {
            SDL_RunOnMainThread(SDL_AudioDeviceGainChanged_OnMainThread, (void *)(uintptr_t)devid, false);
        }
    }
}

void SDL_AudioDeviceDisconnected(SDL_AudioDevice *device)
{
    //SDL_Log("AUDIO DEVICE DISCONNECTED %p '%s'", device, device ? device->name : NULL);

    // lots of risk of various audio backends deadlocking because they're calling
    // this while holding a backend-specific lock, which causes problems when we
    // want to obtain the device lock while its audio thread is also waiting for
    // that lock to be released. So just queue the work on the main thread.
    if (device) {
        RefPhysicalAudioDevice(device);
        SDL_CompareAndSwapAtomicInt(&device->zombie, 0, 1);  // note that we're (un)dead right now, if we haven't already, but leave the event notifications for the main thread.
        SDL_RunOnMainThread(SDL_AudioDeviceDisconnected_OnMainThread, (void *) (size_t) device->instance_id, false);
    }
}


// stubs for audio drivers that don't need a specific entry point...

static void SDL_AudioThreadDeinit_Default(SDL_AudioDevice *device) { /* no-op. */ }
static bool SDL_AudioWaitDevice_Default(SDL_AudioDevice *device) { return true; /* no-op. */ }
static void SDL_AudioUnblockWaitDevice_Default(SDL_AudioDevice *device) { /* no-op. */ }
static bool SDL_AudioPlayDevice_Default(SDL_AudioDevice *device, const Uint8 *buffer, int buffer_size) { return true; /* no-op. */ }
static bool SDL_AudioWaitRecordingDevice_Default(SDL_AudioDevice *device) { return true; /* no-op. */ }
static void SDL_AudioFlushRecording_Default(SDL_AudioDevice *device) { /* no-op. */ }
static void SDL_AudioCloseDevice_Default(SDL_AudioDevice *device) { /* no-op. */ }
static void SDL_AudioDeinitializeStart_Default(void) { /* no-op. */ }
static void SDL_AudioDeinitialize_Default(void) { /* no-op. */ }
static void SDL_AudioFreeDeviceHandle_Default(SDL_AudioDevice *device) { /* no-op. */ }
static bool SDL_AudioSetDeviceGain_Default(SDL_AudioDevice *device, float gain) { return SDL_Unsupported(); }
static float SDL_AudioGetDeviceGain_Default(SDL_AudioDevice *device) { SDL_Unsupported(); return -1.0f; }

static void SDL_AudioThreadInit_Default(SDL_AudioDevice *device)
{
    SDL_SetCurrentThreadPriority(device->recording ? SDL_THREAD_PRIORITY_HIGH : SDL_THREAD_PRIORITY_TIME_CRITICAL);
}

static void SDL_AudioDetectDevices_Default(SDL_AudioDevice **default_playback, SDL_AudioDevice **default_recording)
{
    // you have to write your own implementation if these assertions fail.
    SDL_assert(current_audio.impl.OnlyHasDefaultPlaybackDevice);
    SDL_assert(current_audio.impl.OnlyHasDefaultRecordingDevice || !current_audio.impl.HasRecordingSupport);

    *default_playback = SDL_AddAudioDevice(false, DEFAULT_PLAYBACK_DEVNAME, NULL, NULL, NULL, (void *)((size_t)0x1));
    if (current_audio.impl.HasRecordingSupport) {
        *default_recording = SDL_AddAudioDevice(true, DEFAULT_RECORDING_DEVNAME, NULL, NULL, NULL, (void *)((size_t)0x2));
    }
}

static Uint8 *SDL_AudioGetDeviceBuf_Default(SDL_AudioDevice *device, int *buffer_size)
{
    *buffer_size = 0;
    return NULL;
}

static int SDL_AudioRecordDevice_Default(SDL_AudioDevice *device, void *buffer, int buflen)
{
    SDL_Unsupported();
    return -1;
}

static bool SDL_AudioOpenDevice_Default(SDL_AudioDevice *device)
{
    return SDL_Unsupported();
}

static bool SDL_AudioPostOpenDevice_Default(SDL_AudioDevice *device)
{
    return true;  // just call this success by default. This exists as a special case used by a few backends.
}

// Fill in stub functions for unused driver entry points. This lets us blindly call them without having to check for validity first.
static void CompleteAudioEntryPoints(void)
{
    #define FILL_STUB(x) if (!current_audio.impl.x) { current_audio.impl.x = SDL_Audio##x##_Default; }
    FILL_STUB(DetectDevices);
    FILL_STUB(OpenDevice);
    FILL_STUB(PostOpenDevice);
    FILL_STUB(ThreadInit);
    FILL_STUB(ThreadDeinit);
    FILL_STUB(WaitDevice);
    FILL_STUB(UnblockWaitDevice);
    FILL_STUB(PlayDevice);
    FILL_STUB(GetDeviceBuf);
    FILL_STUB(WaitRecordingDevice);
    FILL_STUB(RecordDevice);
    FILL_STUB(FlushRecording);
    FILL_STUB(CloseDevice);
    FILL_STUB(FreeDeviceHandle);
    FILL_STUB(DeinitializeStart);
    FILL_STUB(Deinitialize);
    FILL_STUB(SetDeviceGain);
    FILL_STUB(GetDeviceGain);
    #undef FILL_STUB
}

typedef struct FindLowestDeviceIDData
{
    const bool recording;
    SDL_AudioDeviceID highest;
    SDL_AudioDevice *result;
} FindLowestDeviceIDData;

static bool SDLCALL FindLowestDeviceID(void *userdata, const SDL_HashTable *table, const void *key, const void *value)
{
    FindLowestDeviceIDData *data = (FindLowestDeviceIDData *) userdata;
    const SDL_AudioDeviceID devid = (SDL_AudioDeviceID) (uintptr_t) key;
    SDL_assert(SDL_IsAudioDevicePhysical(devid));  // should only be iterating device_hash_physical.
    if ((SDL_IsAudioDeviceRecording(devid) == data->recording) && (devid < data->highest)) {
        data->highest = devid;
        data->result = (SDL_AudioDevice *) value;
        SDL_assert(data->result->instance_id == devid);
    }
    return true;  // keep iterating.
}

static SDL_AudioDevice *GetFirstAddedAudioDevice(const bool recording)
{
    const SDL_AudioDeviceID highest = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;  // According to AssignAudioDeviceInstanceId, nothing can have a value this large.

    // (Device IDs increase as new devices are added, so the first device added has the lowest SDL_AudioDeviceID value.)
    FindLowestDeviceIDData data = { recording, highest, NULL };
    SDL_LockRWLockForReading(current_audio.subsystem_rwlock);
    SDL_IterateHashTable(current_audio.device_hash_physical, FindLowestDeviceID, &data);
    SDL_UnlockRWLock(current_audio.subsystem_rwlock);
    return data.result;
}

static Uint32 SDLCALL HashAudioDeviceID(void *userdata, const void *key)
{
    // shift right 2, to dump the first two bits, since these are flags
    //  (recording vs playback, logical vs physical) and the rest are unique incrementing integers.
    return ((Uint32) ((uintptr_t) key)) >> 2;
}

bool SDL_InitAudio(const char *driver_name)
{
    if (SDL_GetCurrentAudioDriver()) {
        SDL_QuitAudio(); // shutdown driver if already running.
    }

    // make sure device IDs start at 2 (because of SDL2 legacy interface), but don't reset the counter on each init, in case the app is holding an old device ID somewhere.
    SDL_CompareAndSwapAtomicInt(&last_device_instance_id, 0, 2);

    SDL_ChooseAudioConverters();
    SDL_SetupAudioResampler();

    SDL_RWLock *subsystem_rwlock = SDL_CreateRWLock();  // create this early, so if it fails we don't have to tear down the whole audio subsystem.
    if (!subsystem_rwlock) {
        return false;
    }

    SDL_HashTable *device_hash_physical = SDL_CreateHashTable(0, false, HashAudioDeviceID, SDL_KeyMatchID, NULL, NULL);
    if (!device_hash_physical) {
        SDL_DestroyRWLock(subsystem_rwlock);
        return false;
    }

    SDL_HashTable *device_hash_logical = SDL_CreateHashTable(0, false, HashAudioDeviceID, SDL_KeyMatchID, NULL, NULL);
    if (!device_hash_logical) {
        SDL_DestroyHashTable(device_hash_physical);
        SDL_DestroyRWLock(subsystem_rwlock);
        return false;
    }

    // Select the proper audio driver
    if (!driver_name) {
        driver_name = SDL_GetHint(SDL_HINT_AUDIO_DRIVER);
    }

    bool initialized = false;
    bool tried_to_init = false;

    if (driver_name && *driver_name != 0) {
        char *driver_name_copy = SDL_strdup(driver_name);
        const char *driver_attempt = driver_name_copy;

        if (!driver_name_copy) {
            SDL_DestroyRWLock(subsystem_rwlock);
            SDL_DestroyHashTable(device_hash_physical);
            SDL_DestroyHashTable(device_hash_logical);
            return false;
        }

        while (driver_attempt && *driver_attempt != 0 && !initialized) {
            char *driver_attempt_end = SDL_strchr(driver_attempt, ',');
            if (driver_attempt_end) {
                *driver_attempt_end = '\0';
            }

            // SDL 1.2 uses the name "dsound", so we'll support both.
            if (SDL_strcmp(driver_attempt, "dsound") == 0) {
                driver_attempt = "directsound";
            } else if (SDL_strcmp(driver_attempt, "pulse") == 0) {  // likewise, "pulse" was renamed to "pulseaudio"
                driver_attempt = "pulseaudio";
            }

            for (int i = 0; bootstrap[i]; ++i) {
                if (!bootstrap[i]->is_preferred && SDL_strcasecmp(bootstrap[i]->name, driver_attempt) == 0) {
                    tried_to_init = true;
                    SDL_zero(current_audio);
                    current_audio.pending_events_tail = &current_audio.pending_events;
                    current_audio.subsystem_rwlock = subsystem_rwlock;
                    current_audio.device_hash_physical = device_hash_physical;
                    current_audio.device_hash_logical = device_hash_logical;
                    if (bootstrap[i]->init(&current_audio.impl)) {
                        current_audio.name = bootstrap[i]->name;
                        current_audio.desc = bootstrap[i]->desc;
                        initialized = true;
                        break;
                    }
                }
            }

            driver_attempt = (driver_attempt_end) ? (driver_attempt_end + 1) : NULL;
        }

        SDL_free(driver_name_copy);
    } else {
        for (int i = 0; (!initialized) && (bootstrap[i]); ++i) {
            if (bootstrap[i]->demand_only) {
                continue;
            }

            tried_to_init = true;
            SDL_zero(current_audio);
            current_audio.pending_events_tail = &current_audio.pending_events;
            current_audio.subsystem_rwlock = subsystem_rwlock;
            current_audio.device_hash_physical = device_hash_physical;
            current_audio.device_hash_logical = device_hash_logical;
            if (bootstrap[i]->init(&current_audio.impl)) {
                current_audio.name = bootstrap[i]->name;
                current_audio.desc = bootstrap[i]->desc;
                initialized = true;
            }
        }
    }

    if (initialized) {
        SDL_DebugLogBackend("audio", current_audio.name);
    } else {
        // specific drivers will set the error message if they fail, but otherwise we do it here.
        if (!tried_to_init) {
            if (driver_name) {
                SDL_SetError("Audio target '%s' not available", driver_name);
            } else {
                SDL_SetError("No available audio device");
            }
        }

        SDL_DestroyRWLock(subsystem_rwlock);
        SDL_DestroyHashTable(device_hash_physical);
        SDL_DestroyHashTable(device_hash_logical);
        SDL_zero(current_audio);
        return false;  // No driver was available, so fail.
    }

    CompleteAudioEntryPoints();

    // Make sure we have a list of devices available at startup...
    SDL_AudioDevice *default_playback = NULL;
    SDL_AudioDevice *default_recording = NULL;
    current_audio.impl.DetectDevices(&default_playback, &default_recording);

    // If no default was _ever_ specified, just take the first device we see, if any.
    if (!default_playback) {
        default_playback = GetFirstAddedAudioDevice(/*recording=*/false);
    }

    if (!default_recording) {
        default_recording = GetFirstAddedAudioDevice(/*recording=*/true);
    }

    if (default_playback) {
        current_audio.default_playback_device_id = default_playback->instance_id;
        RefPhysicalAudioDevice(default_playback);  // extra ref on default devices.
    }

    if (default_recording) {
        current_audio.default_recording_device_id = default_recording->instance_id;
        RefPhysicalAudioDevice(default_recording);  // extra ref on default devices.
    }

    return true;
}

static bool SDLCALL DestroyOnePhysicalAudioDevice(void *userdata, const SDL_HashTable *table, const void *key, const void *value)
{
    const SDL_AudioDeviceID devid = (SDL_AudioDeviceID) (uintptr_t) key;
    SDL_assert(SDL_IsAudioDevicePhysical(devid));   // should only be iterating device_hash_physical.
    SDL_AudioDevice *dev = (SDL_AudioDevice *) value;
    SDL_assert(dev->instance_id == devid);
    DestroyPhysicalAudioDevice(dev);
    return true;  // keep iterating.
}

static bool SDLCALL FindAudioDeviceToClose(void *userdata, const SDL_HashTable *table, const void *key, const void *value)
{
    SDL_AudioDevice *dev = (SDL_AudioDevice *) value;
    if (dev->closed_by_quit || !RefFoundPhysicalAudioDevice(dev)) {
        return true;  // keep iterating.
    }
    dev->closed_by_quit = true;
    *(SDL_AudioDevice **) userdata = dev;
    return false;  // stop iterating, we found one.
}

// Close all devices, which waits for their audio threads, so there are no more callbacks after this. Until then, a callback can still use
//  any other device, and even destroy one, so this looks for the next device each time. shutting_down makes sure that nothing opens them again.
static void CloseAllAudioDevices(void)
{
    SDL_AudioDevice *device;
    do {
        device = NULL;
        SDL_LockRWLockForReading(current_audio.subsystem_rwlock);
        SDL_IterateHashTable(current_audio.device_hash_physical, FindAudioDeviceToClose, &device);
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);

        if (device) {
            SDL_LockMutex(device->lock);
            while (device->logical_devices) {
                DestroyLogicalAudioDevice(device->logical_devices);
            }
            ClosePhysicalAudioDevice(device);
            ReleaseAudioDevice(device);
        }
    } while (device);
}

void SDL_QuitAudio(void)
{
    if (!current_audio.name) {  // not initialized?!
        return;
    }

    current_audio.impl.DeinitializeStart();

    SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
    SDL_SetAtomicInt(&current_audio.shutting_down, 1);
    SDL_UnlockRWLock(current_audio.subsystem_rwlock);

    JoinAudioDeviceClosers(true);  // there are no new ones anymore, and these might still need the device lists.

    CloseAllAudioDevices();  // callbacks might use anything that we destroy below.

    // Destroy any audio streams that still exist...unless app asked to keep it. Both ways remove it from the list. This always takes the
    //  first one, as the completion callbacks of the queued data can destroy or create other streams.
    while (current_audio.existing_streams) {
        SDL_AudioStream *i = current_audio.existing_streams;
        if (i->simplified || SDL_GetBooleanProperty(i->props, SDL_PROP_AUDIOSTREAM_AUTO_CLEANUP_BOOLEAN, true)) {
            SDL_DestroyAudioStream(i);
        } else {
            OnAudioStreamDestroy(i);  // it lives on, but it can't stay in the list with the others.
            i->prev = NULL;
            i->next = NULL;
        }
    }

    SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
    SDL_HashTable *device_hash_physical = current_audio.device_hash_physical;
    SDL_HashTable *device_hash_logical = current_audio.device_hash_logical;
    current_audio.device_hash_physical = current_audio.device_hash_logical = NULL;
    SDL_SetAtomicInt(&current_audio.playback_device_count, 0);
    SDL_SetAtomicInt(&current_audio.recording_device_count, 0);
    SDL_UnlockRWLock(current_audio.subsystem_rwlock);

    SDL_IterateHashTable(device_hash_physical, DestroyOnePhysicalAudioDevice, NULL);
    // device_hash_* will _not_ be empty because we nulled them out in current_audio, but all their items are now free'd pointers. Just destroy the hashes, below.

    // Free the driver data
    current_audio.impl.Deinitialize();

    // the backend might have added more events until now.
    SDL_PendingAudioDeviceEvent *pending_next = NULL;
    for (SDL_PendingAudioDeviceEvent *i = current_audio.pending_events.next; i; i = pending_next) {
        pending_next = i->next;
        SDL_free(i);
    }

    SDL_AudioDevice *next_device = NULL;
    for (SDL_AudioDevice *i = current_audio.destroyed_devices; i; i = next_device) {
        next_device = i->next_destroyed;
        SDL_free(i);
    }

    SDL_DestroyRWLock(current_audio.subsystem_rwlock);
    SDL_DestroyHashTable(device_hash_physical);
    SDL_DestroyHashTable(device_hash_logical);

    SDL_zero(current_audio);
}


void SDL_AudioThreadFinalize(SDL_AudioDevice *device)
{
}

// The callbacks of a stream can unbind it, or other streams, or bind them to another logical device. So these functions remember which streams still
//  need the current buffer. This doesn't include any that a callback binds, as they are added to the start of the list. They start with the next buffer.
static void StartUsingBoundAudioStreams(SDL_AudioDevice *device)
{
    for (SDL_LogicalAudioDevice *logdev = device->logical_devices; logdev; logdev = logdev->next) {
        logdev->next_stream = logdev->bound_streams;
    }
}

static SDL_AudioStream *NextBoundAudioStream(SDL_LogicalAudioDevice *logdev)
{
    SDL_AudioStream *stream = logdev->next_stream;
    if (stream) {
        logdev->next_stream = stream->next_binding;
    }
    return stream;
}

static void MixFloat32Audio(float *dst, const float *src, const int buffer_size)
{
    if (!SDL_MixAudio((Uint8 *) dst, (const Uint8 *) src, SDL_AUDIO_F32, buffer_size, 1.0f)) {
        SDL_assert(!"This shouldn't happen.");
    }
}


// Read from a stream into a buffer of the audio thread. `spec` is the format that the audio thread expects. You must hold the stream's lock.
static int ReadBoundAudioStream(SDL_AudioStream *stream, const SDL_AudioSpec *spec, void *buffer, int buffer_size, float gain)
{
    const int br = SDL_GetAudioStreamDataAdjustGain(stream, buffer, buffer_size, gain);

    // the stream's callbacks might have moved it to a device with another format. Then this isn't usable here, as mixing it would be nothing but noise.
    return ((br > 0) && !SDL_AudioSpecsEqual(&stream->dst_spec, spec, NULL, NULL)) ? 0 : br;
}


// Playback device thread. This is split into chunks, so backends that need to control this directly can use the pieces they need without duplicating effort.

void SDL_PlaybackAudioThreadSetup(SDL_AudioDevice *device)
{
    SDL_assert(!device->recording);
    current_audio.impl.ThreadInit(device);
}

bool SDL_PlaybackAudioThreadIterate(SDL_AudioDevice *device)
{
    SDL_assert(!device->recording);

    SDL_LockMutex(device->lock);

    if (SDL_GetAtomicInt(&device->shutdown)) {
        SDL_UnlockMutex(device->lock);
        return false;  // we're done, shut it down.
    }

    if (SDL_GetAtomicInt(&device->zombie) == 1) {
        // we've been marked as (un)dead but not fully processed. Set up the zombie functions so we stop talking to the real backend.
        SetAudioDeviceZombieFunctions(device);
    }

    bool failed = false;
    int buffer_size = device->buffer_size;
    Uint8 *device_buffer = device->GetDeviceBuf(device, &buffer_size);
    if (buffer_size == 0) {
        // WASAPI (maybe others, later) does this to say "just abandon this iteration and try again next time."
    } else if (!device_buffer) {
        failed = true;
    } else {
        SDL_assert(buffer_size <= device->buffer_size);  // you can ask for less, but not more.
        SDL_assert(AudioDeviceCanUseSimpleCopy(device) == device->simple_copy);  // make sure this hasn't gotten out of sync.

        device->processing = true;

        // can we do a basic copy without silencing/mixing the buffer? This is an extremely likely scenario, so we special-case it.
        if (device->simple_copy) {
            SDL_LogicalAudioDevice *logdev = device->logical_devices;
            SDL_AudioStream *stream = logdev->bound_streams;

            // We should have updated this elsewhere if the format changed!
            SDL_assert(SDL_AudioSpecsEqual(&stream->dst_spec, &device->spec, NULL, NULL));
            SDL_assert(stream->src_spec.format != SDL_AUDIO_UNKNOWN);

            int br = 0;
            if (!SDL_GetAtomicInt(&logdev->paused)) {
                SDL_LockMutex(stream->lock);  // the app might set another channel map when this isn't locked.
                br = ReadBoundAudioStream(stream, &device->spec, device_buffer, buffer_size, logdev->gain);

                // generally channel maps will line up, but if the audio stream's chmap has been explicitly changed, do a final swizzle to device layout.
                if ((br > 0) && (!SDL_AudioChannelMapsEqual(device->spec.channels, stream->dst_chmap, device->chmap))) {
                    ConvertAudio(br / SDL_AUDIO_FRAMESIZE(device->spec), device_buffer, device->spec.format, device->spec.channels, NULL,
                                 device_buffer, device->spec.format, device->spec.channels, device->chmap, NULL, 1.0f);
                }
                SDL_UnlockMutex(stream->lock);
            }

            if (br < 0) {  // Probably OOM. Kill the audio device; the whole thing is likely dying soon anyhow.
                failed = true;
                SDL_memset(device_buffer, device->silence_value, buffer_size);  // just supply silence to the device before we die.
            } else if (br < buffer_size) {
                SDL_memset(device_buffer + br, device->silence_value, buffer_size - br);  // silence whatever we didn't write to.
                if (SDL_XRAY_IS_ENABLED() && !SDL_GetAtomicInt(&logdev->paused)) {
                    SDL_XRayRecordAudioStats((Uint32)(br > 0 ? br : 0), true);
                }
            } else if (SDL_XRAY_IS_ENABLED()) {
                SDL_XRayRecordAudioStats((Uint32)br, false);
            }
        } else {  // need to actually mix (or silence the buffer)
            float *final_mix_buffer = (float *) ((device->spec.format == SDL_AUDIO_F32) ? device_buffer : device->mix_buffer);
            const int needed_samples = buffer_size / SDL_AUDIO_BYTESIZE(device->spec.format);
            const int work_buffer_size = needed_samples * sizeof (float);
            SDL_AudioSpec outspec;

            SDL_assert(work_buffer_size <= device->work_buffer_size);

            SDL_copyp(&outspec, &device->spec);
            outspec.format = SDL_AUDIO_F32;

            SDL_memset(final_mix_buffer, '\0', work_buffer_size);  // start with silence.

            StartUsingBoundAudioStreams(device);
            for (SDL_LogicalAudioDevice *logdev = device->logical_devices; logdev; logdev = logdev->next) {
                if (SDL_GetAtomicInt(&logdev->paused)) {
                    continue;  // paused? Skip this logical device.
                }

                const SDL_AudioPostmixCallback postmix = logdev->postmix;
                const bool use_postmix = (postmix != NULL) && (device->postmix_buffer != NULL);
                float *mix_buffer = final_mix_buffer;
                if (use_postmix) {
                    mix_buffer = device->postmix_buffer;
                    SDL_memset(mix_buffer, '\0', work_buffer_size);  // start with silence.
                }

                for (SDL_AudioStream *stream = NextBoundAudioStream(logdev); stream; stream = NextBoundAudioStream(logdev)) {
                    // We should have updated this elsewhere if the format changed!
                    SDL_assert(SDL_AudioSpecsEqual(&stream->dst_spec, &outspec, NULL, NULL));

                    SDL_assert(stream->src_spec.format != SDL_AUDIO_UNKNOWN);

                    /* We don't explicitly lock the streams for iterating here because the binding linked list can only
                       change while the device lock is held. (we _do_ lock the stream during binding/unbinding to make
                       sure that two threads can't try to bind the same stream to different devices at the same time,
                       though.) But we lock `stream` until we're done with its channel map, as the app might set another. */
                    SDL_LockMutex(stream->lock);
                    const int br = ReadBoundAudioStream(stream, &outspec, device->work_buffer, work_buffer_size, logdev->gain);
                    // generally channel maps will line up, but if the audio stream's chmap has been explicitly changed, do a final swizzle to device layout.
                    if ((br > 0) && !SDL_AudioChannelMapsEqual(device->spec.channels, stream->dst_chmap, device->chmap)) {
                        ConvertAudio(br / SDL_AUDIO_FRAMESIZE(outspec), device->work_buffer, outspec.format, outspec.channels, NULL,
                                     device->work_buffer, outspec.format, outspec.channels, device->chmap, NULL, 1.0f);
                    }
                    SDL_UnlockMutex(stream->lock);

                    if (br < 0) {  // Probably OOM. Kill the audio device; the whole thing is likely dying soon anyhow.
                        failed = true;
                        break;
                    } else if (br > 0) {  // it's okay if we get less than requested, we mix what we have.
                        MixFloat32Audio(mix_buffer, (float *) device->work_buffer, br);
                    }
                }

                if (use_postmix) {
                    SDL_assert(mix_buffer == device->postmix_buffer);
                    if (logdev->postmix) {  // check this again, a stream's callback might have removed or replaced it.
                        logdev->postmix(logdev->postmix_userdata, &outspec, mix_buffer, work_buffer_size);
                    }
                    MixFloat32Audio(final_mix_buffer, mix_buffer, work_buffer_size);
                }
            }

            if (((Uint8 *) final_mix_buffer) != device_buffer) {
                // !!! FIXME: we can't promise the device buf is aligned/padded for SIMD.
                //ConvertAudio(needed_samples / device->spec.channels, final_mix_buffer, SDL_AUDIO_F32, device->spec.channels, NULL, device_buffer, device->spec.format, device->spec.channels, NULL, NULL, 1.0f);
                ConvertAudio(needed_samples / device->spec.channels, final_mix_buffer, SDL_AUDIO_F32, device->spec.channels, NULL, device->work_buffer, device->spec.format, device->spec.channels, NULL, NULL, 1.0f);
                SDL_memcpy(device_buffer, device->work_buffer, buffer_size);
            }
        }

        device->processing = false;
        FreeClosedLogicalAudioDevices(device);
        if (AudioDeviceCanUseSimpleCopy(device) != device->simple_copy) {
            UpdateAudioStreamFormatsPhysical(device);  // a callback changed something, switch over for the next buffer.
        }

        // PlayDevice SHOULD NOT BLOCK, as we are holding a lock right now. Block in WaitDevice instead!
        if (!device->PlayDevice(device, device_buffer, buffer_size)) {
            failed = true;
        }
    }

    const bool close_device = device->close_when_processed;
    device->close_when_processed = false;

    SDL_UnlockMutex(device->lock);

    if (failed) {
        SDL_AudioDeviceDisconnected(device);  // doh.
    }

    if (close_device) {
        CloseProcessedAudioDevice(device);
    }

    return true;  // always go on if not shutting down, even if device failed.
}

void SDL_PlaybackAudioThreadShutdown(SDL_AudioDevice *device)
{
    SDL_assert(!device->recording);
    const int frame_size = SDL_AUDIO_FRAMESIZE(device->spec);
    const int freq = device->spec.freq;
    // Wait for the audio to drain if device didn't die.
    if (!SDL_GetAtomicInt(&device->zombie) && frame_size > 0 && freq > 0 && device->buffer_size > 0) {
        const Uint64 frames = (Uint64)(device->buffer_size / frame_size);
        Uint64 delay = ((frames * 1000ULL) / (Uint64)freq) * 2ULL;
        if (delay > 100ULL) {
            delay = 100ULL;
        }
        SDL_Delay((Uint32)delay);
    }
    current_audio.impl.ThreadDeinit(device);
    SDL_AudioThreadFinalize(device);
}

static int SDLCALL PlaybackAudioThread(void *devicep)  // thread entry point
{
    SDL_AudioDevice *device = (SDL_AudioDevice *)devicep;
    SDL_assert(device != NULL);
    SDL_assert(!device->recording);
    SDL_PlaybackAudioThreadSetup(device);

    while (SDL_PlaybackAudioThreadIterate(device)) {
        if (!device->WaitDevice(device)) {
            SDL_AudioDeviceDisconnected(device);  // doh. (but don't break out of the loop, just be a zombie for now!)
        }
    }

    SDL_PlaybackAudioThreadShutdown(device);
    return 0;
}



// Recording device thread. This is split into chunks, so backends that need to control this directly can use the pieces they need without duplicating effort.

void SDL_RecordingAudioThreadSetup(SDL_AudioDevice *device)
{
    SDL_assert(device->recording);
    current_audio.impl.ThreadInit(device);
}

bool SDL_RecordingAudioThreadIterate(SDL_AudioDevice *device)
{
    SDL_assert(device->recording);

    SDL_LockMutex(device->lock);

    if (SDL_GetAtomicInt(&device->shutdown)) {
        SDL_UnlockMutex(device->lock);
        return false;  // we're done, shut it down.
    }

    if (SDL_GetAtomicInt(&device->zombie) == 1) {
        // we've been marked as (un)dead but not fully processed. Set up the zombie functions so we stop talking to the real backend.
        SetAudioDeviceZombieFunctions(device);
    }

    bool failed = false;

    if (!device->logical_devices) {
        device->FlushRecording(device); // nothing wants data, dump anything pending.
    } else {
        // this SHOULD NOT BLOCK, as we are holding a lock right now. Block in WaitRecordingDevice!
        const int br = device->RecordDevice(device, device->work_buffer, device->buffer_size);
        if (br < 0) {  // uhoh, device failed for some reason!
            failed = true;
        } else if (br > 0) {  // queue the new data to each bound stream.
            device->processing = true;

            StartUsingBoundAudioStreams(device);
            for (SDL_LogicalAudioDevice *logdev = device->logical_devices; logdev; logdev = logdev->next) {
                if (SDL_GetAtomicInt(&logdev->paused)) {
                    continue;  // paused? Skip this logical device.
                }

                void *output_buffer = device->work_buffer;
                int output_size = br;
                SDL_AudioSpec outspec;
                SDL_copyp(&outspec, &device->spec);

                // I don't know why someone would want a postmix on a recording device, but we offer it for API consistency.
                if (logdev->records_float) {
                    // move to float format.
                    outspec.format = SDL_AUDIO_F32;
                    output_buffer = device->postmix_buffer;
                    const int frames = br / SDL_AUDIO_FRAMESIZE(device->spec);
                    output_size = frames * SDL_AUDIO_FRAMESIZE(outspec);
                    ConvertAudio(frames, device->work_buffer, device->spec.format, outspec.channels, NULL, device->postmix_buffer, SDL_AUDIO_F32, outspec.channels, NULL, NULL, logdev->gain);
                    if (logdev->postmix) {
                        logdev->postmix(logdev->postmix_userdata, &outspec, device->postmix_buffer, output_size);
                    }
                }

                for (SDL_AudioStream *stream = NextBoundAudioStream(logdev); stream; stream = NextBoundAudioStream(logdev)) {
                    // We should have updated this elsewhere if the format changed!
                    SDL_assert(stream->src_spec.format == outspec.format);
                    SDL_assert(stream->src_spec.channels == device->spec.channels);
                    SDL_assert(stream->src_spec.freq == device->spec.freq);
                    SDL_assert(stream->dst_spec.format != SDL_AUDIO_UNKNOWN);

                    void *final_buf = output_buffer;

                    /* We don't explicitly lock the streams for iterating here because the binding linked list can only
                       change while the device lock is held. (we _do_ lock the stream during binding/unbinding to make
                       sure that two threads can't try to bind the same stream to different devices at the same time,
                       though.) But we lock `stream` while we use its channel map, as the app might set another. */
                    SDL_LockMutex(stream->lock);

                    // generally channel maps will line up, but if the audio stream's chmap has been explicitly changed, swizzle from device layout to standard layout here. The stream applies its own chmap on top of that.
                    if (device->chmap && !SDL_AudioChannelMapsEqual(device->spec.channels, stream->src_chmap, device->chmap)) {
                        final_buf = device->mix_buffer;  // this is otherwise unused on recording devices, so it makes convenient scratch space here.
                        ConvertAudio(output_size / SDL_AUDIO_FRAMESIZE(outspec), output_buffer, outspec.format, outspec.channels, device->chmap,
                                     final_buf, outspec.format, outspec.channels, NULL, NULL, 1.0f);
                    }

                    const bool put = SDL_PutAudioStreamData(stream, final_buf, output_size);
                    SDL_UnlockMutex(stream->lock);
                    if (!put) {
                        // oh crud, we probably ran out of memory. This is possibly an overreaction to kill the audio device, but it's likely the whole thing is going down in a moment anyhow.
                        failed = true;
                        break;
                    }
                }
            }

            device->processing = false;
            FreeClosedLogicalAudioDevices(device);
            UpdateAudioStreamFormatsPhysical(device);  // if a callback changed something, switch over for the next buffer.
        }
    }

    const bool close_device = device->close_when_processed;
    device->close_when_processed = false;

    SDL_UnlockMutex(device->lock);

    if (failed) {
        SDL_AudioDeviceDisconnected(device);  // doh.
    }

    if (close_device) {
        CloseProcessedAudioDevice(device);
    }

    return true;  // always go on if not shutting down, even if device failed.
}

void SDL_RecordingAudioThreadShutdown(SDL_AudioDevice *device)
{
    SDL_assert(device->recording);
    device->FlushRecording(device);
    current_audio.impl.ThreadDeinit(device);
    SDL_AudioThreadFinalize(device);
}

static int SDLCALL RecordingAudioThread(void *devicep)  // thread entry point
{
    SDL_AudioDevice *device = (SDL_AudioDevice *)devicep;
    SDL_assert(device != NULL);
    SDL_assert(device->recording);
    SDL_RecordingAudioThreadSetup(device);

    do {
        if (!device->WaitRecordingDevice(device)) {
            SDL_AudioDeviceDisconnected(device);  // doh. (but don't break out of the loop, just be a zombie for now!)
        }
    } while (SDL_RecordingAudioThreadIterate(device));

    SDL_RecordingAudioThreadShutdown(device);
    return 0;
}

typedef struct CountAudioDevicesData
{
    int devs_seen;
    int devs_skipped;
    const int num_devices;
    SDL_AudioDeviceID *result;
    const bool recording;
} CountAudioDevicesData;

static bool SDLCALL CountAudioDevices(void *userdata, const SDL_HashTable *table, const void *key, const void *value)
{
    CountAudioDevicesData *data = (CountAudioDevicesData *) userdata;
    const SDL_AudioDeviceID devid = (SDL_AudioDeviceID) (uintptr_t) key;
    SDL_assert(SDL_IsAudioDevicePhysical(devid));  // should only be iterating device_hash_physical.
    if (SDL_IsAudioDeviceRecording(devid) == data->recording) {
        SDL_assert(data->devs_seen < data->num_devices);
        SDL_AudioDevice *device = (SDL_AudioDevice *) value;  // this is normally risky, but we hold the subsystem_rwlock here.
        const bool zombie = SDL_GetAtomicInt(&device->zombie) != 0;
        if (zombie) {
            data->devs_skipped++;
        } else {
            data->result[data->devs_seen++] = devid;
        }
    }
    return true;  // keep iterating.
}

static SDL_AudioDeviceID *GetAudioDevices(int *count, bool recording)
{
    SDL_AudioDeviceID *result = NULL;
    int num_devices = 0;

    if (SDL_GetCurrentAudioDriver()) {
        SDL_LockRWLockForReading(current_audio.subsystem_rwlock);
        {
            num_devices = SDL_GetAtomicInt(recording ? &current_audio.recording_device_count : &current_audio.playback_device_count);
            result = (SDL_AudioDeviceID *) SDL_malloc((num_devices + 1) * sizeof (SDL_AudioDeviceID));
            if (result) {
                CountAudioDevicesData data = { 0, 0, num_devices, result, recording };
                SDL_IterateHashTable(current_audio.device_hash_physical, CountAudioDevices, &data);
                SDL_assert((data.devs_seen + data.devs_skipped) == num_devices);
                num_devices = data.devs_seen;  // might be less if we skipped any.
                result[num_devices] = 0;  // null-terminated.
            }
        }
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);
    } else {
        SDL_SetError("Audio subsystem is not initialized");
    }

    if (count) {
        if (result) {
            *count = num_devices;
        } else {
            *count = 0;
        }
    }
    return result;
}

SDL_AudioDeviceID *SDL_GetAudioPlaybackDevices(int *count)
{
    return GetAudioDevices(count, false);
}

SDL_AudioDeviceID *SDL_GetAudioRecordingDevices(int *count)
{
    return GetAudioDevices(count, true);
}

typedef struct FindAudioDeviceByCallbackData
{
    bool (*callback)(void *userdata, SDL_AudioDevice *device);
    void *userdata;
    SDL_AudioDevice *retval;
} FindAudioDeviceByCallbackData;

static bool SDLCALL FindAudioDeviceByCallback(void *userdata, const SDL_HashTable *table, const void *key, const void *value)
{
    FindAudioDeviceByCallbackData *data = (FindAudioDeviceByCallbackData *) userdata;
    const SDL_AudioDeviceID devid = (SDL_AudioDeviceID) (uintptr_t) key;
    SDL_assert(SDL_IsAudioDevicePhysical(devid));  // should only be iterating device_hash_physical.
    SDL_AudioDevice *device = (SDL_AudioDevice *) value;
    if (data->callback(data->userdata, device)) {  // found it?
        data->retval = device;
        SDL_assert(data->retval->instance_id == devid);
        return false;  // stop iterating, we found it.
    }
    return true;  // keep iterating.
}

SDL_AudioDevice *SDL_FindPhysicalAudioDeviceByCallback(bool (*callback)(void *userdata, SDL_AudioDevice *device), void *userdata)
{
    if (!SDL_GetCurrentAudioDriver()) {
        SDL_SetError("Audio subsystem is not initialized");
        return NULL;
    }

    FindAudioDeviceByCallbackData data = { callback, userdata, NULL };
    SDL_LockRWLockForReading(current_audio.subsystem_rwlock);
    SDL_IterateHashTable(current_audio.device_hash_physical, FindAudioDeviceByCallback, &data);
    SDL_UnlockRWLock(current_audio.subsystem_rwlock);

    if (!data.retval) {
        SDL_SetError("Device not found");
    }

    return data.retval;
}

static bool TestDeviceHandleCallback(void *handle, SDL_AudioDevice *device)
{
    return device->handle == handle;
}

SDL_AudioDevice *SDL_FindPhysicalAudioDeviceByHandle(void *handle)
{
    return SDL_FindPhysicalAudioDeviceByCallback(TestDeviceHandleCallback, handle);
}

const char *SDL_GetAudioDeviceName(SDL_AudioDeviceID devid)
{
    const char *result = NULL;

    if (!SDL_GetCurrentAudioDriver()) {
        SDL_SetError("Audio subsystem is not initialized");
    } else {
        const bool islogical = SDL_IsAudioDeviceLogical(devid);
        const void *vdev = NULL;

        // This does not call ObtainPhysicalAudioDevice() because the device's name never changes, so
        // it doesn't have to lock the whole device, as this can causes a deadlock in sdl2-compat in
        // certain corner cases.
        // However, just to make sure the device pointer itself remains valid (in case the device is
        // unplugged at the wrong moment), we hold the subsystem_rwlock while we copy the string.
        SDL_LockRWLockForReading(current_audio.subsystem_rwlock);

        // Allow default device IDs to be used, just return the current default physical device's name.
        if (devid == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) {
            devid = current_audio.default_playback_device_id;
        } else if (devid == SDL_AUDIO_DEVICE_DEFAULT_RECORDING) {
            devid = current_audio.default_recording_device_id;
        }

        SDL_FindInHashTable(islogical ? current_audio.device_hash_logical : current_audio.device_hash_physical, (const void *) (uintptr_t) devid, &vdev);
        if (!vdev) {
            SDL_SetError("Invalid audio device instance ID");
        } else if (islogical) {
            const SDL_LogicalAudioDevice *logdev = (const SDL_LogicalAudioDevice *) vdev;
            SDL_assert(logdev->instance_id == devid);
            result = SDL_GetPersistentString(logdev->physical_device->name);
        } else {
            const SDL_AudioDevice *device = (const SDL_AudioDevice *) vdev;
            SDL_assert(device->instance_id == devid);
            result = SDL_GetPersistentString(device->name);
        }
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);
    }

    return result;
}

bool SDL_GetAudioDeviceFormat(SDL_AudioDeviceID devid, SDL_AudioSpec *spec, int *sample_frames)
{
    CHECK_PARAM(!spec) {
        return SDL_InvalidParamError("spec");
    }

    bool result = false;
    SDL_AudioDevice *device = ObtainPhysicalAudioDeviceDefaultAllowed(devid);
    if (device) {
        SDL_copyp(spec, &device->spec);
        if (sample_frames) {
            *sample_frames = device->sample_frames;
        }
        result = true;
    }
    ReleaseAudioDevice(device);

    return result;
}

int *SDL_GetAudioDeviceChannelMap(SDL_AudioDeviceID devid, int *count)
{
    int *result = NULL;
    int channels = 0;
    SDL_AudioDevice *device = ObtainPhysicalAudioDeviceDefaultAllowed(devid);
    if (device) {
        channels = device->spec.channels;
        result = SDL_ChannelMapDup(device->chmap, channels);
    }
    ReleaseAudioDevice(device);

    if (count) {
        *count = channels;
    }

    return result;
}

SDL_PropertiesID SDL_GetAudioDeviceProperties(SDL_AudioDeviceID devid)
{
    SDL_AudioDevice *device = NULL;
    SDL_LogicalAudioDevice *logdev = NULL;
    SDL_PropertiesID props = 0;

    if (SDL_IsAudioDeviceLogical(devid)) {
        logdev = ObtainLogicalAudioDevice(devid, &device);
    } else {
        device = ObtainPhysicalAudioDevice(devid);
    }

    if (device) {  // found a device?
        SDL_PropertiesID *propsptr = logdev ? &logdev->props : &device->props;
        props = *propsptr;
        if (!props) {
            props = *propsptr = SDL_CreateProperties();
            if (props != 0) {  // fill in some basic properties.
                if (device->container_id) {
                    SDL_SetStringProperty(props, SDL_PROP_AUDIO_DEVICE_CONTAINER_ID_STRING, device->container_id);
                }
                SDL_SetStringProperty(props, SDL_PROP_AUDIO_DEVICE_UNIQUE_ID_STRING, device->unique_id);
            }
        }

        ReleaseAudioDevice(device);
    }

    return props;
}


// Another thread is closing this device, or it runs PostOpenDevice. You must hold the device lock when calling this.
static bool IsPhysicalDeviceBusy(SDL_AudioDevice *device)
{
    // `processing` means that this is an audio callback. It can't wait for PostOpenDevice, because it keeps the device locked.
    return SDL_GetAtomicInt(&device->shutdown) || (device->post_opening && !device->processing);
}

// this is awkward, but this makes sure we can release the device lock
//  so the device thread can terminate but also not have two things
//  race to close or open the device while the lock is unprotected.
// you hold the lock when calling this, it will release the lock and
//  wait while the shutdown flag is set, or PostOpenDevice is running.
// BE CAREFUL WITH THIS.
static void SerializePhysicalDeviceClose(SDL_AudioDevice *device)
{
    while (IsPhysicalDeviceBusy(device)) {
        SDL_WaitCondition(device->close_cond, device->lock);
    }
}

// Lock two devices while no other thread is opening or closing them. You need a reference to both. This never waits for one of them while it
//  holds the other, because the thread that it waits for might need that one, for example if an audio callback uses the other device.
static void LockPhysicalAudioDevicePair(SDL_AudioDevice *device, SDL_AudioDevice *other) SDL_NO_THREAD_SAFETY_ANALYSIS
{
    SDL_LockMutex(device->lock);
    while (true) {
        SerializePhysicalDeviceClose(device);
        if (!SDL_TryLockMutex(other->lock)) {
            SDL_UnlockMutex(device->lock);
            SDL_LockMutex(other->lock);
        } else if (IsPhysicalDeviceBusy(other)) {
            SDL_UnlockMutex(device->lock);
        } else {
            return;
        }

        // we only have the other one now, so wait for that, and then try to get this one.
        SDL_AudioDevice *swap = device;
        device = other;
        other = swap;
    }
}

// this expects the device lock to be held.
static void ClosePhysicalAudioDevice(SDL_AudioDevice *device)
{
    SDL_assert(device != NULL);

    SerializePhysicalDeviceClose(device);

    if (device->currently_opened) {  // there might be other cleanup even when closed, but only log this if we were fully up and running.
        const char *devtypestr = device->recording ? "recording" : "playback";
        SDL_LogDebug(SDL_LOG_CATEGORY_AUDIO, "AUDIO: closing %s device '%s'", devtypestr, device->name);
    }

    SDL_SetAtomicInt(&device->shutdown, 1);
    while (device->active_gain_ops > 0) {
        SDL_WaitCondition(device->close_cond, device->lock);
    }
    if (device->thread) {
        device->UnblockWaitDevice(device);
    }

    // YOU MUST PROTECT KEY POINTS WITH SerializePhysicalDeviceClose() WHILE THE THREAD JOINS
    SDL_UnlockMutex(device->lock);

    if (device->thread) {
        SDL_WaitThread(device->thread, NULL);
        device->thread = NULL;
    }

    if (device->currently_opened) {
        current_audio.impl.CloseDevice(device);  // if ProvidesOwnCallbackThread, this must join on any existing device thread before returning!
        device->currently_opened = false;
        device->hidden = NULL;  // just in case.
    }

    SDL_LockMutex(device->lock);
    SDL_SetAtomicInt(&device->shutdown, 0);  // ready to go again.
    SDL_BroadcastCondition(device->close_cond);  // release anyone waiting in SerializePhysicalDeviceClose; they'll still block until we release device->lock, though.

    SDL_aligned_free(device->work_buffer);
    device->work_buffer = NULL;

    SDL_aligned_free(device->mix_buffer);
    device->mix_buffer = NULL;

    SDL_aligned_free(device->postmix_buffer);
    device->postmix_buffer = NULL;

    SDL_free(device->chmap);  // the backend sets this in OpenDevice, for the format that it uses.
    device->chmap = NULL;

    SDL_copyp(&device->spec, &device->default_spec);
    device->sample_frames = SDL_GetDefaultSampleFramesFromFreq(device->spec.freq);
    device->silence_value = SDL_GetSilenceValueForFormat(device->spec.format);
}

// close the physical device if it has no more logical devices. This expects the device lock to be held.
static void CloseUnusedPhysicalAudioDevice(SDL_AudioDevice *device)
{
    if (device->processing) {  // this is an audio callback, and closing has to wait until the audio thread is done. See CloseProcessedAudioDevice.
        if (!device->logical_devices && !device->close_when_processed) {
            RefPhysicalAudioDevice(device);
            device->close_when_processed = true;
        }
        return;
    }

    if (!device->logical_devices) {
        SerializePhysicalDeviceClose(device);  // another thread might be reopening the device, and it adds a new logical device before we get the lock back.
    }

    if (!device->logical_devices) {
        ClosePhysicalAudioDevice(device);
    }
}

struct SDL_AudioDeviceCloser
{
    SDL_AudioDevice *device;
    SDL_Thread *thread;
    SDL_AudioDeviceCloser *next;
};

// Free the threads that have closed their device, or wait for all of them.
static void JoinAudioDeviceClosers(bool wait_for_all)
{
    SDL_AudioDeviceCloser *joinable = NULL;

    SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
    SDL_AudioDeviceCloser **link = &current_audio.closers;
    while (*link) {
        SDL_AudioDeviceCloser *closer = *link;
        if (wait_for_all || (SDL_GetThreadState(closer->thread) == SDL_THREAD_COMPLETE)) {
            *link = closer->next;
            closer->next = joinable;
            joinable = closer;
        } else {
            link = &closer->next;
        }
    }
    SDL_UnlockRWLock(current_audio.subsystem_rwlock);

    while (joinable) {
        SDL_AudioDeviceCloser *closer = joinable;
        joinable = closer->next;
        SDL_WaitThread(closer->thread, NULL);
        SDL_free(closer);
    }
}

#ifdef SDL_PLATFORM_EMSCRIPTEN

// The browser calls us from its event loop, so there is no audio thread to wait for (and there might be no threads at all).
static void CloseProcessedAudioDevice(SDL_AudioDevice *device)
{
    SDL_LockMutex(device->lock);
    CloseUnusedPhysicalAudioDevice(device);
    ReleaseAudioDevice(device);
}

#else

static int SDLCALL AudioDeviceCloserThread(void *userdata)
{
    SDL_AudioDevice *device = ((SDL_AudioDeviceCloser *)userdata)->device;
    SDL_LockMutex(device->lock);
    CloseUnusedPhysicalAudioDevice(device);  // (somebody might have opened it again in the meantime.)
    ReleaseAudioDevice(device);
    return 0;
}

// The audio thread calls this at the end of an iteration, without the device lock, if close_when_processed was set. This gives away its reference.
static void CloseProcessedAudioDevice(SDL_AudioDevice *device)
{
    JoinAudioDeviceClosers(false);

    SDL_AudioDeviceCloser *closer = (SDL_AudioDeviceCloser *)SDL_calloc(1, sizeof(*closer));
    if (closer) {
        SDL_Thread *thread = NULL;
        closer->device = device;

        SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
        if (!SDL_GetAtomicInt(&current_audio.shutting_down)) {  // SDL_QuitAudio doesn't wait for new threads, but it closes all devices anyway.
            thread = SDL_CreateThread(AudioDeviceCloserThread, "SDLAudioCloser", closer);
        }
        if (thread) {
            closer->thread = thread;
            closer->next = current_audio.closers;
            current_audio.closers = closer;
        }
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);

        if (thread) {
            return;
        }
        SDL_free(closer);
    }

    // The device stays open, but there is nothing to play or to record. Try it again after the next iteration.
    SDL_LockMutex(device->lock);
    device->close_when_processed = true;
    SDL_UnlockMutex(device->lock);
}

#endif // SDL_PLATFORM_EMSCRIPTEN

void SDL_CloseAudioDevice(SDL_AudioDeviceID devid)
{
    SDL_AudioDevice *device = NULL;
    SDL_LogicalAudioDevice *logdev = ObtainLogicalAudioDevice(devid, &device);
    if (logdev) {
        DestroyLogicalAudioDevice(logdev);
    }

    if (device) {
        CloseUnusedPhysicalAudioDevice(device);  // no more logical devices? Close the physical device, too.
        UnrefPhysicalAudioDevice(device);  // one reference for each logical device.
    }

    ReleaseAudioDevice(device);
}


static SDL_AudioFormat ParseAudioFormatString(const char *string)
{
    if (string) {
        #define CHECK_FMT_STRING(x) if (SDL_strcmp(string, #x) == 0) { return SDL_AUDIO_##x; }
        CHECK_FMT_STRING(U8);
        CHECK_FMT_STRING(S8);
        CHECK_FMT_STRING(S16LE);
        CHECK_FMT_STRING(S16BE);
        CHECK_FMT_STRING(S16);
        CHECK_FMT_STRING(S32LE);
        CHECK_FMT_STRING(S32BE);
        CHECK_FMT_STRING(S32);
        CHECK_FMT_STRING(F32LE);
        CHECK_FMT_STRING(F32BE);
        CHECK_FMT_STRING(F32);
        #undef CHECK_FMT_STRING
    }
    return SDL_AUDIO_UNKNOWN;
}

static void PrepareAudioFormat(SDL_AudioSpec *spec, const SDL_AudioSpec *devspec)
{
    if (spec->freq == 0) {
        const char *hint = SDL_GetHint(SDL_HINT_AUDIO_FREQUENCY);
        const int val = hint ? SDL_atoi(hint) : 0;
        spec->freq = (val > 0) ? val : devspec->freq;
    }

    if (spec->channels == 0) {
        const char *hint = SDL_GetHint(SDL_HINT_AUDIO_CHANNELS);
        const int val = hint ? SDL_atoi(hint) : 0;
        spec->channels = (val > 0) ? val : devspec->channels;
    }
    spec->channels = SDL_min(spec->channels, SDL_MAX_CHANNELMAP_CHANNELS);

    if (spec->format == 0) {
        const SDL_AudioFormat val = ParseAudioFormatString(SDL_GetHint(SDL_HINT_AUDIO_FORMAT));
        spec->format = (val != SDL_AUDIO_UNKNOWN) ? val : devspec->format;
    }
}

void SDL_UpdatedAudioDeviceFormat(SDL_AudioDevice *device)
{
    const int frame_size = SDL_AUDIO_FRAMESIZE(device->spec);
    const int max_frames = (frame_size > 0) ? (SDL_MAX_SINT32 / frame_size) : 0;
    if (device->sample_frames < 0) {
        device->sample_frames = 0;
    } else if (max_frames > 0 && device->sample_frames > max_frames) {
        device->sample_frames = max_frames;
    }
    device->silence_value = SDL_GetSilenceValueForFormat(device->spec.format);
    device->buffer_size = device->sample_frames * frame_size;
}

static void UpdateAudioWorkBufferSize(SDL_AudioDevice *device)
{
    const Uint64 f32_bytes = (Uint64)(device->sample_frames > 0 ? device->sample_frames : 0) * sizeof(float) * (Uint64)(device->spec.channels > 0 ? device->spec.channels : 0);
    const int clamped_f32 = (f32_bytes > (Uint64)SDL_MAX_SINT32) ? SDL_MAX_SINT32 : (int)f32_bytes;
    device->work_buffer_size = SDL_max(device->buffer_size, clamped_f32);  // just in case we end up with a 64-bit audio format at some point.
}

static bool AudioDeviceNeedsMixBuffer(const SDL_AudioDevice *device)
{
    // playback can mix right into the device's buffer if it's float. Recording uses this as scratch space for channel maps, in any format.
    return device->recording || (device->spec.format != SDL_AUDIO_F32);
}

char *SDL_GetAudioThreadName(SDL_AudioDevice *device, char *buf, size_t buflen)
{
    (void)SDL_snprintf(buf, buflen, "SDLAudio%c%d", (device->recording) ? 'C' : 'P', (int) device->instance_id);
    return buf;
}


// this expects the device lock to be held, but releases it while PostOpenDevice runs. The caller needs a reference to the device.
static bool OpenPhysicalAudioDevice(SDL_AudioDevice *device, const SDL_AudioSpec *inspec)
{
    SerializePhysicalDeviceClose(device);  // make sure another thread that's closing didn't release the lock to let the device thread join...

    // Just pretend to open a zombie device. It can still collect logical devices on a default device under the assumption they will all migrate when the default device is officially changed.
    if (SDL_GetAtomicInt(&device->zombie)) {
        return true;  // Braaaaaaaaains.
    }

    const char *devtypestr = device->recording ? "recording" : "playback";

    SDL_AudioSpec spec;
    if (inspec) {
        SDL_copyp(&spec, inspec);
    } else {
        SDL_zero(spec);
    }
    PrepareAudioFormat(&spec, &device->default_spec);

    if (device->currently_opened) {
        if (device->processing) {
            return true;  // this is an audio callback, so the audio thread is using the hardware right now. Keep its format, the streams convert to it.
        }

        SDL_AudioSpec current;
        SDL_copyp(&current, &device->spec);

        // if something has already opened the device at a lower quality, attempt to reopen it with the new request.
        // This prevents something intentionally low quality, like VoIP playback, from making the system sound bad
        // because it opened the hardware before the CD-quality background music arrived. In theory this could cause
        // an audio hitch, but it would be a one-time thing, and as we've learned from default device migration, not
        // actually that painful in practice.
        if ((SDL_AUDIO_BITSIZE(spec.format) <= SDL_AUDIO_BITSIZE(current.format)) && (spec.channels <= current.channels) && (spec.freq <= current.freq)) {
            return true;  // we're already good.
        }

        // uhoh, have to reopen the device...choose the "better" values from each spec.
        spec.format = (SDL_AUDIO_BITSIZE(spec.format) > SDL_AUDIO_BITSIZE(current.format)) ? spec.format : current.format;
        spec.channels = SDL_max(spec.channels, current.channels);
        spec.freq = SDL_max(spec.freq, current.freq);

        SDL_LogDebug(SDL_LOG_CATEGORY_AUDIO, "AUDIO: attempt to reopen %s device '%s' at higher spec! (%s,%d,%d => %s,%d,%d)", devtypestr, device->name, GetShortAudioFormatName(current.format), current.channels, current.freq, GetShortAudioFormatName(spec.format), spec.channels, spec.freq);
        ClosePhysicalAudioDevice(device);
        if (!OpenPhysicalAudioDevice(device, &spec)) {
            // no good, try to go back to our original spec...
            if (!OpenPhysicalAudioDevice(device, &current)) {
                // okay, _now_ we're in trouble. Report the device as disconnected, since we've just broken all the existing logical devices. :(
                // !!! FIXME: the logical devices need a thread to run the zombie implementation.
                SDL_AudioDeviceDisconnected(device);
                return false;
            }
        }

        // adjust all the attached audio streams to the new format, send format change events, etc.
        SDL_copyp(&spec, &device->spec);  // save off whatever we ended up with.
        SDL_copyp(&device->spec, &current);  // put it back to what it was so the next function call doesn't return immediately. The next call will reset it properly.
        SDL_AudioDeviceFormatChangedAlreadyLocked(device, &spec, device->sample_frames);  // if this fails, it's probably because we're out of memory and didn't send the events, but the device is _probably_ functional!

        SDL_LogDebug(SDL_LOG_CATEGORY_AUDIO, "AUDIO: %s device '%s' is now at spec (%s,%d,%d)", devtypestr, device->name, GetShortAudioFormatName(device->spec.format), device->spec.channels, device->spec.freq);

        return true;  // carry on with the reconfigured device!
    }

    while (device->active_gain_ops > 0) {
        SDL_WaitCondition(device->close_cond, device->lock);
    }

    SDL_copyp(&device->spec, &spec);  // this is what current_audio.impl.OpenDevice() will use for the requested format.  !!! FIXME: maybe we should move this to a param instead of changing state, though.

    // These start with the backend's implementation, but we might swap them out with zombie versions later.
    device->WaitDevice = current_audio.impl.WaitDevice;
    device->UnblockWaitDevice = current_audio.impl.UnblockWaitDevice;
    device->PlayDevice = current_audio.impl.PlayDevice;
    device->GetDeviceBuf = current_audio.impl.GetDeviceBuf;
    device->WaitRecordingDevice = current_audio.impl.WaitRecordingDevice;
    device->RecordDevice = current_audio.impl.RecordDevice;
    device->FlushRecording = current_audio.impl.FlushRecording;
    device->sample_frames = SDL_GetDefaultSampleFramesFromFreq(device->spec.freq);
    SDL_UpdatedAudioDeviceFormat(device);  // start this off sane.
    UpdateAudioWorkBufferSize(device);

    SDL_LogDebug(SDL_LOG_CATEGORY_AUDIO, "AUDIO: attempt to open %s device '%s' at spec (%s,%d,%d)", devtypestr, device->name, GetShortAudioFormatName(spec.format), spec.channels, spec.freq);

    device->currently_opened = true;  // mark this true even if impl.OpenDevice fails, so we know to clean up.
    if (!current_audio.impl.OpenDevice(device)) {
        SDL_LogDebug(SDL_LOG_CATEGORY_AUDIO, "AUDIO: open of %s device '%s' failed: %s", devtypestr, device->name, SDL_GetError());
        ClosePhysicalAudioDevice(device);  // clean up anything the backend left half-initialized.
        return false;
    }

    // some backends can only use the channel count of the hardware, no matter what we asked for.
    const int channels = device->spec.channels;
    if (!IsSupportedDeviceChannelCount(channels)) {
        SDL_LogDebug(SDL_LOG_CATEGORY_AUDIO, "AUDIO: open of %s device '%s' failed: it has %d channels", devtypestr, device->name, channels);
        ClosePhysicalAudioDevice(device);
        return SDL_SetError("Audio device has an unsupported number of channels (%d)", channels);
    }

    SDL_UpdatedAudioDeviceFormat(device);  // in case the backend changed things and forgot to call this.
    UpdateAudioWorkBufferSize(device);

    // Allocate a scratch audio buffer
    device->work_buffer = (Uint8 *)SDL_aligned_alloc(SDL_GetSIMDAlignment(), device->work_buffer_size);
    if (!device->work_buffer) {
        SDL_LogDebug(SDL_LOG_CATEGORY_AUDIO, "AUDIO: open of %s device '%s' failed: %s", devtypestr, device->name, SDL_GetError());
        ClosePhysicalAudioDevice(device);
        return false;
    }

    if (AudioDeviceNeedsMixBuffer(device)) {
        device->mix_buffer = (Uint8 *)SDL_aligned_alloc(SDL_GetSIMDAlignment(), device->work_buffer_size);
        if (!device->mix_buffer) {
            SDL_LogDebug(SDL_LOG_CATEGORY_AUDIO, "AUDIO: open of %s device '%s' failed: %s", devtypestr, device->name, SDL_GetError());
            ClosePhysicalAudioDevice(device);
            return false;
        }
    }

    // recording also goes through this buffer when a logical device has a gain, which can be set at any time.
    bool needs_postmix_buffer = device->recording;
    for (SDL_LogicalAudioDevice *logdev = device->logical_devices; logdev && !needs_postmix_buffer; logdev = logdev->next) {
        needs_postmix_buffer = (logdev->postmix != NULL);  // when reopening, there can be postmix callbacks already.
    }
    if (needs_postmix_buffer) {
        device->postmix_buffer = (float *)SDL_aligned_alloc(SDL_GetSIMDAlignment(), device->work_buffer_size);
        if (!device->postmix_buffer) {
            SDL_LogDebug(SDL_LOG_CATEGORY_AUDIO, "AUDIO: open of %s device '%s' failed: %s", devtypestr, device->name, SDL_GetError());
            ClosePhysicalAudioDevice(device);
            return false;
        }
    }

    // Start the audio thread if necessary
    if (!current_audio.impl.ProvidesOwnCallbackThread) {
        char threadname[64];
        SDL_GetAudioThreadName(device, threadname, sizeof (threadname));
        device->thread = SDL_CreateThread(device->recording ? RecordingAudioThread : PlaybackAudioThread, threadname, device);

        if (!device->thread) {
            SDL_LogDebug(SDL_LOG_CATEGORY_AUDIO, "AUDIO: open of %s device '%s' failed: %s", devtypestr, device->name, SDL_GetError());
            ClosePhysicalAudioDevice(device);
            return SDL_SetError("Couldn't create audio thread");
        }
    }

    // if we're reopening, the audio thread might use the streams that are bound already as soon as we drop the lock.
    UpdateAudioStreamFormatsPhysical(device);

    // drop the lock to do PostOpenDevice. SerializePhysicalDeviceClose makes other threads wait if they want to close or open the device now.
    device->post_opening = true;
    SDL_UnlockMutex(device->lock);
    const bool post_opened = current_audio.impl.PostOpenDevice(device);
    SDL_LockMutex(device->lock);
    device->post_opening = false;
    SDL_BroadcastCondition(device->close_cond);  // release anyone waiting in SerializePhysicalDeviceClose; they'll still block until we release device->lock, though.

    if (!post_opened) {
        SDL_LogDebug(SDL_LOG_CATEGORY_AUDIO, "AUDIO: post-open of %s device '%s' failed: %s", devtypestr, device->name, SDL_GetError());
        ClosePhysicalAudioDevice(device);  // clean up anything the backend left half-initialized.
        return false;
    }

    SDL_LogDebug(SDL_LOG_CATEGORY_AUDIO, "AUDIO: attempt to open %s device '%s' succeeded! Opened at spec (%s,%d,%d)", devtypestr, device->name, GetShortAudioFormatName(device->spec.format), device->spec.channels, device->spec.freq);

    return true;
}

SDL_AudioDeviceID SDL_OpenAudioDevice(SDL_AudioDeviceID devid, const SDL_AudioSpec *spec)
{
    if (!SDL_GetCurrentAudioDriver()) {
        SDL_SetError("Audio subsystem is not initialized");
        return 0;
    }

    bool wants_default = ((devid == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) || (devid == SDL_AUDIO_DEVICE_DEFAULT_RECORDING));

    // this will let you use a logical device to make a new logical device on the parent physical device. Could be useful?
    SDL_AudioDevice *device = NULL;
    while (true) {
        if (SDL_IsAudioDevicePhysical(devid)) {  // (this includes the default devices.)
            device = ObtainPhysicalAudioDeviceDefaultAllowed(devid);
        } else {
            SDL_LogicalAudioDevice *logdev = ObtainLogicalAudioDevice(devid, &device);
            if (logdev) {
                wants_default = logdev->opened_as_default;  // was the original logical device meant to be a default? Make this one, too.
            }
        }

        if (!device || !IsPhysicalDeviceBusy(device)) {
            break;
        }

        // this has to release the lock while it waits, and the default device might change until we get it back. So look again after that.
        SerializePhysicalDeviceClose(device);
        ReleaseAudioDevice(device);
    }

    SDL_AudioDeviceID result = 0;

    if (device) {
        SDL_LogicalAudioDevice *logdev = NULL;
        if (SDL_GetAtomicInt(&current_audio.shutting_down)) {  // this is an audio callback, and SDL_QuitAudio might have closed this device already.
            SDL_SetError("Audio subsystem is shutting down");
        } else if (!wants_default && SDL_GetAtomicInt(&device->zombie)) {
            // uhoh, this device is undead, and just waiting to be cleaned up. Refuse explicit opens.
            SDL_SetError("Device was already lost and can't accept new opens");
        } else if ((logdev = (SDL_LogicalAudioDevice *) SDL_calloc(1, sizeof (SDL_LogicalAudioDevice))) == NULL) {
            // SDL_calloc already called SDL_OutOfMemory
        } else if (!OpenPhysicalAudioDevice(device, spec)) {  // if this is the first thing using this physical device, open at the OS level if necessary...
            SDL_free(logdev);
        } else if (!wants_default && SDL_GetAtomicInt(&device->zombie)) {  // check again, opening the device released the lock.
            SDL_SetError("Device was already lost and can't accept new opens");
            SDL_free(logdev);
            CloseUnusedPhysicalAudioDevice(device);
        } else {
            SDL_SetAtomicInt(&logdev->paused, 0);
            logdev->instance_id = AssignAudioDeviceInstanceId(device->recording, /*islogical=*/true);
            logdev->physical_device = device;
            logdev->gain = 1.0f;
            logdev->opened_as_default = wants_default;

            SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
            const bool inserted = SDL_InsertIntoHashTable(current_audio.device_hash_logical, (const void *) (uintptr_t) logdev->instance_id, logdev, false);
            SDL_UnlockRWLock(current_audio.subsystem_rwlock);

            if (!inserted) {
                SDL_free(logdev);
                CloseUnusedPhysicalAudioDevice(device);
            } else {
                result = logdev->instance_id;
                RefPhysicalAudioDevice(device);  // unref'd on successful SDL_CloseAudioDevice
                logdev->next = device->logical_devices;
                if (device->logical_devices) {
                    device->logical_devices->prev = logdev;
                }
                device->logical_devices = logdev;
                UpdateAudioStreamFormatsPhysical(device);
            }
        }
        ReleaseAudioDevice(device);
    }

    return result;
}

static bool SetLogicalAudioDevicePauseState(SDL_AudioDeviceID devid, int value)
{
    SDL_AudioDevice *device = NULL;
    SDL_LogicalAudioDevice *logdev = ObtainLogicalAudioDevice(devid, &device);
    if (logdev) {
        SDL_SetAtomicInt(&logdev->paused, value);
    }
    ReleaseAudioDevice(device);
    return logdev ? true : false;  // ObtainLogicalAudioDevice will have set an error.
}

bool SDL_PauseAudioDevice(SDL_AudioDeviceID devid)
{
    return SetLogicalAudioDevicePauseState(devid, 1);
}

bool SDLCALL SDL_ResumeAudioDevice(SDL_AudioDeviceID devid)
{
    return SetLogicalAudioDevicePauseState(devid, 0);
}

bool SDL_AudioDevicePaused(SDL_AudioDeviceID devid)
{
    SDL_AudioDevice *device = NULL;
    SDL_LogicalAudioDevice *logdev = ObtainLogicalAudioDevice(devid, &device);
    bool result = false;
    if (logdev && SDL_GetAtomicInt(&logdev->paused)) {
        result = true;
    }
    ReleaseAudioDevice(device);
    return result;
}

float SDL_GetAudioDeviceGain(SDL_AudioDeviceID devid)
{
    if (!SDL_GetCurrentAudioDriver()) {
        SDL_SetError("Audio subsystem is not initialized");
        return -1.0f;
    }

    float result = -1.0f;
    SDL_AudioDevice *device = NULL;

    if (!SDL_IsAudioDeviceLogical(devid)) {
        if (!current_audio.impl.HasBackendVolumeControl) {
            SDL_Unsupported();
            return result;
        }
        device = ObtainPhysicalAudioDeviceDefaultAllowed(devid);
        if (device) {
            SerializePhysicalDeviceClose(device);
            device->active_gain_ops++;
            SDL_UnlockMutex(device->lock);
            const float backend_gain = current_audio.impl.GetDeviceGain(device);
            SDL_LockMutex(device->lock);
            if (--device->active_gain_ops == 0) {
                SDL_BroadcastCondition(device->close_cond);
            }
            if (backend_gain >= 0.0f && !SDL_isinf(backend_gain)) {
                result = backend_gain;
            }
        }
    } else {
        SDL_LogicalAudioDevice *logdev = ObtainLogicalAudioDevice(devid, &device);
        if (logdev) {
            result = logdev->gain;
        }
    }
    ReleaseAudioDevice(device);
    return result;
}

bool SDL_SetAudioDeviceGain(SDL_AudioDeviceID devid, float gain)
{
    CHECK_PARAM(!(gain >= 0.0f) || SDL_isinf(gain)) {  // rejects negative, NaN, and +Inf.
        return SDL_InvalidParamError("gain");
    }

    if (!SDL_GetCurrentAudioDriver()) {
        return SDL_SetError("Audio subsystem is not initialized");
    }

    bool result = false;
    SDL_AudioDevice *device = NULL;

    if (!SDL_IsAudioDeviceLogical(devid)) {
        if (!current_audio.impl.HasBackendVolumeControl) {
            return SDL_Unsupported();
        }
        device = ObtainPhysicalAudioDeviceDefaultAllowed(devid);
        if (device) {
            SerializePhysicalDeviceClose(device);
            device->active_gain_ops++;
            SDL_UnlockMutex(device->lock);
            result = current_audio.impl.SetDeviceGain(device, gain);
            SDL_LockMutex(device->lock);
            if (--device->active_gain_ops == 0) {
                SDL_BroadcastCondition(device->close_cond);
            }
        }
    } else {
        SDL_LogicalAudioDevice *logdev = ObtainLogicalAudioDevice(devid, &device);
        if (logdev) {
            logdev->gain = gain;
            UpdateAudioStreamFormatsPhysical(device);
            result = true;
        }
    }
    ReleaseAudioDevice(device);
    return result;
}

bool SDL_SetAudioPostmixCallback(SDL_AudioDeviceID devid, SDL_AudioPostmixCallback callback, void *userdata)
{
    SDL_AudioDevice *device = NULL;
    SDL_LogicalAudioDevice *logdev = ObtainLogicalAudioDevice(devid, &device);
    bool result = false;
    if (logdev) {
        result = true;
        if (callback && !device->postmix_buffer) {
            device->postmix_buffer = (float *)SDL_aligned_alloc(SDL_GetSIMDAlignment(), device->work_buffer_size);
            if (!device->postmix_buffer) {
                result = false;
            }
        }

        if (result) {
            logdev->postmix = callback;
            logdev->postmix_userdata = userdata;
        }

        UpdateAudioStreamFormatsPhysical(device);
    }
    ReleaseAudioDevice(device);
    return result;
}

static void UnlockAudioStreams(SDL_AudioStream * const *streams, int num_streams) SDL_NO_THREAD_SAFETY_ANALYSIS
{
    for (int i = 0; i < num_streams; i++) {
        if (streams[i]) {
            SDL_UnlockMutex(streams[i]->lock);
        }
    }
}

// Lock several streams. Some of them might be NULL, or in the array twice. This never waits for one of them while it holds another one, because
//  the thread that it waits for might need that one, for example to bind the same streams in a different order, or to read it in a callback.
static void LockAudioStreams(SDL_AudioStream * const *streams, int num_streams) SDL_NO_THREAD_SAFETY_ANALYSIS
{
    SDL_AudioStream *waited_for = NULL;
    int i = 0;
    while (i < num_streams) {
        SDL_AudioStream *stream = streams[i];
        if (!stream || SDL_TryLockMutex(stream->lock)) {
            i++;
        } else {
            UnlockAudioStreams(streams, i);
            if (waited_for) {
                SDL_UnlockMutex(waited_for->lock);
            }
            SDL_LockMutex(stream->lock);
            waited_for = stream;  // keep this one, and start again.
            i = 0;
        }
    }
    if (waited_for) {
        SDL_UnlockMutex(waited_for->lock);  // it was locked twice.
    }
}

bool SDL_BindAudioStreams(SDL_AudioDeviceID devid, SDL_AudioStream * const *streams, int num_streams)
{
    SDL_AudioDevice *device = NULL;
    SDL_LogicalAudioDevice *logdev = NULL;
    bool result = true;

    if (num_streams == 0) {
        return true;  // nothing to do
    }

    CHECK_PARAM(num_streams < 0) {
        return SDL_InvalidParamError("num_streams");
    }
    CHECK_PARAM(!streams) {
        return SDL_InvalidParamError("streams");
    }
    CHECK_PARAM(SDL_IsAudioDevicePhysical(devid)) {
        return SDL_SetError("Audio streams are bound to device ids from SDL_OpenAudioDevice, not raw physical devices");
    }

    logdev = ObtainLogicalAudioDevice(devid, &device);
    if (!logdev) {
        result = false;  // ObtainLogicalAudioDevice set the error string.
    } else if (logdev->simplified) {
        result = SDL_SetError("Cannot change stream bindings on device opened with SDL_OpenAudioDeviceStream");
    } else {
        // make sure start of list is sane.
        SDL_assert(!logdev->bound_streams || (logdev->bound_streams->prev_binding == NULL));

        // lock all the streams upfront, so we can verify they aren't bound elsewhere and add them all in one block, as this is intended to add everything or nothing.
        LockAudioStreams(streams, num_streams);
        for (int i = 0; i < num_streams; i++) {
            SDL_AudioStream *stream = streams[i];
            if (!stream) {
                SDL_SetError("Stream #%d is NULL", i);
                result = false;  // to pacify the static analyzer, that doesn't realize SDL_SetError() always returns false.
            } else {
                SDL_assert(stream->bound_device || (!stream->prev_binding && !stream->next_binding));
                if (stream->bound_device) {
                    result = SDL_SetError("Stream #%d is already bound to a device", i);
                } else if (stream->simplified) {  // You can get here if you closed the device instead of destroying the stream.
                    result = SDL_SetError("Cannot change binding on a stream created with SDL_OpenAudioDeviceStream");
                } else {
                    stream->bound_device = logdev;  // set this now, to notice if the same stream is in the array again.
                }
            }

            if (!result) {
                for (int j = 0; j < i; j++) {
                    streams[j]->bound_device = NULL;
                }
                UnlockAudioStreams(streams, num_streams);
                break;
            }
        }
    }

    if (result) {
        // Now that everything is verified, chain everything together.
        const bool recording = device->recording;
        for (int i = 0; i < num_streams; i++) {
            SDL_AudioStream *stream = streams[i];
            if (stream) {  // shouldn't be NULL, but just in case...
                // if the stream never had its non-device-end format set, just set it to the device end's format.
                if (recording && (stream->dst_spec.format == SDL_AUDIO_UNKNOWN)) {
                    SDL_copyp(&stream->dst_spec, &device->spec);
                } else if (!recording && (stream->src_spec.format == SDL_AUDIO_UNKNOWN)) {
                    SDL_copyp(&stream->src_spec, &device->spec);
                }

                stream->device_channels = 0;
                stream->prev_binding = NULL;
                stream->next_binding = logdev->bound_streams;
                if (logdev->bound_streams) {
                    logdev->bound_streams->prev_binding = stream;
                }
                logdev->bound_streams = stream;
                SDL_UnlockMutex(stream->lock);
            }
        }
    }

    UpdateAudioStreamFormatsPhysical(device);

    ReleaseAudioDevice(device);

    return result;
}

bool SDL_BindAudioStream(SDL_AudioDeviceID devid, SDL_AudioStream *stream)
{
    return SDL_BindAudioStreams(devid, &stream, 1);
}

// Find the logical device that this stream is bound to, but only if that is on `device`. You should hold the device's lock, and then such a binding can't change.
// This doesn't lock the stream, because another device's audio thread might be in a callback for it, and that callback might wait for `device`.
static SDL_LogicalAudioDevice *FindAudioStreamBinding(SDL_AudioDevice *device, SDL_AudioStream *stream)
{
    const void *bound_device = SDL_GetAtomicPointer((void **) &stream->bound_device);
    SDL_LogicalAudioDevice *logdev = device->logical_devices;
    while (logdev && (logdev != bound_device)) {
        logdev = logdev->next;
    }
    return logdev;
}

// If the stream is bound, this locks _the physical device_ that it is bound to, before returning.
static SDL_AudioDevice *ObtainBoundAudioDevice(SDL_AudioStream *stream)  // !!! FIXME: SDL_ACQUIRE
{
    /* to prevent deadlock when holding both locks, we _must_ lock the device first, and the stream second, as that is the order the audio thread will do it.
       But this means we have an unlikely, pathological case where a stream could change its binding between when we lookup its bound device and when we lock everything,
       or its logical device could be closed or move to a new default device, so we double-check here. */
    while (true) {
        SDL_AudioDevice *device = NULL;

        SDL_LockMutex(stream->lock);
        if (stream->bound_device) {  // this pointer is only good while we hold the stream lock.
            SDL_LockRWLockForReading(current_audio.subsystem_rwlock);
            device = stream->bound_device->physical_device;
            RefPhysicalAudioDevice(device);
            SDL_UnlockRWLock(current_audio.subsystem_rwlock);
        }
        SDL_UnlockMutex(stream->lock);

        if (!device) {
            return NULL;
        }

        SDL_LockMutex(device->lock);
        if (FindAudioStreamBinding(device, stream)) {
            return device;  // the binding didn't change in the small window where it could, so we're good.
        }
        ReleaseAudioDevice(device);  // it changed bindings! Try again.
    }
}

// !!! FIXME: this and BindAudioStreams are mutex nightmares.  :/
void SDL_UnbindAudioStreams(SDL_AudioStream * const *streams, int num_streams)
{
    if (num_streams <= 0 || !streams) {
        return; // nothing to do
    }

    // Go through this one physical device at a time, so we never wait for a device while we have another one locked. Other threads might want them in a different order.
    for (int i = 0; i < num_streams; i++) {
        SDL_AudioDevice *device = streams[i] ? ObtainBoundAudioDevice(streams[i]) : NULL;
        if (!device) {
            continue;  // nothing to do, it's a NULL stream or it isn't bound (anymore).
        }

        // the audio thread can't run while we have the device locked, so everything on this device stops at the same time.
        for (int j = i; j < num_streams; j++) {
            SDL_AudioStream *stream = streams[j];
            SDL_LogicalAudioDevice *logdev = stream ? FindAudioStreamBinding(device, stream) : NULL;
            // don't allow unbinding from "simplified" devices (opened with SDL_OpenAudioDeviceStream). Just ignore them.
            if (logdev && !logdev->simplified) {
                SDL_LockMutex(stream->lock);
                if (logdev->bound_streams == stream) {
                    SDL_assert(!stream->prev_binding);
                    logdev->bound_streams = stream->next_binding;
                }
                if (stream->prev_binding) {
                    stream->prev_binding->next_binding = stream->next_binding;
                }
                if (stream->next_binding) {
                    stream->next_binding->prev_binding = stream->prev_binding;
                }
                if (logdev->next_stream == stream) {
                    logdev->next_stream = stream->next_binding;
                }
                stream->prev_binding = stream->next_binding = NULL;
                stream->bound_device = NULL;
                SDL_UnlockMutex(stream->lock);
            }
        }

        UpdateAudioStreamFormatsPhysical(device);
        ReleaseAudioDevice(device);
    }
}

void SDL_UnbindAudioStream(SDL_AudioStream *stream)
{
    SDL_UnbindAudioStreams(&stream, 1);
}

SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream *stream)
{
    SDL_AudioDeviceID result = 0;

    CHECK_PARAM(!stream) {
        SDL_InvalidParamError("stream");
        return 0;
    }

    SDL_LockMutex(stream->lock);
    if (stream->bound_device) {
        result = stream->bound_device->instance_id;
    } else {
        SDL_SetError("Audio stream not bound to an audio device");
    }
    SDL_UnlockMutex(stream->lock);

    return result;
}

SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID devid, const SDL_AudioSpec *spec, SDL_AudioStreamCallback callback, void *userdata)
{
    SDL_AudioDeviceID logdevid = SDL_OpenAudioDevice(devid, spec);
    if (!logdevid) {
        return NULL;  // error string should already be set.
    }

    bool failed = false;
    SDL_AudioStream *stream = NULL;
    SDL_AudioDevice *device = NULL;
    SDL_LogicalAudioDevice *logdev = ObtainLogicalAudioDevice(logdevid, &device);
    if (!logdev) { // this shouldn't happen, but just in case.
        failed = true;
    } else {
        SDL_SetAtomicInt(&logdev->paused, 1);   // start the device paused, to match SDL2.

        SDL_assert(device != NULL);
        const bool recording = device->recording;

        // if the app didn't request a format _at all_, just make a stream that does no conversion; they can query for it later.
        SDL_AudioSpec tmpspec;
        if (!spec) {
            SDL_copyp(&tmpspec, &device->spec);
            spec = &tmpspec;
        }

        if (recording) {
            stream = SDL_CreateAudioStream(&device->spec, spec);
        } else {
            stream = SDL_CreateAudioStream(spec, &device->spec);
        }

        if (!stream) {
            failed = true;
        } else {
            // don't do all the complicated validation and locking of SDL_BindAudioStream just to set a few fields here.
            logdev->bound_streams = stream;
            logdev->simplified = true;  // forbid further binding changes on this logical device.

            stream->bound_device = logdev;
            stream->simplified = true;  // so we know to close the audio device when this is destroyed.

            UpdateAudioStreamFormatsPhysical(device);

            if (callback) {
                bool rc;
                if (recording) {
                    rc = SDL_SetAudioStreamPutCallback(stream, callback, userdata);
                } else {
                    rc = SDL_SetAudioStreamGetCallback(stream, callback, userdata);
                }
                SDL_assert(rc);  // should only fail if stream==NULL atm.
            }
        }
    }

    ReleaseAudioDevice(device);

    if (failed) {
        SDL_DestroyAudioStream(stream);
        SDL_CloseAudioDevice(logdevid);
        stream = NULL;
    }

    return stream;
}

bool SDL_PauseAudioStreamDevice(SDL_AudioStream *stream)
{
    SDL_AudioDeviceID devid = SDL_GetAudioStreamDevice(stream);
    if (!devid) {
        return false;
    }

    return SDL_PauseAudioDevice(devid);
}

bool SDL_ResumeAudioStreamDevice(SDL_AudioStream *stream)
{
    SDL_AudioDeviceID devid = SDL_GetAudioStreamDevice(stream);
    if (!devid) {
        return false;
    }

    return SDL_ResumeAudioDevice(devid);
}

bool SDL_AudioStreamDevicePaused(SDL_AudioStream *stream)
{
    SDL_AudioDeviceID devid = SDL_GetAudioStreamDevice(stream);
    if (!devid) {
        return false;
    }

    return SDL_AudioDevicePaused(devid);
}

#if SDL_BYTEORDER == SDL_LIL_ENDIAN
#define NATIVE(type) SDL_AUDIO_##type##LE
#define SWAPPED(type) SDL_AUDIO_##type##BE
#else
#define NATIVE(type) SDL_AUDIO_##type##BE
#define SWAPPED(type) SDL_AUDIO_##type##LE
#endif

#define NUM_FORMATS 8
// always favor Float32 in native byte order, since we're probably going to convert to that for processing anyhow.
static const SDL_AudioFormat format_list[NUM_FORMATS][NUM_FORMATS + 1] = {
    { SDL_AUDIO_U8, NATIVE(F32),  SWAPPED(F32), SDL_AUDIO_S8, NATIVE(S16),  SWAPPED(S16), NATIVE(S32),  SWAPPED(S32), SDL_AUDIO_UNKNOWN },
    { SDL_AUDIO_S8, NATIVE(F32),  SWAPPED(F32), SDL_AUDIO_U8, NATIVE(S16),  SWAPPED(S16), NATIVE(S32),  SWAPPED(S32), SDL_AUDIO_UNKNOWN },
    { NATIVE(S16),  NATIVE(F32),  SWAPPED(F32), SWAPPED(S16), NATIVE(S32),  SWAPPED(S32), SDL_AUDIO_U8, SDL_AUDIO_S8, SDL_AUDIO_UNKNOWN },
    { SWAPPED(S16), NATIVE(F32),  SWAPPED(F32), NATIVE(S16),  SWAPPED(S32), NATIVE(S32),  SDL_AUDIO_U8, SDL_AUDIO_S8, SDL_AUDIO_UNKNOWN },
    { NATIVE(S32),  NATIVE(F32),  SWAPPED(F32), SWAPPED(S32), NATIVE(S16),  SWAPPED(S16), SDL_AUDIO_U8, SDL_AUDIO_S8, SDL_AUDIO_UNKNOWN },
    { SWAPPED(S32), NATIVE(F32),  SWAPPED(F32), NATIVE(S32),  SWAPPED(S16), NATIVE(S16),  SDL_AUDIO_U8, SDL_AUDIO_S8, SDL_AUDIO_UNKNOWN },
    { NATIVE(F32),  SWAPPED(F32), NATIVE(S32),  SWAPPED(S32), NATIVE(S16),  SWAPPED(S16), SDL_AUDIO_U8, SDL_AUDIO_S8, SDL_AUDIO_UNKNOWN },
    { SWAPPED(F32), NATIVE(F32),  SWAPPED(S32), NATIVE(S32),  SWAPPED(S16), NATIVE(S16),  SDL_AUDIO_U8, SDL_AUDIO_S8, SDL_AUDIO_UNKNOWN },
};

#undef NATIVE
#undef SWAPPED

const SDL_AudioFormat *SDL_ClosestAudioFormats(SDL_AudioFormat format)
{
    for (int i = 0; i < NUM_FORMATS; i++) {
        if (format_list[i][0] == format) {
            return &format_list[i][0];
        }
    }
    return &format_list[0][NUM_FORMATS]; // not found; return what looks like a list with only a zero in it.
}

const char *SDL_GetAudioFormatName(SDL_AudioFormat format)
{
    switch (format) {
#define CASE(X) \
    case X: return #X;
    CASE(SDL_AUDIO_U8)
    CASE(SDL_AUDIO_S8)
    CASE(SDL_AUDIO_S16LE)
    CASE(SDL_AUDIO_S16BE)
    CASE(SDL_AUDIO_S32LE)
    CASE(SDL_AUDIO_S32BE)
    CASE(SDL_AUDIO_F32LE)
    CASE(SDL_AUDIO_F32BE)
#undef CASE
    default:
        return "SDL_AUDIO_UNKNOWN";
    }
}

int SDL_GetSilenceValueForFormat(SDL_AudioFormat format)
{
    return (format == SDL_AUDIO_U8) ? 0x80 : 0x00;
}

// called internally by backends when the system default device changes.
void SDL_DefaultAudioDeviceChanged(SDL_AudioDevice *new_default_device)
{
    if (!new_default_device) {  // !!! FIXME: what should we do in this case? Maybe all devices are lost, so there _isn't_ a default?
        return;  // uhoh.
    }

    const bool recording = new_default_device->recording;

    // change the official default over right away, so new opens will go to the new device.
    SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
    const SDL_AudioDeviceID current_devid = recording ? current_audio.default_recording_device_id : current_audio.default_playback_device_id;
    // Default device gets an extra ref, so it lives until a new default replaces it, even if disconnected.
    const bool changed = (new_default_device->instance_id != current_devid) && RefFoundPhysicalAudioDevice(new_default_device);
    SDL_AudioDevice *current_default_device = NULL;
    if (changed) {
        // reference both devices until we're done here.
        RefPhysicalAudioDevice(new_default_device);
        SDL_FindInHashTable(current_audio.device_hash_physical, (const void *) (uintptr_t) current_devid, (const void **) &current_default_device);
        if (current_default_device) {
            RefPhysicalAudioDevice(current_default_device);
        }

        if (recording) {
            current_audio.default_recording_device_id = new_default_device->instance_id;
        } else {
            current_audio.default_playback_device_id = new_default_device->instance_id;
        }
    }
    SDL_UnlockRWLock(current_audio.subsystem_rwlock);

    if (!changed) {
        return;  // this is already the default, or it's gone since the backend has found it.
    }

    // Queue up events to push to the queue next time it pumps (presumably
    //  in a safer thread).
    // !!! FIXME: this duplicates some code we could probably refactor.
    SDL_PendingAudioDeviceEvent pending;
    pending.next = NULL;
    SDL_PendingAudioDeviceEvent *pending_tail = &pending;

    if (current_default_device) {
        // migrate any logical devices that were opened as a default to the new physical device...

        SDL_assert(current_default_device->recording == recording);

        LockPhysicalAudioDevicePair(new_default_device, current_default_device);  // if another thread is opening the old one right now, its new logical device has to migrate, too.

        // See if we have to open the new physical device, and if so, find the best audiospec for it.
        SDL_AudioSpec spec;
        bool needs_migration = false;
        SDL_zero(spec);

        for (SDL_LogicalAudioDevice *logdev = current_default_device->logical_devices; logdev; logdev = logdev->next) {
            if (logdev->opened_as_default) {
                needs_migration = true;
                for (SDL_AudioStream *stream = logdev->bound_streams; stream; stream = stream->next_binding) {
                    const SDL_AudioSpec *streamspec = recording ? &stream->dst_spec : &stream->src_spec;
                    if (SDL_AUDIO_BITSIZE(streamspec->format) > SDL_AUDIO_BITSIZE(spec.format)) {
                        spec.format = streamspec->format;
                    }
                    if (streamspec->channels > spec.channels) {
                        spec.channels = streamspec->channels;
                    }
                    if (streamspec->freq > spec.freq) {
                        spec.freq = streamspec->freq;
                    }
                }
            }
        }

        bool ready = !needs_migration;
        while (!ready) {
            // New default physical device not been opened yet? Open at the OS level...
            // This has to release the new device and lock it again. An audio callback might have it then, and want the old one, so we can't hold that.
            SDL_UnlockMutex(current_default_device->lock);
            needs_migration = OpenPhysicalAudioDevice(new_default_device, &spec);  // if this fails, uhoh, just leave everything on the old default, nothing to be done.
            SDL_UnlockMutex(new_default_device->lock);
            LockPhysicalAudioDevicePair(new_default_device, current_default_device);

            // do it again if another thread has used the new device in the meantime, and closed it.
            ready = !needs_migration || new_default_device->currently_opened || SDL_GetAtomicInt(&new_default_device->zombie);
        }

        if (needs_migration) {
            // we don't currently report channel map changes, so we'll leave them as NULL for now.
            const bool spec_changed = !SDL_AudioSpecsEqual(&current_default_device->spec, &new_default_device->spec, NULL, NULL);
            SDL_LogicalAudioDevice *next = NULL;
            for (SDL_LogicalAudioDevice *logdev = current_default_device->logical_devices; logdev; logdev = next) {
                next = logdev->next;

                if (!logdev->opened_as_default) {
                    continue;  // not opened as a default, leave it on the current physical device.
                }

                // now migrate the logical device. Hold subsystem_rwlock so ObtainLogicalAudioDevice doesn't get a device in the middle of transition.
                SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
                if (logdev->next) {
                    logdev->next->prev = logdev->prev;
                }
                if (logdev->prev) {
                    logdev->prev->next = logdev->next;
                }
                if (current_default_device->logical_devices == logdev) {
                    current_default_device->logical_devices = logdev->next;
                }

                logdev->physical_device = new_default_device;
                logdev->prev = NULL;
                logdev->next = new_default_device->logical_devices;
                if (new_default_device->logical_devices) {
                    new_default_device->logical_devices->prev = logdev;
                }
                new_default_device->logical_devices = logdev;
                SDL_UnlockRWLock(current_audio.subsystem_rwlock);

                SDL_assert(SDL_GetAtomicInt(&current_default_device->refcount) > 1);  // we should hold at least one extra reference to this device, beyond logical devices, during this phase...
                RefPhysicalAudioDevice(new_default_device);
                UnrefPhysicalAudioDevice(current_default_device);

                if (logdev->postmix && !new_default_device->postmix_buffer) {
                    new_default_device->postmix_buffer = (float *)SDL_aligned_alloc(SDL_GetSIMDAlignment(), new_default_device->work_buffer_size);
                    if (!new_default_device->postmix_buffer) {
                        // OOM allocating postmix_buffer on new device: detach callback safely rather than dereferencing NULL
                        logdev->postmix = NULL;
                        logdev->postmix_userdata = NULL;
                    }
                }

                // Queue an event for each logical device we moved.
                if (spec_changed) {
                    SDL_PendingAudioDeviceEvent *p = (SDL_PendingAudioDeviceEvent *)SDL_malloc(sizeof(SDL_PendingAudioDeviceEvent));
                    if (p) { // if this failed, no event for you, but you have deeper problems anyhow.
                        p->type = SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED;
                        p->devid = logdev->instance_id;
                        p->next = NULL;
                        pending_tail->next = p;
                        pending_tail = p;
                    }
                }
            }

            UpdateAudioStreamFormatsPhysical(current_default_device);
            UpdateAudioStreamFormatsPhysical(new_default_device);

            CloseUnusedPhysicalAudioDevice(current_default_device);  // nothing left on the current physical device? Close it.
            CloseUnusedPhysicalAudioDevice(new_default_device);  // the logical devices might have been closed while we opened this.
        }

        ReleaseAudioDevice(current_default_device);
        SDL_UnlockMutex(new_default_device->lock);

        // Default device gets an extra ref, so it lives until a new default replaces it, even if disconnected.
        UnrefPhysicalAudioDevice(current_default_device);  // (despite the name, it's no longer current at this point)
    }

    UnrefPhysicalAudioDevice(new_default_device);

    if (pending.next) {
        SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
        SDL_assert(current_audio.pending_events_tail != NULL);
        SDL_assert(current_audio.pending_events_tail->next == NULL);
        current_audio.pending_events_tail->next = pending.next;
        current_audio.pending_events_tail = pending_tail;
        SDL_UnlockRWLock(current_audio.subsystem_rwlock);
    }
}

bool SDL_AudioDeviceFormatChangedAlreadyLocked(SDL_AudioDevice *device, const SDL_AudioSpec *newspec, int new_sample_frames)
{
    const int orig_work_buffer_size = device->work_buffer_size;

    // we don't currently have any place where channel maps change from under you, but we can check that if necessary later.
    if (SDL_AudioSpecsEqual(&device->spec, newspec, NULL, NULL) && (new_sample_frames == device->sample_frames)) {
        return true;  // we're already in that format.
    }

    if (!IsSupportedDeviceChannelCount(newspec->channels)) {
        return SDL_SetError("Audio device has an unsupported number of channels (%d)", newspec->channels);
    }

    const int new_frame_size = SDL_AUDIO_FRAMESIZE(*newspec);
    if (new_sample_frames <= 0 || new_frame_size <= 0 ||
        (Uint64)new_sample_frames > ((Uint64)SDL_MAX_SINT32 / (Uint64)SDL_max((size_t)new_frame_size, sizeof(float) * (size_t)newspec->channels))) {
        return SDL_SetError("Audio device format size overflow");
    }

    const int new_buffer_size = new_sample_frames * new_frame_size;
    const int new_f32_size = (int)((size_t)new_sample_frames * sizeof(float) * (size_t)newspec->channels);
    const int new_work_buffer_size = SDL_max(new_buffer_size, new_f32_size);
    const bool reallocate_work_buffer = (new_work_buffer_size > orig_work_buffer_size);
    const bool need_mix_buffer = device->recording || (newspec->format != SDL_AUDIO_F32);
    const size_t simd_align = SDL_GetSIMDAlignment();

    /* Pre-allocate replacement buffers before mutating device state or freeing existing buffers
     * so OOM leaves the device's existing buffers intact (preventing NULL deref in zombie threads). */
    Uint8 *new_work_buffer = NULL;
    float *new_postmix_buffer = NULL;
    Uint8 *new_mix_buffer = NULL;
    bool kill_device = false;

    if (reallocate_work_buffer) {
        if (device->work_buffer) {
            new_work_buffer = (Uint8 *)SDL_aligned_alloc(simd_align, new_work_buffer_size);
            if (!new_work_buffer) {
                kill_device = true;
            }
        }
        if (!kill_device && device->postmix_buffer) {
            new_postmix_buffer = (float *)SDL_aligned_alloc(simd_align, new_work_buffer_size);
            if (!new_postmix_buffer) {
                kill_device = true;
            }
        }
    }

    if (!kill_device && need_mix_buffer && device->work_buffer && (reallocate_work_buffer || !device->mix_buffer)) {
        new_mix_buffer = (Uint8 *)SDL_aligned_alloc(simd_align, new_work_buffer_size);
        if (!new_mix_buffer) {
            kill_device = true;
        }
    }

    if (kill_device) {
        SDL_aligned_free(new_work_buffer);
        SDL_aligned_free(new_postmix_buffer);
        SDL_aligned_free(new_mix_buffer);
    } else {
        SDL_copyp(&device->spec, newspec);
        UpdateAudioStreamFormatsPhysical(device);

        device->sample_frames = new_sample_frames;
        SDL_UpdatedAudioDeviceFormat(device);
        UpdateAudioWorkBufferSize(device);

        if (new_work_buffer) {
            SDL_aligned_free(device->work_buffer);
            device->work_buffer = new_work_buffer;
        }
        if (new_postmix_buffer) {
            SDL_aligned_free(device->postmix_buffer);
            device->postmix_buffer = new_postmix_buffer;
        }
        if (!need_mix_buffer) {
            SDL_aligned_free(device->mix_buffer);
            device->mix_buffer = NULL;
        } else if (new_mix_buffer) {
            SDL_aligned_free(device->mix_buffer);
            device->mix_buffer = new_mix_buffer;
        }
    }

    // Post an event for the physical device, and each logical device on this physical device.
    if (!kill_device) {
        // Queue up events to push to the queue next time it pumps (presumably
        //  in a safer thread).
        // !!! FIXME: this duplicates some code we could probably refactor.
        SDL_PendingAudioDeviceEvent pending;
        pending.next = NULL;
        SDL_PendingAudioDeviceEvent *pending_tail = &pending;

        SDL_PendingAudioDeviceEvent *p;

        p = (SDL_PendingAudioDeviceEvent *)SDL_malloc(sizeof(SDL_PendingAudioDeviceEvent));
        if (p) { // if this failed, no event for you, but you have deeper problems anyhow.
            p->type = SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED;
            p->devid = device->instance_id;
            p->next = NULL;
            pending_tail->next = p;
            pending_tail = p;
        }

        for (SDL_LogicalAudioDevice *logdev = device->logical_devices; logdev; logdev = logdev->next) {
            p = (SDL_PendingAudioDeviceEvent *)SDL_malloc(sizeof(SDL_PendingAudioDeviceEvent));
            if (p) { // if this failed, no event for you, but you have deeper problems anyhow.
                p->type = SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED;
                p->devid = logdev->instance_id;
                p->next = NULL;
                pending_tail->next = p;
                pending_tail = p;
            }
        }

        if (pending.next) {
            SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
            SDL_assert(current_audio.pending_events_tail != NULL);
            SDL_assert(current_audio.pending_events_tail->next == NULL);
            current_audio.pending_events_tail->next = pending.next;
            current_audio.pending_events_tail = pending_tail;
            SDL_UnlockRWLock(current_audio.subsystem_rwlock);
        }
    }

    if (kill_device) {
        return false;
    }
    return true;
}

bool SDL_AudioDeviceFormatChanged(SDL_AudioDevice *device, const SDL_AudioSpec *newspec, int new_sample_frames)
{
    ObtainPhysicalAudioDeviceObj(device);
    const bool result = SDL_AudioDeviceFormatChangedAlreadyLocked(device, newspec, new_sample_frames);
    ReleaseAudioDevice(device);
    return result;
}

// This is an internal function, so SDL_PumpEvents() can check for pending audio device events.
// ("UpdateSubsystem" is the same naming that the other things that hook into PumpEvents use.)
void SDL_UpdateAudio(void)
{
    SDL_LockRWLockForReading(current_audio.subsystem_rwlock);
    SDL_PendingAudioDeviceEvent *pending_events = current_audio.pending_events.next;
    SDL_UnlockRWLock(current_audio.subsystem_rwlock);

    if (!pending_events) {
        return;  // nothing to do, check next time.
    }

    // okay, let's take this whole list of events so we can dump the lock, and new ones can queue up for a later update.
    SDL_LockRWLockForWriting(current_audio.subsystem_rwlock);
    pending_events = current_audio.pending_events.next;  // in case this changed...
    current_audio.pending_events.next = NULL;
    current_audio.pending_events_tail = &current_audio.pending_events;
    SDL_UnlockRWLock(current_audio.subsystem_rwlock);

    SDL_PendingAudioDeviceEvent *pending_next = NULL;
    for (SDL_PendingAudioDeviceEvent *i = pending_events; i; i = pending_next) {
        pending_next = i->next;
        if (SDL_EventEnabled(i->type)) {
            SDL_Event event;
            SDL_zero(event);
            event.type = i->type;
            event.adevice.which = (Uint32) i->devid;
            event.adevice.recording = SDL_IsAudioDeviceRecording(i->devid);  // bit #0 of devid is set for playback devices and unset for recording.
            SDL_PushEvent(&event);
        }
        SDL_free(i);
    }
}

