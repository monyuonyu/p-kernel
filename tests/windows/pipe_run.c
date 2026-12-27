/*
 *  tests/windows/pipe_run.c — pipe_run.exe <program.exe>
 *
 *  Runs a program with its stdin on a pipe made by Windows, and copies this
 *  process's own stdin into it. For wine started from Linux (run_three_p0.py,
 *  P0_BIN2): there stdin is a Unix pipe, PeekNamedPipe does not work on it,
 *  and sio.c's read then waits in ReadFile with the whole kernel stopped.
 *  stdout and stderr go where this process's go. Exits with the program's code.
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static HANDLE w;

static DWORD WINAPI pump(LPVOID a)
{
    char b[256];
    DWORD n, m;
    (void)a;
    while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), b, sizeof b, &n, NULL) && n > 0)
        if (!WriteFile(w, b, n, &m, NULL)) break;
    CloseHandle(w);
    return 0;
}

int main(int argc, char **argv)
{
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    HANDLE r;
    DWORD rc = 99;
    char cmd[1024];

    if (argc != 2 || strlen(argv[1]) > 1000) { fprintf(stderr, "pipe_run <program.exe>\n"); return 98; }
    if (!CreatePipe(&r, &w, &sa, 0)) { fprintf(stderr, "pipe_run: CreatePipe %lu\n", GetLastError()); return 97; }
    SetHandleInformation(w, HANDLE_FLAG_INHERIT, 0);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = r;
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    snprintf(cmd, sizeof cmd, "\"%s\"", argv[1]);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        fprintf(stderr, "pipe_run: CreateProcess %lu\n", GetLastError());
        return 96;
    }
    CloseHandle(r);
    CreateThread(NULL, 0, pump, NULL, 0, NULL);
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &rc);
    return (int)rc;
}
