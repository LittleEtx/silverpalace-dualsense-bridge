// Lightweight native DualSense -> XInput bridge, loaded as a dsound.dll proxy.
// Reads DualSense/Edge HID input directly and intercepts the game's two XInput imports
// (XInputGetState / XInputSetState) in the main executable's import/delay-import tables.
// No external driver, service, or helper process is needed.
#include <windows.h>
#include <initguid.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <xinput.h>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdint>
#include <cstring>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "user32.lib")

// Forward every system DirectSound export to the renamed original DLL.
#pragma comment(linker, "/export:DirectSoundCaptureCreate=dsound_orig.DirectSoundCaptureCreate")
#pragma comment(linker, "/export:DirectSoundCaptureCreate8=dsound_orig.DirectSoundCaptureCreate8")
#pragma comment(linker, "/export:DirectSoundCaptureEnumerateA=dsound_orig.DirectSoundCaptureEnumerateA")
#pragma comment(linker, "/export:DirectSoundCaptureEnumerateW=dsound_orig.DirectSoundCaptureEnumerateW")
#pragma comment(linker, "/export:DirectSoundCreate=dsound_orig.DirectSoundCreate")
#pragma comment(linker, "/export:DirectSoundCreate8=dsound_orig.DirectSoundCreate8")
#pragma comment(linker, "/export:DirectSoundEnumerateA=dsound_orig.DirectSoundEnumerateA")
#pragma comment(linker, "/export:DirectSoundEnumerateW=dsound_orig.DirectSoundEnumerateW")
#pragma comment(linker, "/export:DirectSoundFullDuplexCreate=dsound_orig.DirectSoundFullDuplexCreate")
#pragma comment(linker, "/export:DllCanUnloadNow=dsound_orig.DllCanUnloadNow,PRIVATE")
#pragma comment(linker, "/export:DllGetClassObject=dsound_orig.DllGetClassObject,PRIVATE")
#pragma comment(linker, "/export:GetDeviceID=dsound_orig.GetDeviceID")

static const GUID GUID_HID_INTERFACE =
    { 0x4d1e55b2, 0xf16f, 0x11cf, { 0x88, 0xcb, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30 } };

using PfnXInputGetState = DWORD (WINAPI*)(DWORD, XINPUT_STATE*);
using PfnXInputSetState = DWORD (WINAPI*)(DWORD, XINPUT_VIBRATION*);

static PfnXInputGetState g_realGetState = nullptr;
static PfnXInputSetState g_realSetState = nullptr;

static SRWLOCK g_stateLock = SRWLOCK_INIT;
static XINPUT_GAMEPAD g_gamepad = {};
static std::atomic<uint32_t> g_packet = 0;
static std::atomic<bool> g_connected = false;
static std::atomic<bool> g_isUsb = false;
static std::atomic<bool> g_stop = false;

static HANDLE g_hid = INVALID_HANDLE_VALUE;
static SRWLOCK g_ioLock = SRWLOCK_INIT;
static std::atomic<BYTE> g_rumbleLeft = 0;
static std::atomic<BYTE> g_rumbleRight = 0;
static std::atomic<bool> g_canWrite = false;
static wchar_t g_engineIniPath[MAX_PATH * 2] = {};

static void LogLine(const char* format, ...)
{
    char message[1024] = {};
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message) - 1, format, args);
    va_end(args);

    SYSTEMTIME now;
    GetLocalTime(&now);
    char line[1280] = {};
    int n = snprintf(line, sizeof(line), "%04u-%02u-%02u %02u:%02u:%02u.%03u %s\r\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds,
        message);
    if (n <= 0)
        return;
    wchar_t logPath[MAX_PATH] = {};
    DWORD tempLen = GetTempPathW(MAX_PATH, logPath);
    if (tempLen == 0 || tempLen + 32 >= MAX_PATH)
        return;
    lstrcatW(logPath, L"SilverPalaceDualSense.log");
    HANDLE logFile = CreateFileW(
        logPath,
        FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (logFile != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        WriteFile(logFile, line, (DWORD)strlen(line), &written, nullptr);
        CloseHandle(logFile);
    }
}

