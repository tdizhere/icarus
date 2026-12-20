#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#define COBJMACROS

#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <string.h>

#include "hooks_audio.h"

bool ha_wasapi_start(ha_wasapi_t *session)
{
    IMMDeviceEnumerator *enumerator = NULL;
    IMMDevice *device = NULL;
    IAudioClient *client = NULL;
    IAudioCaptureClient *capture = NULL;
    WAVEFORMATEX format;
    HRESULT hr;
    if (!session) return false;
    memset(session, 0, sizeof(*session));
    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr)) return false;
    session->com_initialized = true;
    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                          &IID_IMMDeviceEnumerator, (void **)&enumerator);
    if (SUCCEEDED(hr)) hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eCapture, eConsole, &device);
    if (SUCCEEDED(hr)) hr = IMMDevice_Activate(device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&client);
    memset(&format, 0, sizeof(format));
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 1;
    format.nSamplesPerSec = HA_AUDIO_SAMPLE_RATE;
    format.wBitsPerSample = 16;
    format.nBlockAlign = 2;
    format.nAvgBytesPerSec = HA_AUDIO_SAMPLE_RATE * 2u;
    if (SUCCEEDED(hr)) hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
        1000000, 0, &format, NULL);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(client, &IID_IAudioCaptureClient, (void **)&capture);
    if (SUCCEEDED(hr)) hr = IAudioClient_Start(client);
    if (device) IMMDevice_Release(device);
    if (enumerator) IMMDeviceEnumerator_Release(enumerator);
    if (FAILED(hr)) {
        if (capture) IAudioCaptureClient_Release(capture);
        if (client) IAudioClient_Release(client);
        ha_wasapi_stop(session);
        return false;
    }
    session->client = client;
    session->capture = capture;
    return true;
}

bool ha_wasapi_poll(ha_wasapi_t *session, ha_pcm_ring_t *ring)
{
    IAudioCaptureClient *capture;
    unsigned packets;
    if (!session || !session->capture || !ring) return false;
    capture = (IAudioCaptureClient *)session->capture;
    for (packets = 0; packets < 32u; ++packets) {
        UINT32 available = 0, frames = 0;
        DWORD flags = 0;
        BYTE *data = NULL;
        HRESULT hr = IAudioCaptureClient_GetNextPacketSize(capture, &available);
        if (FAILED(hr)) return false;
        if (available == 0) return true;
        hr = IAudioCaptureClient_GetBuffer(capture, &data, &frames, &flags, NULL, NULL);
        if (FAILED(hr)) return false;
        if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
            static const int16_t silence[320] = {0};
            UINT32 left = frames;
            while (left) {
                UINT32 n = left > 320u ? 320u : left;
                (void)ha_pcm_ring_write(ring, silence, n);
                left -= n;
            }
        } else if (data) {
            (void)ha_pcm_ring_write(ring, (const int16_t *)data, frames);
        } else {
            (void)IAudioCaptureClient_ReleaseBuffer(capture, frames);
            return false;
        }
        if (FAILED(IAudioCaptureClient_ReleaseBuffer(capture, frames))) return false;
    }
    return true;
}

void ha_wasapi_stop(ha_wasapi_t *session)
{
    if (!session) return;
    if (session->client) (void)IAudioClient_Stop((IAudioClient *)session->client);
    if (session->capture) IAudioCaptureClient_Release((IAudioCaptureClient *)session->capture);
    if (session->client) IAudioClient_Release((IAudioClient *)session->client);
    if (session->com_initialized) CoUninitialize();
    memset(session, 0, sizeof(*session));
}

