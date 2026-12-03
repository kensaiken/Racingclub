// "Instalar Racing Club+.exe": opens the graphical installer (instalador.pyw next to this file) with the Python bundled
// in toolchain\python. No console window. When the folder is incomplete it says why instead of asking for Python:
// run from inside the zip (not extracted), or the small update package (no toolchain) used as if it were the installer.
#include <windows.h>
#include <wchar.h>

static int fail(const wchar_t* msg) { MessageBoxW(NULL, msg, L"Racing Club+", MB_ICONERROR); return 1; }

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdLine, int show) {
    (void)inst; (void)prev; (void)cmdLine; (void)show;
    wchar_t dir[MAX_PATH], py[MAX_PATH], gui[MAX_PATH], cmd[3 * MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return 1;
    wchar_t* slash = wcsrchr(dir, L'\\');
    if (slash) *slash = 0;
    swprintf(gui, MAX_PATH, L"%ls\\instalador.pyw", dir);
    if (GetFileAttributesW(gui) == INVALID_FILE_ATTRIBUTES)
        return fail(L"Descomprime primero el zip completo (clic derecho > Extraer todo) y abre este programa desde la carpeta extraída.\n\n"
                    L"Extract the whole zip first (right click > Extract All) and run this program from the extracted folder.");
    swprintf(py, MAX_PATH, L"%ls\\toolchain\\python\\pythonw.exe", dir);
    if (GetFileAttributesW(py) == INVALID_FILE_ATTRIBUTES)
        return fail(L"Esta carpeta es el paquete de ACTUALIZACIÓN (RacingClubPlus-Update), no el instalador completo: no lleva el compilador.\n\n"
                    L"Para instalar por primera vez descarga el instalador completo (RacingClubPlus-Installer). "
                    L"Si ya lo tienes, usa su botón \"Actualizar\" o descomprime este paquete encima de su carpeta.\n\n"
                    L"This is the UPDATE package, not the full installer. For a first install download RacingClubPlus-Installer.");
    swprintf(cmd, 3 * MAX_PATH, L"\"%ls\" \"%ls\"", py, gui);
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi))
        return fail(L"No se puede abrir el instalador (toolchain\\python dañado). Vuelve a descomprimir el instalador completo.");
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}
