#include <catch2/catch_test_macros.hpp>
#include <LLUtils/PlatformUtility.h>
#include "../Support/AllocFailure.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <new>
#include <stdexcept>
#include <string>
#include <system_error>
#include <tuple>
#include <vector>
#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_LINUX
    #include <cstdio>
    #include <dlfcn.h>
    #include <pthread.h>
    #include <thread>
    #include <sys/wait.h>
    #include <unistd.h>

namespace
{
    enum class PthreadFailure
    {
        None,
        AttrInit,
        AttrSetStackSize,
        Create,
        Join
    };
    std::atomic<bool> failPopen{false};
    enum class DladdrMode
    {
        Real,
        Synthetic
    };
    std::atomic<DladdrMode> dladdrMode{DladdrMode::Real};
    std::atomic<bool> monitorPthreadCreate{false};
    std::atomic<PthreadFailure> pthreadFailure{PthreadFailure::None};
    std::atomic<unsigned> monitoredPthreadCreateCalls{0};
}  // namespace

#if defined(LLUTILS_TEST_GCOV)
extern "C" void __gcov_dump(void);
#endif

extern "C" FILE* __real_popen(const char* command, const char* type);
extern "C" FILE* __wrap_popen(const char* command, const char* type)
{
    if (failPopen.load())
    {
        errno = EMFILE;
        return nullptr;
    }
    return __real_popen(command, type);
}

extern "C" int __real_dladdr(const void* address, Dl_info* info);
extern "C" int __wrap_dladdr(const void* address, Dl_info* info)
{
    if (dladdrMode.load() == DladdrMode::Synthetic)
    {
        // Longer than libstdc++'s small-string buffer so enrichment assignments allocate.
        info->dli_fname = "libexample-long-module-name.so";
        info->dli_sname = "_Z3foov";
        info->dli_fbase = nullptr;
        info->dli_saddr = const_cast<void*>(address);
        return 1;
    }
    return __real_dladdr(address, info);
}

extern "C" int __real_pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                                     void* (*startRoutine)(void*), void* argument);
extern "C" int __real_pthread_attr_init(pthread_attr_t* attributes);
extern "C" int __real_pthread_attr_setstacksize(pthread_attr_t* attributes, std::size_t stackSize);
extern "C" int __real_pthread_join(pthread_t thread, void** result);
extern "C" int __wrap_pthread_attr_init(pthread_attr_t* attributes)
{
    if (pthreadFailure.load(std::memory_order_relaxed) == PthreadFailure::AttrInit)
        return ENOMEM;
    return __real_pthread_attr_init(attributes);
}
extern "C" int __wrap_pthread_attr_setstacksize(pthread_attr_t* attributes, std::size_t stackSize)
{
    if (pthreadFailure.load(std::memory_order_relaxed) == PthreadFailure::AttrSetStackSize)
        return EINVAL;
    return __real_pthread_attr_setstacksize(attributes, stackSize);
}
extern "C" int __wrap_pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                                     void* (*startRoutine)(void*), void* argument)
{
    if (monitorPthreadCreate.load(std::memory_order_relaxed))
    {
        monitoredPthreadCreateCalls.fetch_add(1, std::memory_order_relaxed);
        if (pthreadFailure.load(std::memory_order_relaxed) == PthreadFailure::Create)
            return EAGAIN;
    }
    return __real_pthread_create(thread, attributes, startRoutine, argument);
}
extern "C" int __wrap_pthread_join(pthread_t thread, void** result)
{
    const auto actualResult = __real_pthread_join(thread, result);
    if (actualResult == 0 && pthreadFailure.load(std::memory_order_relaxed) == PthreadFailure::Join)
        return EINVAL;
    return actualResult;
}

struct HelperFailureResult
{
    PthreadFailure failure{};
    int errorCode{};
    std::string errorMessage;
    unsigned helperCreateCalls{};
};

