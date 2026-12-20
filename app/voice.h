#ifndef ICARUS_VOICE_H
#define ICARUS_VOICE_H

#include <wchar.h>

/* Local SAPI dictation. A WAV path is optional and is used only for testing. */
int icarus_voice_run(int execute, const wchar_t *wav_path, int preview_only);

#endif