static inline short StickX(BYTE v)
{
    int value = ((int)v - 128) * 256;
    if (value > 32767) value = 32767;
    if (value < -32768) value = -32768;
    return (short)value;
}

static inline short StickY(BYTE v)
{
    int value = (128 - (int)v) * 256;
    if (value > 32767) value = 32767;
    if (value < -32768) value = -32768;
    return (short)value;
}

static void ApplyRadialDeadzone(short& x, short& y, float deadzone)
{
    float fx = x / 32767.0f;
    float fy = y / 32767.0f;
    float magnitude = sqrtf(fx * fx + fy * fy);
    if (magnitude <= deadzone)
    {
        x = 0;
        y = 0;
        return;
    }
    float scaled = (magnitude - deadzone) / (1.0f - deadzone);
    if (scaled > 1.0f) scaled = 1.0f;
    fx = (fx / magnitude) * scaled;
    fy = (fy / magnitude) * scaled;
    x = (short)(fx * 32767.0f);
    y = (short)(fy * 32767.0f);
}

static void UpdateFromDualSenseReport(const BYTE* report, DWORD length)
{
    int offset = 0;
    if (report[0] == 0x31)
        offset = 2; // Bluetooth input report has a two-byte prefix
    else if (report[0] != 0x01)
        return;

    if (length < (DWORD)(offset + 12))
        return;

    XINPUT_GAMEPAD pad = {};

    BYTE face = report[8 + offset];
    if (face & 0x10) pad.wButtons |= XINPUT_GAMEPAD_X; // Square
    if (face & 0x20) pad.wButtons |= XINPUT_GAMEPAD_A; // Cross
    if (face & 0x40) pad.wButtons |= XINPUT_GAMEPAD_B; // Circle
    if (face & 0x80) pad.wButtons |= XINPUT_GAMEPAD_Y; // Triangle

    static const WORD dpadLut[9] = {
        XINPUT_GAMEPAD_DPAD_UP,
        XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_RIGHT,
        XINPUT_GAMEPAD_DPAD_RIGHT,
        XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_RIGHT,
        XINPUT_GAMEPAD_DPAD_DOWN,
        XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT,
        XINPUT_GAMEPAD_DPAD_LEFT,
        XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_LEFT,
        0
    };
    pad.wButtons |= dpadLut[face & 0x0F];

    BYTE misc = report[9 + offset];
    if (misc & 0x01) pad.wButtons |= XINPUT_GAMEPAD_LEFT_SHOULDER;
    if (misc & 0x02) pad.wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
    if (misc & 0x04) { /* L2 analog */ }
    if (misc & 0x08) { /* R2 analog */ }
    if (misc & 0x10) pad.wButtons |= XINPUT_GAMEPAD_BACK;   // Create/Share also maps to View
    if (misc & 0x20) pad.wButtons |= XINPUT_GAMEPAD_START;  // Options
    if (misc & 0x40) pad.wButtons |= XINPUT_GAMEPAD_LEFT_THUMB;
    if (misc & 0x80) pad.wButtons |= XINPUT_GAMEPAD_RIGHT_THUMB;

    BYTE system = report[10 + offset];
    if (system & 0x01) pad.wButtons |= 0x0400; // Guide / PS button (XInput reserved bit)
    if (system & 0x02) pad.wButtons |= XINPUT_GAMEPAD_BACK; // Touchpad click -> Xbox View

    BYTE lt = report[5 + offset];
    BYTE rt = report[6 + offset];
    pad.bLeftTrigger = lt < 4 ? 0 : lt;
    pad.bRightTrigger = rt < 4 ? 0 : rt;

    pad.sThumbLX = StickX(report[1 + offset]);
    pad.sThumbLY = StickY(report[2 + offset]);
    pad.sThumbRX = StickX(report[3 + offset]);
    pad.sThumbRY = StickY(report[4 + offset]);
    ApplyRadialDeadzone(pad.sThumbLX, pad.sThumbLY, 0.12f);
    ApplyRadialDeadzone(pad.sThumbRX, pad.sThumbRY, 0.12f);

    AcquireSRWLockExclusive(&g_stateLock);
    g_gamepad = pad;
    g_packet.fetch_add(1);
    ReleaseSRWLockExclusive(&g_stateLock);
}