void* CaptureWithInjectedHelperFailure(void* context)
{
    auto& result = *static_cast<HelperFailureResult*>(context);
    monitoredPthreadCreateCalls.store(0, std::memory_order_relaxed);
    monitorPthreadCreate.store(true, std::memory_order_relaxed);
    pthreadFailure.store(result.failure, std::memory_order_relaxed);
    try
    {
        static_cast<void>(LLUtils::PlatformUtility::GetCallStack(0));
    }
    catch (const std::system_error& error)
    {
        result.errorCode    = error.code().value();
        result.errorMessage = error.what();
    }
    catch (...)
    {
        result.errorCode = -1;
    }
    pthreadFailure.store(PthreadFailure::None, std::memory_order_relaxed);
    monitorPthreadCreate.store(false, std::memory_order_relaxed);
    result.helperCreateCalls = monitoredPthreadCreateCalls.load(std::memory_order_relaxed);
    return nullptr;
}

HelperFailureResult RunInjectedHelperFailure(PthreadFailure failure)
{
    HelperFailureResult result{failure};
    pthread_attr_t attributes{};
    if (pthread_attr_init(&attributes) != 0 || pthread_attr_setstacksize(&attributes, 128 * 1024) != 0)
        return result;

    pthread_t worker{};
    const auto createError = pthread_create(&worker, &attributes, CaptureWithInjectedHelperFailure, &result);
    pthread_attr_destroy(&attributes);
    if (createError == 0)
        pthread_join(worker, nullptr);
    else
        result.errorCode = createError;
    return result;
}
#endif

#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_WIN32
#include <Windows.h>
#endif

namespace
{
    using namespace LLUtils;
}  // namespace

TEST_CASE("PlatformUtility GetCurrentThreadId returns nonzero", "[utilities][platform]")
{
    REQUIRE(PlatformUtility::GetCurrentThreadId() != 0);
}

TEST_CASE("PlatformUtility GetCallStack captures frames and honors skip", "[utilities][platform]")
{
    const auto stack0 = PlatformUtility::GetCallStack(0);
    REQUIRE_FALSE(stack0.empty());

    const auto stack64 = PlatformUtility::GetCallStack(64);
    REQUIRE(stack64.empty());

    REQUIRE(stack0.size() >= 2);
    const auto stack1 = PlatformUtility::GetCallStack(1);
    REQUIRE(stack1.size() == stack0.size() - 1);

    const auto stackNegative = PlatformUtility::GetCallStack(-1);
    REQUIRE(stackNegative.size() == stack0.size());
}

#if defined(LLUTILS_ENABLE_DEBUG_SYMBOLS) && LLUTILS_ENABLE_DEBUG_SYMBOLS == 1
TEST_CASE("PlatformUtility GetCallStack enriches frame symbols", "[utilities][platform]")
{
    const auto stack = PlatformUtility::GetCallStack(0);
    REQUIRE_FALSE(stack.empty());
    REQUIRE(std::any_of(stack.begin(), stack.end(), [](const PlatformUtility::StackTraceEntry& entry) {
        return !entry.moduleName.empty() || !entry.name.empty();
    }));
}
#endif

#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_LINUX && defined(LLUTILS_ENABLE_LINUX_SOURCE_INFO) &&                  \
    LLUTILS_ENABLE_LINUX_SOURCE_INFO == 1
namespace
{
    #if defined(__GNUC__) || defined(__clang__)
        __attribute__((noinline))
    #endif
    PlatformUtility::StackTrace CaptureStackForSourceLocationTest()
    {
        return PlatformUtility::GetCallStack(0);
    }

    bool HasTestSourceLocation(const PlatformUtility::StackTrace& stack)
    {
        return std::any_of(stack.begin(), stack.end(), [](const auto& entry) {
            return entry.sourceFileName.find("TestPlatformUtility.cpp") != native_string_type::npos && entry.line != 0;
        });
    }

    struct StackCaptureResult
    {
        std::size_t stackSize{};
        unsigned helperCreateCalls{};
        bool hasSourceLocation{};
        int error{};
    };

