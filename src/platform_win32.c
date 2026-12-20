/* Windows ConPTY platform layer. This file is compiled only on Windows and
 * has not been runtime-validated in the current macOS development
 * environment; see docs/PLATFORM.md. */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "platform.h"
#include "config.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

struct TermoPty {
  HPCON hpc;
  HANDLE process;
  HANDLE in_write;
  HANDLE out_read;
  HANDLE read_event;
  HANDLE wake_event;
  OVERLAPPED read_ov;
  bool read_pending;
  bool closed;
};

static wchar_t *utf8_to_wide(const char *s) {
  if (!s) s = "";
  int needed = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
  if (needed <= 0) return NULL;
  wchar_t *out = malloc((size_t)needed * sizeof(wchar_t));
  if (!out) return NULL;
  if (MultiByteToWideChar(CP_UTF8, 0, s, -1, out, needed) <= 0) {
    free(out);
    return NULL;
  }
  return out;
}

static bool append_wchar(wchar_t **buf, size_t *len, size_t *cap,
                         const wchar_t *s) {
  size_t n = wcslen(s);
  if (*len + n + 1 > *cap) {
    size_t ncap = *cap ? *cap * 2 : 256;
    while (ncap < *len + n + 1) ncap *= 2;
    wchar_t *p = realloc(*buf, ncap * sizeof(wchar_t));
    if (!p) return false;
    *buf = p;
    *cap = ncap;
  }
  memcpy(*buf + *len, s, (n + 1) * sizeof(wchar_t));
  *len += n;
  return true;
}

static bool append_quoted_arg(wchar_t **buf, size_t *len, size_t *cap,
                              const wchar_t *arg) {
  bool needs_quotes = !arg[0];
  for (const wchar_t *p = arg; *p; p++) {
    if (*p == L' ' || *p == L'\t' || *p == L'"') {
      needs_quotes = true;
      break;
    }
  }
  if (*len > 0 && !append_wchar(buf, len, cap, L" ")) return false;
  if (!needs_quotes) return append_wchar(buf, len, cap, arg);
  if (!append_wchar(buf, len, cap, L"\"")) return false;
  size_t backslashes = 0;
  for (const wchar_t *p = arg; *p; p++) {
    if (*p == L'\\') {
      backslashes++;
    } else if (*p == L'"') {
      for (size_t i = 0; i < backslashes * 2 + 1; i++)
        if (!append_wchar(buf, len, cap, L"\\")) return false;
      if (!append_wchar(buf, len, cap, L"\"")) return false;
      backslashes = 0;
    } else {
      for (size_t i = 0; i < backslashes; i++)
        if (!append_wchar(buf, len, cap, L"\\")) return false;
      backslashes = 0;
      wchar_t one[2] = {*p, L'\0'};
      if (!append_wchar(buf, len, cap, one)) return false;
    }
  }
  for (size_t i = 0; i < backslashes * 2; i++)
    if (!append_wchar(buf, len, cap, L"\\")) return false;
  return append_wchar(buf, len, cap, L"\"");
}

static wchar_t *build_command_line(const char *const argv[]) {
  wchar_t *line = NULL;
  size_t len = 0, cap = 0;
  for (size_t i = 0; argv[i]; i++) {
    wchar_t *w = utf8_to_wide(argv[i]);
    if (!w) {
      free(line);
      return NULL;
    }
    bool ok = append_quoted_arg(&line, &len, &cap, w);
    free(w);
    if (!ok) {
      free(line);
      return NULL;
    }
  }
  return line;
}

static void set_env_utf8(const char *name, const char *value) {
  wchar_t *wname = utf8_to_wide(name);
  wchar_t *wvalue = value ? utf8_to_wide(value) : NULL;
  if (wname) SetEnvironmentVariableW(wname, wvalue);
  free(wname);
  free(wvalue);
}

static void error_text(char *err, size_t err_cap, const char *what) {
  DWORD e = GetLastError();
  snprintf(err, err_cap, "%s: Windows error %lu", what, (unsigned long)e);
}

static bool create_output_pipe(TermoPty *pty, HANDLE *out_write,
                               char *err, size_t err_cap) {
  wchar_t name[128];
  for (unsigned attempt = 0; attempt < 16; attempt++) {
    swprintf(name, sizeof(name) / sizeof(name[0]),
             L"\\\\.\\pipe\\termo-%lu-%u", (unsigned long)GetCurrentProcessId(),
             attempt);
    HANDLE server = CreateNamedPipeW(
        name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 0, 65536, 0, NULL);
    if (server == INVALID_HANDLE_VALUE) {
      if (GetLastError() == ERROR_ACCESS_DENIED) continue;
      error_text(err, err_cap, "CreateNamedPipe");
      return false;
    }
    HANDLE client = CreateFileW(name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, NULL);
    if (client == INVALID_HANDLE_VALUE) {
      CloseHandle(server);
      if (GetLastError() == ERROR_PIPE_BUSY) continue;
      error_text(err, err_cap, "CreateFile(pipe)");
      return false;
    }
    BOOL connected = ConnectNamedPipe(server, NULL);
    if (!connected && GetLastError() != ERROR_PIPE_CONNECTED) {
      error_text(err, err_cap, "ConnectNamedPipe");
      CloseHandle(client);
      CloseHandle(server);
      return false;
    }
    pty->out_read = server;
    *out_write = client;
    return true;
  }
  snprintf(err, err_cap, "could not create a unique ConPTY pipe");
  return false;
}

