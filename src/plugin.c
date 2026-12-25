// VLC 3 interface plugin: starts the thumbnail helper and tells it what is playing.
//
// Deliberately tiny. It runs inside VLC, so it does no decoding, drawing or
// polling: it listens for "input-current" and writes the media URI to a pipe.
// The helper exits when that pipe closes, including when VLC crashes.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// ---- The few parts of the VLC 3.0 plugin ABI we need (include/vlc_*.h) ----

typedef struct vlc_object {
    const char *object_type;
    char *header;
    int flags;
    _Bool force;
    void *libvlc;
    struct vlc_object *parent; // for an interface, this is the playlist
} vlc_object;

typedef union { int64_t i_int; void *p_address; double align; } vlc_value;
typedef int (*vlc_callback)(vlc_object *, const char *, vlc_value, vlc_value, void *);
typedef int (*vlc_set_cb)(void *, void *, int, ...);

enum { MODULE_CREATE = 0, MODULE_SHORTCUT = 0x101, MODULE_CAPABILITY, MODULE_SCORE,
       MODULE_CB_OPEN, MODULE_CB_CLOSE, MODULE_NO_UNLOAD, MODULE_NAME,
       MODULE_SHORTNAME, MODULE_DESCRIPTION };

__declspec(dllimport) void *playlist_CurrentInput(vlc_object *playlist);
__declspec(dllimport) void *input_GetItem(void *input);
__declspec(dllimport) char *input_item_GetURI(void *item);
__declspec(dllimport) void vlc_object_release(vlc_object *);
__declspec(dllimport) void var_AddCallback(vlc_object *, const char *, vlc_callback, void *);
__declspec(dllimport) void var_DelCallback(vlc_object *, const char *, vlc_callback, void *);

// ---- Plugin ----

extern IMAGE_DOS_HEADER __ImageBase;
static volatile LONG active;
static HANDLE pipe_out;
static CRITICAL_SECTION pipe_lock;
// VLC allocates with msvcrt.dll. This DLL may be built against another C
// runtime, so strings from VLC must go back to msvcrt's free().
static void (*vlc_free)(void *);

static void send_uri(void *input) {
    char *uri = input ? input_item_GetURI(input_GetItem(input)) : NULL;
    uint32_t len = uri ? (uint32_t)strlen(uri) : 0;
    if (len > 32768) len = 0;
    char *msg = malloc(4 + len);
    if (msg) {
        memcpy(msg, &len, 4);
        if (len) memcpy(msg + 4, uri, len);
        // The pipe is non-blocking: a stuck helper can never stall VLC.
        DWORD written;
        EnterCriticalSection(&pipe_lock);
        WriteFile(pipe_out, msg, 4 + len, &written, NULL);
        LeaveCriticalSection(&pipe_lock);
        free(msg);
    }
    if (uri) vlc_free(uri);
}

static int on_input(vlc_object *obj, const char *name, vlc_value old, vlc_value now, void *data) {
    (void)obj; (void)name; (void)old; (void)data;
    send_uri(now.p_address);
    return 0;
}

static BOOL start_helper(HANDLE pipe_in) {
    // The helper sits one folder above this DLL's own folder.
    WCHAR exe[MAX_PATH + 32], cmd[MAX_PATH + 96];
    DWORD n = GetModuleFileNameW((HMODULE)&__ImageBase, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return FALSE;
    for (int up = 0; up < 2; up++) {
        WCHAR *slash = wcsrchr(exe, L'\\');
        if (!slash) return FALSE;
        *slash = 0;
    }
    wcscat(exe, L"\\vlc-thumbfast.exe");
    wsprintfW(cmd, L"\"%s\" --vlc-pid %lu", exe, GetCurrentProcessId());

    // Pass on the pipe and nothing else, so no VLC file handles leak.
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = malloc(size);
    if (!attrs || !InitializeProcThreadAttributeList(attrs, 1, 0, &size)) { free(attrs); return FALSE; }
    UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                              &pipe_in, sizeof pipe_in, NULL, NULL);
    STARTUPINFOEXW si = {0};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = pipe_in;
    si.lpAttributeList = attrs;
    PROCESS_INFORMATION pi;
    BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT,
                             NULL, NULL, &si.StartupInfo, &pi);
    if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    DeleteProcThreadAttributeList(attrs);
    free(attrs);
    return ok;
}

static int Open(vlc_object *intf) {
    HMODULE crt = GetModuleHandleW(L"msvcrt.dll");
    vlc_free = crt ? (void (*)(void *))(void *)GetProcAddress(crt, "free") : NULL;
    if (!vlc_free || InterlockedCompareExchange(&active, 1, 0)) return -1;
    HANDLE pipe_in;
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    if (!CreatePipe(&pipe_in, &pipe_out, &sa, 1 << 17)) { active = 0; return -1; }
    SetHandleInformation(pipe_out, HANDLE_FLAG_INHERIT, 0);
    DWORD mode = PIPE_NOWAIT;
    SetNamedPipeHandleState(pipe_out, &mode, NULL, NULL);
    BOOL ok = start_helper(pipe_in);
    CloseHandle(pipe_in);
    if (!ok) { CloseHandle(pipe_out); active = 0; return -1; }

    InitializeCriticalSection(&pipe_lock);
    var_AddCallback(intf->parent, "input-current", on_input, NULL);
    void *input = playlist_CurrentInput(intf->parent);
    if (input) { send_uri(input); vlc_object_release(input); }
    return 0;
}

static void Close(vlc_object *intf) {
    var_DelCallback(intf->parent, "input-current", on_input, NULL);
    CloseHandle(pipe_out);
    DeleteCriticalSection(&pipe_lock);
    active = 0;
}

__declspec(dllexport) int vlc_entry__3_0_0f(vlc_set_cb set, void *ctx) {
    void *m = NULL;
    if (set(ctx, NULL, MODULE_CREATE, &m) ||
        set(ctx, m, MODULE_NAME, "thumbfast") ||
        set(ctx, m, MODULE_SHORTNAME, "Thumbfast") ||
        set(ctx, m, MODULE_DESCRIPTION, "Seekbar thumbnails") ||
        set(ctx, m, MODULE_CAPABILITY, "interface") ||
        set(ctx, m, MODULE_SCORE, 0) ||
        set(ctx, m, MODULE_CB_OPEN, "Open", (void *)Open) ||
        set(ctx, m, MODULE_CB_CLOSE, "Close", (void *)Close)) return -1;
    return 0;
}