/* Verify mirrored Win32 constants at compile time. */
_Static_assert(HA_WM_KEYDOWN == WM_KEYDOWN, "HA_WM_KEYDOWN mismatch");
_Static_assert(HA_WM_KEYUP == WM_KEYUP, "HA_WM_KEYUP mismatch");
_Static_assert(HA_WM_SYSKEYDOWN == WM_SYSKEYDOWN, "HA_WM_SYSKEYDOWN mismatch");
_Static_assert(HA_WM_SYSKEYUP == WM_SYSKEYUP, "HA_WM_SYSKEYUP mismatch");
_Static_assert(HA_WM_MOUSEMOVE == WM_MOUSEMOVE, "HA_WM_MOUSEMOVE mismatch");
_Static_assert(HA_WM_LBUTTONDOWN == WM_LBUTTONDOWN, "HA_WM_LBUTTONDOWN mismatch");
_Static_assert(HA_WM_LBUTTONUP == WM_LBUTTONUP, "HA_WM_LBUTTONUP mismatch");
_Static_assert(HA_WM_RBUTTONDOWN == WM_RBUTTONDOWN, "HA_WM_RBUTTONDOWN mismatch");
_Static_assert(HA_WM_RBUTTONUP == WM_RBUTTONUP, "HA_WM_RBUTTONUP mismatch");
_Static_assert(HA_WM_MBUTTONDOWN == WM_MBUTTONDOWN, "HA_WM_MBUTTONDOWN mismatch");
_Static_assert(HA_WM_MBUTTONUP == WM_MBUTTONUP, "HA_WM_MBUTTONUP mismatch");
_Static_assert(HA_WM_MOUSEWHEEL == WM_MOUSEWHEEL, "HA_WM_MOUSEWHEEL mismatch");
_Static_assert(HA_WM_XBUTTONDOWN == WM_XBUTTONDOWN, "HA_WM_XBUTTONDOWN mismatch");
_Static_assert(HA_WM_XBUTTONUP == WM_XBUTTONUP, "HA_WM_XBUTTONUP mismatch");
_Static_assert(HA_WM_MOUSEHWHEEL == WM_MOUSEHWHEEL, "HA_WM_MOUSEHWHEEL mismatch");
_Static_assert(HA_VK_CONTROL == VK_CONTROL, "HA_VK_CONTROL mismatch");
_Static_assert(HA_VK_ESCAPE == VK_ESCAPE, "HA_VK_ESCAPE mismatch");
_Static_assert(HA_VK_SPACE == VK_SPACE, "HA_VK_SPACE mismatch");
_Static_assert(HA_VK_LCONTROL == VK_LCONTROL, "HA_VK_LCONTROL mismatch");
_Static_assert(HA_VK_RCONTROL == VK_RCONTROL, "HA_VK_RCONTROL mismatch");
_Static_assert(HA_KEY_FLAG_INJECTED == LLKHF_INJECTED, "LLKHF_INJECTED mismatch");
_Static_assert(HA_MOUSE_FLAG_INJECTED == LLMHF_INJECTED, "LLMHF_INJECTED mismatch");
#ifdef LLKHF_LOWER_IL_INJECTED
_Static_assert(HA_KEY_FLAG_LOWER_IL_INJECTED == LLKHF_LOWER_IL_INJECTED,
               "LLKHF_LOWER_IL_INJECTED mismatch");
#endif
#ifdef LLMHF_LOWER_IL_INJECTED
_Static_assert(HA_MOUSE_FLAG_LOWER_IL_INJECTED == LLMHF_LOWER_IL_INJECTED,
               "LLMHF_LOWER_IL_INJECTED mismatch");
#endif

/* ========================================================================= */
/* Static helpers (zero dynamic allocation, zero blocking calls)             */
/* ========================================================================= */

static inline uint32_t ha_load_acq_u32(const volatile uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static inline void ha_store_rel_u32(volatile uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}

static inline uint32_t ha_load_rlx_u32(const volatile uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_RELAXED);
}

static inline void ha_store_rlx_u32(volatile uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
}