    void* CaptureOnCurrentStack(void* context)
    {
        auto& result = *static_cast<StackCaptureResult*>(context);
        pthread_attr_t currentAttributes{};
        result.error = pthread_getattr_np(pthread_self(), &currentAttributes);
        if (result.error != 0)
            return nullptr;
        result.error = pthread_attr_getstacksize(&currentAttributes, &result.stackSize);
        pthread_attr_destroy(&currentAttributes);
        if (result.error != 0)
            return nullptr;

        monitoredPthreadCreateCalls.store(0, std::memory_order_relaxed);
        monitorPthreadCreate.store(true, std::memory_order_relaxed);
        try
        {
            const auto stack = PlatformUtility::GetCallStack(0);
            result.hasSourceLocation = HasTestSourceLocation(stack);
        }
        catch (...)
        {
            result.error = -1;
        }
        monitorPthreadCreate.store(false, std::memory_order_relaxed);
        result.helperCreateCalls = monitoredPthreadCreateCalls.load(std::memory_order_relaxed);
        return nullptr;
    }

    StackCaptureResult CaptureWithStackSize(std::size_t stackSize)
    {
        StackCaptureResult result;
        pthread_attr_t attributes{};
        result.error = pthread_attr_init(&attributes);
        if (result.error != 0)
            return result;
        result.error = pthread_attr_setstacksize(&attributes, stackSize);
        if (result.error != 0)
        {
            pthread_attr_destroy(&attributes);
            return result;
        }

        pthread_t worker{};
        result.error = pthread_create(&worker, &attributes, CaptureOnCurrentStack, &result);
        pthread_attr_destroy(&attributes);
        if (result.error == 0)
            result.error = pthread_join(worker, nullptr);
        return result;
    }
}  // namespace

TEST_CASE("PlatformUtility GetCallStack resolves Linux source file and line", "[utilities][platform]")
{
    const auto stack = CaptureStackForSourceLocationTest();
    CHECK(HasTestSourceLocation(stack));
}

TEST_CASE("PlatformUtility GetCallStack uses caller headroom when it is sufficient", "[utilities][platform]")
{
    const auto result = CaptureWithStackSize(1024 * 1024);
    REQUIRE(result.error == 0);
    CHECK(result.stackSize >= 1024 * 1024);
#if defined(__x86_64__) || defined(__aarch64__)
    CHECK(result.helperCreateCalls == 0);
#else
    CHECK(result.helperCreateCalls == 1);
#endif
    CHECK(result.hasSourceLocation);
}

TEST_CASE("PlatformUtility GetCallStack uses a helper when caller headroom is too small", "[utilities][platform]")
{
    const auto result = CaptureWithStackSize(128 * 1024);
    REQUIRE(result.error == 0);
    CHECK(result.helperCreateCalls == 1);
    CHECK(result.hasSourceLocation);
}

TEST_CASE("PlatformUtility GetCallStack reports helper setup and creation failures", "[utilities][platform]")
{
    const std::array failures{
        std::tuple{PthreadFailure::AttrInit, ENOMEM, "pthread_attr_init failed for DWARF lookup"},
        std::tuple{PthreadFailure::AttrSetStackSize, EINVAL, "pthread_attr_setstacksize failed for DWARF lookup"},
        std::tuple{PthreadFailure::Create, EAGAIN, "pthread_create failed for DWARF lookup"}};
    for (const auto& [failure, expectedCode, expectedMessage] : failures)
    {
        const auto result = RunInjectedHelperFailure(failure);
        CHECK(result.errorCode == expectedCode);
        CHECK(result.errorMessage.find(expectedMessage) != std::string::npos);
        CHECK(result.errorMessage.find("262144 bytes") != std::string::npos);
        CHECK(result.helperCreateCalls == (failure == PthreadFailure::Create ? 1 : 0));
    }
}