TermoPty *termo_pty_spawn(const char *const argv[], const char *term, int cols,
                          int rows, char *err, size_t err_cap) {
  if (!argv || !argv[0] || cols <= 0 || rows <= 0) {
    snprintf(err, err_cap, "invalid spawn arguments");
    return NULL;
  }

  TermoPty *pty = calloc(1, sizeof(*pty));
  if (!pty) {
    snprintf(err, err_cap, "out of memory");
    return NULL;
  }
  pty->hpc = NULL;
  pty->process = NULL;
  pty->in_write = NULL;
  pty->out_read = NULL;
  pty->read_event = CreateEventW(NULL, FALSE, FALSE, NULL);
  pty->wake_event = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!pty->read_event || !pty->wake_event) {
    error_text(err, err_cap, "CreateEvent");
    goto fail;
  }

  HANDLE in_read = NULL;
  if (!CreatePipe(&in_read, &pty->in_write, NULL, 0)) {
    error_text(err, err_cap, "CreatePipe(input)");
    goto fail;
  }
  SetHandleInformation(pty->in_write, HANDLE_FLAG_INHERIT, 0);

  HANDLE out_write = NULL;
  if (!create_output_pipe(pty, &out_write, err, err_cap)) {
    CloseHandle(in_read);
    goto fail;
  }

  COORD size = {.X = (SHORT)cols, .Y = (SHORT)rows};
  HRESULT hr = CreatePseudoConsole(size, in_read, out_write, 0, &pty->hpc);
  CloseHandle(in_read);
  CloseHandle(out_write);
  if (FAILED(hr)) {
    snprintf(err, err_cap, "CreatePseudoConsole failed (0x%08lx)",
             (unsigned long)hr);
    goto fail;
  }

  SIZE_T attr_size = 0;
  InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);
  LPPROC_THREAD_ATTRIBUTE_LIST attrs = malloc(attr_size);
  if (!attrs ||
      !InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size)) {
    free(attrs);
    error_text(err, err_cap, "InitializeProcThreadAttributeList");
    goto fail;
  }
  if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                 pty->hpc, sizeof(pty->hpc), NULL, NULL)) {
    error_text(err, err_cap, "UpdateProcThreadAttribute");
    DeleteProcThreadAttributeList(attrs);
    free(attrs);
    goto fail;
  }

  wchar_t *cmdline = build_command_line(argv);
  if (!cmdline) {
    DeleteProcThreadAttributeList(attrs);
    free(attrs);
    snprintf(err, err_cap, "out of memory");
    goto fail;
  }

  if (term && term[0]) set_env_utf8("TERM", term);
  set_env_utf8("COLORTERM", "truecolor");
  set_env_utf8("TERM_PROGRAM", TERMO_NAME);
  set_env_utf8("TERM_PROGRAM_VERSION", TERMO_VERSION);
  set_env_utf8("LINES", NULL);
  set_env_utf8("COLUMNS", NULL);

  STARTUPINFOEXW si;
  ZeroMemory(&si, sizeof(si));
  si.StartupInfo.cb = sizeof(si);
  si.lpAttributeList = attrs;
  PROCESS_INFORMATION pi;
  ZeroMemory(&pi, sizeof(pi));
  BOOL ok = CreateProcessW(NULL, cmdline, NULL, NULL, FALSE,
                           EXTENDED_STARTUPINFO_PRESENT |
                               CREATE_UNICODE_ENVIRONMENT,
                           NULL, NULL, &si.StartupInfo, &pi);
  free(cmdline);
  DeleteProcThreadAttributeList(attrs);
  free(attrs);
  if (!ok) {
    error_text(err, err_cap, "CreateProcess");
    goto fail;
  }
  CloseHandle(pi.hThread);
  pty->process = pi.hProcess;
  return pty;

fail:
  if (pty->hpc) ClosePseudoConsole(pty->hpc);
  if (pty->in_write) CloseHandle(pty->in_write);
  if (pty->out_read) CloseHandle(pty->out_read);
  if (pty->read_event) CloseHandle(pty->read_event);
  if (pty->wake_event) CloseHandle(pty->wake_event);
  if (pty->process) CloseHandle(pty->process);
  free(pty);
  return NULL;
}

static bool finish_pending_read(TermoPty *pty, DWORD *bytes, bool cancel) {
  if (cancel) CancelIoEx(pty->out_read, &pty->read_ov);
  BOOL ok = GetOverlappedResult(pty->out_read, &pty->read_ov, bytes, TRUE);
  pty->read_pending = false;
  return ok != FALSE;
}

