import { fileIo as fs } from '@kit.CoreFileKit';
import { deviceInfo } from '@kit.BasicServicesKit';
import { hilog } from '@kit.PerformanceAnalysisKit';

const LOG_DOMAIN = 0xD001100;
const LOG_TAG = 'TouchLayout';

export type TouchMoveMode = 'fixed_stick' | 'floating_stick' | 'dpad';
export type TouchControlKind = 'button' | 'stick_left' | 'stick_right' | 'dpad' | 'menu';
export type TouchControlShape = 'circle' | 'pill' | 'stick' | 'dpad';

// Android KeyEvent keycodes matching ohos_gamepad.cpp & Unity AndroidGamepadWithDpadAxes
export const ANDROID_KEY_A = 96;
export const ANDROID_KEY_B = 97;
export const ANDROID_KEY_X = 99;
export const ANDROID_KEY_Y = 100;
export const ANDROID_KEY_LB = 102;
export const ANDROID_KEY_RB = 103;
export const ANDROID_KEY_LT = 104;
export const ANDROID_KEY_RT = 105;
export const ANDROID_KEY_L3 = 106;
export const ANDROID_KEY_R3 = 107;
export const ANDROID_KEY_START = 108;
export const ANDROID_KEY_SELECT = 109;

export interface TouchControlItem {
  id: string;
  kind: TouchControlKind;
  shape: TouchControlShape;
  label: string;
  nameZh: string;
  nameEn: string;
  androidKey: number;
  x: number;        // normalized center X in [0.04, 0.96]
  y: number;        // normalized center Y in [0.06, 0.94]
  baseSize: number; // base width/diameter in vp at scale 1.0
  scale: number;    // per-control scale in [0.6, 1.8]
  opacity: number;  // per-control opacity in [0.15, 1.0]
  visible: boolean;
}

export interface TouchControlsConfig {
  version: number;
  enabled: boolean;
  autoHideOnPhysicalPad: boolean;
  moveMode: TouchMoveMode;
  hapticEnabled: boolean;
  globalOpacity: number;
  globalScale: number;
  stickDeadzone: number;
  controls: Array<TouchControlItem>;
}

interface RawTouchControlItem {
  id?: string;
  x?: number;
  y?: number;
  scale?: number;
  opacity?: number;
  visible?: boolean;
}

interface RawTouchControlsConfig {
  version?: number;
  enabled?: boolean;
  autoHideOnPhysicalPad?: boolean;
  moveMode?: string;
  hapticEnabled?: boolean;
  globalOpacity?: number;
  globalScale?: number;
  stickDeadzone?: number;
  controls?: Array<RawTouchControlItem>;
}

export function clampNum(val: number, minVal: number, maxVal: number): number {
  if (val < minVal) {
    return minVal;
  }
  if (val > maxVal) {
    return maxVal;
  }
  return val;
}

export function getNormalizedDeviceType(): string {
  try {
    return (deviceInfo.deviceType || '').toLowerCase();
  } catch (_e) {
    return 'phone';
  }
}

export function isMobileTouchDevice(): boolean {
  const dt = getNormalizedDeviceType();
  return dt === 'phone' || dt === 'tablet';
}

export function isTabletDevice(): boolean {
  return getNormalizedDeviceType() === 'tablet';
}

