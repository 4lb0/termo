#include "platform.h"

#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
      exit(1);                                                               \
    }                                                                        \
  } while (0)

static void on_alarm(int sig) {
  (void)sig;
  const char msg[] = "FAIL test_pty: timeout\n";
  write(STDERR_FILENO, msg, sizeof(msg) - 1);
  _exit(1);
}

static size_t run_command(const char *const argv[], const char *term,
                          int resize_cols, int resize_rows, char *out,
                          size_t out_cap, int *exit_code) {
  char err[256];
  TermoPty *pty =
      termo_pty_spawn(argv, term, 40, 10, err, sizeof(err));
  CHECK(pty != NULL);
  if (resize_cols > 0) CHECK(termo_pty_resize(pty, resize_cols, resize_rows) == 0);
  size_t total = 0;
  for (;;) {
    char buf[1024];
    long n = termo_pty_read(pty, buf, sizeof(buf));
    if (n == 0) break;
    CHECK(n > 0);
    size_t copy = (size_t)n;
    if (total + copy + 1 < out_cap) {
      memcpy(out + total, buf, copy);
      total += copy;
      out[total] = '\0';
    }
  }
  CHECK(termo_pty_read(pty, out, 1) == 0);
  CHECK(termo_pty_wait(pty, exit_code, 2000) == 1);
  termo_pty_free(pty);
  return total;
}

typedef struct {
  TermoPty *pty;
  char buf[64];
  long result;
} ReaderArgs;

static void *cancel_reader(void *userdata) {
  ReaderArgs *args = userdata;
  args->result = termo_pty_read(args->pty, args->buf, sizeof(args->buf));
  return NULL;
}

