#include "platform.h"

#include <signal.h>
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
  CHECK(termo_pty_wait(pty, exit_code, 2000) == 1);
  termo_pty_free(pty);
  return total;
}

int main(void) {
  signal(SIGALRM, on_alarm);
  alarm(10);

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
                        "printf '%s:%s' \"$TERM\" \"$COLORTERM\"; exit 0", NULL};
  run_command(cmd4, "xterm-256color", 0, 0, out, sizeof(out), &code);
  CHECK(strstr(out, "xterm-256color:truecolor") != NULL);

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

  printf("test_pty: ok\n");
  return 0;
}