TEST_CASE("PlatformUtility GetCallStack terminates if helper join fails", "[utilities][platform]")
{
    const auto child = fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        std::set_terminate([]() noexcept {
#if defined(LLUTILS_TEST_GCOV)
            // terminate() ends the child before normal gcov shutdown can persist this invariant branch.
            __gcov_dump();
#endif
            _exit(104);
        });
        HelperFailureResult result{PthreadFailure::Join};
        pthread_attr_t attributes{};
        if (pthread_attr_init(&attributes) != 0 || pthread_attr_setstacksize(&attributes, 128 * 1024) != 0)
            _exit(101);
        pthread_t worker{};
        const auto createError = pthread_create(&worker, &attributes, CaptureWithInjectedHelperFailure, &result);
        pthread_attr_destroy(&attributes);
        if (createError != 0)
            _exit(102);
        pthread_join(worker, nullptr);
        _exit(103);
    }

    int status{};
    REQUIRE(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 104);
}
#endif

TEST_CASE("PlatformUtility GetExePath points to an existing file", "[utilities][platform]")
{
    const auto exePath = PlatformUtility::GetExePath();
    REQUIRE_FALSE(exePath.empty());
    REQUIRE(std::filesystem::exists(exePath));
}

TEST_CASE("PlatformUtility GetExeFolder points to an existing directory", "[utilities][platform]")
{
    const auto exeFolder = PlatformUtility::GetExeFolder();
    REQUIRE_FALSE(exeFolder.empty());
    REQUIRE(std::filesystem::exists(exeFolder));
    REQUIRE(std::filesystem::path(exeFolder) ==
            std::filesystem::path(PlatformUtility::GetExePath()).parent_path());
}

TEST_CASE("PlatformUtility nanosleep does not throw", "[utilities][platform]")
{
    REQUIRE_NOTHROW(PlatformUtility::nanosleep(0));
    REQUIRE_NOTHROW(PlatformUtility::nanosleep(1'000'000));
}