long termo_pty_read_timeout(TermoPty *pty, void *buf, size_t cap,
                            int timeout_ms) {
  if (!pty || !pty->out_read) return -2;
  if (!buf || cap == 0) return -1;

  if (pty->read_pending) {
    /* Not expected in normal single-reader use; finish the old request. */
    DWORD discarded = 0;
    finish_pending_read(pty, &discarded, true);
  }

  DWORD want = cap > 0x7fffffffu ? 0x7fffffffu : (DWORD)cap;
  ZeroMemory(&pty->read_ov, sizeof(pty->read_ov));
  pty->read_ov.hEvent = pty->read_event;
  ResetEvent(pty->read_event);

  DWORD bytes = 0;
  BOOL ok = ReadFile(pty->out_read, buf, want, NULL, &pty->read_ov);
  if (ok) return (long)pty->read_ov.InternalHigh;
  DWORD e = GetLastError();
  if (e != ERROR_IO_PENDING) {
    if (e == ERROR_BROKEN_PIPE || e == ERROR_HANDLE_EOF) return 0;
    return -1;
  }
  pty->read_pending = true;

  DWORD wait_ms = timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms;
  HANDLE handles[2] = {pty->wake_event, pty->read_event};
  DWORD wr = WaitForMultipleObjects(2, handles, FALSE, wait_ms);
  if (wr == WAIT_OBJECT_0) {
    finish_pending_read(pty, &bytes, true);
    return -2;
  }
  if (wr == WAIT_OBJECT_0 + 1) {
    BOOL done = finish_pending_read(pty, &bytes, false);
    if (!done) {
      DWORD fe = GetLastError();
      if (fe == ERROR_BROKEN_PIPE || fe == ERROR_HANDLE_EOF ||
          fe == ERROR_OPERATION_ABORTED)
        return 0;
      return -1;
    }
    return (long)bytes;
  }
  if (wr == WAIT_TIMEOUT) {
    finish_pending_read(pty, &bytes, true);
    return -3;
  }
  finish_pending_read(pty, &bytes, true);
  return -1;
}

long termo_pty_read(TermoPty *pty, void *buf, size_t cap) {
  return termo_pty_read_timeout(pty, buf, cap, -1);
}

int termo_pty_write(TermoPty *pty, const void *data, size_t len) {
  if (!pty || !pty->in_write) return -1;
  const uint8_t *p = data;
  size_t off = 0;
  while (off < len) {
    DWORD chunk = (len - off) > 65536u ? 65536u : (DWORD)(len - off);
    DWORD written = 0;
    if (!WriteFile(pty->in_write, p + off, chunk, &written, NULL))
      return -1;
    if (written == 0) return -1;
    off += written;
  }
  return 0;
}

int termo_pty_resize(TermoPty *pty, int cols, int rows) {
  if (!pty || !pty->hpc) return -1;
  if (cols <= 0) cols = 1;
  if (rows <= 0) rows = 1;
  COORD size = {.X = (SHORT)cols, .Y = (SHORT)rows};
  return SUCCEEDED(ResizePseudoConsole(pty->hpc, size)) ? 0 : -1;
}

void termo_pty_wake(TermoPty *pty) {
  if (pty && pty->wake_event) SetEvent(pty->wake_event);
}

int termo_pty_wait(TermoPty *pty, int *exit_code, int timeout_ms) {
  if (!pty || !pty->process) return -1;
  DWORD wait_ms = timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms;
  DWORD wr = WaitForSingleObject(pty->process, wait_ms);
  if (wr == WAIT_TIMEOUT) return 0;
  if (wr != WAIT_OBJECT_0) return -1;
  DWORD code = 0;
  if (!GetExitCodeProcess(pty->process, &code)) return -1;
  if (exit_code) *exit_code = (int)code;
  return 1;
}

void termo_pty_terminate(TermoPty *pty) {
  if (!pty || !pty->process) return;
  if (termo_pty_wait(pty, NULL, 0) == 1) return;
  TerminateProcess(pty->process, 1);
  termo_pty_wait(pty, NULL, 2000);
}

void termo_pty_free(TermoPty *pty) {
  if (!pty) return;
  if (pty->closed) {
    free(pty);
    return;
  }
  pty->closed = true;
  if (pty->process) termo_pty_terminate(pty);
  /* Close our read end before closing the pseudoconsole so ClosePseudoConsole
   * cannot block on a full output pipe after the reader has stopped. */
  if (pty->out_read) {
    if (pty->read_pending) {
      DWORD bytes = 0;
      finish_pending_read(pty, &bytes, true);
    }
    CloseHandle(pty->out_read);
    pty->out_read = NULL;
  }
  if (pty->hpc) {
    ClosePseudoConsole(pty->hpc);
    pty->hpc = NULL;
  }
  if (pty->in_write) CloseHandle(pty->in_write);
  if (pty->read_event) CloseHandle(pty->read_event);
  if (pty->wake_event) CloseHandle(pty->wake_event);
  if (pty->process) CloseHandle(pty->process);
  free(pty);
}