int main(void) {
  signal(SIGALRM, on_alarm);
  alarm(10);

  /* Invalid spawn arguments fail with a message and no partial object. */
  {
    char err[256] = {0};
    const char *argv_ok[] = {"/bin/sh", "-c", "exit 0", NULL};
    const char *argv_empty[] = {NULL};
    CHECK(!termo_pty_spawn(NULL, "xterm-256color", 40, 10, err, sizeof(err)));
    CHECK(err[0] != '\0');
    CHECK(!termo_pty_spawn(argv_empty, "xterm-256color", 40, 10, err,
                           sizeof(err)));
    CHECK(!termo_pty_spawn(argv_ok, "xterm-256color", 0, 10, err,
                           sizeof(err)));
    CHECK(!termo_pty_spawn(argv_ok, "xterm-256color", 40, 0, err,
                           sizeof(err)));
    CHECK(strstr(err, "invalid spawn arguments") != NULL);
  }

  /* Null-safe helpers. */
  {
    char buf[8];
    CHECK(termo_pty_read(NULL, buf, sizeof(buf)) == -2);
    CHECK(termo_pty_read_timeout(NULL, buf, sizeof(buf), 0) == -2);
    CHECK(termo_pty_write(NULL, buf, sizeof(buf)) == -1);
    CHECK(termo_pty_resize(NULL, 80, 24) == -1);
    CHECK(termo_pty_wait(NULL, NULL, 0) == -1);
    termo_pty_wake(NULL);
    termo_pty_terminate(NULL);
    termo_pty_free(NULL);
  }

  char out[4096];
  int code = -1;
  const char *cmd1[] = {"/bin/sh", "-c", "printf 'hello'; exit 7", NULL};
  run_command(cmd1, "xterm-256color", 0, 0, out, sizeof(out), &code);
  CHECK(strstr(out, "hello") != NULL);
  CHECK(code == 7);
  CHECK(strstr(out, "exec") == NULL);

  const char *cmd2[] = {"/bin/sh", "-c", "stty size; exit 0", NULL};
  out[0] = '\0';
  run_command(cmd2, "xterm-256color", 0, 0, out, sizeof(out), &code);
  CHECK(strstr(out, "10 40") != NULL);
  CHECK(code == 0);

  out[0] = '\0';
  const char *cmd3[] = {"/bin/sh", "-c", "stty size; exit 0", NULL};
  run_command(cmd3, "xterm-256color", 50, 20, out, sizeof(out), &code);
  CHECK(strstr(out, "20 50") != NULL);

  out[0] = '\0';
  const char *cmd4[] = {"/bin/sh", "-c",
                        "printf '%s:%s:%s:%s' \"$TERM\" \"$COLORTERM\" "
                        "\"$TERM_PROGRAM\" \"$TERM_PROGRAM_VERSION\"; exit 0",
                        NULL};
  run_command(cmd4, "xterm-256color", 0, 0, out, sizeof(out), &code);
  CHECK(strstr(out, "xterm-256color:truecolor:termo:0.1.0") != NULL);

  /* A minimal GUI environment must still get a UTF-8 locale (tmux needs it). */
  unsetenv("LC_ALL");
  unsetenv("LC_CTYPE");
  unsetenv("LANG");
  out[0] = '\0';
  const char *cmd_locale[] = {
      "/bin/sh", "-c",
      "printf '%s|%s' \"${LC_CTYPE}\" \"${LANG}\"; exit 0", NULL};
  run_command(cmd_locale, "xterm-256color", 0, 0, out, sizeof(out), &code);
  CHECK(strstr(out, "UTF-8") != NULL);

  /* Interactive write/read through the PTY. */
  TermoPty *pty = NULL;
  char err[256];
  const char *cmd5[] = {"/bin/sh", "-c",
                        "read line; printf 'got:%s\\n' \"$line\"; exit 0", NULL};
  pty = termo_pty_spawn(cmd5, "xterm-256color", 40, 10, err, sizeof(err));
  CHECK(pty != NULL);
  CHECK(termo_pty_write(pty, "hi\n", 3) == 0);
  size_t total = 0;
  for (;;) {
    char buf[512];
    long n = termo_pty_read(pty, buf, sizeof(buf));
    if (n == 0) break;
    CHECK(n > 0);
    if (total + (size_t)n + 1 < sizeof(out)) {
      memcpy(out + total, buf, (size_t)n);
      total += (size_t)n;
      out[total] = '\0';
    }
  }
  CHECK(strstr(out, "got:hi") != NULL);
  CHECK(termo_pty_wait(pty, &code, 2000) == 1);
  CHECK(code == 0);
  termo_pty_free(pty);

  /* Read timeout reports no data, and wake cancels a blocked reader. */
  {
    const char *waiting[] = {"/bin/sh", "-c", "read line; exit 0", NULL};
    pty = termo_pty_spawn(waiting, "xterm-256color", 40, 10, err, sizeof(err));
    CHECK(pty != NULL);
    char buf[64];
    CHECK(termo_pty_read_timeout(pty, buf, sizeof(buf), 20) == -3);
    CHECK(termo_pty_wait(pty, &code, 0) == 0);
    CHECK(termo_pty_wait(pty, &code, 10) == 0);
    termo_pty_wake(pty);
    termo_pty_wake(pty);
    CHECK(termo_pty_read_timeout(pty, buf, sizeof(buf), 100) == -2);
    termo_pty_free(pty);

    const char *sleeping[] = {"/bin/sh", "-c", "sleep 5", NULL};
    pty = termo_pty_spawn(sleeping, "xterm-256color", 40, 10, err, sizeof(err));
    CHECK(pty != NULL);
    ReaderArgs args = {.pty = pty, .result = 0};
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, cancel_reader, &args) == 0);
    termo_pty_wake(pty);
    CHECK(pthread_join(thread, NULL) == 0);
    CHECK(args.result == -2);
    termo_pty_free(pty);
  }

  /* EXEC failure is reported on the PTY and exits 127. */
  {
    const char *bad_exec[] = {"/nonexistent/termo-test-command", NULL};
    out[0] = '\0';
    run_command(bad_exec, "xterm-256color", 0, 0, out, sizeof(out), &code);
    CHECK(code == 127);
    CHECK(strstr(out, "exec") != NULL);
    CHECK(strstr(out, "/nonexistent/termo-test-command") != NULL);
  }

  /* Large output burst through the PTY. */
  {
    const char *big_out[] = {
        "/bin/sh", "-c",
        "dd if=/dev/zero bs=4096 count=32 2>/dev/null | tr '\\000' x; exit 0",
        NULL};
    pty = termo_pty_spawn(big_out, "xterm-256color", 80, 24, err,
                          sizeof(err));
    CHECK(pty != NULL);
    char buf[4096];
    size_t count = 0;
    bool all_x = true;
    for (;;) {
      long n = termo_pty_read(pty, buf, sizeof(buf));
      if (n == 0) break;
      CHECK(n > 0);
      for (long i = 0; i < n; i++)
        if (buf[i] != 'x') all_x = false;
      count += (size_t)n;
    }
    CHECK(count == 32u * 4096u);
    CHECK(all_x);
    CHECK(termo_pty_wait(pty, &code, 2000) == 1);
    CHECK(code == 0);
    termo_pty_free(pty);
  }

  /* Large input burst through the PTY, after the child switches to raw mode. */
  {
    const char *raw_reader[] = {
        "/bin/sh", "-c",
        "stty raw -echo; printf 'READY\\n'; dd bs=1024 count=64 of=/dev/null 2>/dev/null; "
        "printf 'DONE\\n'; exit 0",
        NULL};
    pty = termo_pty_spawn(raw_reader, "xterm-256color", 80, 24, err,
                          sizeof(err));
    CHECK(pty != NULL);
    char seen[256] = {0};
    size_t seen_len = 0;
    bool ready = false;
    while (!ready) {
      char buf[128];
      long n = termo_pty_read_timeout(pty, buf, sizeof(buf), 2000);
      CHECK(n > 0);
      for (long i = 0; i < n && seen_len + 1 < sizeof(seen); i++) {
        seen[seen_len++] = buf[i];
        seen[seen_len] = '\0';
      }
      ready = strstr(seen, "READY") != NULL;
    }
    size_t payload = 64u * 1024u;
    char *data = malloc(payload);
    CHECK(data != NULL);
    memset(data, 'z', payload);
    CHECK(termo_pty_write(pty, data, payload) == 0);
    free(data);
    out[0] = '\0';
    total = 0;
    for (;;) {
      char buf[512];
      long n = termo_pty_read(pty, buf, sizeof(buf));
      if (n == 0) break;
      CHECK(n > 0);
      if (total + (size_t)n + 1 < sizeof(out)) {
        memcpy(out + total, buf, (size_t)n);
        total += (size_t)n;
        out[total] = '\0';
      }
    }
    CHECK(strstr(out, "DONE") != NULL);
    /* Raw mode disables echo, so the 64 KiB input must not come back. */
    CHECK(total < 1024);
    CHECK(termo_pty_wait(pty, &code, 2000) == 1);
    CHECK(code == 0);
    termo_pty_free(pty);
  }

  /* Resize validation clamps invalid geometry and reaches the child. */
  {
    const char *resize_cmd[] = {
        "/bin/sh", "-c",
        "printf 'READY\\n'; read line; stty size; printf 'DONE\\n'; exit 0",
        NULL};
    pty = termo_pty_spawn(resize_cmd, "xterm-256color", 40, 10, err,
                          sizeof(err));
    CHECK(pty != NULL);
    char seen[64] = {0};
    size_t seen_len = 0;
    while (strstr(seen, "READY") == NULL) {
      char buf[64];
      long n = termo_pty_read_timeout(pty, buf, sizeof(buf), 2000);
      CHECK(n > 0);
      for (long i = 0; i < n && seen_len + 1 < sizeof(seen); i++) {
        seen[seen_len++] = buf[i];
        seen[seen_len] = '\0';
      }
    }
    CHECK(termo_pty_resize(pty, 0, 0) == 0);
    CHECK(termo_pty_write(pty, "\n", 1) == 0);
    out[0] = '\0';
    total = 0;
    for (;;) {
      char buf[256];
      long n = termo_pty_read(pty, buf, sizeof(buf));
      if (n == 0) break;
      CHECK(n > 0);
      if (total + (size_t)n + 1 < sizeof(out)) {
        memcpy(out + total, buf, (size_t)n);
        total += (size_t)n;
        out[total] = '\0';
      }
    }
    CHECK(strstr(out, "1 1") != NULL);
    CHECK(strstr(out, "DONE") != NULL);
    CHECK(termo_pty_wait(pty, &code, 2000) == 1);
    CHECK(code == 0);
    termo_pty_free(pty);
  }

  /* Repeated spawn/free cycles clean up child processes and descriptors. */
  {
    const char *quick[] = {"/bin/sh", "-c", "exit 0", NULL};
    for (int i = 0; i < 4; i++) {
      pty = termo_pty_spawn(quick, "xterm-256color", 40, 10, err,
                            sizeof(err));
      CHECK(pty != NULL);
      for (;;) {
        char buf[64];
        long n = termo_pty_read(pty, buf, sizeof(buf));
        if (n == 0) break;
        CHECK(n > 0);
      }
      CHECK(termo_pty_wait(pty, &code, 2000) == 1);
      CHECK(code == 0);
      termo_pty_free(pty);
    }
  }

  printf("test_pty: ok\n");
  return 0;
}