static inline int32_t ha_load_acq_i32(const volatile int32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static inline void ha_store_rel_i32(volatile int32_t *p, int32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}

static inline bool ha_is_ctrl_down(const ha_input_state_t *in)
{
    return in->ctrl_left_down != 0 ||
           in->ctrl_right_down != 0 ||
           in->ctrl_gen_down != 0;
}

static inline uint64_t ha_abs_diff_i64(int64_t a, int64_t b)
{
    /* Inputs are promoted from int32_t, so difference fits in int64_t. */
    int64_t d = a - b;
    return d < 0 ? (uint64_t)(-d) : (uint64_t)d;
}

/* Portable Newton-Raphson sqrt on non-negative double (avoids -lm). */
static double ha_sqrt_nonneg(double x)
{
    double s = 1.0;
    double g;
    int i;

    if (!(x > 0.0)) return 0.0;
    while (x < 0.25) {
        x *= 4.0;
        s *= 0.5;
    }
    while (x > 1.0) {
        x *= 0.25;
        s *= 2.0;
    }
    g = 0.5 * (x + 1.0);
    for (i = 0; i < 6; ++i) {
        g = 0.5 * (g + x / g);
    }
    return g * s;
}

/* ========================================================================= */
/* TKT-013: Low-level input hook state machine                               */
/* ========================================================================= */

static PVOID volatile g_active_input = NULL;

void ha_input_init(ha_input_state_t *in, sg_control_state_t *ctrl, ha_ptt_mode_t mode)
{
    if (!in) return;
    memset(in, 0, sizeof(*in));
    in->control = ctrl;
    in->ptt_mode = (mode == HA_PTT_TOGGLE) ? HA_PTT_TOGGLE : HA_PTT_HOLD;
    in->mouse_preempt_px = 0;
}

void ha_input_set_mouse_threshold(ha_input_state_t *in, int64_t min_manhattan_px)
{
    if (!in) return;
    in->mouse_preempt_px = min_manhattan_px > 0 ? min_manhattan_px : 0;
}

void ha_input_reset(ha_input_state_t *in)
{
    if (!in) return;
    ha_store_rel_i32(&in->ptt_active, 0);
    in->ctrl_left_down = 0;
    in->ctrl_right_down = 0;
    in->ctrl_gen_down = 0;
    in->space_down = 0;
    in->space_was_ptt = 0;
    in->esc_down = 0;
    in->last_mouse_x = 0;
    in->last_mouse_y = 0;
    in->has_mouse_pos = 0;
    in->event_count = 0;
    in->last_event_qpc = 0;
}

bool ha_is_ptt_active(const ha_input_state_t *in)
{
    if (!in) return false;
    return ha_load_acq_i32(&in->ptt_active) != 0;
}

uint32_t ha_handle_key_event(ha_input_state_t *in, const ha_key_event_t *ev)
{
    bool is_down;
    bool is_up;
    uint32_t res = HA_EV_NONE;

    if (!in || !in->control || !ev) return HA_EV_NONE;

    /* Ignore injected keystrokes so agent SendInput cannot preempt itself. */
    if ((ev->flags & (HA_KEY_FLAG_INJECTED | HA_KEY_FLAG_LOWER_IL_INJECTED)) != 0u) {
        return HA_EV_IGNORED_INJECT;
    }

    in->event_count += 1u;
    in->last_event_qpc = ev->qpc_tick;

    is_down = (ev->msg == HA_WM_KEYDOWN || ev->msg == HA_WM_SYSKEYDOWN);
    is_up = (ev->msg == HA_WM_KEYUP || ev->msg == HA_WM_SYSKEYUP);
    if (!is_down && !is_up) return HA_EV_NONE;

    /* Track Ctrl modifiers; do not preempt on bare Ctrl press/release. */
    if (ev->vk_code == HA_VK_LCONTROL ||
        ev->vk_code == HA_VK_RCONTROL ||
        ev->vk_code == HA_VK_CONTROL) {
        int32_t v = is_down ? 1 : 0;
        if (ev->vk_code == HA_VK_LCONTROL) in->ctrl_left_down = v;
        else if (ev->vk_code == HA_VK_RCONTROL) in->ctrl_right_down = v;
        else in->ctrl_gen_down = v;

        if (is_up && in->ptt_mode == HA_PTT_HOLD &&
            ha_load_acq_i32(&in->ptt_active) != 0 && !ha_is_ctrl_down(in)) {
            ha_store_rel_i32(&in->ptt_active, 0);
            res |= HA_EV_PTT_STOPPED;
        }
        return res;
    }

    /* Escape: single press preempts; double-press inside window hard-kills. */
    if (ev->vk_code == HA_VK_ESCAPE) {
        if (is_down) {
            if (in->esc_down == 0) {
                in->esc_down = 1;
                sg_on_human_input(in->control);
                res |= HA_EV_PREEMPTED;
                if (sg_on_escape_key(in->control, ev->qpc_tick)) {
                    ha_store_rel_i32(&in->ptt_active, 0);
                    res |= HA_EV_KILL_TRIGGERED;
                }
            }
        } else {
            in->esc_down = 0;
        }
        return res;
    }

    /* Space: Ctrl+Space controls PTT; plain Space preempts. */
    if (ev->vk_code == HA_VK_SPACE) {
        if (is_down) {
            if (ha_is_ctrl_down(in)) {
                if (in->control->kill_active != 0) {
                    ha_store_rel_i32(&in->ptt_active, 0);
                    return HA_EV_NONE;
                }
                res |= HA_EV_SWALLOW;
                if (in->space_down == 0) {
                    in->space_down = 1;
                    in->space_was_ptt = 1;
                    if (in->ptt_mode == HA_PTT_HOLD) {
                        if (ha_load_acq_i32(&in->ptt_active) == 0) {
                            ha_store_rel_i32(&in->ptt_active, 1);
                            res |= HA_EV_PTT_STARTED;
                        }
                    } else {
                        if (ha_load_acq_i32(&in->ptt_active) == 0) {
                            ha_store_rel_i32(&in->ptt_active, 1);
                            res |= HA_EV_PTT_STARTED;
                        } else {
                            ha_store_rel_i32(&in->ptt_active, 0);
                            res |= HA_EV_PTT_STOPPED;
                        }
                    }
                }
                return res;
            }
            /* Re-arm repeat tracking while keeping normal preemption. */
            if (in->space_down == 0) {
                in->space_down = 1;
                in->space_was_ptt = 0;
            }
            sg_on_human_input(in->control);
            return HA_EV_PREEMPTED;
        } else {
            bool was_ptt = (in->space_was_ptt != 0);
            in->space_down = 0;
            in->space_was_ptt = 0;
            if (was_ptt) {
                res |= HA_EV_SWALLOW;
                if (in->ptt_mode == HA_PTT_HOLD &&
                    ha_load_acq_i32(&in->ptt_active) != 0) {
                    ha_store_rel_i32(&in->ptt_active, 0);
                    res |= HA_EV_PTT_STOPPED;
                }
            }
            return res;
        }
    }

    /* Any other physical key-down immediately preempts autonomous action. */
    if (is_down) {
        sg_on_human_input(in->control);
        return HA_EV_PREEMPTED;
    }
    return HA_EV_NONE;
}

uint32_t ha_handle_mouse_event(ha_input_state_t *in, const ha_mouse_event_t *ev)
{
    if (!in || !in->control || !ev) return HA_EV_NONE;

    /* Ignore injected pointer events so agent SendInput cannot preempt itself. */
    if ((ev->flags & (HA_MOUSE_FLAG_INJECTED | HA_MOUSE_FLAG_LOWER_IL_INJECTED)) != 0u) {
        return HA_EV_IGNORED_INJECT;
    }

    in->event_count += 1u;
    in->last_event_qpc = ev->qpc_tick;

    if (ev->msg == HA_WM_MOUSEMOVE) {
        int64_t threshold = in->mouse_preempt_px;
        if (in->has_mouse_pos != 0) {
            uint64_t dist = ha_abs_diff_i64((int64_t)ev->x, (int64_t)in->last_mouse_x) +
                            ha_abs_diff_i64((int64_t)ev->y, (int64_t)in->last_mouse_y);
            if (threshold <= 0 || dist >= (uint64_t)threshold) {
                in->last_mouse_x = ev->x;
                in->last_mouse_y = ev->y;
                sg_on_human_input(in->control);
                return HA_EV_PREEMPTED;
            }
            return HA_EV_NONE;
        }
        in->last_mouse_x = ev->x;
        in->last_mouse_y = ev->y;
        in->has_mouse_pos = 1;
        if (threshold <= 0) {
            sg_on_human_input(in->control);
            return HA_EV_PREEMPTED;
        }
        return HA_EV_NONE;
    }

    if (ev->msg == HA_WM_LBUTTONDOWN ||
        ev->msg == HA_WM_RBUTTONDOWN ||
        ev->msg == HA_WM_MBUTTONDOWN ||
        ev->msg == HA_WM_XBUTTONDOWN ||
        ev->msg == HA_WM_MOUSEWHEEL ||
        ev->msg == HA_WM_MOUSEHWHEEL) {
        sg_on_human_input(in->control);
        return HA_EV_PREEMPTED;
    }

    return HA_EV_NONE;
}

static LRESULT CALLBACK ha_low_level_kbd_proc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION && lParam != 0) {
        ha_input_state_t *st = (ha_input_state_t *)__atomic_load_n(&g_active_input,
                                                                   __ATOMIC_ACQUIRE);
        if (st) {
            const KBDLLHOOKSTRUCT *kb = (const KBDLLHOOKSTRUCT *)lParam;
            LARGE_INTEGER qpc;
            ha_key_event_t ev;
            uint32_t res;

            QueryPerformanceCounter(&qpc);
            ev.msg = (uint32_t)wParam;
            ev.vk_code = (uint32_t)kb->vkCode;
            ev.scan_code = (uint32_t)kb->scanCode;
            ev.flags = (uint32_t)kb->flags;
            ev.qpc_tick = (int64_t)qpc.QuadPart;

            res = ha_handle_key_event(st, &ev);
            if ((res & HA_EV_SWALLOW) != 0u) return 1;
        }
    }
    return CallNextHookEx(NULL, nCode, wParam, lParam);
}