export function createDefaultControls(tablet: boolean): Array<TouchControlItem> {
  if (tablet) {
    return [
      {
        id: 'left_stick',
        kind: 'stick_left',
        shape: 'stick',
        label: 'L',
        nameZh: '左摇杆',
        nameEn: 'Left Stick',
        androidKey: 0,
        x: 0.115,
        y: 0.72,
        baseSize: 136,
        scale: 1.0,
        opacity: 0.85,
        visible: true,
      },
      {
        id: 'dpad',
        kind: 'dpad',
        shape: 'dpad',
        label: 'D-Pad',
        nameZh: '十字方向键',
        nameEn: 'D-Pad',
        androidKey: 0,
        x: 0.245,
        y: 0.80,
        baseSize: 118,
        scale: 1.0,
        opacity: 0.85,
        visible: false,
      },
      {
        id: 'right_stick',
        kind: 'stick_right',
        shape: 'stick',
        label: 'R',
        nameZh: '右摇杆',
        nameEn: 'Right Stick',
        androidKey: 0,
        x: 0.72,
        y: 0.79,
        baseSize: 118,
        scale: 1.0,
        opacity: 0.80,
        visible: false,
      },
      {
        id: 'btn_a',
        kind: 'button',
        shape: 'circle',
        label: 'A',
        nameZh: 'A 键',
        nameEn: 'Button A',
        androidKey: ANDROID_KEY_A,
        x: 0.88,
        y: 0.83,
        baseSize: 60,
        scale: 1.0,
        opacity: 0.88,
        visible: true,
      },
      {
        id: 'btn_x',
        kind: 'button',
        shape: 'circle',
        label: 'X',
        nameZh: 'X 键',
        nameEn: 'Button X',
        androidKey: ANDROID_KEY_X,
        x: 0.82,
        y: 0.71,
        baseSize: 60,
        scale: 1.0,
        opacity: 0.88,
        visible: true,
      },
      {
        id: 'btn_b',
        kind: 'button',
        shape: 'circle',
        label: 'B',
        nameZh: 'B 键',
        nameEn: 'Button B',
        androidKey: ANDROID_KEY_B,
        x: 0.94,
        y: 0.71,
        baseSize: 60,
        scale: 1.0,
        opacity: 0.88,
        visible: true,
      },
      {
        id: 'btn_y',
        kind: 'button',
        shape: 'circle',
        label: 'Y',
        nameZh: 'Y 键',
        nameEn: 'Button Y',
        androidKey: ANDROID_KEY_Y,
        x: 0.88,
        y: 0.59,
        baseSize: 58,
        scale: 1.0,
        opacity: 0.85,
        visible: true,
      },
      {
        id: 'btn_lb',
        kind: 'button',
        shape: 'pill',
        label: 'LB',
        nameZh: 'LB 键',
        nameEn: 'Button LB',
        androidKey: ANDROID_KEY_LB,
        x: 0.08,
        y: 0.34,
        baseSize: 64,
        scale: 1.0,
        opacity: 0.82,
        visible: true,
      },
      {
        id: 'btn_lt',
        kind: 'button',
        shape: 'pill',
        label: 'LT',
        nameZh: 'LT 键',
        nameEn: 'Button LT',
        androidKey: ANDROID_KEY_LT,
        x: 0.165,
        y: 0.34,
        baseSize: 64,
        scale: 1.0,
        opacity: 0.85,
        visible: true,
      },
      {
        id: 'btn_rb',
        kind: 'button',
        shape: 'pill',
        label: 'RB',
        nameZh: 'RB 键',
        nameEn: 'Button RB',
        androidKey: ANDROID_KEY_RB,
        x: 0.835,
        y: 0.38,
        baseSize: 66,
        scale: 1.0,
        opacity: 0.85,
        visible: true,
      },
      {
        id: 'btn_rt',
        kind: 'button',
        shape: 'pill',
        label: 'RT',
        nameZh: 'RT 键',
        nameEn: 'Button RT',
        androidKey: ANDROID_KEY_RT,
        x: 0.92,
        y: 0.38,
        baseSize: 66,
        scale: 1.0,
        opacity: 0.88,
        visible: true,
      },
      {
        id: 'btn_select',
        kind: 'button',
        shape: 'pill',
        label: 'SEL',
        nameZh: 'Select 键',
        nameEn: 'Select',
        androidKey: ANDROID_KEY_SELECT,
        x: 0.41,
        y: 0.08,
        baseSize: 54,
        scale: 1.0,
        opacity: 0.72,
        visible: true,
      },
      {
        id: 'btn_menu',
        kind: 'menu',
        shape: 'pill',
        label: '⚙',
        nameZh: '控制面板入口',
        nameEn: 'Panel Menu',
        androidKey: 0,
        x: 0.50,
        y: 0.08,
        baseSize: 50,
        scale: 1.0,
        opacity: 0.78,
        visible: true,
      },
      {
        id: 'btn_start',
        kind: 'button',
        shape: 'pill',
        label: 'STR',
        nameZh: 'Start 键',
        nameEn: 'Start',
        androidKey: ANDROID_KEY_START,
        x: 0.59,
        y: 0.08,
        baseSize: 54,
        scale: 1.0,
        opacity: 0.72,
        visible: true,
      },
      {
        id: 'btn_l3',
        kind: 'button',
        shape: 'circle',
        label: 'L3',
        nameZh: 'L3 键',
        nameEn: 'Button L3',
        androidKey: ANDROID_KEY_L3,
        x: 0.24,
        y: 0.54,
        baseSize: 44,
        scale: 1.0,
        opacity: 0.75,
        visible: false,
      },
      {
        id: 'btn_r3',
        kind: 'button',
        shape: 'circle',
        label: 'R3',
        nameZh: 'R3 键',
        nameEn: 'Button R3',
        androidKey: ANDROID_KEY_R3,
        x: 0.75,
        y: 0.54,
        baseSize: 44,
        scale: 1.0,
        opacity: 0.75,
        visible: false,
      },
    ];
  }

  // Phone widescreen ergonomic layout (Silksong tuned)
  return [
    {
      id: 'left_stick',
      kind: 'stick_left',
      shape: 'stick',
      label: 'L',
      nameZh: '左摇杆',
      nameEn: 'Left Stick',
      androidKey: 0,
      x: 0.135,
      y: 0.67,
      baseSize: 126,
      scale: 1.0,
      opacity: 0.85,
      visible: true,
    },
    {
      id: 'dpad',
      kind: 'dpad',
      shape: 'dpad',
      label: 'D-Pad',
      nameZh: '十字方向键',
      nameEn: 'D-Pad',
      androidKey: 0,
      x: 0.27,
      y: 0.76,
      baseSize: 110,
      scale: 1.0,
      opacity: 0.85,
      visible: false,
    },
    {
      id: 'right_stick',
      kind: 'stick_right',
      shape: 'stick',
      label: 'R',
      nameZh: '右摇杆',
      nameEn: 'Right Stick',
      androidKey: 0,
      x: 0.68,
      y: 0.74,
      baseSize: 108,
      scale: 1.0,
      opacity: 0.80,
      visible: false,
    },
    {
      id: 'btn_a',
      kind: 'button',
      shape: 'circle',
      label: 'A',
      nameZh: 'A 键',
      nameEn: 'Button A',
      androidKey: ANDROID_KEY_A,
      x: 0.86,
      y: 0.80,
      baseSize: 54,
      scale: 1.0,
      opacity: 0.88,
      visible: true,
    },
    {
      id: 'btn_x',
      kind: 'button',
      shape: 'circle',
      label: 'X',
      nameZh: 'X 键',
      nameEn: 'Button X',
      androidKey: ANDROID_KEY_X,
      x: 0.785,
      y: 0.64,
      baseSize: 54,
      scale: 1.0,
      opacity: 0.88,
      visible: true,
    },
    {
      id: 'btn_b',
      kind: 'button',
      shape: 'circle',
      label: 'B',
      nameZh: 'B 键',
      nameEn: 'Button B',
      androidKey: ANDROID_KEY_B,
      x: 0.935,
      y: 0.64,
      baseSize: 54,
      scale: 1.0,
      opacity: 0.88,
      visible: true,
    },
    {
      id: 'btn_y',
      kind: 'button',
      shape: 'circle',
      label: 'Y',
      nameZh: 'Y 键',
      nameEn: 'Button Y',
      androidKey: ANDROID_KEY_Y,
      x: 0.86,
      y: 0.48,
      baseSize: 52,
      scale: 1.0,
      opacity: 0.85,
      visible: true,
    },
    {
      id: 'btn_lb',
      kind: 'button',
      shape: 'pill',
      label: 'LB',
      nameZh: 'LB 键',
      nameEn: 'Button LB',
      androidKey: ANDROID_KEY_LB,
      x: 0.085,
      y: 0.25,
      baseSize: 58,
      scale: 1.0,
      opacity: 0.82,
      visible: true,
    },
    {
      id: 'btn_lt',
      kind: 'button',
      shape: 'pill',
      label: 'LT',
      nameZh: 'LT 键',
      nameEn: 'Button LT',
      androidKey: ANDROID_KEY_LT,
      x: 0.18,
      y: 0.25,
      baseSize: 58,
      scale: 1.0,
      opacity: 0.85,
      visible: true,
    },
    {
      id: 'btn_rb',
      kind: 'button',
      shape: 'pill',
      label: 'RB',
      nameZh: 'RB 键',
      nameEn: 'Button RB',
      androidKey: ANDROID_KEY_RB,
      x: 0.81,
      y: 0.26,
      baseSize: 60,
      scale: 1.0,
      opacity: 0.85,
      visible: true,
    },
    {
      id: 'btn_rt',
      kind: 'button',
      shape: 'pill',
      label: 'RT',
      nameZh: 'RT 键',
      nameEn: 'Button RT',
      androidKey: ANDROID_KEY_RT,
      x: 0.915,
      y: 0.26,
      baseSize: 60,
      scale: 1.0,
      opacity: 0.88,
      visible: true,
    },
    {
      id: 'btn_select',
      kind: 'button',
      shape: 'pill',
      label: 'SEL',
      nameZh: 'Select 键',
      nameEn: 'Select',
      androidKey: ANDROID_KEY_SELECT,
      x: 0.39,
      y: 0.10,
      baseSize: 48,
      scale: 1.0,
      opacity: 0.72,
      visible: true,
    },
    {
      id: 'btn_menu',
      kind: 'menu',
      shape: 'pill',
      label: '⚙',
      nameZh: '控制面板入口',
      nameEn: 'Panel Menu',
      androidKey: 0,
      x: 0.50,
      y: 0.10,
      baseSize: 46,
      scale: 1.0,
      opacity: 0.78,
      visible: true,
    },
    {
      id: 'btn_start',
      kind: 'button',
      shape: 'pill',
      label: 'STR',
      nameZh: 'Start 键',
      nameEn: 'Start',
      androidKey: ANDROID_KEY_START,
      x: 0.61,
      y: 0.10,
      baseSize: 48,
      scale: 1.0,
      opacity: 0.72,
      visible: true,
    },
    {
      id: 'btn_l3',
      kind: 'button',
      shape: 'circle',
      label: 'L3',
      nameZh: 'L3 键',
      nameEn: 'Button L3',
      androidKey: ANDROID_KEY_L3,
      x: 0.26,
      y: 0.44,
      baseSize: 42,
      scale: 1.0,
      opacity: 0.75,
      visible: false,
    },
    {
      id: 'btn_r3',
      kind: 'button',
      shape: 'circle',
      label: 'R3',
      nameZh: 'R3 键',
      nameEn: 'Button R3',
      androidKey: ANDROID_KEY_R3,
      x: 0.72,
      y: 0.44,
      baseSize: 42,
      scale: 1.0,
      opacity: 0.75,
      visible: false,
    },
  ];
}

