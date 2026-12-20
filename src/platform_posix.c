#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "platform.h"

#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

struct TermoPty {
  int master;
  int wake_r;
  int wake_w;
  int wake_sent;
  pid_t pid;
  int reaped;
  int exit_code;
};

static int set_cloexec(int fd) {
  int flags = fcntl(fd, F_GETFD);
  if (flags < 0) return -1;
  return fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

static int set_nonblock(int fd) {
  int flags = fcntl(fd, F_GETFL);
  if (flags < 0) return -1;
  return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static void sleep_ms(int ms) {
  struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L};
  nanosleep(&ts, NULL);
}

static void close_fd(int *fd) {
  if (*fd >= 0) {
    close(*fd);
    *fd = -1;
  }
}

static int status_to_exit_code(int status) {
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
  return 1;
}

TermoPty *termo_pty_spawn(const char *const argv[], const char *term, int cols,
                          int rows, char *err, size_t err_cap) {
  if (!argv || !argv[0] || cols <= 0 || rows <= 0) {
    snprintf(err, err_cap, "invalid spawn arguments");
    return NULL;
  }

  /* A GUI app launched from Finder may have a minimal environment. Fill in
   * the login fields and a UTF-8 locale the child shell/tmux expects. Without
   * a UTF-8 LC_CTYPE/LANG, tmux runs in C locale and replaces accented and
   * box/block characters with underscores. */
#ifdef __APPLE__
  const char *utf8_locale = "en_US.UTF-8";
#else
  const char *utf8_locale = "C.UTF-8";
#endif
  struct passwd *pw = getpwuid(getuid());
  if (pw) {
    if ((!getenv("HOME") || !getenv("HOME")[0]) && pw->pw_dir && pw->pw_dir[0])
      setenv("HOME", pw->pw_dir, 1);
    if ((!getenv("USER") || !getenv("USER")[0]) && pw->pw_name &&
        pw->pw_name[0])
      setenv("USER", pw->pw_name, 1);
    if ((!getenv("LOGNAME") || !getenv("LOGNAME")[0]) && pw->pw_name &&
        pw->pw_name[0])
      setenv("LOGNAME", pw->pw_name, 1);
    if ((!getenv("SHELL") || !getenv("SHELL")[0]) && pw->pw_shell &&
        pw->pw_shell[0])
      setenv("SHELL", pw->pw_shell, 1);
  }
  const char *lc_all = getenv("LC_ALL");
  if (!lc_all || !lc_all[0]) {
    const char *lc_ctype = getenv("LC_CTYPE");
    if (!lc_ctype || !lc_ctype[0] || strcmp(lc_ctype, "C") == 0 ||
        strcmp(lc_ctype, "POSIX") == 0)
      setenv("LC_CTYPE", utf8_locale, 1);
    const char *lang = getenv("LANG");
    if (!lang || !lang[0] || strcmp(lang, "C") == 0 ||
        strcmp(lang, "POSIX") == 0)
      setenv("LANG", utf8_locale, 1);
  }

  TermoPty *pty = calloc(1, sizeof(*pty));
  if (!pty) {
    snprintf(err, err_cap, "out of memory");
    return NULL;
  }
  pty->master = -1;
  pty->wake_r = -1;
  pty->wake_w = -1;
  pty->pid = -1;

  int master = posix_openpt(O_RDWR | O_NOCTTY);
  if (master < 0) {
    snprintf(err, err_cap, "posix_openpt: %s", strerror(errno));
    free(pty);
    return NULL;
  }
  set_cloexec(master);
  if (grantpt(master) != 0 || unlockpt(master) != 0) {
    snprintf(err, err_cap, "grantpt/unlockpt: %s", strerror(errno));
    close(master);
    free(pty);
    return NULL;
  }
  const char *slave_name = ptsname(master);
  if (!slave_name) {
    snprintf(err, err_cap, "ptsname: %s", strerror(errno));
    close(master);
    free(pty);
    return NULL;
  }
  char slave_path[256];
  if (snprintf(slave_path, sizeof(slave_path), "%s", slave_name) >=
      (int)sizeof(slave_path)) {
    snprintf(err, err_cap, "slave pty path too long");
    close(master);
    free(pty);
    return NULL;
  }
  int slave = open(slave_path, O_RDWR | O_NOCTTY);
  if (slave < 0) {
    snprintf(err, err_cap, "open %s: %s", slave_path, strerror(errno));
    close(master);
    free(pty);
    return NULL;
  }
  set_cloexec(slave);

  struct winsize ws;
  memset(&ws, 0, sizeof(ws));
  ws.ws_col = (unsigned short)cols;
  ws.ws_row = (unsigned short)rows;
  ioctl(slave, TIOCSWINSZ, &ws);

  int wake[2];
  if (pipe(wake) != 0) {
    snprintf(err, err_cap, "pipe: %s", strerror(errno));
    close(slave);
    close(master);
    free(pty);
    return NULL;
  }
  set_cloexec(wake[0]);
  set_cloexec(wake[1]);
  set_nonblock(wake[0]);
  set_nonblock(wake[1]);

  pid_t pid = fork();
  if (pid < 0) {
    snprintf(err, err_cap, "fork: %s", strerror(errno));
    close(wake[0]);
    close(wake[1]);
    close(slave);
    close(master);
    free(pty);
    return NULL;
  }

  if (pid == 0) {
    /* Child. */
    close(master);
    close(wake[0]);
    close(wake[1]);

    if (setsid() < 0) _exit(126);
    if (ioctl(slave, TIOCSCTTY, 0) < 0) _exit(126);
    if (dup2(slave, STDIN_FILENO) < 0 || dup2(slave, STDOUT_FILENO) < 0 ||
        dup2(slave, STDERR_FILENO) < 0)
      _exit(126);
    if (slave > STDERR_FILENO) close(slave);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    const int sigs[] = {SIGINT,  SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU,
                        SIGCHLD, SIGPIPE, SIGTERM, SIGHUP};
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
      sigaction(sigs[i], &sa, NULL);
    sigset_t empty;
    sigemptyset(&empty);
    sigprocmask(SIG_SETMASK, &empty, NULL);

    if (term && term[0]) setenv("TERM", term, 1);
    setenv("COLORTERM", "truecolor", 1);
    setenv("TERM_PROGRAM", TERMO_NAME, 1);
    setenv("TERM_PROGRAM_VERSION", TERMO_VERSION, 1);
    unsetenv("LINES");
    unsetenv("COLUMNS");

    execvp(argv[0], (char *const *)argv);
    dprintf(STDERR_FILENO, "%s: exec %s: %s\r\n", TERMO_NAME, argv[0],
            strerror(errno));
    _exit(127);
  }

  /* Parent. */
  close(slave);
  set_nonblock(master);
  pty->master = master;
  pty->wake_r = wake[0];
  pty->wake_w = wake[1];
  pty->pid = pid;
  return pty;
}

long termo_pty_read_timeout(TermoPty *pty, void *buf, size_t cap,
                            int timeout_ms) {
  if (!pty || pty->master < 0) return -2;
  if (!buf || cap == 0) return -1;

  for (;;) {
    struct pollfd fds[2];
    fds[0].fd = pty->master;
    fds[0].events = POLLIN;
    fds[0].revents = 0;
    fds[1].fd = pty->wake_r;
    fds[1].events = POLLIN;
    fds[1].revents = 0;

    int r = poll(fds, 2, timeout_ms);
    if (r < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    if (r == 0) return -3;
    if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) return -2;
    if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
      ssize_t n = read(pty->master, buf, cap);
      if (n > 0) return (long)n;
      if (n == 0) return 0;
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        if (fds[0].revents & (POLLHUP | POLLERR)) return 0;
        continue;
      }
      if (errno == EIO) return 0;
      return -1;
    }
  }
}