static void SendUsbRumbleReport(BYTE leftMotor, BYTE rightMotor)
{
    if (!g_isUsb.load() || !g_canWrite.load())
        return;

    BYTE report[48] = {};
    report[0] = 0x02;   // USB output report id
    report[1] = 0x0F;   // allow motor + LED/effect settings
    report[2] = 0x55;   // apply lighting/rumble settings
    report[3] = rightMotor; // high-frequency / light motor
    report[4] = leftMotor;  // low-frequency / heavy motor
    report[45] = 0;     // lightbar R
    report[46] = 140;   // lightbar G
    report[47] = 255;   // lightbar B

    AcquireSRWLockExclusive(&g_ioLock);
    HANDLE h = g_hid;
    if (h != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        WriteFile(h, report, sizeof(report), &written, nullptr);
    }
    ReleaseSRWLockExclusive(&g_ioLock);
}

static void SendInitialUsbReport()
{
    if (!g_isUsb.load() || !g_canWrite.load())
        return;

    BYTE report[48] = {};
    report[0] = 0x02;
    report[1] = 0x0F;
    report[2] = 0x15; // initialize the controller's lightbar/LED state
    report[45] = 0;
    report[46] = 140;
    report[47] = 255;

    AcquireSRWLockExclusive(&g_ioLock);
    if (g_hid != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        WriteFile(g_hid, report, sizeof(report), &written, nullptr);
    }
    ReleaseSRWLockExclusive(&g_ioLock);
}

static HANDLE OpenDualSenseDevice(DWORD* inputLength, DWORD* outputLength, bool* isUsb, bool* canWrite)
{
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_HID_INTERFACE, nullptr, nullptr,
        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE)
        return INVALID_HANDLE_VALUE;

    SP_DEVICE_INTERFACE_DATA iface = {};
    iface.cbSize = sizeof(iface);

    for (DWORD index = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &GUID_HID_INTERFACE, index, &iface); ++index)
    {
        DWORD required = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &iface, nullptr, 0, &required, nullptr);
        if (required == 0)
            continue;

        BYTE* detailBuf = (BYTE*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, required);
        if (!detailBuf)
            break;
        SP_DEVICE_INTERFACE_DETAIL_DATA_W* detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)detailBuf;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, required, &required, nullptr))
        {
            HeapFree(GetProcessHeap(), 0, detailBuf);
            continue;
        }

        HANDLE h = CreateFileW(detail->DevicePath,
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, 0, nullptr);
        bool openedReadWrite = true;
        if (h == INVALID_HANDLE_VALUE)
        {
            // Some overlays/anti-cheat components may already hold the HID collection.
            // Input only is still enough for mapping; retry with a read-only handle.
            h = CreateFileW(detail->DevicePath,
                GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr, OPEN_EXISTING, 0, nullptr);
            openedReadWrite = false;
        }
        HeapFree(GetProcessHeap(), 0, detailBuf);
        if (h == INVALID_HANDLE_VALUE)
        {
            static ULONGLONG lastErrorLogTick = 0;
            ULONGLONG nowTick = GetTickCount64();
            if (nowTick - lastErrorLogTick > 10000)
            {
                lastErrorLogTick = nowTick;
                LogLine("HID CreateFile failed, lastError=%lu", GetLastError());
            }
            continue;
        }

        HIDD_ATTRIBUTES attributes = {};
        attributes.Size = sizeof(attributes);
        bool match = HidD_GetAttributes(h, &attributes) &&
            attributes.VendorID == 0x054C &&
            (attributes.ProductID == 0x0CE6 || attributes.ProductID == 0x0DF2);

        PHIDP_PREPARSED_DATA preparsed = nullptr;
        HIDP_CAPS caps = {};
        if (match && HidD_GetPreparsedData(h, &preparsed))
        {
            if (HidP_GetCaps(preparsed, &caps) == HIDP_STATUS_SUCCESS)
            {
                bool gamepadCollection = caps.UsagePage == 0x01 && caps.Usage == 0x05 &&
                    caps.InputReportByteLength >= 64 &&
                    caps.InputReportByteLength <= 128;
                if (gamepadCollection)
                {
                    *inputLength = caps.InputReportByteLength;
                    *outputLength = caps.OutputReportByteLength;
                    *isUsb = caps.InputReportByteLength == 64;
                    *canWrite = openedReadWrite;
                    HidD_FreePreparsedData(preparsed);
                    SetupDiDestroyDeviceInfoList(set);
                    return h;
                }
            }
            HidD_FreePreparsedData(preparsed);
        }
        CloseHandle(h);
    }

    SetupDiDestroyDeviceInfoList(set);
    return INVALID_HANDLE_VALUE;
}