static LRESULT CALLBACK ha_low_level_mouse_proc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION && lParam != 0) {
        ha_input_state_t *st = (ha_input_state_t *)__atomic_load_n(&g_active_input,
                                                                   __ATOMIC_ACQUIRE);
        if (st) {
            const MSLLHOOKSTRUCT *ms = (const MSLLHOOKSTRUCT *)lParam;
            LARGE_INTEGER qpc;
            ha_mouse_event_t ev;

            QueryPerformanceCounter(&qpc);
            ev.msg = (uint32_t)wParam;
            ev.x = (int32_t)ms->pt.x;
            ev.y = (int32_t)ms->pt.y;
            ev.mouse_data = (uint32_t)ms->mouseData;
            ev.flags = (uint32_t)ms->flags;
            ev.qpc_tick = (int64_t)qpc.QuadPart;

            (void)ha_handle_mouse_event(st, &ev);
        }
    }
    return CallNextHookEx(NULL, nCode, wParam, lParam);
}

bool ha_hooks_install(ha_hooks_handle_t *h, ha_input_state_t *state)
{
    HMODULE mod;
    HHOOK kbd;
    HHOOK mouse;

    if (!h || !state || !state->control) return false;
    if (h->installed != 0) return false;

    if (InterlockedCompareExchangePointer(&g_active_input,
                                          (PVOID)state, NULL) != NULL) {
        return false;
    }

    memset(h, 0, sizeof(*h));
    mod = GetModuleHandleW(NULL);

    kbd = SetWindowsHookExW(WH_KEYBOARD_LL, ha_low_level_kbd_proc, mod, 0);
    if (!kbd) {
        (void)InterlockedCompareExchangePointer(&g_active_input,
                                                NULL, (PVOID)state);
        return false;
    }

    mouse = SetWindowsHookExW(WH_MOUSE_LL, ha_low_level_mouse_proc, mod, 0);
    if (!mouse) {
        UnhookWindowsHookEx(kbd);
        (void)InterlockedCompareExchangePointer(&g_active_input,
                                                NULL, (PVOID)state);
        return false;
    }

    h->kbd_hook = (void *)kbd;
    h->mouse_hook = (void *)mouse;
    h->owner = (void *)state;
    ha_store_rel_i32(&h->installed, 1);
    return true;
}