export function createDefaultTouchConfig(): TouchControlsConfig {
  const mobile = isMobileTouchDevice();
  const tablet = isTabletDevice();
  return {
    version: 1,
    enabled: mobile,
    autoHideOnPhysicalPad: true,
    moveMode: 'fixed_stick',
    hapticEnabled: mobile,
    globalOpacity: 0.85,
    globalScale: 1.0,
    stickDeadzone: 0.14,
    controls: createDefaultControls(tablet),
  };
}

export function cloneTouchConfig(src: TouchControlsConfig): TouchControlsConfig {
  const copied: Array<TouchControlItem> = [];
  for (let i = 0; i < src.controls.length; i++) {
    const c = src.controls[i];
    copied.push({
      id: c.id,
      kind: c.kind,
      shape: c.shape,
      label: c.label,
      nameZh: c.nameZh,
      nameEn: c.nameEn,
      androidKey: c.androidKey,
      x: c.x,
      y: c.y,
      baseSize: c.baseSize,
      scale: c.scale,
      opacity: c.opacity,
      visible: c.visible,
    });
  }
  return {
    version: src.version,
    enabled: src.enabled,
    autoHideOnPhysicalPad: src.autoHideOnPhysicalPad,
    moveMode: src.moveMode,
    hapticEnabled: src.hapticEnabled,
    globalOpacity: src.globalOpacity,
    globalScale: src.globalScale,
    stickDeadzone: src.stickDeadzone,
    controls: copied,
  };
}

