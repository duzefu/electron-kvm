const keyboardHook = require('./build/Release/keyboard_hook.node');

// Map Windows VK codes to Electron keyCode strings
const VK_TO_KEY_CODE = {
  0x08: 'Backspace', 0x09: 'Tab', 0x0D: 'Enter', 0x10: 'Shift',
  0x11: 'Control', 0x12: 'Alt', 0x13: 'Pause', 0x14: 'CapsLock',
  0x1B: 'Escape', 0x20: ' ', 0x21: 'PageUp', 0x22: 'PageDown',
  0x23: 'End', 0x24: 'Home', 0x25: 'ArrowLeft', 0x26: 'ArrowUp',
  0x27: 'ArrowRight', 0x28: 'ArrowDown', 0x2C: 'PrintScreen',
  0x2D: 'Insert', 0x2E: 'Delete', 0x5B: 'Meta', 0x5C: 'Meta',
  0x5D: 'ContextMenu', 0x90: 'NumLock', 0x91: 'ScrollLock',
  0x70: 'F1', 0x71: 'F2', 0x72: 'F3', 0x73: 'F4',
  0x74: 'F5', 0x75: 'F6', 0x76: 'F7', 0x77: 'F8',
  0x78: 'F9', 0x79: 'F10', 0x7A: 'F11', 0x7B: 'F12',
  0x2A: 'PrintScreen',
};

// Map Windows VK codes to DOM KeyboardEvent.code values
const VK_TO_CODE = {
  0x08: 'Backspace', 0x09: 'Tab', 0x0D: 'Enter', 0x10: 'ShiftLeft',
  0x11: 'ControlLeft', 0x12: 'AltLeft', 0x14: 'CapsLock',
  0x1B: 'Escape', 0x20: 'Space', 0x21: 'PageUp', 0x22: 'PageDown',
  0x23: 'End', 0x24: 'Home', 0x25: 'ArrowLeft', 0x26: 'ArrowUp',
  0x27: 'ArrowRight', 0x28: 'ArrowDown', 0x2D: 'Insert', 0x2E: 'Delete',
  0x5B: 'MetaLeft', 0x5C: 'MetaRight', 0x5D: 'ContextMenu',
  0x90: 'NumLock', 0x91: 'ScrollLock',
  0x70: 'F1', 0x71: 'F2', 0x72: 'F3', 0x73: 'F4',
  0x74: 'F5', 0x75: 'F6', 0x76: 'F7', 0x77: 'F8',
  0x78: 'F9', 0x79: 'F10', 0x7A: 'F11', 0x7B: 'F12',
};

// Track pressed modifier keys
const pressedModifiers = {
  shift: false,
  ctrl: false,
  alt: false,
  meta: false,
};

class KeyboardHookManager {
  constructor() {
    this.isHooked = false;
    this.keyCallback = null;
    this.modeChangeCallback = null;
  }

  install() {
    if (!this.isHooked) {
      this.isHooked = keyboardHook.install();
      return this.isHooked;
    }
    return false;
  }

  uninstall() {
    if (this.isHooked) {
      keyboardHook.uninstall();
      this.isHooked = false;
      return true;
    }
    return false;
  }

  setCallback(callback, onModeChange) {
    this.keyCallback = callback;
    this.modeChangeCallback = onModeChange;

    keyboardHook.setCallback((vkCode, scanCode, flags, isKeyDown, keyName) => {
      // flags === 0xFFFFFFFF means mode change event
      if (flags === 0xFFFFFFFF) {
        if (this.modeChangeCallback) {
          this.modeChangeCallback(isKeyDown);
        }
        return;
      }

      // Track modifier state
      const vk = vkCode;
      if (vk === 0x10) pressedModifiers.shift = isKeyDown;
      else if (vk === 0x11) pressedModifiers.ctrl = isKeyDown;
      else if (vk === 0x12) pressedModifiers.alt = isKeyDown;
      else if (vk === 0x5B || vk === 0x5C) pressedModifiers.meta = isKeyDown;

      if (this.keyCallback) {
        this.keyCallback({
          vkCode,
          scanCode,
          flags,
          isKeyDown,
          keyName,
          code: VK_TO_CODE[vk] || this._vkToCode(vk),
          modifiers: this._getActiveModifiers(),
        });
      }
    });
  }

  setCaptureMode(enabled) {
    keyboardHook.setCaptureMode(enabled);
  }

  setActive(active) {
    keyboardHook.setActive(active);
  }

  getCaptureMode() {
    return keyboardHook.getCaptureMode();
  }

  _vkToCode(vk) {
    if (vk >= 0x41 && vk <= 0x5A) {
      return 'Key' + String.fromCharCode(vk);
    }
    if (vk >= 0x30 && vk <= 0x39) {
      return 'Digit' + String.fromCharCode(vk);
    }
    return 'Unidentified';
  }

  _getActiveModifiers() {
    const mods = [];
    if (pressedModifiers.shift) mods.push('shift');
    if (pressedModifiers.ctrl) mods.push('control');
    if (pressedModifiers.alt) mods.push('alt');
    if (pressedModifiers.meta) mods.push('meta');
    return mods;
  }

  // Convert a keyboard event to Electron sendInputEvent format
  toSendInputEvent(evt) {
    const type = evt.isKeyDown ? 'keyDown' : 'keyUp';
    let keyCode = VK_TO_KEY_CODE[evt.vkCode];
    if (!keyCode) {
      if (evt.vkCode >= 0x41 && evt.vkCode <= 0x5A) {
        keyCode = String.fromCharCode(evt.vkCode);
      } else if (evt.vkCode >= 0x30 && evt.vkCode <= 0x39) {
        keyCode = String.fromCharCode(evt.vkCode);
      } else {
        keyCode = 'Unidentified';
      }
    }

    return {
      type,
      keyCode,
      code: evt.code || 'Unidentified',
      modifiers: evt.modifiers || [],
    };
  }
}

module.exports = new KeyboardHookManager();