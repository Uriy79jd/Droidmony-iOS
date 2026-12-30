/* The first moments of a run, written down so that the next run can tell what happened, also when the app died before it showed anything
 * (app/early.c). Two small files in Library/Application Support: "early-stage" (how far the run got) and "early-crash" (the signal or
 * exception that ended it). */
#include <stdbool.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
void early_begin(void);                     /* first thing in main(): reads what the run before left, then watches this run */
void early_stage(const char *what);         /* this run got so far (a short plain word or two) */
bool early_reached(const char *what);       /* this run has passed that stage */
const char *early_stages(void);            /* this run's stages so far, one a line */
/* What the run before left: its last stage and how it ended, as text (empty when it got to the screen and nothing was caught). */
const char *early_before(void);
bool early_before_failed(void);             /* the run before died before its screen was up, or a crash was caught */
void early_note(const char *text, size_t n);            /* appended to early-crash (open/write/close only: also from a signal handler) */
void early_on_signal(int sig, void *info, void *context);     /* also called by Harbor's own fault handler (kernel/port.c) */
#ifdef __cplusplus
}
#endif
