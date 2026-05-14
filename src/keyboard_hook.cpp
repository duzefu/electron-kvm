#include <windows.h>
#include <node_api.h>

// ============================================================
// State
// ============================================================

static HHOOK keyboardHook = NULL;
static volatile bool isHooked = false;
static volatile bool captureMode = true;   // Default: capture ON
static volatile bool activeWindow = true;  // Default: window is active

// N-API thread-safe function for async callback to JS
static napi_threadsafe_function tsfn = NULL;

// ============================================================
// Thread-safe state accessor via InterlockedExchange
// ============================================================

static volatile LONG s_captureMode = 1;  // 1 = true
static volatile LONG s_activeWindow = 1; // 1 = true

static bool GetCaptureMode() {
    return InterlockedCompareExchange(&s_captureMode, 0, 0) != 0;
}

static void SetCaptureMode(bool val) {
    InterlockedExchange(&s_captureMode, val ? 1 : 0);
}

static bool GetActiveWindow() {
    return InterlockedCompareExchange(&s_activeWindow, 0, 0) != 0;
}

static void SetActiveWindow(bool val) {
    InterlockedExchange(&s_activeWindow, val ? 1 : 0);
}

// ============================================================
// Keyboard event data for ring buffer
// ============================================================

struct KeyEvent {
    UINT vkCode;
    UINT scanCode;
    DWORD flags;       // KBDLLHOOKSTRUCT flags, or 0xFFFFFFFF for mode change
    bool isKeyDown;    // For mode change events, this carries new state
};

static const int BUFFER_SIZE = 1024;
static KeyEvent ringBuffer[BUFFER_SIZE];
static volatile LONG bufferCount = 0;
static volatile LONG bufferHead = 0;
static volatile LONG bufferTail = 0;

// ============================================================
// Helper: VK code to DOM key name
// ============================================================

static const char* vkToKeyName(UINT vkCode) {
    switch (vkCode) {
        case VK_BACK:       return "Backspace";
        case VK_TAB:        return "Tab";
        case VK_CLEAR:      return "Clear";
        case VK_RETURN:     return "Enter";
        case VK_SHIFT:      return "Shift";
        case VK_CONTROL:    return "Control";
        case VK_MENU:       return "Alt";
        case VK_PAUSE:      return "Pause";
        case VK_CAPITAL:    return "CapsLock";
        case VK_ESCAPE:     return "Escape";
        case VK_SPACE:      return " ";
        case VK_PRIOR:      return "PageUp";
        case VK_NEXT:       return "PageDown";
        case VK_END:        return "End";
        case VK_HOME:       return "Home";
        case VK_LEFT:       return "ArrowLeft";
        case VK_UP:         return "ArrowUp";
        case VK_RIGHT:      return "ArrowRight";
        case VK_DOWN:       return "ArrowDown";
        case VK_SNAPSHOT:   return "PrintScreen";
        case VK_INSERT:     return "Insert";
        case VK_DELETE:     return "Delete";
        case VK_LWIN:       return "Meta";
        case VK_RWIN:       return "Meta";
        case VK_APPS:       return "ContextMenu";
        case VK_NUMLOCK:    return "NumLock";
        case VK_SCROLL:     return "ScrollLock";
        case VK_F1:         return "F1";
        case VK_F2:         return "F2";
        case VK_F3:         return "F3";
        case VK_F4:         return "F4";
        case VK_F5:         return "F5";
        case VK_F6:         return "F6";
        case VK_F7:         return "F7";
        case VK_F8:         return "F8";
        case VK_F9:         return "F9";
        case VK_F10:        return "F10";
        case VK_F11:        return "F11";
        case VK_F12:        return "F12";
        default:            return NULL;
    }
}

// ============================================================
// TSFN callback: drain ring buffer and call JS for each event
// ============================================================