TEST_CASE("PlatformUtility nanosleep sleeps at least one second for ns >= 1e9", "[utilities][platform]")
{
    using namespace std::chrono;
    const auto start = steady_clock::now();
    PlatformUtility::nanosleep(1'100'000'000);
    REQUIRE(duration_cast<milliseconds>(steady_clock::now() - start) >= milliseconds(1000));
}

TEST_CASE("PlatformUtility GetLastErrorAsString is empty with no error", "[utilities][platform]")
{
#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_LINUX
    REQUIRE(PlatformUtility::GetLastErrorAsString<>().empty());
#else
    REQUIRE_NOTHROW(PlatformUtility::GetLastErrorAsString<>());
#endif
}

TEST_CASE("PlatformUtility GetCPUCoresInfo reports nonzero cores", "[utilities][platform]")
{
#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_WIN32
    const auto info = PlatformUtility::GetCPUCoresInfo();
    REQUIRE(info.physicalCores > 0);
    REQUIRE(info.logicalCores > 0);
#else
    try
    {
        const auto info = PlatformUtility::GetCPUCoresInfo();
        REQUIRE(info.physicalCores > 0);
        REQUIRE(info.logicalCores > 0);
    }
    catch (const std::runtime_error&)
    {
        WARN("lscpu not installed or popen failed; install lscpu to enable GetCPUCoresInfo test");
    }
    catch (const std::invalid_argument&)
    {
        WARN("lscpu output empty; install lscpu to enable GetCPUCoresInfo test");
    }
#endif
}

TEST_CASE("PlatformUtility GetOSVersion is Win32-only", "[utilities][platform]")
{
#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_WIN32
    const auto version = PlatformUtility::GetOSVersion();
    REQUIRE(version.major > 0);
    REQUIRE(version.build > 0);
#else
    REQUIRE_THROWS_AS(PlatformUtility::GetOSVersion(), std::runtime_error);
#endif
}

TEST_CASE("PlatformUtility GetAppDataFolder is Win32-only", "[utilities][platform]")
{
#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_WIN32
    const auto appData = PlatformUtility::GetAppDataFolder();
    REQUIRE_FALSE(appData.empty());
#else
    REQUIRE_THROWS_AS(PlatformUtility::GetAppDataFolder(), std::logic_error);
#endif
}

#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_WIN32
TEST_CASE("PlatformUtility GetModulePath nullptr returns empty", "[utilities][platform]")
{
    REQUIRE(PlatformUtility::GetModulePath(nullptr).empty());
}

TEST_CASE("PlatformUtility GetDllPath points to an existing file", "[utilities][platform]")
{
    const auto dllPath = PlatformUtility::GetDllPath();
    REQUIRE_FALSE(dllPath.empty());
    REQUIRE(std::filesystem::exists(dllPath));
}

TEST_CASE("PlatformUtility GetDllFolder points to an existing directory", "[utilities][platform]")
{
    const auto dllFolder = PlatformUtility::GetDllFolder();
    REQUIRE_FALSE(dllFolder.empty());
    REQUIRE(std::filesystem::exists(dllFolder));
    REQUIRE(std::filesystem::path(dllFolder) ==
            std::filesystem::path(PlatformUtility::GetDllPath()).parent_path());
}
#endif

#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_WIN32
TEST_CASE("PlatformUtility CreateDIB single pass writes pixel bytes contiguously", "[utilities][platform]")
{
    constexpr uint32_t width = 2, height = 2, bpp = 32, rowPitch = 8;
    std::uint8_t source[16] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                               0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10};
    const auto dib = PlatformUtility::CreateDIB(width, height, bpp, rowPitch,
                                                reinterpret_cast<const std::byte*>(source));
    REQUIRE(dib.size() == sizeof(BITMAPINFOHEADER) + 16);
    const auto* header = reinterpret_cast<const BITMAPINFOHEADER*>(dib.data());
    REQUIRE(header->biSize == sizeof(BITMAPINFOHEADER));
    REQUIRE(header->biWidth == static_cast<LONG>(width));
    REQUIRE(header->biHeight == static_cast<LONG>(height));
    REQUIRE(header->biPlanes == 1);
    REQUIRE(header->biBitCount == bpp);
    REQUIRE(header->biCompression == BI_RGB);
    for (size_t i = 0; i < 16; ++i)
        REQUIRE(dib.data()[sizeof(BITMAPINFOHEADER) + i] == static_cast<std::byte>(source[i]));
}

TEST_CASE("PlatformUtility CreateDIB multi pass writes each line at its stride offset", "[utilities][platform]")
{
    constexpr uint32_t width = 2, height = 2, bpp = 32, rowPitch = 16;
    std::uint8_t source[32] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                               0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
                               0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
                               0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f};
    const auto lineSize = LLUtils::Utility::Align(static_cast<uint32_t>(bpp * width),
                                                  static_cast<uint32_t>(sizeof(DWORD) * CHAR_BIT)) /
                          static_cast<uint32_t>(CHAR_BIT);
    const auto dib = PlatformUtility::CreateDIB(width, height, bpp, rowPitch,
                                                reinterpret_cast<const std::byte*>(source));
    REQUIRE(dib.size() == sizeof(BITMAPINFOHEADER) + 16);
    for (uint32_t y = 0; y < height; ++y)
    {
        for (size_t x = 0; x < lineSize; ++x)
        {
            REQUIRE(dib.data()[sizeof(BITMAPINFOHEADER) + y * lineSize + x] == static_cast<std::byte>(source[y * rowPitch + x]));
        }
    }
}
#endif

TEST_CASE("PlatformUtility GetLastErrorAsString formats a recorded error", "[utilities] [platform]")
{
#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_WIN32
    ::SetLastError(ERROR_FILE_NOT_FOUND);
    const auto wideMessage = PlatformUtility::GetLastErrorAsString<>();
    REQUIRE_FALSE(wideMessage.empty());

    const auto narrowMessage = PlatformUtility::GetLastErrorAsString<char>();
    REQUIRE_FALSE(narrowMessage.empty());

    ::SetLastError(0);
    REQUIRE(PlatformUtility::GetLastErrorAsString<>().empty());
#elif LLUTILS_PLATFORM == LLUTILS_PLATFORM_LINUX
    errno = ENOENT;
    REQUIRE(PlatformUtility::GetLastErrorAsString<>().empty());
#endif
}

