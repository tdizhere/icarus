#ifndef ICARUS_SESSION_H
#define ICARUS_SESSION_H

/* Interactive session. Task text is supplied by the user at launch. */
int icarus_session_run(const char *task, int execute);
int icarus_vision_smoke(void);
int icarus_cursor_check(void);

#endif
