#if defined(LLUTILS_STACK_USAGE_BENCHMARK_BASELINE)
    // The baseline runs the same stack walk and symbol enrichment without DWARF source lookup.
    #undef LLUTILS_ENABLE_LINUX_SOURCE_INFO
#endif

// Build both utilities_stack_usage_baseline and utilities_stack_usage_benchmark, redirect each to CSV,
// then compare them with CompareStackUsage.py. Run from the same build/configuration for both targets.
#include <LLUtils/PlatformUtility.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <exception>
#include <pthread.h>

#if !defined(__linux__) || !(defined(__x86_64__) || defined(__aarch64__))
    #error This stack watermark benchmark currently supports Linux x86-64 and AArch64.
#endif

namespace
{
    using namespace LLUtils;

    constexpr std::size_t StackSize  = 2 * 1024 * 1024;
    constexpr std::size_t StackGap   = 256;
    constexpr unsigned Repetitions   = 5;
    constexpr unsigned MaximumDepth = 64;
    constexpr std::array<std::size_t, 4> FrameSizes{256, 1024, 4096, 16384};
    constexpr std::array<unsigned, 7> Depths{0, 1, 2, 4, 8, 16, 32};
    constexpr unsigned FinalDepth = MaximumDepth;

    constexpr unsigned char Watermark = 0xA5;

    struct Measurement
    {
        std::size_t configuredStack{};
        std::size_t highWaterBytes{};
        std::size_t capturedFrames{};
        bool resolvedSource{};
        int error{};
    };

    struct WorkerContext
    {
        std::size_t frameBytes{};
        unsigned depth{};
        Measurement measurement{};
    };

    #if defined(__GNUC__) || defined(__clang__)
        __attribute__((always_inline))
    #endif
    inline std::uintptr_t ReadStackPointer() noexcept
    {
        std::uintptr_t stackPointer{};
#if defined(__x86_64__)
        asm volatile("mov %%rsp, %0" : "=r"(stackPointer));
#else
        asm volatile("mov %0, sp" : "=r"(stackPointer));
#endif
        return stackPointer;
    }

    template<std::size_t FrameBytes>
    #if defined(__GNUC__) || defined(__clang__)
        __attribute__((noinline))
    #endif
    void CaptureAtDepth(unsigned remainingDepth, Measurement& measurement)
    {
        if (remainingDepth == 0)
        {
            const auto trace             = PlatformUtility::GetCallStack(0);
            measurement.capturedFrames   = trace.size();
            measurement.resolvedSource  = std::any_of(trace.begin(), trace.end(), [](const auto& entry) {
                return entry.sourceFileName.find("BenchmarkStackUsage.cpp") != native_string_type::npos &&
                       entry.line != 0;
            });
            return;
        }

        volatile unsigned char frame[FrameBytes];
        // Touch every byte so optimized builds cannot shrink the synthetic frame to sparse stores.
        for (std::size_t index = 0; index < FrameBytes; ++index)
            frame[index] = static_cast<unsigned char>(remainingDepth + index);
        CaptureAtDepth<FrameBytes>(remainingDepth - 1, measurement);
        if (frame[0] == 0xFF)
            measurement.error = -1;
    }

    template<std::size_t FrameBytes>
    void Capture(WorkerContext& context)
    {
        CaptureAtDepth<FrameBytes>(context.depth, context.measurement);
    }