static DWORD WINAPI HidReadThread(LPVOID)
{
    // Let the process finish its loader work before touching setup APIs.
    Sleep(150);

    while (!g_stop.load())
    {
        DWORD inputLength = 0, outputLength = 0;
        bool isUsb = false;
        bool canWrite = false;
        HANDLE h = OpenDualSenseDevice(&inputLength, &outputLength, &isUsb, &canWrite);
        if (h == INVALID_HANDLE_VALUE)
        {
            g_connected.store(false);
            Sleep(500);
            continue;
        }

        AcquireSRWLockExclusive(&g_ioLock);
        g_hid = h;
        g_isUsb.store(isUsb);
        g_canWrite.store(canWrite);
        ReleaseSRWLockExclusive(&g_ioLock);

        g_connected.store(true);
        LogLine("HID opened: inputLen=%lu outputLen=%lu usb=%d canWrite=%d",
            inputLength, outputLength, isUsb ? 1 : 0, canWrite ? 1 : 0);
        SendInitialUsbReport();

        BYTE report[128] = {};
        while (!g_stop.load())
        {
            DWORD bytesRead = 0;
            BOOL ok = ReadFile(h, report, inputLength, &bytesRead, nullptr);
            if (!ok || bytesRead == 0)
            {
                LogLine("HID ReadFile failed, lastError=%lu", GetLastError());
                break;
            }
            UpdateFromDualSenseReport(report, bytesRead);
        }

        g_connected.store(false);
        LogLine("HID disconnected");
        AcquireSRWLockExclusive(&g_ioLock);
        if (g_hid == h)
            g_hid = INVALID_HANDLE_VALUE;
        ReleaseSRWLockExclusive(&g_ioLock);
        CloseHandle(h);
        Sleep(500);
    }
    return 0;
}

static DWORD WINAPI HookXInputGetState(DWORD dwUserIndex, XINPUT_STATE* pState)
{
    if (dwUserIndex == 0 && g_connected.load() && pState != nullptr)
    {
        AcquireSRWLockShared(&g_stateLock);
        *pState = {};
        pState->Gamepad = g_gamepad;
        pState->dwPacketNumber = g_packet.load();
        ReleaseSRWLockShared(&g_stateLock);
        return ERROR_SUCCESS;
    }
    if (g_realGetState)
        return g_realGetState(dwUserIndex, pState);
    return ERROR_DEVICE_NOT_CONNECTED;
}

static DWORD WINAPI HookXInputSetState(DWORD dwUserIndex, XINPUT_VIBRATION* pVibration)
{
    if (dwUserIndex == 0 && g_connected.load())
    {
        BYTE left = 0, right = 0;
        if (pVibration)
        {
            left = (BYTE)(pVibration->wLeftMotorSpeed >> 8);
            right = (BYTE)(pVibration->wRightMotorSpeed >> 8);
        }
        g_rumbleLeft.store(left);
        g_rumbleRight.store(right);
        SendUsbRumbleReport(left, right);
        return ERROR_SUCCESS;
    }
    if (g_realSetState)
        return g_realSetState(dwUserIndex, pVibration);
    return ERROR_DEVICE_NOT_CONNECTED;
}