#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_LINUX
TEST_CASE("PlatformUtility GetCPUCoresInfo throws when lscpu is unavailable via PATH", "[utilities] [platform]")
{
    const char* oldPath = std::getenv("PATH");
    const std::string savedPath = oldPath ? oldPath : "";
    REQUIRE(setenv("PATH", "", 1) == 0);
    REQUIRE_THROWS_AS(PlatformUtility::GetCPUCoresInfo(), std::invalid_argument);
    REQUIRE(setenv("PATH", savedPath.c_str(), 1) == 0);
}

TEST_CASE("PlatformUtility GetCPUCoresInfo parses piped lscpu output", "[utilities] [platform]")
{
    const auto directory = std::filesystem::temp_directory_path() / "llutils-fake-bin";
    std::error_code error;
    std::filesystem::remove_all(directory, error);
    REQUIRE(std::filesystem::create_directories(directory));
    const auto writeScript = [&](const char* name, const char* body) {
        const auto path = directory / name;
        FILE* file      = std::fopen(path.string().c_str(), "w");
        REQUIRE(file != nullptr);
        REQUIRE(std::fputs(body, file) >= 0);
        REQUIRE(std::fclose(file) == 0);
        std::filesystem::permissions(
            path,
            std::filesystem::perms::owner_all | std::filesystem::perms::group_read |
                std::filesystem::perms::group_exec | std::filesystem::perms::others_read |
                std::filesystem::perms::others_exec,
            std::filesystem::perm_options::replace);
    };
    writeScript("lscpu", "#!/bin/sh\necho 'Core(s) per socket: 4'\n");
    writeScript("grep", "#!/bin/sh\nprintf '4\\n'\n");
    const char* oldPath             = std::getenv("PATH");
    const std::string savedPath     = oldPath ? oldPath : "";
    REQUIRE(setenv("PATH", directory.string().c_str(), 1) == 0);
    const auto info = PlatformUtility::GetCPUCoresInfo();
    REQUIRE(setenv("PATH", savedPath.c_str(), 1) == 0);
    std::filesystem::remove_all(directory, error);
    CHECK(info.physicalCores == 4);
    CHECK(info.logicalCores > 0);
}
#endif

#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_WIN32
TEST_CASE("PlatformUtility GetModulePath for the executable module", "[utilities] [platform]")
{
    const auto modulePath = PlatformUtility::GetModulePath(::GetModuleHandle(nullptr));
    REQUIRE_FALSE(modulePath.empty());
    REQUIRE(std::filesystem::exists(modulePath));
    REQUIRE(modulePath == PlatformUtility::GetExePath());
}

TEST_CASE("PlatformUtility CreateDIB divVersion 5 uses BITMAPV5HEADER", "[utilities] [platform]")
{
    constexpr uint32_t width = 1, height = 1, bpp = 32, rowPitch = 4;
    const std::uint8_t source[4] = {0xde, 0xad, 0xbe, 0xef};
    const auto dib = PlatformUtility::CreateDIB<5>(width, height, bpp, rowPitch,
                                                   reinterpret_cast<const std::byte*>(source));
    REQUIRE(dib.size() == sizeof(BITMAPV5HEADER) + 4);
    const auto* header = reinterpret_cast<const BITMAPV5HEADER*>(dib.data());
    REQUIRE(header->bV5Size == sizeof(BITMAPV5HEADER));
    REQUIRE(header->bV5Width == static_cast<LONG>(width));
    REQUIRE(header->bV5Planes == 1);
    REQUIRE(header->bV5BitCount == bpp);
    for (size_t i = 0; i < 4; ++i)
        REQUIRE(dib.data()[sizeof(BITMAPV5HEADER) + i] == static_cast<std::byte>(source[i]));
}

