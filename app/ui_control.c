#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#define COBJMACROS
#include <windows.h>
#include <oleauto.h>
#include <initguid.h>
#include <uiautomationclient.h>
#include <stdio.h>
#include <wchar.h>
#include <ctype.h>
#include <string.h>
#include "ui_control.h"

int ui_parse_click_request(const char *task, wchar_t label[97])
{
    const char *start, *end;
    char utf8[385];
    size_t len;
    int n;
    if (!task || !label) return 0;
    label[0] = 0;
    while (*task && isspace((unsigned char)*task)) ++task;
    if (_strnicmp(task, "click", 5) || !isspace((unsigned char)task[5])) return 0;
    task += 5;
    while (*task && isspace((unsigned char)*task)) ++task;
    if (!_strnicmp(task, "on", 2) && isspace((unsigned char)task[2])) {
        task += 2;
        while (*task && isspace((unsigned char)*task)) ++task;
    }
    start = task;
    end = start + strlen(start);
    while (end > start && isspace((unsigned char)end[-1])) --end;
    if (end - start >= 2 && ((*start == '"' && end[-1] == '"') ||
                              (*start == '\'' && end[-1] == '\''))) { ++start; --end; }
    len = (size_t)(end - start);
    if (!len || len >= sizeof(utf8)) return 0;
    for (n = 0; n < (int)len; ++n) if ((unsigned char)start[n] < 32u) return 0;
    memcpy(utf8, start, len); utf8[len] = 0;
    n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, label, 97);
    return n > 1;
}

static int clickable(CONTROLTYPEID type)
{
    return type == UIA_ButtonControlTypeId || type == UIA_HyperlinkControlTypeId ||
           type == UIA_MenuItemControlTypeId || type == UIA_TabItemControlTypeId ||
           type == UIA_ListItemControlTypeId || type == UIA_TreeItemControlTypeId ||
           type == UIA_SplitButtonControlTypeId;
}

/* A sibling overlay in the same HWND can cover the reported rectangle.
 * Require the hit element or one of its control-view ancestors to match. */
static int hits_element(IUIAutomation *uia, IUIAutomationElement *expected, POINT point)
{
    IUIAutomationTreeWalker *walker = NULL;
    IUIAutomationElement *hit = NULL, *parent = NULL;
    int depth, ok = 0;
    if (FAILED(IUIAutomation_ElementFromPoint(uia, point, &hit)) || !hit) goto done;
    if (FAILED(IUIAutomation_get_ControlViewWalker(uia, &walker)) || !walker) goto done;
    for (depth = 0; depth < 8 && hit; ++depth) {
        BOOL same = FALSE;
        if (SUCCEEDED(IUIAutomation_CompareElements(uia, hit, expected, &same)) && same) {
            ok = 1; break;
        }
        if (FAILED(IUIAutomationTreeWalker_GetParentElement(walker, hit, &parent))) break;
        IUIAutomationElement_Release(hit);
        hit = parent;
        parent = NULL;
    }
done:
    if (parent) IUIAutomationElement_Release(parent);
    if (hit) IUIAutomationElement_Release(hit);
    if (walker) IUIAutomationTreeWalker_Release(walker);
    return ok;
}