static bool PatchIatSlot(IMAGE_THUNK_DATA64* slot, void* replacement)
{
    DWORD oldProtect = 0;
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &oldProtect))
        return false;
    slot->u1.Function = (ULONGLONG)replacement;
    VirtualProtect(slot, sizeof(*slot), oldProtect, &oldProtect);
    FlushInstructionCache(GetCurrentProcess(), slot, sizeof(*slot));
    return true;
}

struct DelayLoadDescriptor
{
    DWORD grAttrs;
    DWORD rvaDLLName;
    DWORD rvaHmod;
    DWORD rvaIAT;
    DWORD rvaINT;
    DWORD rvaBoundIAT;
    DWORD rvaUnloadIAT;
    DWORD dwTimeStamp;
};

static void InstallDelayXInputHooks(BYTE* base, IMAGE_NT_HEADERS64* nt, bool& hookedGet, bool& hookedSet)
{
    IMAGE_DATA_DIRECTORY delayDir =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (delayDir.VirtualAddress == 0 || delayDir.Size == 0)
    {
        LogLine("No delay-import directory present.");
        return;
    }

    DelayLoadDescriptor* descs = (DelayLoadDescriptor*)(base + delayDir.VirtualAddress);
    DWORD count = delayDir.Size / (DWORD)sizeof(DelayLoadDescriptor);
    LogLine("Delay IAT scan: dir=%p count=%lu", descs, count);
    for (DWORD d = 0; d < count; ++d)
    {
        DelayLoadDescriptor& desc = descs[d];
        if (desc.rvaDLLName == 0)
            break;

        bool fieldsAreRva = (desc.grAttrs & 1) != 0;
        auto fieldPtr = [&](DWORD field) -> BYTE*
        {
            return fieldsAreRva ? base + field : (BYTE*)(uintptr_t)field;
        };

        BYTE* dllNamePtr = fieldPtr(desc.rvaDLLName);
        if (!dllNamePtr)
            continue;
        const char* dllName = (const char*)dllNamePtr;
        if (_stricmp(dllName, "xinput1_4.dll") != 0 &&
            _stricmp(dllName, "xinput1_3.dll") != 0 &&
            _stricmp(dllName, "xinput9_1_0.dll") != 0)
            continue;

        IMAGE_THUNK_DATA64* names = desc.rvaINT
            ? (IMAGE_THUNK_DATA64*)fieldPtr(desc.rvaINT)
            : nullptr;
        IMAGE_THUNK_DATA64* iat = desc.rvaIAT
            ? (IMAGE_THUNK_DATA64*)fieldPtr(desc.rvaIAT)
            : nullptr;
        if (!names || !iat)
        {
            LogLine("Delay XInput descriptor lacks INT/IAT: dll=%s", dllName);
            continue;
        }

        for (DWORD i = 0; names[i].u1.AddressOfData != 0; ++i)
        {
            unsigned int ordinal = 0;
            const char* functionName = nullptr;
            if (IMAGE_SNAP_BY_ORDINAL64(names[i].u1.Ordinal))
            {
                ordinal = (unsigned int)IMAGE_ORDINAL64(names[i].u1.Ordinal);
            }
            else
            {
                IMAGE_IMPORT_BY_NAME* importName =
                    (IMAGE_IMPORT_BY_NAME*)(base + names[i].u1.AddressOfData);
                functionName = (const char*)importName->Name;
            }

            bool isGetState = ordinal == 2 || (functionName && strcmp(functionName, "XInputGetState") == 0);
            bool isSetState = ordinal == 3 || (functionName && strcmp(functionName, "XInputSetState") == 0);
            if (isGetState)
            {
                uintptr_t oldSlot = (uintptr_t)iat[i].u1.Function;
                bool patched = PatchIatSlot(&iat[i], (void*)&HookXInputGetState);
                if (patched) hookedGet = true;
                LogLine("Delay IAT patch XInputGetState slot=%p oldSlot=%p new=%p ok=%d",
                    &iat[i], (void*)oldSlot, (void*)&HookXInputGetState, patched ? 1 : 0);
            }
            else if (isSetState)
            {
                uintptr_t oldSlot = (uintptr_t)iat[i].u1.Function;
                bool patched = PatchIatSlot(&iat[i], (void*)&HookXInputSetState);
                if (patched) hookedSet = true;
                LogLine("Delay IAT patch XInputSetState slot=%p oldSlot=%p new=%p ok=%d",
                    &iat[i], (void*)oldSlot, (void*)&HookXInputSetState, patched ? 1 : 0);
            }
        }
    }
}