void ha_hooks_remove(ha_hooks_handle_t *h)
{
    if (!h) return;
    if (h->installed == 0) {
        memset(h, 0, sizeof(*h));
        return;
    }
    if (h->kbd_hook) UnhookWindowsHookEx((HHOOK)h->kbd_hook);
    if (h->mouse_hook) UnhookWindowsHookEx((HHOOK)h->mouse_hook);
    if (h->owner) {
        (void)InterlockedCompareExchangePointer(&g_active_input,
                                                NULL, h->owner);
    }
    memset(h, 0, sizeof(*h));
}

/* ========================================================================= */
/* TKT-014: Atomic SPSC PCM ring buffer (indices in [0, 2*capacity))         */
/* ========================================================================= */

static inline uint32_t ha_ring_used_span(uint32_t head, uint32_t tail, uint32_t cap)
{
    uint32_t span = cap * 2u;
    if (head >= tail) return head - tail;
    return (span - tail) + head;
}

static inline uint32_t ha_ring_advance(uint32_t idx, uint32_t n, uint32_t cap)
{
    uint32_t span = cap * 2u;
    idx += n;
    if (idx >= span) idx -= span;
    return idx;
}

bool ha_pcm_ring_init(ha_pcm_ring_t *r, int16_t *storage, size_t capacity_samples)
{
    if (!r || !storage) return false;
    if (capacity_samples == 0 || capacity_samples > (size_t)HA_PCM_RING_MAX_SAMPLES) {
        return false;
    }
    memset(r, 0, sizeof(*r));
    memset(storage, 0, capacity_samples * sizeof(int16_t));
    r->storage = storage;
    r->capacity = (uint32_t)capacity_samples;
    ha_store_rel_u32(&r->head, 0u);
    ha_store_rel_u32(&r->tail, 0u);
    r->dropped_samples = 0u;
    return true;
}

