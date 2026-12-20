#ifndef TERMO_PLATFORM_H
#define TERMO_PLATFORM_H

#include <stddef.h>

/* Platform process layer: PTY creation, child lifecycle, I/O.
 * It knows nothing about SDL, VT parsing, or rendering. */

typedef struct TermoPty TermoPty;

/* Start argv on a new pseudo-terminal of cols x rows. If term is non-NULL it
 * is exported as TERM in the child environment. Returns NULL and fills err on
 * failure. */
TermoPty *termo_pty_spawn(const char *const argv[], const char *term, int cols,
                          int rows, char *err, size_t err_cap);

/* Blocking read. Returns >0 bytes read, 0 on EOF, -1 on error, -2 if the read
 * was cancelled by termo_pty_wake(). */
long termo_pty_read(TermoPty *pty, void *buf, size_t cap);

/* Like termo_pty_read(), but waits at most timeout_ms (negative = forever).
 * Returns -3 if the timeout expired before any data or EOF arrived. */
long termo_pty_read_timeout(TermoPty *pty, void *buf, size_t cap,
                            int timeout_ms);

/* Write all bytes to the child. Returns 0 on success, -1 on error. */
int termo_pty_write(TermoPty *pty, const void *data, size_t len);

/* Propagate terminal geometry to the PTY. Returns 0 on success, -1 on error. */
int termo_pty_resize(TermoPty *pty, int cols, int rows);

/* Wake any thread blocked in termo_pty_read() or termo_pty_write(). */
void termo_pty_wake(TermoPty *pty);

/* Poll for child exit. timeout_ms: 0 non-blocking, <0 wait forever, >0 wait
 * up to timeout_ms. Returns 1 if exited (fills exit_code if non-NULL),
 * 0 if still running, -1 on error. */
int termo_pty_wait(TermoPty *pty, int *exit_code, int timeout_ms);

/* Ask the child process (group) to terminate and reap it. */
void termo_pty_terminate(TermoPty *pty);

/* Close handles, terminate any remaining child, and free the object. */
void termo_pty_free(TermoPty *pty);

#endif