static void CallJsCallback(napi_env env, napi_value js_cb, void* context, void* data) {
    if (env == NULL || js_cb == NULL) return;

    while (true) {
        LONG count = InterlockedCompareExchange(&bufferCount, 0, 0);
        if (count <= 0) break;

        LONG tail = InterlockedCompareExchange(&bufferTail, 0, 0);

        KeyEvent* evt = &ringBuffer[tail];

        napi_value argv[5];
        napi_create_uint32(env, evt->vkCode, &argv[0]);
        napi_create_uint32(env, evt->scanCode, &argv[1]);
        napi_create_uint32(env, evt->flags, &argv[2]);
        napi_get_boolean(env, evt->isKeyDown, &argv[3]);

        const char* keyName = vkToKeyName(evt->vkCode);
        napi_value keyNameValue;
        if (keyName) {
            napi_create_string_utf8(env, keyName, NAPI_AUTO_LENGTH, &keyNameValue);
        } else if (evt->vkCode >= 0x41 && evt->vkCode <= 0x5A) {
            char ch = (char)('a' + (evt->vkCode - 0x41));
            char str[2] = { ch, '\0' };
            napi_create_string_utf8(env, str, 1, &keyNameValue);
        } else if (evt->vkCode >= 0x30 && evt->vkCode <= 0x39) {
            char ch = (char)('0' + (evt->vkCode - 0x30));
            char str[2] = { ch, '\0' };
            napi_create_string_utf8(env, str, 1, &keyNameValue);
        } else {
            napi_create_string_utf8(env, "Unidentified", NAPI_AUTO_LENGTH, &keyNameValue);
        }
        argv[4] = keyNameValue;

        napi_value global;
        napi_get_global(env, &global);
        napi_call_function(env, global, js_cb, 5, argv, NULL);

        LONG nextTail = (tail + 1) % BUFFER_SIZE;
        InterlockedExchange(&bufferTail, nextTail);
        InterlockedDecrement(&bufferCount);
    }
}

// ============================================================
// Keyboard hook callback (runs in hook thread)
// ============================================================

LRESULT CALLBACK KeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0) {
        KBDLLHOOKSTRUCT* kbStruct = (KBDLLHOOKSTRUCT*)lParam;
        bool isKeyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
        bool isActive = GetActiveWindow();
        bool isCapture = GetCaptureMode();

        // Scroll Lock: toggle capture mode when window is active
        if (kbStruct->vkCode == VK_SCROLL && isKeyDown && isActive) {
            bool newMode = !isCapture;
            SetCaptureMode(newMode);

            // Enqueue mode change event
            if (tsfn != NULL) {
                LONG head = InterlockedCompareExchange(&bufferHead, 0, 0);
                LONG count = InterlockedCompareExchange(&bufferCount, 0, 0);
                if (count < BUFFER_SIZE - 1) {
                    ringBuffer[head].vkCode = VK_SCROLL;
                    ringBuffer[head].scanCode = kbStruct->scanCode;
                    ringBuffer[head].flags = 0xFFFFFFFF; // sentinel: mode change
                    ringBuffer[head].isKeyDown = newMode;
                    InterlockedExchange(&bufferHead, (head + 1) % BUFFER_SIZE);
                    InterlockedIncrement(&bufferCount);
                    napi_call_threadsafe_function(tsfn, NULL, napi_tsfn_nonblocking);
                }
            }

            return 1; // Block Scroll Lock
        }

        // If window is active and capture is ON, intercept all keys
        if (isActive && isCapture) {
            if (tsfn != NULL) {
                LONG head = InterlockedCompareExchange(&bufferHead, 0, 0);
                LONG count = InterlockedCompareExchange(&bufferCount, 0, 0);
                if (count < BUFFER_SIZE - 1) {
                    ringBuffer[head].vkCode = kbStruct->vkCode;
                    ringBuffer[head].scanCode = kbStruct->scanCode;
                    ringBuffer[head].flags = kbStruct->flags;
                    ringBuffer[head].isKeyDown = isKeyDown;
                    InterlockedExchange(&bufferHead, (head + 1) % BUFFER_SIZE);
                    InterlockedIncrement(&bufferCount);
                    napi_call_threadsafe_function(tsfn, NULL, napi_tsfn_nonblocking);
                }
            }
            return 1; // Block key from reaching system
        }
    }

    return CallNextHookEx(keyboardHook, nCode, wParam, lParam);
}

