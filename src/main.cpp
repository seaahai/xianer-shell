#include <windows.h>

#include "app/App.h"

int WINAPI wWinMain(_In_ HINSTANCE hinst, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int showCmd) {
    return xs::RunApp(hinst, showCmd);
}
