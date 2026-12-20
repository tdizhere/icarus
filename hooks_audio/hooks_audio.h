#ifndef SKYDIVE_HOOKS_AUDIO_H
#define SKYDIVE_HOOKS_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "safety_gate.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================= */
/* Ticket TKT-013: Low-level input hook state machine + Win32 LL wrapper     */
/* Zero dynamic allocation, < 1 ms non-blocking callbacks, QPC-only timing.  */
/* ========================================================================= */

/* Win32 message & flag mirrors (verified via _Static_assert in .c) */
#define HA_WM_KEYDOWN                   0x0100u
#define HA_WM_KEYUP                     0x0101u
#define HA_WM_SYSKEYDOWN                0x0104u
#define HA_WM_SYSKEYUP                  0x0105u

#define HA_WM_MOUSEMOVE                 0x0200u
#define HA_WM_LBUTTONDOWN               0x0201u
#define HA_WM_LBUTTONUP                 0x0202u
#define HA_WM_RBUTTONDOWN               0x0204u
#define HA_WM_RBUTTONUP                 0x0205u
#define HA_WM_MBUTTONDOWN               0x0207u
#define HA_WM_MBUTTONUP                 0x0208u
#define HA_WM_MOUSEWHEEL                0x020Au
#define HA_WM_XBUTTONDOWN               0x020Bu
#define HA_WM_XBUTTONUP                 0x020Cu
#define HA_WM_MOUSEHWHEEL               0x020Eu

#define HA_VK_CONTROL                   0x11u
#define HA_VK_ESCAPE                    0x1Bu
#define HA_VK_SPACE                     0x20u
#define HA_VK_LCONTROL                  0xA2u
#define HA_VK_RCONTROL                  0xA3u

#define HA_KEY_FLAG_LOWER_IL_INJECTED   0x02u
#define HA_KEY_FLAG_INJECTED            0x10u
#define HA_MOUSE_FLAG_INJECTED          0x01u
#define HA_MOUSE_FLAG_LOWER_IL_INJECTED 0x02u

/* Handler result bitmask */
#define HA_EV_NONE                      0u
#define HA_EV_IGNORED_INJECT            (1u << 0)
#define HA_EV_PREEMPTED                 (1u << 1)
#define HA_EV_KILL_TRIGGERED            (1u << 2)
#define HA_EV_PTT_STARTED               (1u << 3)
#define HA_EV_PTT_STOPPED               (1u << 4)
#define HA_EV_SWALLOW                   (1u << 5)

typedef enum {
    HA_PTT_HOLD   = 0, /* Active while Ctrl+Space is held down */
    HA_PTT_TOGGLE = 1  /* Toggles on each fresh Ctrl+Space key-down */
} ha_ptt_mode_t;

typedef struct {
    uint32_t msg;       /* HA_WM_KEY* / HA_WM_SYSKEY* */
    uint32_t vk_code;   /* Win32 virtual key code */
    uint32_t scan_code;
    uint32_t flags;     /* KBDLLHOOKSTRUCT.flags */
    int64_t  qpc_tick;  /* Monotonic QPC tick (> 0 for double-Escape timing) */
} ha_key_event_t;

typedef struct {
    uint32_t msg;        /* HA_WM_MOUSE* */
    int32_t  x;
    int32_t  y;
    uint32_t mouse_data;
    uint32_t flags;      /* MSLLHOOKSTRUCT.flags */
    int64_t  qpc_tick;   /* Monotonic QPC tick */
} ha_mouse_event_t;

typedef struct {
    sg_control_state_t *control;          /* Non-owning pointer */
    ha_ptt_mode_t       ptt_mode;
    volatile int32_t    ptt_active;       /* 1 while push-to-talk active */
    volatile int32_t    ctrl_left_down;
    volatile int32_t    ctrl_right_down;
    volatile int32_t    ctrl_gen_down;
    volatile int32_t    space_down;       /* Suppresses auto-repeat toggling */
    volatile int32_t    space_was_ptt;    /* Tracks Space release after PTT start */
    volatile int32_t    esc_down;         /* Suppresses auto-repeat kill trigger */
    volatile int32_t    last_mouse_x;
    volatile int32_t    last_mouse_y;
    volatile int32_t    has_mouse_pos;
    volatile int64_t    mouse_preempt_px; /* Min Manhattan px move (0 = any move) */
    volatile uint32_t   event_count;
    volatile int64_t    last_event_qpc;
} ha_input_state_t;

typedef struct {
    void             *kbd_hook;
    void             *mouse_hook;
    void             *owner;
    volatile int32_t  installed;
} ha_hooks_handle_t;

void     ha_input_init(ha_input_state_t *in, sg_control_state_t *ctrl, ha_ptt_mode_t mode);
void     ha_input_set_mouse_threshold(ha_input_state_t *in, int64_t min_manhattan_px);
void     ha_input_reset(ha_input_state_t *in);
uint32_t ha_handle_key_event(ha_input_state_t *in, const ha_key_event_t *ev);
uint32_t ha_handle_mouse_event(ha_input_state_t *in, const ha_mouse_event_t *ev);
bool     ha_is_ptt_active(const ha_input_state_t *in);