static void InstallXInputIatHooks()
{
    BYTE* base = (BYTE*)GetModuleHandleW(nullptr);
    if (!base)
        return;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return;
    IMAGE_NT_HEADERS64* nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return;

    bool hookedGet = false;
    bool hookedSet = false;

    IMAGE_DATA_DIRECTORY dir =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress != 0 && dir.Size != 0)
    {
        IMAGE_IMPORT_DESCRIPTOR* imports = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress);
        LogLine("IAT scan: exeBase=%p imports=%p", base, imports);
        for (; imports->Name != 0; ++imports)
        {
            const char* dllName = (const char*)(base + imports->Name);
            if (_stricmp(dllName, "xinput1_4.dll") != 0 && _stricmp(dllName, "xinput1_3.dll") != 0)
                continue;

            IMAGE_THUNK_DATA64* names = imports->OriginalFirstThunk
                ? (IMAGE_THUNK_DATA64*)(base + imports->OriginalFirstThunk)
                : nullptr;
            IMAGE_THUNK_DATA64* iat = (IMAGE_THUNK_DATA64*)(base + imports->FirstThunk);
            if (!names || !iat)
                continue;

            for (DWORD i = 0; names[i].u1.AddressOfData != 0; ++i)
            {
                unsigned int ordinal = 0;
                const char* functionName = nullptr;
                if (IMAGE_SNAP_BY_ORDINAL64(names[i].u1.Ordinal))
                {
                    ordinal = (unsigned int)IMAGE_ORDINAL64(names[i].u1.Ordinal);
                }
                else
                {
                    IMAGE_IMPORT_BY_NAME* importName =
                        (IMAGE_IMPORT_BY_NAME*)(base + names[i].u1.AddressOfData);
                    functionName = (const char*)importName->Name;
                }

                bool isGetState = ordinal == 2 || (functionName && strcmp(functionName, "XInputGetState") == 0);
                bool isSetState = ordinal == 3 || (functionName && strcmp(functionName, "XInputSetState") == 0);
                if (isGetState)
                {
                    if (!g_realGetState)
                        g_realGetState = (PfnXInputGetState)(uintptr_t)iat[i].u1.Function;
                    bool patched = PatchIatSlot(&iat[i], (void*)&HookXInputGetState);
                    if (patched) hookedGet = true;
                    LogLine("IAT patch XInputGetState slot=%p old=%p new=%p ok=%d",
                        &iat[i], g_realGetState, &HookXInputGetState, patched ? 1 : 0);
                }
                else if (isSetState)
                {
                    if (!g_realSetState)
                        g_realSetState = (PfnXInputSetState)(uintptr_t)iat[i].u1.Function;
                    bool patched = PatchIatSlot(&iat[i], (void*)&HookXInputSetState);
                    if (patched) hookedSet = true;
                    LogLine("IAT patch XInputSetState slot=%p old=%p new=%p ok=%d",
                        &iat[i], g_realSetState, &HookXInputSetState, patched ? 1 : 0);
                }
            }
        }
    }

    InstallDelayXInputHooks(base, nt, hookedGet, hookedSet);
    LogLine("XInput hook install result: get=%d set=%d", hookedGet ? 1 : 0, hookedSet ? 1 : 0);
    if (!hookedGet || !hookedSet)
        LogLine("WARNING: one or both XInput hooks were not installed.");
}

