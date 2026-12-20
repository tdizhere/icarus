#ifndef ICARUS_UI_CONTROL_H
#define ICARUS_UI_CONTROL_H

#include <windows.h>

/* Resolve one exact, visible, enabled, non-password control in the current
 * foreground window. Returns its physical screen point and owning root.
 * This only observes UI state. The caller must authorize and recheck input. */
int ui_find_click_target(HWND foreground, const wchar_t *label, POINT *point, HWND *root);
/* Parse a standalone "click [on] <label>" request from the user. */
int ui_parse_click_request(const char *task, wchar_t label[97]);

#endif