long termo_pty_read(TermoPty *pty, void *buf, size_t cap) {
  return termo_pty_read_timeout(pty, buf, cap, -1);
}

int termo_pty_write(TermoPty *pty, const void *data, size_t len) {
  if (!pty || pty->master < 0) return -1;
  const unsigned char *p = data;
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(pty->master, p + off, len - off);
    if (n > 0) {
      off += (size_t)n;
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      struct pollfd fds[2];
      fds[0].fd = pty->master;
      fds[0].events = POLLOUT;
      fds[0].revents = 0;
      fds[1].fd = pty->wake_r;
      fds[1].events = POLLIN;
      fds[1].revents = 0;
      int r = poll(fds, 2, 1000);
      if (r < 0 && errno != EINTR) return -1;
      if (r > 0 && (fds[1].revents & (POLLIN | POLLHUP | POLLERR))) return -1;
      continue;
    }
    return -1;
  }
  return 0;
}

int termo_pty_resize(TermoPty *pty, int cols, int rows) {
  if (!pty || pty->master < 0) return -1;
  if (cols <= 0) cols = 1;
  if (rows <= 0) rows = 1;
  struct winsize ws;
  memset(&ws, 0, sizeof(ws));
  ws.ws_col = (unsigned short)cols;
  ws.ws_row = (unsigned short)rows;
  while (ioctl(pty->master, TIOCSWINSZ, &ws) < 0) {
    if (errno == EINTR) continue;
    return -1;
  }
  return 0;
}

void termo_pty_wake(TermoPty *pty) {
  if (!pty || pty->wake_w < 0 || pty->wake_sent) return;
  pty->wake_sent = 1;
  unsigned char b = 1;
  ssize_t n = write(pty->wake_w, &b, 1);
  (void)n;
}

int termo_pty_wait(TermoPty *pty, int *exit_code, int timeout_ms) {
  if (!pty || pty->pid <= 0) return -1;
  if (pty->reaped) {
    if (exit_code) *exit_code = pty->exit_code;
    return 1;
  }
  int elapsed = 0;
  for (;;) {
    int status = 0;
    pid_t r = waitpid(pty->pid, &status, WNOHANG);
    if (r == pty->pid) {
      pty->reaped = 1;
      pty->exit_code = status_to_exit_code(status);
      if (exit_code) *exit_code = pty->exit_code;
      return 1;
    }
    if (r < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    if (timeout_ms == 0) return 0;
    if (timeout_ms > 0 && elapsed >= timeout_ms) return 0;
    int step = 10;
    if (timeout_ms > 0 && timeout_ms - elapsed < step) step = timeout_ms - elapsed;
    sleep_ms(step);
    if (timeout_ms > 0) elapsed += step;
  }
}

void termo_pty_terminate(TermoPty *pty) {
  if (!pty || pty->pid <= 0 || pty->reaped) return;
  pid_t pid = pty->pid;
  if (kill(-pid, SIGHUP) != 0) kill(pid, SIGHUP);
  if (termo_pty_wait(pty, NULL, 200) == 1) return;
  if (kill(-pid, SIGTERM) != 0) kill(pid, SIGTERM);
  if (termo_pty_wait(pty, NULL, 200) == 1) return;
  if (kill(-pid, SIGKILL) != 0) kill(pid, SIGKILL);
  termo_pty_wait(pty, NULL, -1);
}

void termo_pty_free(TermoPty *pty) {
  if (!pty) return;
  close_fd(&pty->master);
  close_fd(&pty->wake_r);
  close_fd(&pty->wake_w);
  termo_pty_terminate(pty);
  free(pty);
}