// The game rewrites Engine.ini when it exits and drops [ConsoleVariables].
// Re-apply the game's own PS5-icon setting during DLL detach (after that rewrite)
// so the original official shortcut can be used on the next launch without a wrapper.
//
// This DLL sits at:
//   <GameRoot>\SilverPalace\Binaries\Win64\dsound.dll
// and the user config is:
//   <GameRoot>\SilverPalace\Saved\Config\WindowsClient\Engine.ini
static void BuildEngineIniPath(HMODULE module)
{
    wchar_t path[MAX_PATH * 2] = {};
    DWORD length = GetModuleFileNameW(module, path, (DWORD)(sizeof(path) / sizeof(path[0])));
    if (length == 0 || length >= (DWORD)(sizeof(path) / sizeof(path[0])))
        return;

    // Remove dsound.dll, Win64 and Binaries to reach <GameRoot>\SilverPalace.
    for (int i = 0; i < 3; ++i)
    {
        wchar_t* slash = wcsrchr(path, L'\\');
        if (!slash)
            return;
        *slash = L'\0';
    }
    if (wcslen(path) + 40 >= (sizeof(g_engineIniPath) / sizeof(g_engineIniPath[0])))
        return;
    wcscpy_s(g_engineIniPath, path);
    lstrcatW(g_engineIniPath, L"\\Saved\\Config\\WindowsClient\\Engine.ini");
}

static void PersistPs5IconSettingAtExit()
{
    static const char* keyNeedle = "sp.keyicon.forcedeviceset=2";
    static char buffer[65536];
    if (g_engineIniPath[0] == L'\0')
        return;

    HANDLE h = CreateFileW(g_engineIniPath, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;

    DWORD bytesRead = 0;
    BOOL ok = ReadFile(h, buffer, sizeof(buffer) - 1, &bytesRead, nullptr);
    if (!ok)
    {
        CloseHandle(h);
        return;
    }
    buffer[bytesRead] = '\0';

    bool found = false;
    size_t needleLen = strlen(keyNeedle);
    if (bytesRead >= needleLen)
    {
        for (DWORD i = 0; i + needleLen <= bytesRead; ++i)
        {
            bool match = true;
            for (size_t j = 0; j < needleLen; ++j)
            {
                char a = buffer[i + j];
                if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
                if (a != keyNeedle[j]) { match = false; break; }
            }
            if (match) { found = true; break; }
        }
    }

    if (!found)
    {
        const char* section = "[ConsoleVariables]\r\nSP.KeyIcon.ForceDeviceSet=2\r\n";
        bool needNewline = bytesRead > 0 && buffer[bytesRead - 1] != '\n';
        SetFilePointer(h, 0, nullptr, FILE_END);
        DWORD written = 0;
        if (needNewline)
            WriteFile(h, "\r\n", 2, &written, nullptr);
        WriteFile(h, section, (DWORD)strlen(section), &written, nullptr);
        FlushFileBuffers(h);
    }
    CloseHandle(h);
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(module);
        BuildEngineIniPath(module);
        LogLine("dsound proxy loaded");
        InstallXInputIatHooks();
        HANDLE thread = CreateThread(nullptr, 0, HidReadThread, nullptr, 0, nullptr);
        if (thread)
            CloseHandle(thread);
    }
    else if (reason == DLL_PROCESS_DETACH)
    {
        g_stop.store(true);
        AcquireSRWLockExclusive(&g_ioLock);
        if (g_hid != INVALID_HANDLE_VALUE)
        {
            CloseHandle(g_hid);
            g_hid = INVALID_HANDLE_VALUE;
        }
        ReleaseSRWLockExclusive(&g_ioLock);
        PersistPs5IconSettingAtExit();
    }
    return TRUE;
}