/* Win32 WH_KEYBOARD_LL / WH_MOUSE_LL install & remove.
 * Calling thread must run a Win32 message pump while hooks remain installed.
 * Callbacks perform zero blocking I/O and zero dynamic allocation. */
bool ha_hooks_install(ha_hooks_handle_t *h, ha_input_state_t *state);
void ha_hooks_remove(ha_hooks_handle_t *h);

/* ========================================================================= */
/* Ticket TKT-014: Fixed 1 s PCM ring (SPSC atomic) + < 1 MB energy/ZCR VAD  */
/* ========================================================================= */

#define HA_AUDIO_SAMPLE_RATE    16000u
#define HA_PCM_1S_SAMPLES       HA_AUDIO_SAMPLE_RATE /* 16000 * 2 B = 32000 B (1.0 s) */
#define HA_PCM_RING_MAX_SAMPLES 0x3FFFFFFFu          /* Keeps 2*cap < INT32_MAX */

/* Caller-supplied atomic SPSC ring using indices in [0, 2*capacity).
 * Producer exclusively updates head; consumer exclusively updates tail.
 * Never overwrites unread samples (drop-new on full, counted in dropped_samples). */
typedef struct {
    int16_t           *storage;
    uint32_t           capacity;
    volatile uint32_t  head;
    volatile uint32_t  tail;
    volatile uint64_t  dropped_samples;
} ha_pcm_ring_t;

/* Fixed static 1-second 16 kHz mono int16 ring (32,000 B payload). */
typedef struct {
    ha_pcm_ring_t ring;
    int16_t       storage[HA_PCM_1S_SAMPLES];
} ha_pcm_ring_1s_t;

bool   ha_pcm_ring_init(ha_pcm_ring_t *r, int16_t *storage, size_t capacity_samples);
bool   ha_pcm_ring_1s_init(ha_pcm_ring_1s_t *r);
void   ha_pcm_ring_reset(ha_pcm_ring_t *r);
size_t ha_pcm_ring_available_read(const ha_pcm_ring_t *r);
size_t ha_pcm_ring_available_write(const ha_pcm_ring_t *r);
size_t ha_pcm_ring_write(ha_pcm_ring_t *r, const int16_t *samples, size_t count);
size_t ha_pcm_ring_read(ha_pcm_ring_t *r, int16_t *out_samples, size_t count);

/* Shared-mode WASAPI capture. Start, poll and stop on the same COM thread.
 * Start opens the microphone; callers must obtain user permission first. */
typedef struct {
    void *client;
    void *capture;
    bool com_initialized;
} ha_wasapi_t;
bool ha_wasapi_start(ha_wasapi_t *session);
bool ha_wasapi_poll(ha_wasapi_t *session, ha_pcm_ring_t *ring);
void ha_wasapi_stop(ha_wasapi_t *session);

/* VAD output flags */
#define HA_VAD_NONE          0u
#define HA_VAD_SPEECH_START  (1u << 0)
#define HA_VAD_SPEECH_ACTIVE (1u << 1)
#define HA_VAD_SPEECH_END    (1u << 2)

typedef struct {
    float    rms_threshold;   /* Normalized [0.0, 1.0]; default 0.015f */
    float    zcr_min;         /* Min zero-crossing rate [0.0, 1.0]; default 0.005f */
    float    zcr_max;         /* Max zero-crossing rate [0.0, 1.0]; default 0.50f */
    uint32_t attack_frames;   /* Consecutive voiced frames to trigger start (min 1) */
    uint32_t hangover_frames; /* Consecutive unvoiced frames held active before end */
} ha_vad_config_t;

typedef struct {
    uint32_t flags;        /* HA_VAD_* bitmask */
    bool     frame_voiced; /* True if this frame alone met RMS + ZCR criteria */
    float    rms;          /* Normalized RMS in [0.0, 1.0] */
    float    zcr;          /* Zero-crossing rate in [0.0, 1.0] */
} ha_vad_result_t;

typedef struct {
    ha_vad_config_t cfg;
    bool            in_speech;
    uint32_t        attack_count;
    uint32_t        hangover_count;
    uint64_t        frames_processed;
    uint64_t        speech_frames;
    int16_t         prev_sample;
    bool            has_prev_sample;
} ha_vad_state_t;

ha_vad_config_t ha_vad_default_config(void);
bool            ha_vad_init(ha_vad_state_t *vad, const ha_vad_config_t *cfg);
void            ha_vad_reset(ha_vad_state_t *vad);
ha_vad_result_t ha_vad_process_frame(ha_vad_state_t *vad,
                                     const int16_t  *samples,
                                     size_t          count);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_HOOKS_AUDIO_H */