export function applyMoveModeVisibility(cfg: TouchControlsConfig, mode: TouchMoveMode): void {
  cfg.moveMode = mode;
  let stick: TouchControlItem | null = null;
  let dpad: TouchControlItem | null = null;
  for (let i = 0; i < cfg.controls.length; i++) {
    const c = cfg.controls[i];
    if (c.id === 'left_stick') {
      stick = c;
    } else if (c.id === 'dpad') {
      dpad = c;
    }
  }
  if (mode === 'dpad') {
    if (dpad) {
      dpad.visible = true;
      if (stick && stick.visible) {
        dpad.x = stick.x;
        dpad.y = stick.y;
      }
    }
    if (stick) {
      stick.visible = false;
    }
  } else {
    if (stick) {
      stick.visible = true;
    }
    if (dpad && stick) {
      const dx = dpad.x - stick.x;
      const dy = dpad.y - stick.y;
      if (Math.sqrt(dx * dx + dy * dy) < 0.08) {
        dpad.visible = false;
        dpad.x = isTabletDevice() ? 0.245 : 0.27;
        dpad.y = isTabletDevice() ? 0.80 : 0.76;
      }
    }
  }
}

export function findControlById(cfg: TouchControlsConfig, id: string): TouchControlItem | null {
  for (let i = 0; i < cfg.controls.length; i++) {
    if (cfg.controls[i].id === id) {
      return cfg.controls[i];
    }
  }
  return null;
}

