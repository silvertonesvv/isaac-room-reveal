#define DirectInput8Create Sys_DirectInput8Create
#include <windows.h>
#include <psapi.h>
#include <cstdint>
#include <cstring>
#include <cstdarg>
#include <cstdio>
#undef DirectInput8Create

static void DebugLog(const char* fmt, ...)
{
    char buffer[2048]{};
    va_list args;
    va_start(args, fmt);
    vsnprintf(
        buffer,
        sizeof(buffer),
        fmt,
        args
    );
    va_end(args);
    char logPath[MAX_PATH]{};
    DWORD len = GetTempPathA(
        MAX_PATH,
        logPath
    );
    if (len > 0 && len < MAX_PATH)
    {
        const char filename[] =
            "isaac_dinput8.log";
        if (len + sizeof(filename) <= MAX_PATH)
        {
            memcpy(
                logPath + len,
                filename,
                sizeof(filename)
            );
        }
    }
    else
    {
        strcpy_s(
            logPath,
            "C:\\isaac_dinput8.log"
        );
    }
    HANDLE file = CreateFileA(
        logPath,
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (file != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        WriteFile(
            file,
            buffer,
            (DWORD)strlen(buffer),
            &written,
            nullptr
        );
        const char newline[] = "\r\n";
        WriteFile(
            file,
            newline,
            2,
            &written,
            nullptr
        );
        CloseHandle(file);
    }
    OutputDebugStringA(buffer);
    OutputDebugStringA("\r\n");
}

void* p_DirectInput8Create = nullptr;
HMODULE originalDinput = nullptr;

extern "C"
__declspec(dllexport)
__attribute__((naked))
void DirectInput8Create()
{
    __asm__ __volatile__(
        "jmp *%0"
        :
        : "m"(p_DirectInput8Create)
    );
}

bool LoadOriginalDLL()
{
    char path[MAX_PATH]{};
    DWORD len =
        GetSystemDirectoryA(
            path,
            MAX_PATH
        );
    if (len == 0 ||
        len >= MAX_PATH)
    {
        DebugLog(
            "ERROR: GetSystemDirectoryA failed"
        );
        return false;
    }
    const char suffix[] =
        "\\dinput8.dll";
    if (len + sizeof(suffix) > MAX_PATH)
    {
        return false;
    }
    memcpy(
        path + len,
        suffix,
        sizeof(suffix)
    );
    DebugLog(
        "Loading original dinput8: %s",
        path
    );
    originalDinput =
        LoadLibraryA(path);
    if (!originalDinput)
    {
        DebugLog(
            "ERROR: LoadLibraryA failed: %lu",
            GetLastError()
        );
        return false;
    }
    p_DirectInput8Create =
        reinterpret_cast<void*>(
            GetProcAddress(
                originalDinput,
                "DirectInput8Create"
            )
        );
    if (!p_DirectInput8Create)
    {
        DebugLog(
            "ERROR: DirectInput8Create not found"
        );
        return false;
    }
    DebugLog(
        "Original dinput8 loaded at %08lX",
        (unsigned long)(
            uintptr_t(originalDinput)
        )
    );
    DebugLog(
        "Original DirectInput8Create = %08lX",
        (unsigned long)(
            uintptr_t(p_DirectInput8Create)
        )
    );
    return true;
}

struct RoomDescriptor
{
    char pad_00[0x3C];
    int32_t DisplayFlags;
};

uintptr_t levelHookAddr = 0;
void* levelTrampoline = nullptr;
typedef RoomDescriptor* (__attribute__((thiscall))
    *tGetRoom)(
        void* pThis,
        int32_t idx,
        int32_t dimension
    );

RoomDescriptor* __attribute__((thiscall))
Hooked_GetRoom(
    void* pThis,
    int32_t idx,
    int32_t dimension
)
{
    RoomDescriptor* room =
        reinterpret_cast<tGetRoom>(
            levelTrampoline
        )(
            pThis,
            idx,
            dimension
        );
    if (!room)
        return nullptr;
    int32_t before =
        room->DisplayFlags;

    room->DisplayFlags |= 1;
    static LONG loggedOnce = 0;
    if (InterlockedCompareExchange(
            &loggedOnce,
            1,
            0
        ) == 0)
    {
        DebugLog(
            "Hooked_GetRoom CALLED:"
            " this=%08lX"
            " idx=%ld"
            " dimension=%ld"
            " room=%08lX",
            (unsigned long)(
                uintptr_t(pThis)
            ),
            (long)idx,
            (long)dimension,
            (unsigned long)(
                uintptr_t(room)
            )
        );
        DebugLog(
            "DisplayFlags: %08lX -> %08lX",
            (unsigned long)before,
            (unsigned long)room->DisplayFlags
        );
    }
    return room;
}

uintptr_t FindPattern(
    const char* moduleName,
    const char* pattern,
    const char* mask
)
{
    MODULEINFO modInfo{};
    HMODULE hModule =
        GetModuleHandleA(
            moduleName
        );
    if (!hModule)
    {
        DebugLog(
            "ERROR: module %s not found",
            moduleName
        );
        return 0;
    }
    if (!GetModuleInformation(
            GetCurrentProcess(),
            hModule,
            &modInfo,
            sizeof(modInfo)
        ))
    {
        DebugLog(
            "ERROR: GetModuleInformation failed"
        );
        return 0;
    }
    uintptr_t base =
        reinterpret_cast<uintptr_t>(
            modInfo.lpBaseOfDll
        );
    uintptr_t size =
        static_cast<uintptr_t>(
            modInfo.SizeOfImage
        );
    size_t patternLength =
        strlen(mask);
    if (patternLength == 0 ||
        patternLength > size)
    {
        return 0;
    }
    for (uintptr_t i = 0;
         i <= size - patternLength;
         ++i)
    {
        bool found = true;
        for (size_t j = 0;
             j < patternLength;
             ++j)
        {
            if (
                mask[j] != '?' &&
                pattern[j] !=
                    *reinterpret_cast<const char*>(
                        base + i + j
                    )
            )
            {
                found = false;
                break;
            }
        }
        if (found)
            return base + i;
    }
    return 0;
}

bool CreateTrampoline(
    uintptr_t target,
    size_t stolenBytes,
    void** trampolineOut
)
{
    if (!trampolineOut ||
        stolenBytes < 5)
    {
        return false;
    }
    const size_t size =
        stolenBytes + 5;
    void* trampoline =
        VirtualAlloc(
            nullptr,
            size,
            MEM_COMMIT | MEM_RESERVE,
            PAGE_EXECUTE_READWRITE
        );
    if (!trampoline)
    {
        DebugLog(
            "ERROR: VirtualAlloc failed: %lu",
            GetLastError()
        );
        return false;
    }
    memcpy(
        trampoline,
        reinterpret_cast<void*>(target),
        stolenBytes
    );
    uint8_t* code =
        reinterpret_cast<uint8_t*>(
            trampoline
        );
    code[stolenBytes] = 0xE9;
    int32_t relative =
        static_cast<int32_t>(
            (target + stolenBytes)
            -
            (
                reinterpret_cast<uintptr_t>(
                    trampoline
                )
                +
                stolenBytes
                +
                5
            )
        );
    *reinterpret_cast<int32_t*>(
        code + stolenBytes + 1
    ) = relative;
    FlushInstructionCache(
        GetCurrentProcess(),
        trampoline,
        size
    );
    *trampolineOut =
        trampoline;
    return true;
}

bool WriteJump(
    uintptr_t source,
    void* destination,
    size_t patchSize
)
{
    if (patchSize < 5 ||
        patchSize > 16)
    {
        return false;
    }
    DWORD oldProtect = 0;
    if (!VirtualProtect(
            reinterpret_cast<void*>(source),
            patchSize,
            PAGE_EXECUTE_READWRITE,
            &oldProtect
        ))
    {
        return false;
    }
    uint8_t patch[16]{};
    patch[0] = 0xE9;
    int32_t relative =
        static_cast<int32_t>(
            reinterpret_cast<uintptr_t>(
                destination
            )
            -
            (source + 5)
        );
    *reinterpret_cast<int32_t*>(
        patch + 1
    ) = relative;
    for (size_t i = 5;
         i < patchSize;
         ++i)
    {
        patch[i] = 0x90;
    }
    memcpy(
        reinterpret_cast<void*>(source),
        patch,
        patchSize
    );
    FlushInstructionCache(
        GetCurrentProcess(),
        reinterpret_cast<void*>(source),
        patchSize
    );
    DWORD dummy = 0;
    VirtualProtect(
        reinterpret_cast<void*>(source),
        patchSize,
        oldProtect,
        &dummy
    );
    return true;
}

DWORD WINAPI MainThread(LPVOID)
{
    DebugLog("");
    DebugLog("========================================");
    DebugLog("ISAAC dinput8 proxy START");
    DebugLog("========================================");
    if (!LoadOriginalDLL())
    {
        DebugLog(
            "FATAL: LoadOriginalDLL failed"
        );
        return 0;
    }
    Sleep(2000);
    if (!GetModuleHandleA("isaac-ng.exe"))
    {
        DebugLog(
            "FATAL: isaac-ng.exe not found"
        );
        return 0;
    }

    const char pattern[] =
        "\x55\x8b\xec"
        "\x6a\xff"
        "\x68\x00\x00\x00\x00"
        "\x64\xa1\x00\x00\x00\x00"
        "\x50"
        "\x56"
        "\x57"
        "\xa1\x00\x00\x00\x00"
        "\x33\xc5"
        "\x50"
        "\x8d\x45\x00"
        "\x64\xa3\x00\x00\x00\x00"
        "\x8b\xf1"
        "\x64\xa1";
    const char mask[] =
        "xxxxxx????xx????xxxx????xxxxx?xx????xxxx";
    DebugLog(
        "Searching Level::GetRoomByIdx..."
    );
    levelHookAddr =
        FindPattern(
            "isaac-ng.exe",
            pattern,
            mask
        );
    if (!levelHookAddr)
    {
        DebugLog(
            "ERROR: Level::GetRoomByIdx NOT FOUND"
        );
        return 0;
    }
    DebugLog(
        "Level::GetRoomByIdx = %08lX",
        (unsigned long)levelHookAddr
    );
    if (!CreateTrampoline(
            levelHookAddr,
            10,
            &levelTrampoline
        ))
    {
        DebugLog(
            "ERROR: trampoline creation failed"
        );
        return 0;
    }
    DebugLog(
        "Trampoline = %08lX",
        (unsigned long)(
            uintptr_t(levelTrampoline)
        )
    );
    if (!WriteJump(
            levelHookAddr,
            reinterpret_cast<void*>(
                Hooked_GetRoom
            ),
            10
        ))
    {
        DebugLog(
            "ERROR: JMP installation failed"
        );
        return 0;
    }
    DebugLog(
        "GetRoom JMP installed"
    );
    DebugLog(
        "========================================"
    );
    DebugLog(
        "Ready."
    );
    DebugLog(
        "No manual UpdateVisibility call."
    );
    DebugLog(
        "========================================"
    );

    return 0;
}

BOOL APIENTRY DllMain(
    HMODULE hModule,
    DWORD reason,
    LPVOID
)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(
            hModule
        );
        CreateThread(
            nullptr,
            0,
            MainThread,
            nullptr,
            0,
            nullptr
        );
    }
    return TRUE;
}