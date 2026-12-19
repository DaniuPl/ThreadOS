/* OpenAL Soft on ThreadOS: the sound out (apps/openal)
 *
 * Where a Linux system has PulseAudio or ALSA, ThreadOS has one call,
 * SYS64_SND_STREAM: begin, a block of frames, end - sixteen-bit stereo
 * at 48 kHz, which the PC's HDA and the phone's virtio-sound both play
 * (apps/webkit/media/gstthreadossink.c is the same for GStreamer). A
 * write waits until there is room for the block, and that is what sets
 * the mixer's pace: its thread renders a block and hands it over, as
 * the OSS backend does with write().
 *
 * One program plays at a time. A program that finds another one
 * playing - or a machine with nothing to play on - mixes on all the
 * same, paced by the clock: its sources go on playing and their
 * offsets move, as a game expects of them, and the stream is asked for
 * again before each block, so that the sound is heard from the first
 * block after the other program lets go.
 */

#include "config.h"

#include "threados.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "althrd_setname.h"
#include "core/device.h"
#include "core/helpers.h"
#include "core/logging.h"

#include "usys64.h"

namespace {

using namespace std::string_view_literals;

constexpr auto SampleRate = 48000u;
/* The most one write takes (the kernel's HDA_STREAM_MAX_FRAMES): 21
   milliseconds, and two of them queued at the most */
constexpr auto BlockFrames = 1024u;

constexpr auto StreamBegin = 0;
constexpr auto StreamWrite = 1;
constexpr auto StreamEnd = 2;

auto stream(int const op, void const *const frames, unsigned const n) -> std::int64_t
{
    return syscall64_3(SYS64_SND_STREAM, op,
        static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(frames)), n);
}

[[nodiscard]] constexpr auto GetDeviceName() noexcept { return "ThreadOS Sound"sv; }


struct ThreadOSPlayback final : BackendBase {
    explicit ThreadOSPlayback(gsl::not_null<DeviceBase*> const device) noexcept
        : BackendBase{device}
    { }
    ~ThreadOSPlayback() override;

    void mixerProc();

    void open(std::string_view name) override;
    auto reset() -> bool override;
    void start() override;
    void stop() override;

    std::vector<std::byte> mMixData;
    /* The stream is the mixer thread's while it runs, stop()'s after */
    bool mBegun{false};

    std::atomic<bool> mKillNow{true};
    std::thread mThread;
};

ThreadOSPlayback::~ThreadOSPlayback() = default;


void ThreadOSPlayback::mixerProc()
{
    SetRTPriority();
    althrd_setname(GetMixerThreadName());

    auto const frames = mDevice->mUpdateSize;
    auto const block = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::nanoseconds{std::chrono::seconds{frames}} / mDevice->mSampleRate);
    auto next = std::chrono::steady_clock::now();
    auto told = false;

    while(!mKillNow.load(std::memory_order_acquire)
        && mDevice->Connected.load(std::memory_order_acquire))
    {
        mDevice->renderSamples(mMixData.data(), frames, mDevice->channelsFromFmt());

        if(!mBegun)
        {
            mBegun = stream(StreamBegin, nullptr, 0) == 0;
            if(!mBegun && !told)
            {
                WARN("The sound is another program's, or there is none: mixing unheard");
                told = true;
            }
        }
        if(mBegun && stream(StreamWrite, mMixData.data(), frames) < 0)
        {
            /* Taken from this program - a Bluetooth headset gone, say:
               asked for again with the next block */
            WARN("The sound stream was lost");
            mBegun = false;
        }
        if(mBegun)
        {
            next = std::chrono::steady_clock::now();
            told = false;
            continue;
        }
        next += block;
        std::this_thread::sleep_until(next);
    }
}


void ThreadOSPlayback::open(std::string_view name)
{
    if(name.empty())
        name = GetDeviceName();
    else if(name != GetDeviceName())
        throw al::backend_exception{al::backend_error::NoDevice, "Device name \"{}\" not found",
            name};

    mDeviceName = name;
}

auto ThreadOSPlayback::reset() -> bool
{
    /* The one format there is; OpenAL Soft converts to it, and a
       program asking for surround gets it mixed down to two */
    mDevice->FmtChans = DevFmtStereo;
    mDevice->FmtType = DevFmtShort;
    mDevice->mAmbiOrder = 0;
    mDevice->mSampleRate = SampleRate;
    mDevice->mUpdateSize = BlockFrames;
    mDevice->mBufferSize = BlockFrames * 2;
    setDefaultWFXChannelOrder();

    mMixData.resize(std::size_t{mDevice->mUpdateSize} * mDevice->frameSizeFromFmt());
    return true;
}

void ThreadOSPlayback::start()
{
    mKillNow.store(false, std::memory_order_release);
    mThread = std::thread{&ThreadOSPlayback::mixerProc, this};
}

void ThreadOSPlayback::stop()
{
    if(mKillNow.exchange(true, std::memory_order_acq_rel) || !mThread.joinable())
        return;
    mThread.join();

    /* Ended, so that the last block does not go on sounding and another
       program may play */
    if(mBegun)
        stream(StreamEnd, nullptr, 0);
    mBegun = false;
}

} // namespace


auto ThreadOSBackendFactory::init() -> bool
{ return true; }

auto ThreadOSBackendFactory::querySupport(BackendType const type) -> bool
{ return type == BackendType::Playback; }

auto ThreadOSBackendFactory::enumerate(BackendType const type) -> std::vector<std::string>
{
    if(type == BackendType::Playback)
        return std::vector{std::string{GetDeviceName()}};
    return {};
}

auto ThreadOSBackendFactory::createBackend(gsl::not_null<DeviceBase*> const device,
    BackendType const type) -> BackendPtr
{
    if(type == BackendType::Playback)
        return BackendPtr{new ThreadOSPlayback{device}};
    return nullptr;
}

auto ThreadOSBackendFactory::getFactory() -> BackendFactory&
{
    static ThreadOSBackendFactory factory{};
    return factory;
}