export function loadTouchConfig(filesDir: string): TouchControlsConfig {
  const def = createDefaultTouchConfig();
  if (!filesDir) {
    return def;
  }
  const cfgPath = `${filesDir}/touch-layout.json`;
  try {
    if (!fs.accessSync(cfgPath)) {
      saveTouchConfig(filesDir, def);
      return def;
    }
    const text = fs.readTextSync(cfgPath);
    const parsed = JSON.parse(text) as RawTouchControlsConfig;
    if (typeof parsed.enabled === 'boolean') {
      def.enabled = parsed.enabled;
    }
    if (typeof parsed.autoHideOnPhysicalPad === 'boolean') {
      def.autoHideOnPhysicalPad = parsed.autoHideOnPhysicalPad;
    }
    if (parsed.moveMode === 'fixed_stick' || parsed.moveMode === 'floating_stick' || parsed.moveMode === 'dpad') {
      def.moveMode = parsed.moveMode;
    }
    if (typeof parsed.hapticEnabled === 'boolean') {
      def.hapticEnabled = parsed.hapticEnabled;
    }
    if (typeof parsed.globalOpacity === 'number' && !isNaN(parsed.globalOpacity)) {
      def.globalOpacity = clampNum(parsed.globalOpacity, 0.25, 1.0);
    }
    if (typeof parsed.globalScale === 'number' && !isNaN(parsed.globalScale)) {
      def.globalScale = clampNum(parsed.globalScale, 0.7, 1.4);
    }
    if (typeof parsed.stickDeadzone === 'number' && !isNaN(parsed.stickDeadzone)) {
      def.stickDeadzone = clampNum(parsed.stickDeadzone, 0.05, 0.35);
    }
    if (Array.isArray(parsed.controls)) {
      const rawMap: Map<string, RawTouchControlItem> = new Map();
      for (let i = 0; i < parsed.controls.length; i++) {
        const rc = parsed.controls[i];
        if (rc && typeof rc.id === 'string' && rc.id.length > 0) {
          rawMap.set(rc.id, rc);
        }
      }
      for (let i = 0; i < def.controls.length; i++) {
        const c = def.controls[i];
        const saved = rawMap.get(c.id);
        if (saved) {
          if (typeof saved.x === 'number' && !isNaN(saved.x)) {
            c.x = clampNum(saved.x, 0.04, 0.96);
          }
          if (typeof saved.y === 'number' && !isNaN(saved.y)) {
            c.y = clampNum(saved.y, 0.06, 0.94);
          }
          if (typeof saved.scale === 'number' && !isNaN(saved.scale)) {
            c.scale = clampNum(saved.scale, 0.6, 1.8);
          }
          if (typeof saved.opacity === 'number' && !isNaN(saved.opacity)) {
            c.opacity = clampNum(saved.opacity, 0.15, 1.0);
          }
          if (typeof saved.visible === 'boolean') {
            c.visible = saved.visible;
          }
        }
      }
    }
  } catch (e) {
    hilog.warn(LOG_DOMAIN, LOG_TAG, 'Failed to read touch-layout.json: %{public}s', String(e));
  }
  return def;
}

export function saveTouchConfig(filesDir: string, cfg: TouchControlsConfig): void {
  if (!filesDir) {
    return;
  }
  const targetPath = `${filesDir}/touch-layout.json`;
  const tmpPath = `${targetPath}.tmp`;
  try {
    const content = JSON.stringify(cfg, null, 2);
    const file = fs.openSync(tmpPath, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
    try {
      fs.writeSync(file.fd, content);
    } finally {
      fs.closeSync(file.fd);
    }
    fs.renameSync(tmpPath, targetPath);
  } catch (e) {
    hilog.warn(LOG_DOMAIN, LOG_TAG, 'Failed to save touch-layout.json: %{public}s', String(e));
  }
}