int ui_find_click_target(HWND foreground, const wchar_t *label, POINT *point, HWND *root)
{
    IUIAutomation *uia = NULL;
    IUIAutomation2 *limits = NULL;
    IUIAutomationElement *base = NULL, *element = NULL;
    IUIAutomationCondition *condition = NULL;
    IUIAutomationElementArray *matches = NULL;
    VARIANT value;
    HRESULT init, hr;
    POINT selected = {0, 0};
    int count = 0, found = 0, i, ok = 0;
    size_t n;
    int debug = GetEnvironmentVariableW(L"ICARUS_UI_DEBUG", NULL, 0) > 0;
    if (point) { point->x = 0; point->y = 0; }
    if (root) *root = NULL;
    if (!foreground || !label || !point || !root || GetForegroundWindow() != foreground) {
        if (debug) fprintf(stderr, "UIA foreground unavailable or changed\n");
        return 0;
    }
    n = wcslen(label);
    if (!n || n > 96) return 0;
    for (i = 0; i < (int)n; ++i) if (label[i] < 32) return 0;
    init = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(init)) { if (debug) fprintf(stderr, "UIA COM init failed: %08lx\n", (unsigned long)init); return 0; }
    VariantInit(&value);
    V_VT(&value) = VT_BSTR;
    V_BSTR(&value) = SysAllocStringLen(label, (UINT)n);
    if (!V_BSTR(&value)) goto done;
    hr = CoCreateInstance(&CLSID_CUIAutomation8, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IUIAutomation, (void **)&uia);
    if (FAILED(hr) || !uia) { if (debug) fprintf(stderr, "UIA create failed: %08lx\n", (unsigned long)hr); goto done; }
    hr = IUIAutomation_QueryInterface(uia, &IID_IUIAutomation2, (void **)&limits);
    if (FAILED(hr) || !limits) { if (debug) fprintf(stderr, "UIA2 unavailable: %08lx\n", (unsigned long)hr); goto done; }
    hr = IUIAutomation2_put_ConnectionTimeout(limits, 1000);
    if (FAILED(hr)) { if (debug) fprintf(stderr, "UIA connection timeout setup failed: %08lx\n", (unsigned long)hr); goto done; }
    hr = IUIAutomation2_put_TransactionTimeout(limits, 1000);
    if (FAILED(hr)) { if (debug) fprintf(stderr, "UIA transaction timeout setup failed: %08lx\n", (unsigned long)hr); goto done; }
    hr = IUIAutomation_ElementFromHandle(uia, (UIA_HWND)foreground, &base);
    if (FAILED(hr) || !base) { if (debug) fprintf(stderr, "UIA root failed: %08lx\n", (unsigned long)hr); goto done; }
    hr = IUIAutomation_CreatePropertyConditionEx(uia, UIA_NamePropertyId, value,
              PropertyConditionFlags_IgnoreCase, &condition);
    if (FAILED(hr) || !condition) { if (debug) fprintf(stderr, "UIA condition failed: %08lx\n", (unsigned long)hr); goto done; }
    hr = IUIAutomationElement_FindAll(base, TreeScope_Subtree, condition, &matches);
    if (FAILED(hr) ||
        !matches || FAILED(IUIAutomationElementArray_get_Length(matches, &count)) ||
        count <= 0 || count > 32) {
        if (debug) fprintf(stderr, "UIA search failed or count out of range: hr=%08lx count=%d\n", (unsigned long)hr, count);
        goto done;
    }
    if (debug) fprintf(stderr, "UIA name matches: %d\n", count);
    for (i = 0; i < count; ++i) {
        BOOL enabled = FALSE, offscreen = TRUE, password = TRUE;
        CONTROLTYPEID type = 0;
        RECT rect, bounds;
        BSTR name = NULL;
        POINT p;
        HWND hit;
        int match = 0;
        HRESULT type_hr, enabled_hr, offscreen_hr, password_hr;
        if (FAILED(IUIAutomationElementArray_GetElement(matches, i, &element)) || !element) goto done;
        enabled_hr = IUIAutomationElement_get_CurrentIsEnabled(element, &enabled);
        offscreen_hr = IUIAutomationElement_get_CurrentIsOffscreen(element, &offscreen);
        password_hr = IUIAutomationElement_get_CurrentIsPassword(element, &password);
        type_hr = IUIAutomationElement_get_CurrentControlType(element, &type);
        if (SUCCEEDED(enabled_hr) && enabled &&
            SUCCEEDED(offscreen_hr) && !offscreen &&
            SUCCEEDED(password_hr) && !password &&
            SUCCEEDED(type_hr) && clickable(type) &&
            SUCCEEDED(IUIAutomationElement_get_CurrentName(element, &name)) && name &&
            CompareStringOrdinal(name, (int)SysStringLen(name), label, (int)n, TRUE) == CSTR_EQUAL &&
            SUCCEEDED(IUIAutomationElement_get_CurrentBoundingRectangle(element, &rect)) &&
            GetWindowRect(foreground, &bounds) && rect.left < rect.right && rect.top < rect.bottom) {
            p.x = rect.left + (LONG)(((LONGLONG)rect.right - rect.left) / 2);
            p.y = rect.top + (LONG)(((LONGLONG)rect.bottom - rect.top) / 2);
            hit = WindowFromPoint(p);
            {
                int in_bounds = PtInRect(&bounds, p) && MonitorFromPoint(p, MONITOR_DEFAULTTONULL);
                int same_root = hit && GetAncestor(hit, GA_ROOT) == foreground;
                int same_element = in_bounds && same_root && hits_element(uia, element, p);
                match = in_bounds && same_root && same_element;
                if (debug) fprintf(stderr, "UIA hit: bounds=%d root=%d element=%d\n",
                                   in_bounds, same_root, same_element);
            }
            if (match) { selected = p; ++found; }
        }
        if (debug) fprintf(stderr, "UIA candidate %d: type=%d enabled=%d offscreen=%d password=%d match=%d\n",
                           i, (int)type, (int)enabled, (int)offscreen, (int)password, match);
        if (name) SysFreeString(name);
        IUIAutomationElement_Release(element);
        element = NULL;
        if (found > 1) goto done;
    }
    if (found == 1 && GetForegroundWindow() == foreground) {
        *point = selected;
        *root = foreground;
        ok = 1;
    }
done:
    if (element) IUIAutomationElement_Release(element);
    if (matches) IUIAutomationElementArray_Release(matches);
    if (condition) IUIAutomationCondition_Release(condition);
    if (base) IUIAutomationElement_Release(base);
    if (limits) IUIAutomation2_Release(limits);
    if (uia) IUIAutomation_Release(uia);
    VariantClear(&value);
    CoUninitialize();
    return ok;
}
