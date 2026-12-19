/* TotK Recomp Multiplayer Server.exe (MIT): reads install.txt and launches the dedicated
   co-op server GUI from <install>\addons\setup\server\coop_server_view.py --app. */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>
#include <stdlib.h>

#define TITLE L"TotK Recomp Multiplayer"
#define PATH_CAP 4096

static int file_exists(const wchar_t *p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static int read_first_line(const wchar_t *path, wchar_t *out, size_t cap) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    char buf[4096];
    DWORD n = 0;
    BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &n, NULL);
    CloseHandle(h);
    if (!ok || n == 0) return 0;
    buf[n] = '\0';
    char *s = buf;
    if (n >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s += 3;
    for (char *p = s; *p; p++) {
        if (*p == '\r' || *p == '\n') { *p = '\0'; break; }
    }
    int len = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap);
    if (len <= 1) return 0;
    size_t wlen = wcslen(out);
    while (wlen > 0 && (out[wlen - 1] == L' ' || out[wlen - 1] == L'\t' || out[wlen - 1] == L'\\')) out[--wlen] = 0;
    return wlen > 0;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmdLine, int nShowCmd) {
    (void)hInst; (void)hPrev; (void)lpCmdLine; (void)nShowCmd;
    SetProcessDPIAware();

    wchar_t self[PATH_CAP];
    DWORD n = GetModuleFileNameW(NULL, self, PATH_CAP);
    if (n == 0 || n >= PATH_CAP) {
        MessageBoxW(NULL, L"Cannot find this program's folder.", TITLE, MB_OK | MB_ICONERROR);
        return 1;
    }
    wchar_t *sep = wcsrchr(self, L'\\');
    if (!sep) return 1;
    *sep = 0;

    wchar_t inst_file[PATH_CAP], inst[PATH_CAP], setup[PATH_CAP], srv[PATH_CAP], py[PATH_CAP];
    swprintf(inst_file, PATH_CAP, L"%ls\\install.txt", self);
    if (!read_first_line(inst_file, inst, PATH_CAP)) {
        MessageBoxW(NULL, L"Not installed yet: run \"Install TotK Recomp Multiplayer.exe\" first.", TITLE, MB_OK | MB_ICONINFORMATION);
        return 1;
    }
    swprintf(setup, PATH_CAP, L"%ls\\addons\\setup", inst);
    swprintf(srv, PATH_CAP, L"%ls\\server", setup);
    swprintf(py, PATH_CAP, L"%ls\\python\\pythonw.exe", setup);
    if (!file_exists(py)) {
        MessageBoxW(NULL, L"Not installed yet: run \"Install TotK Recomp Multiplayer.exe\" first.", TITLE, MB_OK | MB_ICONINFORMATION);
        return 1;
    }

    size_t cmd_cap = PATH_CAP * 4 + 96;
    wchar_t *cmd = (wchar_t *)calloc(cmd_cap, sizeof(wchar_t));
    if (!cmd) return 1;
    swprintf(cmd, cmd_cap, L"\"%ls\" -I \"%ls\\server\\coop_server_view.py\" --app --folder \"%ls\\server\"", py, setup, setup);

    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi = {0};
    if (!CreateProcessW(py, cmd, NULL, NULL, FALSE, 0, NULL, srv, &si, &pi)) {
        free(cmd);
        MessageBoxW(NULL, L"Could not start Python (python\\pythonw.exe).", TITLE, MB_OK | MB_ICONERROR);
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    free(cmd);
    return 0;
}
