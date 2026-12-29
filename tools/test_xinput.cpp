// Standalone verification harness for the dsound.dll proxy.
// Build and run from a folder that contains:
//   dsound.dll, dsound_orig.dll, test_xinput.exe
#include <windows.h>
#include <xinput.h>
#include <cstdio>
#include <cstdlib>

#pragma comment(lib, "xinput.lib")

int main(int argc, char** argv)
{
    int seconds = 10;
    if (argc > 1)
    {
        int requested = atoi(argv[1]);
        if (requested > 0 && requested <= 300)
            seconds = requested;
    }

    HMODULE proxy = LoadLibraryA("dsound.dll");
    if (!proxy)
    {
        printf("LoadLibrary(dsound.dll) failed: %lu\n", GetLastError());
        return 1;
    }
    printf("dsound proxy loaded; polling XInput for %d seconds...\n", seconds);

    // Call SetState once so both XInput imports are exercised (vibration is left off).
    XINPUT_VIBRATION idle = {};
    XInputSetState(0, &idle);

    int iterations = seconds * 4;
    for (int tick = 0; tick < iterations; ++tick)
    {
        XINPUT_STATE state = {};
        DWORD result = XInputGetState(0, &state);
        printf("t=%5.1fs connected=%d packet=%lu buttons=0x%04X "
               "LX=%6d LY=%6d RX=%6d RY=%6d LT=%3u RT=%3u\n",
            tick * 0.25, result == ERROR_SUCCESS ? 1 : 0,
            state.dwPacketNumber, state.Gamepad.wButtons,
            state.Gamepad.sThumbLX, state.Gamepad.sThumbLY,
            state.Gamepad.sThumbRX, state.Gamepad.sThumbRY,
            state.Gamepad.bLeftTrigger, state.Gamepad.bRightTrigger);
        fflush(stdout);
        Sleep(250);
    }
    return 0;
}