    void* RunWorker(void* argument)
    {
        auto& context = *static_cast<WorkerContext*>(argument);
        pthread_attr_t attributes{};
        context.measurement.error = pthread_getattr_np(pthread_self(), &attributes);
        if (context.measurement.error != 0)
            return nullptr;

        void* stackBase{};
        std::size_t stackBytes{};
        context.measurement.error = pthread_attr_getstack(&attributes, &stackBase, &stackBytes);
        const auto stackSizeError = pthread_attr_getstacksize(&attributes, &context.measurement.configuredStack);
        pthread_attr_destroy(&attributes);
        if (context.measurement.error != 0)
            return nullptr;
        if (stackSizeError != 0)
        {
            context.measurement.error = stackSizeError;
            return nullptr;
        }

        // Read the real stack pointer before touching unused stack memory. The gap keeps the
        // watermark writes away from this function's live frame and ABI scratch area.
        const auto stackPointer = ReadStackPointer();
        const auto lowerBound   = reinterpret_cast<std::uintptr_t>(stackBase);
        if (stackPointer <= lowerBound + StackGap || stackPointer > lowerBound + stackBytes)
        {
            context.measurement.error = -2;
            return nullptr;
        }

        auto* watermarkBegin = static_cast<volatile unsigned char*>(stackBase);
        auto* watermarkEnd   = reinterpret_cast<volatile unsigned char*>(stackPointer - StackGap);
        for (auto* address = watermarkBegin; address < watermarkEnd; ++address)
            *address = Watermark;

        switch (context.frameBytes)
        {
            case 256: Capture<256>(context); break;
            case 1024: Capture<1024>(context); break;
            case 4096: Capture<4096>(context); break;
            case 16384: Capture<16384>(context); break;
            default: context.measurement.error = -3; return nullptr;
        }

        if (context.measurement.error != 0)
            return nullptr;

        auto* firstTouched = watermarkEnd;
        for (auto* address = watermarkBegin; address < watermarkEnd; ++address)
        {
            if (*address != Watermark)
            {
                firstTouched = address;
                break;
            }
        }
        // The measurement includes StackGap, making it conservative by a small fixed amount. The
        // paired baseline isolates DWARF's incremental peak and cancels this fixed measurement offset.
        context.measurement.highWaterBytes = stackPointer - reinterpret_cast<std::uintptr_t>(firstTouched);
        return nullptr;
    }

    Measurement Measure(std::size_t frameBytes, unsigned depth)
    {
        WorkerContext context{frameBytes, depth, {}};
        pthread_attr_t attributes{};
        auto error = pthread_attr_init(&attributes);
        if (error != 0)
        {
            context.measurement.error = error;
            return context.measurement;
        }
        error = pthread_attr_setstacksize(&attributes, StackSize);
        if (error != 0)
        {
            pthread_attr_destroy(&attributes);
            context.measurement.error = error;
            return context.measurement;
        }

        pthread_t worker{};
        error = pthread_create(&worker, &attributes, RunWorker, &context);
        pthread_attr_destroy(&attributes);
        if (error != 0)
        {
            context.measurement.error = error;
            return context.measurement;
        }
        error = pthread_join(worker, nullptr);
        if (error != 0)
        {
            std::fprintf(stderr, "pthread_join failed: %d\n", error);
            std::terminate();
        }
        return context.measurement;
    }

    void PrintGroup(std::size_t frameBytes, unsigned depth)
    {
        std::array<std::size_t, Repetitions> highWater{};
        Measurement last{};
        for (unsigned repeat = 0; repeat < Repetitions; ++repeat)
        {
            last = Measure(frameBytes, depth);
            if (last.error != 0)
            {
                std::fprintf(stderr, "stack measurement failed: %d\n", last.error);
                std::exit(EXIT_FAILURE);
            }
            highWater[repeat] = last.highWaterBytes;
        }
        std::sort(highWater.begin(), highWater.end());
        std::printf("%zu,%u,%u,%zu,%zu,%zu,%zu,%u,%zu\n", frameBytes, depth, Repetitions,
                    last.configuredStack, highWater[Repetitions / 2], highWater.front(), highWater.back(),
                    static_cast<unsigned>(last.resolvedSource), last.capturedFrames);
    }
}  // namespace

int main()
{
#if defined(LLUTILS_STACK_USAGE_BENCHMARK_BASELINE)
    constexpr const char* mode = "without-source-info";
#else
    constexpr const char* mode = "with-source-info";
#endif
    std::printf("# mode=%s compiler=%s pointer_bytes=%zu stack_bytes=%zu\n", mode, __VERSION__, sizeof(void*),
                StackSize);
    std::puts("frame_bytes,recursive_depth,repetitions,configured_stack,median_high_water,min_high_water,max_high_water,source_resolved,captured_frames");

    for (const auto frameBytes : FrameSizes)
    {
        for (const auto depth : Depths)
            PrintGroup(frameBytes, depth);
        PrintGroup(frameBytes, FinalDepth);
    }
    return 0;
}
