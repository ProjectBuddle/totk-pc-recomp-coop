/* Install TotK Recomp Multiplayer.exe (MIT): locates the official TotK Recomp setup folder
   (saved in upstream.txt or chosen via folder picker) and starts payload\addon\addon_install.py
   using that setup's bundled python\pythonw.exe. Passes through any CLI arguments. */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <wchar.h>
#include <stdlib.h>

#define TITLE L"TotK Recomp Multiplayer"
#define PATH_CAP 4096

static int dir_exists(const wchar_t *p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static int file_exists(const wchar_t *p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static int is_valid_setup(const wchar_t *dir) {
    wchar_t py[PATH_CAP], cli[PATH_CAP];
    if (!dir || !*dir || !dir_exists(dir)) return 0;
    if (swprintf(py, PATH_CAP, L"%ls\\python\\pythonw.exe", dir) < 0) return 0;
    if (swprintf(cli, PATH_CAP, L"%ls\\installer\\cli.py", dir) < 0) return 0;
    return file_exists(py) && file_exists(cli);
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

static void write_line(const wchar_t *path, const wchar_t *text) {
    char utf8[4096];
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof(utf8) - 2, NULL, NULL);
    if (n <= 1) return;
    utf8[n - 1] = '\n';
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, utf8, (DWORD)n, &written, NULL);
    CloseHandle(h);
}

static int pick_folder(wchar_t *out, size_t cap) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    BROWSEINFOW bi = {0};
    bi.lpszTitle = L"Choose your TotK Recomp setup folder (the one with TotK-Setup.exe, from TotK Recomp's GitHub release named in this add-on's README)";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_NONEWFOLDERBUTTON;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    int ok = 0;
    if (pidl) {
        wchar_t tmp[MAX_PATH];
        if (SHGetPathFromIDListW(pidl, tmp)) {
            wcsncpy(out, tmp, cap - 1);
            out[cap - 1] = 0;
            ok = 1;
        }
        CoTaskMemFree(pidl);
    }
    CoUninitialize();
    return ok;
}

static const wchar_t *skip_argv0(const wchar_t *line) {
    if (*line == L'"') {
        line++;
        while (*line && *line != L'"') line++;
        if (*line) line++;
    } else {
        while (*line && *line != L' ' && *line != L'\t') line++;
    }
    while (*line == L' ' || *line == L'\t') line++;
    return line;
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
    if (!sep) {
        MessageBoxW(NULL, L"Cannot find this program's folder.", TITLE, MB_OK | MB_ICONERROR);
        return 1;
    }
    *sep = 0;

    wchar_t upstream_file[PATH_CAP], upstream[PATH_CAP] = {0};
    swprintf(upstream_file, PATH_CAP, L"%ls\\upstream.txt", self);
    if (!read_first_line(upstream_file, upstream, PATH_CAP) || !is_valid_setup(upstream)) {
        for (;;) {
            if (!pick_folder(upstream, PATH_CAP)) return 0;
            if (is_valid_setup(upstream)) break;
            MessageBoxW(NULL,
                        L"That folder is not a TotK Recomp setup (no python\\pythonw.exe and installer\\ in it).\n"
                        L"Unzip TotK Recomp's Windows setup first, then choose its folder.",
                        TITLE, MB_OK | MB_ICONWARNING);
        }
        write_line(upstream_file, upstream);
    }

    wchar_t py[PATH_CAP];
    swprintf(py, PATH_CAP, L"%ls\\python\\pythonw.exe", upstream);
    const wchar_t *extra = skip_argv0(GetCommandLineW());
    size_t cmd_cap = PATH_CAP * 4 + wcslen(extra) + 64;
    wchar_t *cmd = (wchar_t *)calloc(cmd_cap, sizeof(wchar_t));
    if (!cmd) return 1;
    swprintf(cmd, cmd_cap, L"\"%ls\" -I \"%ls\\payload\\addon\\addon_install.py\" --upstream \"%ls\"%ls%ls",
             py, self, upstream, *extra ? L" " : L"", extra);

    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi = {0};
    if (!CreateProcessW(py, cmd, NULL, NULL, FALSE, 0, NULL, self, &si, &pi)) {
        free(cmd);
        MessageBoxW(NULL, L"Could not start Python (python\\pythonw.exe).", TITLE, MB_OK | MB_ICONERROR);
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    free(cmd);
    return 0;
}