TEST_CASE("PlatformUtility CreateDIB zero size produces header only", "[utilities] [platform]")
{
    const std::uint8_t source[4] = {0x01, 0x02, 0x03, 0x04};
    const auto dib = PlatformUtility::CreateDIB(0, 0, 32, 0, reinterpret_cast<const std::byte*>(source));
    REQUIRE(dib.size() == sizeof(BITMAPINFOHEADER));
    const auto* header = reinterpret_cast<const BITMAPINFOHEADER*>(dib.data());
    REQUIRE(header->biWidth == 0);
    REQUIRE(header->biHeight == 0);
}
#endif

#if LLUTILS_PLATFORM == LLUTILS_PLATFORM_LINUX
#if defined(LLUTILS_ENABLE_LINUX_SOURCE_INFO) && LLUTILS_ENABLE_LINUX_SOURCE_INFO == 1
TEST_CASE("PlatformUtility GetCallStack handles concurrent source lookups", "[utilities][platform]")
{
    constexpr uint32_t ThreadCount = 8;
    constexpr uint32_t CallsPerThread = 4;
    std::atomic<uint32_t> successfulCalls{};
    std::vector<std::thread> workers;
    workers.reserve(ThreadCount);
    for (uint32_t threadIndex = 0; threadIndex < ThreadCount; ++threadIndex)
    {
        workers.emplace_back([&] {
            for (uint32_t callIndex = 0; callIndex < CallsPerThread; ++callIndex)
            {
                if (!PlatformUtility::GetCallStack(0).empty())
                    successfulCalls.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (auto& worker : workers)
        worker.join();

    CHECK(successfulCalls.load(std::memory_order_relaxed) == ThreadCount * CallsPerThread);
}
#endif

TEST_CASE("PlatformUtility GetCPUCoresInfo propagates popen failure", "[utilities] [platform]")
{
    failPopen.store(true);
    const auto result = [&] {
        try
        {
            (void) PlatformUtility::GetCPUCoresInfo();
            return false;
        }
        catch (const std::runtime_error& error)
        {
            return std::string(error.what()).find("popen() failed") != std::string::npos;
        }
    }();
    failPopen.store(false);
    CHECK(result);
}

#if defined(LLUTILS_ENABLE_DEBUG_SYMBOLS) && LLUTILS_ENABLE_DEBUG_SYMBOLS == 1
TEST_CASE("PlatformUtility GetCallStack demangles dladdr symbols", "[utilities] [platform]")
{
    dladdrMode.store(DladdrMode::Synthetic);
    const auto stack = PlatformUtility::GetCallStack(0);
    dladdrMode.store(DladdrMode::Real);
    REQUIRE_FALSE(stack.empty());
    CHECK(stack.front().moduleName == "libexample-long-module-name.so");
    CHECK(stack.front().name == "foo()");
}
#endif

TEST_CASE("PlatformUtility GetCallStack survives enrichment allocation failures", "[utilities] [platform]")
{
    // glibc declares dladdr noexcept, so a throwing shim cannot reach the enrichment catch;
    // failing the moduleName assignment's allocation exercises the same boundary everywhere.
    dladdrMode.store(DladdrMode::Synthetic);
    bool degraded = false;
    for (long attempt = 0; attempt < 600 && !degraded; ++attempt)
    {
        try
        {
            LLUtils::TestSupport::AllocationFailureScope scope(attempt);
            const auto stack = PlatformUtility::GetCallStack(0);
            degraded         = std::any_of(stack.begin(), stack.end(), [](const PlatformUtility::StackTraceEntry& entry) {
                return entry.moduleName != "libexample-long-module-name.so";
            });
        }
        catch (const std::bad_alloc&)
        {
        }
    }
    dladdrMode.store(DladdrMode::Real);
    CHECK(degraded);
}
#endif
