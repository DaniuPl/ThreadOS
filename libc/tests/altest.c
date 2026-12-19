/* altest: OpenAL Soft on ThreadOS (t_openal)
 *
 * What a game asks of OpenAL - Minecraft through LWJGL asks the same -
 * with every answer printed for the test to read:
 *
 *   the default device, which is ThreadOS's sound stream
 *   (apps/openal/threados.cpp), mixing at the stream's 48 kHz;
 *   a device of a name there is none of, refused with ALC_INVALID_VALUE;
 *   the errors of AL calls made wrong, as alGetError reports them -
 *   OpenAL Soft raises each one as a C++ exception inside itself;
 *   a 1000 Hz tone recorded at 44.1 kHz, two seconds of it, played to
 *   its end: its offset moving while it plays, and its state STOPPED
 *   after. t_openal hears the tone in what QEMU's HDA played.
 */

#include <stdio.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include <AL/al.h>
#include <AL/alc.h>

#define RATE 44100
#define SECONDS 2
#define HERTZ 1000

static short tone[RATE * SECONDS];

static const char *al_error(ALenum e)
{
    switch (e) {
    case AL_NO_ERROR: return "AL_NO_ERROR";
    case AL_INVALID_NAME: return "AL_INVALID_NAME";
    case AL_INVALID_ENUM: return "AL_INVALID_ENUM";
    case AL_INVALID_VALUE: return "AL_INVALID_VALUE";
    case AL_INVALID_OPERATION: return "AL_INVALID_OPERATION";
    case AL_OUT_OF_MEMORY: return "AL_OUT_OF_MEMORY";
    }
    return "another error";
}

static void sleep_ms(long ms)
{
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&t, 0);
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);

    ALCdevice *none = alcOpenDevice("No Such Device");
    printf("altest: a device of another name: %s, %s\n", none ? "opened" : "refused",
           alcGetError(0) == ALC_INVALID_VALUE ? "ALC_INVALID_VALUE" : "another error");

    ALCdevice *dev = alcOpenDevice(0);
    if (!dev) {
        printf("altest: no device\n");
        return 1;
    }
    printf("altest: device %s\n", alcGetString(dev, ALC_ALL_DEVICES_SPECIFIER));
    printf("altest: the default %s\n",
           alcGetString(0, ALC_DEFAULT_ALL_DEVICES_SPECIFIER));
    ALCcontext *ctx = alcCreateContext(dev, 0);
    if (!ctx || !alcMakeContextCurrent(ctx)) {
        printf("altest: no context\n");
        return 1;
    }
    ALCint hz = 0;
    alcGetIntegerv(dev, ALC_FREQUENCY, 1, &hz);
    printf("altest: mixing at %d Hz\n", hz);
    printf("altest: %s, version %s\n", alGetString(AL_RENDERER), alGetString(AL_VERSION));

    ALuint src = 0, buf = 0;
    alGenSources(1, &src);
    alGenBuffers(1, &buf);

    ALint v = 0;
    alGetSourcei(src + 1000, AL_SOURCE_STATE, &v);
    printf("altest: a source that is not there: %s\n", al_error(alGetError()));
    alSourcei(src, 0x7777, 1);
    printf("altest: a property sources have not: %s\n", al_error(alGetError()));
    alBufferData(buf, AL_FORMAT_MONO16, tone, 3, RATE);
    printf("altest: half a sample of data: %s\n", al_error(alGetError()));

    for (int i = 0; i < RATE * SECONDS; i++)
        tone[i] = (short)(16000 * sin(2 * M_PI * HERTZ * i / (double)RATE));
    alBufferData(buf, AL_FORMAT_MONO16, tone, sizeof tone, RATE);
    alSourcei(src, AL_BUFFER, (ALint)buf);
    printf("altest: the tone in a buffer: %s\n", al_error(alGetError()));
    alDeleteBuffers(1, &buf);
    printf("altest: deleting the buffer a source holds: %s\n", al_error(alGetError()));

    alSourcePlay(src);
    ALint state = 0, at = 0, moved = 0, last = -1;
    for (int t = 0; t < 600; t++) {
        alGetSourcei(src, AL_SOURCE_STATE, &state);
        alGetSourcei(src, AL_SAMPLE_OFFSET, &at);
        if (state != AL_PLAYING)
            break;
        if (at > last && last >= 0)
            moved++;
        last = at;
        sleep_ms(20);
    }
    printf("altest: %s, the offset moved %s\n",
           state == AL_STOPPED ? "played to the end" : "did not stop",
           moved >= 20 ? "while it played" : "too little");
    printf("altest: errors left: %s\n", al_error(alGetError()));

    alDeleteSources(1, &src);
    alDeleteBuffers(1, &buf);
    alcMakeContextCurrent(0);
    alcDestroyContext(ctx);
    printf("altest: closed: %s\n", alcCloseDevice(dev) ? "yes" : "no");
    return 0;
}