bool ha_pcm_ring_1s_init(ha_pcm_ring_1s_t *r)
{
    if (!r) return false;
    return ha_pcm_ring_init(&r->ring, r->storage, HA_PCM_1S_SAMPLES);
}

void ha_pcm_ring_reset(ha_pcm_ring_t *r)
{
    if (!r || !r->storage || r->capacity == 0) return;
    ha_store_rel_u32(&r->head, 0u);
    ha_store_rel_u32(&r->tail, 0u);
    r->dropped_samples = 0u;
}

size_t ha_pcm_ring_available_read(const ha_pcm_ring_t *r)
{
    uint32_t head;
    uint32_t tail;
    uint32_t used;
    if (!r || !r->storage || r->capacity == 0) return 0;
    head = ha_load_acq_u32(&r->head);
    tail = ha_load_acq_u32(&r->tail);
    used = ha_ring_used_span(head, tail, r->capacity);
    return used <= r->capacity ? (size_t)used : (size_t)r->capacity;
}

size_t ha_pcm_ring_available_write(const ha_pcm_ring_t *r)
{
    size_t used;
    if (!r || !r->storage || r->capacity == 0) return 0;
    used = ha_pcm_ring_available_read(r);
    return used <= (size_t)r->capacity ? (size_t)r->capacity - used : 0;
}

size_t ha_pcm_ring_write(ha_pcm_ring_t *r, const int16_t *samples, size_t count)
{
    uint32_t cap;
    uint32_t head;
    uint32_t tail;
    uint32_t used;
    uint32_t avail;
    uint32_t to_write;
    uint32_t pos;
    uint32_t first;
    uint32_t second;

    if (!r || !r->storage || r->capacity == 0 || count == 0) return 0;
    if (!samples) return 0;

    cap = r->capacity;
    head = ha_load_rlx_u32(&r->head);
    tail = ha_load_acq_u32(&r->tail);
    used = ha_ring_used_span(head, tail, cap);
    avail = (used <= cap) ? (cap - used) : 0u;

    if (count > (size_t)avail) {
        to_write = avail;
        r->dropped_samples += (uint64_t)(count - (size_t)avail);
    } else {
        to_write = (uint32_t)count;
    }
    if (to_write == 0u) return 0;

    pos = (head >= cap) ? (head - cap) : head;
    first = cap - pos;
    if (first > to_write) first = to_write;
    second = to_write - first;

    memcpy(r->storage + pos, samples, (size_t)first * sizeof(int16_t));
    if (second > 0u) {
        memcpy(r->storage, samples + first, (size_t)second * sizeof(int16_t));
    }

    ha_store_rel_u32(&r->head, ha_ring_advance(head, to_write, cap));
    return (size_t)to_write;
}

size_t ha_pcm_ring_read(ha_pcm_ring_t *r, int16_t *out_samples, size_t count)
{
    uint32_t cap;
    uint32_t head;
    uint32_t tail;
    uint32_t used;
    uint32_t to_read;
    uint32_t pos;
    uint32_t first;
    uint32_t second;

    if (!r || !r->storage || r->capacity == 0 || count == 0) return 0;
    if (!out_samples) return 0;

    cap = r->capacity;
    head = ha_load_acq_u32(&r->head);
    tail = ha_load_rlx_u32(&r->tail);
    used = ha_ring_used_span(head, tail, cap);
    if (used > cap) used = cap;

    to_read = (count > (size_t)used) ? used : (uint32_t)count;
    if (to_read == 0u) return 0;

    pos = (tail >= cap) ? (tail - cap) : tail;
    first = cap - pos;
    if (first > to_read) first = to_read;
    second = to_read - first;

    memcpy(out_samples, r->storage + pos, (size_t)first * sizeof(int16_t));
    if (second > 0u) {
        memcpy(out_samples + first, r->storage, (size_t)second * sizeof(int16_t));
    }

    ha_store_rel_u32(&r->tail, ha_ring_advance(tail, to_read, cap));
    return (size_t)to_read;
}