// ============================================================
// Hook thread procedure
// ============================================================

static DWORD WINAPI HookThreadProc(LPVOID lpParam) {
    keyboardHook = SetWindowsHookEx(WH_KEYBOARD_LL, KeyboardProc, GetModuleHandle(NULL), 0);
    if (keyboardHook == NULL) {
        isHooked = false;
        return 1;
    }
    isHooked = true;

    MSG msg;
    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    UnhookWindowsHookEx(keyboardHook);
    keyboardHook = NULL;
    isHooked = false;
    return 0;
}

static HANDLE hookThread = NULL;

// ============================================================
// N-API exported functions
// ============================================================

napi_value InstallHook(napi_env env, napi_callback_info info) {
    napi_value result;

    if (!isHooked) {
        hookThread = CreateThread(NULL, 0, HookThreadProc, NULL, 0, NULL);
        napi_get_boolean(env, hookThread != NULL, &result);
    } else {
        napi_get_boolean(env, true, &result);
    }

    return result;
}

napi_value UninstallHook(napi_env env, napi_callback_info info) {
    if (isHooked) {
        if (hookThread != NULL) {
            PostThreadMessage(GetThreadId(hookThread), WM_QUIT, 0, 0);
            WaitForSingleObject(hookThread, 5000);
            CloseHandle(hookThread);
            hookThread = NULL;
        }
    }

    if (tsfn != NULL) {
        napi_release_threadsafe_function(tsfn, napi_tsfn_release);
        tsfn = NULL;
    }

    napi_value result;
    napi_get_boolean(env, true, &result);
    return result;
}

napi_value SetCallback(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, NULL, NULL);

    // Release previous tsfn if exists
    if (tsfn != NULL) {
        napi_release_threadsafe_function(tsfn, napi_tsfn_release);
        tsfn = NULL;
    }

    if (argc >= 1) {
        napi_value work_name;
        napi_create_string_utf8(env, "KeyboardHookCallback", NAPI_AUTO_LENGTH, &work_name);

        napi_create_threadsafe_function(
            env,
            args[0],
            work_name,
            NULL,
            0,
            1,
            NULL,
            NULL,
            NULL,
            CallJsCallback,
            &tsfn
        );
    }

    napi_value result;
    napi_get_boolean(env, true, &result);
    return result;
}

napi_value SetCaptureMode(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, NULL, NULL);

    if (argc >= 1) {
        bool val;
        napi_get_value_bool(env, args[0], &val);
        SetCaptureMode(val);
    }

    napi_value result;
    napi_get_boolean(env, GetCaptureMode(), &result);
    return result;
}

napi_value SetActive(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, NULL, NULL);

    if (argc >= 1) {
        bool val;
        napi_get_value_bool(env, args[0], &val);
        SetActiveWindow(val);
    }

    napi_value result;
    napi_get_boolean(env, GetActiveWindow(), &result);
    return result;
}

napi_value GetCaptureMode(napi_env env, napi_callback_info info) {
    napi_value result;
    napi_get_boolean(env, GetCaptureMode(), &result);
    return result;
}

// ============================================================
// Module initialization
// ============================================================

napi_value Init(napi_env env, napi_value exports) {
    napi_property_descriptor desc[] = {
        { "install", NULL, InstallHook, NULL, NULL, NULL, napi_default, NULL },
        { "uninstall", NULL, UninstallHook, NULL, NULL, NULL, napi_default, NULL },
        { "setCallback", NULL, SetCallback, NULL, NULL, NULL, napi_default, NULL },
        { "setCaptureMode", NULL, SetCaptureMode, NULL, NULL, NULL, napi_default, NULL },
        { "setActive", NULL, SetActive, NULL, NULL, NULL, napi_default, NULL },
        { "getCaptureMode", NULL, GetCaptureMode, NULL, NULL, NULL, napi_default, NULL }
    };

    napi_define_properties(env, exports, 6, desc);
    return exports;
}

NAPI_MODULE(NODE_GYP_MODULE_NAME, Init)