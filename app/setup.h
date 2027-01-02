/* "Skip Setup" in the three-finger menu (app/setup.c). */
#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Before HarmonyOS starts: its settings say that the setup is done (on), or what they said before it was skipped (off). root: the folder of
 * the installed system. Returns what was done, in a word for the report; the text stays until the next call. */
const char *setup_settings(const char *root, bool on);
/* Is the setup skipped? Set by the menu, from the next start on. */
bool setup_skipped(const char *root);
bool setup_skip(const char *root, bool on);
#ifdef __cplusplus
}
#endif