/* ========================================================================= */
/* TKT-014: Deterministic RMS-energy + zero-crossing-rate VAD                */
/* ========================================================================= */

ha_vad_config_t ha_vad_default_config(void)
{
    ha_vad_config_t cfg;
    cfg.rms_threshold = 0.015f;
    cfg.zcr_min = 0.005f;
    cfg.zcr_max = 0.50f;
    cfg.attack_frames = 2u;
    cfg.hangover_frames = 8u;
    return cfg;
}

bool ha_vad_init(ha_vad_state_t *vad, const ha_vad_config_t *cfg)
{
    ha_vad_config_t chosen;
    if (!vad) return false;

    chosen = cfg ? *cfg : ha_vad_default_config();
    /* Reject NaN and out-of-range thresholds (fail closed). */
    if (!(chosen.rms_threshold >= 0.0f && chosen.rms_threshold <= 1.0f)) return false;
    if (!(chosen.zcr_min >= 0.0f && chosen.zcr_min <= 1.0f)) return false;
    if (!(chosen.zcr_max >= 0.0f && chosen.zcr_max <= 1.0f)) return false;
    if (chosen.zcr_min > chosen.zcr_max) return false;
    if (chosen.attack_frames == 0u) chosen.attack_frames = 1u;

    memset(vad, 0, sizeof(*vad));
    vad->cfg = chosen;
    return true;
}

void ha_vad_reset(ha_vad_state_t *vad)
{
    if (!vad) return;
    vad->in_speech = false;
    vad->attack_count = 0u;
    vad->hangover_count = 0u;
    vad->frames_processed = 0u;
    vad->speech_frames = 0u;
    vad->prev_sample = 0;
    vad->has_prev_sample = false;
}

ha_vad_result_t ha_vad_process_frame(ha_vad_state_t *vad,
                                     const int16_t  *samples,
                                     size_t          count)
{
    ha_vad_result_t out;
    double sum_sq = 0.0;
    double rms;
    double zcr = 0.0;
    size_t i;
    size_t crossings = 0u;
    size_t zcr_pairs = 0u;
    int16_t prev;
    bool has_prev;
    bool voiced;

    memset(&out, 0, sizeof(out));
    if (!vad || !samples || count == 0u) return out;

    prev = vad->prev_sample;
    has_prev = vad->has_prev_sample;

    for (i = 0u; i < count; ++i) {
        int16_t cur = samples[i];
        double s = (double)cur / 32768.0;
        sum_sq += s * s;

        if (has_prev) {
            ++zcr_pairs;
            if ((prev >= 0 && cur < 0) || (prev < 0 && cur >= 0)) {
                ++crossings;
            }
        }
        prev = cur;
        has_prev = true;
    }

    vad->prev_sample = prev;
    vad->has_prev_sample = true;
    vad->frames_processed += 1u;

    rms = ha_sqrt_nonneg(sum_sq / (double)count);
    if (zcr_pairs > 0u) {
        zcr = (double)crossings / (double)zcr_pairs;
    }

    out.rms = (float)rms;
    out.zcr = (float)zcr;

    voiced = (rms >= (double)vad->cfg.rms_threshold) &&
             (zcr >= (double)vad->cfg.zcr_min) &&
             (zcr <= (double)vad->cfg.zcr_max);
    out.frame_voiced = voiced;

    if (!vad->in_speech) {
        if (voiced) {
            vad->attack_count += 1u;
            if (vad->attack_count >= vad->cfg.attack_frames) {
                vad->in_speech = true;
                vad->attack_count = 0u;
                vad->hangover_count = 0u;
                vad->speech_frames += 1u;
                out.flags = HA_VAD_SPEECH_START | HA_VAD_SPEECH_ACTIVE;
            }
        } else {
            vad->attack_count = 0u;
        }
    } else {
        if (voiced) {
            vad->hangover_count = 0u;
            vad->speech_frames += 1u;
            out.flags = HA_VAD_SPEECH_ACTIVE;
        } else if (vad->hangover_count < vad->cfg.hangover_frames) {
            vad->hangover_count += 1u;
            vad->speech_frames += 1u;
            out.flags = HA_VAD_SPEECH_ACTIVE;
        } else {
            vad->in_speech = false;
            vad->hangover_count = 0u;
            out.flags = HA_VAD_SPEECH_END;
        }
    }

    return out;
}
