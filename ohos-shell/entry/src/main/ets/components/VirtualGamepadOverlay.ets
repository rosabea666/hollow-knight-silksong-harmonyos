import { vibrator } from '@kit.SensorServiceKit';
import ohosBridge from 'libohos_bridge.so';
import {
  TouchControlItem,
  TouchControlsConfig,
  clampNum,
  createDefaultControls,
  findControlById,
  isTabletDevice,
} from '../utils/TouchLayoutManager';

type PointerClaimKind = 'button' | 'stick_left' | 'stick_right' | 'dpad' | 'menu' | 'passthrough';

interface PointerClaim {
  kind: PointerClaimKind;
  controlId: string;
  androidKey: number;
  originX: number;
  originY: number;
  radius: number;
}

interface Vec2 {
  x: number;
  y: number;
}

function triggerLightHaptic(): void {
  try {
    vibrator.startVibration(
      { type: 'time', duration: 10 },
      { id: 0, usage: 'touch' }
    ).catch(() => {});
  } catch (_e) {
    // Ignore on devices without vibrator support.
  }
}

@Component
export struct VirtualGamepadOverlay {
  @Link config: TouchControlsConfig;
  @Prop configVersion: number = 0;
  @Prop editMode: boolean = false;
  @Prop lang: string = 'zh';
  onOpenOverlay: () => void = () => {};
  onSaveConfig: () => void = () => {};
  onExitEditMode: () => void = () => {};

  @State containerW: number = 880;
  @State containerH: number = 400;

  // Live gameplay visual states
  @State pressedKeyMap: string = '|'; // serialized '|id1|id2|' for fast lightweight UI updates
  @State leftStickActive: boolean = false;
  @State leftFloatX: number = -1;
  @State leftFloatY: number = -1;
  @State leftKnobX: number = 0;
  @State leftKnobY: number = 0;
  @State rightStickActive: boolean = false;
  @State rightKnobX: number = 0;
  @State rightKnobY: number = 0;
  @State dpadActive: boolean = false;
  @State dpadHatX: number = 0;
  @State dpadHatY: number = 0;

  // Layout editor states
  @State selectedId: string = '';
  @State showHiddenDrawer: boolean = false;
  @State editTick: number = 0;

  private pointerClaims: Map<number, PointerClaim> = new Map();
  private buttonRefCounts: Map<string, number> = new Map();
  private dragPointerId: number = -1;
  private dragOffsetX: number = 0;
  private dragOffsetY: number = 0;

  private t(zh: string, en: string): string {
    return this.lang === 'zh' ? zh : en;
  }

  private toPx(vpVal: number): number {
    try {
      return this.getUIContext().vp2px(vpVal);
    } catch (_e) {
      return vpVal;
    }
  }

  aboutToDisappear(): void {
    this.releaseAllActiveTouches();
  }

  public releaseAllActiveTouches(): void {
    if (this.pointerClaims.size > 0) {
      this.pointerClaims.clear();
    }
    if (this.buttonRefCounts.size > 0) {
      this.buttonRefCounts.clear();
    }
    this.pressedKeyMap = '|';
    this.leftStickActive = false;
    this.leftFloatX = -1;
    this.leftFloatY = -1;
    this.leftKnobX = 0;
    this.leftKnobY = 0;
    this.rightStickActive = false;
    this.rightKnobX = 0;
    this.rightKnobY = 0;
    this.dpadActive = false;
    this.dpadHatX = 0;
    this.dpadHatY = 0;
    this.dragPointerId = -1;
    ohosBridge.releaseVirtualGamepadInputs();
  }

  private getControlWidth(ctrl: TouchControlItem): number {
    return ctrl.baseSize * ctrl.scale * this.config.globalScale;
  }

  private getControlHeight(ctrl: TouchControlItem): number {
    const w = this.getControlWidth(ctrl);
    if (ctrl.shape === 'pill') {
      return Math.max(26, w * 0.56);
    }
    return w;
  }

  private getControlCenterX(ctrl: TouchControlItem): number {
    return ctrl.x * this.containerW;
  }

  private getControlCenterY(ctrl: TouchControlItem): number {
    return ctrl.y * this.containerH;
  }

  private getEffectiveOpacity(ctrl: TouchControlItem): number {
    if (this.editMode) {
      return clampNum(Math.max(0.35, ctrl.opacity * this.config.globalOpacity), 0.35, 1.0);
    }
    if (ctrl.kind === 'stick_left' && this.config.moveMode === 'floating_stick' && !this.leftStickActive) {
      return clampNum(ctrl.opacity * this.config.globalOpacity * 0.45, 0.12, 0.65);
    }
    return clampNum(ctrl.opacity * this.config.globalOpacity, 0.12, 1.0);
  }

  private isControlPressed(id: string): boolean {
    return this.pressedKeyMap.indexOf(`|${id}|`) >= 0;
  }

  private rebuildPressedKeyMap(): void {
    let acc = '|';
    this.buttonRefCounts.forEach((cnt: number, id: string) => {
      if (cnt > 0) {
        acc += `${id}|`;
      }
    });
    this.pressedKeyMap = acc;
  }

  private hitTestControl(x: number, y: number, ctrl: TouchControlItem, hitPad: number): boolean {
    const cx = this.getControlCenterX(ctrl);
    const cy = this.getControlCenterY(ctrl);
    const w = this.getControlWidth(ctrl);
    const h = this.getControlHeight(ctrl);
    if (ctrl.shape === 'pill') {
      const halfW = (w * 0.5) * hitPad;
      const halfH = (h * 0.5) * hitPad;
      return Math.abs(x - cx) <= halfW && Math.abs(y - cy) <= halfH;
    }
    const r = (w * 0.5) * hitPad;
    const dx = x - cx;
    const dy = y - cy;
    return (dx * dx + dy * dy) <= (r * r);
  }

  private findHitControl(x: number, y: number, hitPad: number): TouchControlItem | null {
    // Priority: menu -> face/shoulder buttons -> dpad -> left stick -> right stick
    const kinds: Array<TouchControlItem> = [];
    for (let i = 0; i < this.config.controls.length; i++) {
      const c = this.config.controls[i];
      if (c.visible && c.kind === 'menu') {
        kinds.push(c);
      }
    }
    for (let i = 0; i < this.config.controls.length; i++) {
      const c = this.config.controls[i];
      if (c.visible && c.kind === 'button') {
        kinds.push(c);
      }
    }
    for (let i = 0; i < this.config.controls.length; i++) {
      const c = this.config.controls[i];
      if (c.visible && c.kind === 'dpad') {
        kinds.push(c);
      }
    }
    for (let i = 0; i < this.config.controls.length; i++) {
      const c = this.config.controls[i];
      if (c.visible && (c.kind === 'stick_left' || c.kind === 'stick_right')) {
        kinds.push(c);
      }
    }

    let best: TouchControlItem | null = null;
    let bestDistSq = Number.MAX_VALUE;
    for (let i = 0; i < kinds.length; i++) {
      const c = kinds[i];
      if (this.hitTestControl(x, y, c, hitPad)) {
        const dx = x - this.getControlCenterX(c);
        const dy = y - this.getControlCenterY(c);
        const dSq = dx * dx + dy * dy;
        // Prefer menu/buttons over larger stick bases when slightly overlapping
        if (!best || (c.kind === 'menu' && best.kind !== 'menu') ||
            (c.kind === 'button' && best.kind !== 'button' && best.kind !== 'menu') ||
            (c.kind === best.kind && dSq < bestDistSq)) {
          best = c;
          bestDistSq = dSq;
        }
      }
    }
    return best;
  }

  private hasActiveClaimOfKind(kind: PointerClaimKind): boolean {
    let found = false;
    this.pointerClaims.forEach((claim: PointerClaim) => {
      if (claim.kind === kind) {
        found = true;
      }
    });
    return found;
  }

  private computeStickAxis(dx: number, dy: number, maxRadius: number): Vec2 {
    const dist = Math.sqrt(dx * dx + dy * dy);
    if (dist <= 0.001 || maxRadius <= 1) {
      return { x: 0, y: 0 };
    }
    const rawMag = Math.min(1.0, dist / maxRadius);
    const dead = this.config.stickDeadzone;
    if (rawMag < dead) {
      return { x: 0, y: 0 };
    }
    const scaled = (rawMag - dead) / Math.max(0.05, 1.0 - dead);
    return {
      x: clampNum((dx / dist) * scaled, -1.0, 1.0),
      y: clampNum((dy / dist) * scaled, -1.0, 1.0),
    };
  }

  private computeDpadHat(dx: number, dy: number, radius: number): Vec2 {
    const dist = Math.sqrt(dx * dx + dy * dy);
    if (dist < radius * 0.16) {
      return { x: 0, y: 0 };
    }
    const angle = Math.atan2(dy, dx); // radians, 0 = right, pi/2 = down, -pi/2 = up
    // 8-way sectors of 45 degrees (pi/8 half-width)
    const sector = Math.round(angle / (Math.PI / 4));
    let hx = 0;
    let hy = 0;
    if (sector === 0) {
      hx = 1;
      hy = 0;
    } else if (sector === 1) {
      hx = 1;
      hy = 1;
    } else if (sector === 2) {
      hx = 0;
      hy = 1;
    } else if (sector === 3) {
      hx = -1;
      hy = 1;
    } else if (sector === 4 || sector === -4) {
      hx = -1;
      hy = 0;
    } else if (sector === -3) {
      hx = -1;
      hy = -1;
    } else if (sector === -2) {
      hx = 0;
      hy = -1;
    } else if (sector === -1) {
      hx = 1;
      hy = -1;
    }
    return { x: hx, y: hy };
  }

  private updateStickFromPointer(claim: PointerClaim, px: number, py: number): void {
    const dx = px - claim.originX;
    const dy = py - claim.originY;
    const maxR = Math.max(18, claim.radius * 0.72);
    const dist = Math.sqrt(dx * dx + dy * dy);
    let kx = dx;
    let ky = dy;
    if (dist > maxR) {
      kx = (dx / dist) * maxR;
      ky = (dy / dist) * maxR;
    }
    const norm = this.computeStickAxis(dx, dy, maxR);
    if (claim.kind === 'stick_left') {
      this.leftKnobX = kx;
      this.leftKnobY = ky;
      ohosBridge.setVirtualGamepadStick(0, norm.x, norm.y);
    } else if (claim.kind === 'stick_right') {
      this.rightKnobX = kx;
      this.rightKnobY = ky;
      ohosBridge.setVirtualGamepadStick(1, norm.x, norm.y);
    }
  }

  private updateDpadFromPointer(claim: PointerClaim, px: number, py: number): void {
    const dx = px - claim.originX;
    const dy = py - claim.originY;
    const hat = this.computeDpadHat(dx, dy, claim.radius);
    if (hat.x !== this.dpadHatX || hat.y !== this.dpadHatY) {
      if (this.config.hapticEnabled && (hat.x !== 0 || hat.y !== 0)) {
        triggerLightHaptic();
      }
      this.dpadHatX = hat.x;
      this.dpadHatY = hat.y;
      ohosBridge.setVirtualGamepadDpad(hat.x, hat.y);
    }
  }

  private pressButton(ctrl: TouchControlItem): void {
    const prev = this.buttonRefCounts.get(ctrl.id) ?? 0;
    this.buttonRefCounts.set(ctrl.id, prev + 1);
    if (prev === 0) {
      this.rebuildPressedKeyMap();
      if (ctrl.androidKey > 0) {
        ohosBridge.setVirtualGamepadButton(ctrl.androidKey, true);
      }
      if (this.config.hapticEnabled) {
        triggerLightHaptic();
      }
    }
  }

  private releaseButton(controlId: string, androidKey: number): void {
    const prev = this.buttonRefCounts.get(controlId) ?? 0;
    if (prev <= 1) {
      this.buttonRefCounts.delete(controlId);
      this.rebuildPressedKeyMap();
      if (androidKey > 0) {
        ohosBridge.setVirtualGamepadButton(androidKey, false);
      }
    } else {
      this.buttonRefCounts.set(controlId, prev - 1);
    }
  }

  private handlePlayTouch(event: TouchEvent): void {
    const touches = event.changedTouches;
    if (!touches || touches.length === 0) {
      return;
    }
    const ts = event.timestamp || 0;

    for (let i = 0; i < touches.length; i++) {
      const t = touches[i];
      const pid = t.id;
      const tx = t.x;
      const ty = t.y;

      if (t.type === TouchType.Down) {
        const hit = this.findHitControl(tx, ty, 1.15);
        if (hit) {
          if (hit.kind === 'menu') {
            this.pointerClaims.set(pid, {
              kind: 'menu',
              controlId: hit.id,
              androidKey: 0,
              originX: this.getControlCenterX(hit),
              originY: this.getControlCenterY(hit),
              radius: this.getControlWidth(hit) * 0.5,
            });
            this.pressButton(hit);
          } else if (hit.kind === 'button') {
            this.pointerClaims.set(pid, {
              kind: 'button',
              controlId: hit.id,
              androidKey: hit.androidKey,
              originX: this.getControlCenterX(hit),
              originY: this.getControlCenterY(hit),
              radius: this.getControlWidth(hit) * 0.5,
            });
            this.pressButton(hit);
          } else if (hit.kind === 'stick_left' && !this.hasActiveClaimOfKind('stick_left')) {
            const radius = this.getControlWidth(hit) * 0.5;
            const isFloating = (this.config.moveMode === 'floating_stick');
            const ox = isFloating ? tx : this.getControlCenterX(hit);
            const oy = isFloating ? ty : this.getControlCenterY(hit);
            const claim: PointerClaim = {
              kind: 'stick_left',
              controlId: hit.id,
              androidKey: 0,
              originX: ox,
              originY: oy,
              radius: radius,
            };
            this.pointerClaims.set(pid, claim);
            this.leftStickActive = true;
            if (isFloating) {
              this.leftFloatX = ox;
              this.leftFloatY = oy;
              this.leftKnobX = 0;
              this.leftKnobY = 0;
            } else {
              this.leftFloatX = -1;
              this.leftFloatY = -1;
              this.updateStickFromPointer(claim, tx, ty);
            }
          } else if (hit.kind === 'stick_right' && !this.hasActiveClaimOfKind('stick_right')) {
            const radius = this.getControlWidth(hit) * 0.5;
            const claim: PointerClaim = {
              kind: 'stick_right',
              controlId: hit.id,
              androidKey: 0,
              originX: this.getControlCenterX(hit),
              originY: this.getControlCenterY(hit),
              radius: radius,
            };
            this.pointerClaims.set(pid, claim);
            this.rightStickActive = true;
            this.updateStickFromPointer(claim, tx, ty);
          } else if (hit.kind === 'dpad' && !this.hasActiveClaimOfKind('dpad')) {
            const radius = this.getControlWidth(hit) * 0.5;
            const claim: PointerClaim = {
              kind: 'dpad',
              controlId: hit.id,
              androidKey: 0,
              originX: this.getControlCenterX(hit),
              originY: this.getControlCenterY(hit),
              radius: radius,
            };
            this.pointerClaims.set(pid, claim);
            this.dpadActive = true;
            this.updateDpadFromPointer(claim, tx, ty);
          } else {
            this.pointerClaims.set(pid, {
              kind: 'passthrough',
              controlId: '',
              androidKey: 0,
              originX: tx,
              originY: ty,
              radius: 0,
            });
            ohosBridge.onTouchEvent(0, pid, this.toPx(tx), this.toPx(ty), ts);
          }
        } else {
          // Floating joystick: tapping anywhere in left half blank space activates floating stick
          const leftStickCtrl = findControlById(this.config, 'left_stick');
          if (this.config.moveMode === 'floating_stick' &&
              leftStickCtrl && leftStickCtrl.visible &&
              tx < this.containerW * 0.45 &&
              !this.hasActiveClaimOfKind('stick_left')) {
            const radius = this.getControlWidth(leftStickCtrl) * 0.5;
            const ox = clampNum(tx, radius * 0.65, this.containerW * 0.45);
            const oy = clampNum(ty, radius * 0.65, this.containerH - radius * 0.65);
            const claim: PointerClaim = {
              kind: 'stick_left',
              controlId: leftStickCtrl.id,
              androidKey: 0,
              originX: ox,
              originY: oy,
              radius: radius,
            };
            this.pointerClaims.set(pid, claim);
            this.leftStickActive = true;
            this.leftFloatX = ox;
            this.leftFloatY = oy;
            this.leftKnobX = 0;
            this.leftKnobY = 0;
          } else {
            // Blank area passthrough to underlying game
            this.pointerClaims.set(pid, {
              kind: 'passthrough',
              controlId: '',
              androidKey: 0,
              originX: tx,
              originY: ty,
              radius: 0,
            });
            ohosBridge.onTouchEvent(0, pid, this.toPx(tx), this.toPx(ty), ts);
          }
        }
      } else if (t.type === TouchType.Move) {
        const claim = this.pointerClaims.get(pid);
        if (!claim) {
          continue;
        }
        if (claim.kind === 'stick_left' || claim.kind === 'stick_right') {
          this.updateStickFromPointer(claim, tx, ty);
        } else if (claim.kind === 'dpad') {
          this.updateDpadFromPointer(claim, tx, ty);
        } else if (claim.kind === 'passthrough') {
          ohosBridge.onTouchEvent(2, pid, this.toPx(tx), this.toPx(ty), ts);
        }
      } else if (t.type === TouchType.Up || t.type === TouchType.Cancel) {
        const claim = this.pointerClaims.get(pid);
        if (!claim) {
          continue;
        }
        this.pointerClaims.delete(pid);
        if (claim.kind === 'menu') {
          this.releaseButton(claim.controlId, 0);
          if (t.type === TouchType.Up) {
            this.releaseAllActiveTouches();
            this.onOpenOverlay();
          }
        } else if (claim.kind === 'button') {
          this.releaseButton(claim.controlId, claim.androidKey);
        } else if (claim.kind === 'stick_left') {
          this.leftStickActive = false;
          this.leftFloatX = -1;
          this.leftFloatY = -1;
          this.leftKnobX = 0;
          this.leftKnobY = 0;
          ohosBridge.setVirtualGamepadStick(0, 0, 0);
        } else if (claim.kind === 'stick_right') {
          this.rightStickActive = false;
          this.rightKnobX = 0;
          this.rightKnobY = 0;
          ohosBridge.setVirtualGamepadStick(1, 0, 0);
        } else if (claim.kind === 'dpad') {
          this.dpadActive = false;
          this.dpadHatX = 0;
          this.dpadHatY = 0;
          ohosBridge.setVirtualGamepadDpad(0, 0);
        } else if (claim.kind === 'passthrough') {
          ohosBridge.onTouchEvent(t.type === TouchType.Up ? 1 : 3, pid, this.toPx(tx), this.toPx(ty), ts);
        }
      }
    }
  }

  private handleEditTouch(event: TouchEvent): void {
    const touches = event.changedTouches;
    if (!touches || touches.length === 0) {
      return;
    }
    const t = touches[0];
    if (t.type === TouchType.Down) {
      const hit = this.findHitControl(t.x, t.y, 1.25);
      if (hit) {
        this.selectedId = hit.id;
        this.dragPointerId = t.id;
        this.dragOffsetX = t.x - this.getControlCenterX(hit);
        this.dragOffsetY = t.y - this.getControlCenterY(hit);
        this.showHiddenDrawer = false;
      } else {
        this.selectedId = '';
        this.dragPointerId = -1;
      }
    } else if (t.type === TouchType.Move) {
      if (this.dragPointerId === t.id && this.selectedId.length > 0 && this.containerW > 1 && this.containerH > 1) {
        const ctrl = findControlById(this.config, this.selectedId);
        if (ctrl) {
          const newCx = t.x - this.dragOffsetX;
          const newCy = t.y - this.dragOffsetY;
          ctrl.x = clampNum(newCx / this.containerW, 0.04, 0.96);
          ctrl.y = clampNum(newCy / this.containerH, 0.06, 0.94);
          this.editTick++;
        }
      }
    } else if (t.type === TouchType.Up || t.type === TouchType.Cancel) {
      if (this.dragPointerId === t.id) {
        this.dragPointerId = -1;
        this.onSaveConfig();
      }
    }
  }

  private getSelectedControl(): TouchControlItem | null {
    if (this.selectedId.length === 0) {
      return null;
    }
    return findControlById(this.config, this.selectedId);
  }

  private getEditorTitle(): string {
    const sel = this.getSelectedControl();
    if (!sel) {
      return this.t(
        '布局编辑：拖动调整位置，点选按键调大小/透明度/显隐',
        'Layout Editor: Drag to move, tap to customize'
      );
    }
    const name = this.lang === 'zh' ? sel.nameZh : sel.nameEn;
    return `${this.t('编辑', 'Edit')}: ${name} (${Math.round(sel.x * 100)}%, ${Math.round(sel.y * 100)}%)`;
  }

  private getSelectedScalePercent(): number {
    const sel = this.getSelectedControl();
    return sel ? Math.round(sel.scale * 100) : 100;
  }

  private getSelectedOpacityPercent(): number {
    const sel = this.getSelectedControl();
    return sel ? Math.round(sel.opacity * 100) : 85;
  }

  private canHideSelected(): boolean {
    const sel = this.getSelectedControl();
    return sel !== null && sel.kind !== 'menu';
  }

  private isToolbarAtBottom(): boolean {
    const sel = this.getSelectedControl();
    return sel !== null && sel.y < 0.38;
  }

  private getHiddenControls(): Array<TouchControlItem> {
    const list: Array<TouchControlItem> = [];
    for (let i = 0; i < this.config.controls.length; i++) {
      if (!this.config.controls[i].visible) {
        list.push(this.config.controls[i]);
      }
    }
    return list;
  }

  private resetControlsToDefault(): void {
    const defaults = createDefaultControls(isTabletDevice());
    this.config.controls = defaults;
    this.selectedId = '';
    this.showHiddenDrawer = false;
    this.editTick++;
    this.onSaveConfig();
  }

  @Builder
  private renderStick(ctrl: TouchControlItem) {
    Stack({ alignContent: Alignment.Center }) {
      // Outer ring
      Stack()
        .width(this.getControlWidth(ctrl))
        .height(this.getControlWidth(ctrl))
        .backgroundColor(
          (ctrl.kind === 'stick_left' ? this.leftStickActive : this.rightStickActive)
            ? '#38D99B4E'
            : '#40141821'
        )
        .border({
          width: this.editMode && this.selectedId === ctrl.id ? 2.5 : 1.5,
          color: this.editMode && this.selectedId === ctrl.id
            ? '#F6C86E'
            : ((ctrl.kind === 'stick_left' ? this.leftStickActive : this.rightStickActive) ? '#E8B86B' : '#99D8DFEE'),
          radius: this.getControlWidth(ctrl) * 0.5,
        })

      // Inner guide ring
      Stack()
        .width(this.getControlWidth(ctrl) * 0.56)
        .height(this.getControlWidth(ctrl) * 0.56)
        .backgroundColor(Color.Transparent)
        .border({
          width: 1,
          color: '#40FFFFFF',
          radius: this.getControlWidth(ctrl) * 0.28,
        })

      // Thumb knob
      Stack({ alignContent: Alignment.Center }) {
        Text(ctrl.label)
          .fontSize(Math.max(11, this.getControlWidth(ctrl) * 0.13))
          .fontWeight(FontWeight.Bold)
          .fontColor('#FFFFFF')
      }
      .width(this.getControlWidth(ctrl) * 0.42)
      .height(this.getControlWidth(ctrl) * 0.42)
      .backgroundColor(
        (ctrl.kind === 'stick_left' ? this.leftStickActive : this.rightStickActive)
          ? '#CCD99B4E'
          : '#99252D3D'
      )
      .border({
        width: 1.5,
        color: '#CCFFFFFF',
        radius: this.getControlWidth(ctrl) * 0.21,
      })
      .translate({
        x: ctrl.kind === 'stick_left' ? this.leftKnobX : this.rightKnobX,
        y: ctrl.kind === 'stick_left' ? this.leftKnobY : this.rightKnobY,
      })
    }
    .width(this.getControlWidth(ctrl))
    .height(this.getControlWidth(ctrl))
    .opacity(this.getEffectiveOpacity(ctrl))
    .position({
      x: (ctrl.kind === 'stick_left' && !this.editMode && this.leftFloatX >= 0
        ? this.leftFloatX
        : this.getControlCenterX(ctrl)) - this.getControlWidth(ctrl) * 0.5,
      y: (ctrl.kind === 'stick_left' && !this.editMode && this.leftFloatY >= 0
        ? this.leftFloatY
        : this.getControlCenterY(ctrl)) - this.getControlWidth(ctrl) * 0.5,
    })
  }

  @Builder
  private renderDpad(ctrl: TouchControlItem) {
    Stack({ alignContent: Alignment.Center }) {
      // Base halo
      Stack()
        .width(this.getControlWidth(ctrl))
        .height(this.getControlWidth(ctrl))
        .backgroundColor('#36141821')
        .border({
          width: this.editMode && this.selectedId === ctrl.id ? 2.5 : 1,
          color: this.editMode && this.selectedId === ctrl.id ? '#F6C86E' : '#66D8DFEE',
          radius: this.getControlWidth(ctrl) * 0.5,
        })

      // Up arm
      Stack({ alignContent: Alignment.Center }) {
        Text('▲')
          .fontSize(Math.max(10, this.getControlWidth(ctrl) * 0.13))
          .fontColor(this.dpadHatY < -0.5 ? '#11141B' : '#E2E6EE')
      }
      .width(this.getControlWidth(ctrl) * 0.30)
      .height(this.getControlWidth(ctrl) * 0.34)
      .backgroundColor(this.dpadHatY < -0.5 ? '#E5A952' : '#70202634')
      .border({ width: 1, color: '#88C8D2E3', radius: 6 })
      .translate({ x: 0, y: -this.getControlWidth(ctrl) * 0.28 })

      // Down arm
      Stack({ alignContent: Alignment.Center }) {
        Text('▼')
          .fontSize(Math.max(10, this.getControlWidth(ctrl) * 0.13))
          .fontColor(this.dpadHatY > 0.5 ? '#11141B' : '#E2E6EE')
      }
      .width(this.getControlWidth(ctrl) * 0.30)
      .height(this.getControlWidth(ctrl) * 0.34)
      .backgroundColor(this.dpadHatY > 0.5 ? '#E5A952' : '#70202634')
      .border({ width: 1, color: '#88C8D2E3', radius: 6 })
      .translate({ x: 0, y: this.getControlWidth(ctrl) * 0.28 })

      // Left arm
      Stack({ alignContent: Alignment.Center }) {
        Text('◀')
          .fontSize(Math.max(10, this.getControlWidth(ctrl) * 0.13))
          .fontColor(this.dpadHatX < -0.5 ? '#11141B' : '#E2E6EE')
      }
      .width(this.getControlWidth(ctrl) * 0.34)
      .height(this.getControlWidth(ctrl) * 0.30)
      .backgroundColor(this.dpadHatX < -0.5 ? '#E5A952' : '#70202634')
      .border({ width: 1, color: '#88C8D2E3', radius: 6 })
      .translate({ x: -this.getControlWidth(ctrl) * 0.28, y: 0 })

      // Right arm
      Stack({ alignContent: Alignment.Center }) {
        Text('▶')
          .fontSize(Math.max(10, this.getControlWidth(ctrl) * 0.13))
          .fontColor(this.dpadHatX > 0.5 ? '#11141B' : '#E2E6EE')
      }
      .width(this.getControlWidth(ctrl) * 0.34)
      .height(this.getControlWidth(ctrl) * 0.30)
      .backgroundColor(this.dpadHatX > 0.5 ? '#E5A952' : '#70202634')
      .border({ width: 1, color: '#88C8D2E3', radius: 6 })
      .translate({ x: this.getControlWidth(ctrl) * 0.28, y: 0 })

      // Center pivot
      Stack()
        .width(this.getControlWidth(ctrl) * 0.20)
        .height(this.getControlWidth(ctrl) * 0.20)
        .backgroundColor('#80202634')
        .borderRadius(this.getControlWidth(ctrl) * 0.10)
    }
    .width(this.getControlWidth(ctrl))
    .height(this.getControlWidth(ctrl))
    .opacity(this.getEffectiveOpacity(ctrl))
    .position({
      x: this.getControlCenterX(ctrl) - this.getControlWidth(ctrl) * 0.5,
      y: this.getControlCenterY(ctrl) - this.getControlWidth(ctrl) * 0.5,
    })
  }

  @Builder
  private renderButton(ctrl: TouchControlItem) {
    Stack({ alignContent: Alignment.Center }) {
      Text(ctrl.label)
        .fontSize(
          ctrl.shape === 'pill'
            ? Math.max(11, this.getControlHeight(ctrl) * 0.44)
            : Math.max(13, this.getControlWidth(ctrl) * 0.34)
        )
        .fontWeight(FontWeight.Bold)
        .fontColor(this.isControlPressed(ctrl.id) ? '#11141B' : '#F2F5FA')
    }
    .width(this.getControlWidth(ctrl))
    .height(this.getControlHeight(ctrl))
    .backgroundColor(
      this.isControlPressed(ctrl.id)
        ? '#E6D99B4E'
        : (ctrl.kind === 'menu' ? '#7A1F2838' : '#66181E2B')
    )
    .border({
      width: this.editMode && this.selectedId === ctrl.id ? 2.5 : (this.isControlPressed(ctrl.id) ? 2 : 1.4),
      color: this.editMode && this.selectedId === ctrl.id
        ? '#F6C86E'
        : (this.isControlPressed(ctrl.id) ? '#FFF1D0' : (ctrl.kind === 'menu' ? '#BBD99B4E' : '#B0CFD8EA')),
      radius: ctrl.shape === 'pill' ? this.getControlHeight(ctrl) * 0.5 : this.getControlWidth(ctrl) * 0.5,
    })
    .opacity(this.getEffectiveOpacity(ctrl))
    .scale({
      x: this.isControlPressed(ctrl.id) ? 0.93 : 1.0,
      y: this.isControlPressed(ctrl.id) ? 0.93 : 1.0,
    })
    .position({
      x: this.getControlCenterX(ctrl) - this.getControlWidth(ctrl) * 0.5,
      y: this.getControlCenterY(ctrl) - this.getControlHeight(ctrl) * 0.5,
    })
  }

  @Builder
  private renderEditorToolbar() {
    Column({ space: 8 }) {
      // Top bar: title + actions
      Row({ space: 8 }) {
        Text(this.getEditorTitle())
          .fontSize(12)
          .fontWeight(FontWeight.Medium)
          .fontColor('#F5E6C8')
          .layoutWeight(1)
          .maxLines(1)
          .textOverflow({ overflow: TextOverflow.Ellipsis })

        Button(this.t(`隐藏项 (${this.getHiddenControls().length})`, `Hidden (${this.getHiddenControls().length})`))
          .fontSize(11)
          .height(28)
          .backgroundColor(this.showHiddenDrawer ? '#D99B4E' : '#283040')
          .fontColor(this.showHiddenDrawer ? '#11141B' : '#E2E6EE')
          .borderRadius(6)
          .onClick(() => {
            this.showHiddenDrawer = !this.showHiddenDrawer;
          })

        Button(this.t('重置默认', 'Reset'))
          .fontSize(11)
          .height(28)
          .backgroundColor('#5B2A2A')
          .fontColor('#F5B8B8')
          .borderRadius(6)
          .onClick(() => {
            this.resetControlsToDefault();
          })

        Button(this.t('保存并退出', 'Done'))
          .fontSize(11)
          .height(28)
          .fontWeight(FontWeight.Bold)
          .backgroundColor('#D99B4E')
          .fontColor('#11141B')
          .borderRadius(6)
          .onClick(() => {
            this.onSaveConfig();
            this.selectedId = '';
            this.showHiddenDrawer = false;
            this.onExitEditMode();
          })
      }
      .width('100%')

      // Per-button slider controls when a button is selected
      if (this.getSelectedControl() !== null) {
        Row({ space: 10 }) {
          Row({ space: 4 }) {
            Text(`${this.t('大小', 'Size')} ${this.getSelectedScalePercent()}%`)
              .fontSize(11)
              .fontColor('#C8D0DF')
              .width(68)
            Slider({
              value: this.getSelectedScalePercent(),
              min: 60,
              max: 180,
              step: 5,
            })
              .layoutWeight(1)
              .selectedColor('#D99B4E')
              .trackColor('#353F52')
              .onChange((val: number) => {
                const sel = this.getSelectedControl();
                if (sel) {
                  sel.scale = clampNum(val / 100, 0.6, 1.8);
                  this.editTick++;
                  this.onSaveConfig();
                }
              })
          }
          .layoutWeight(1)

          Row({ space: 4 }) {
            Text(`${this.t('透明', 'Alpha')} ${this.getSelectedOpacityPercent()}%`)
              .fontSize(11)
              .fontColor('#C8D0DF')
              .width(72)
            Slider({
              value: this.getSelectedOpacityPercent(),
              min: 15,
              max: 100,
              step: 5,
            })
              .layoutWeight(1)
              .selectedColor('#D99B4E')
              .trackColor('#353F52')
              .onChange((val: number) => {
                const sel = this.getSelectedControl();
                if (sel) {
                  sel.opacity = clampNum(val / 100, 0.15, 1.0);
                  this.editTick++;
                  this.onSaveConfig();
                }
              })
          }
          .layoutWeight(1)

          if (this.canHideSelected()) {
            Button(this.t('隐藏此键', 'Hide'))
              .fontSize(11)
              .height(26)
              .backgroundColor('#4B2B31')
              .fontColor('#F5B8B8')
              .borderRadius(5)
              .onClick(() => {
                const sel = this.getSelectedControl();
                if (sel) {
                  sel.visible = false;
                  this.selectedId = '';
                  this.editTick++;
                  this.onSaveConfig();
                }
              })
          }
        }
        .width('100%')
      }

      // Drawer to re-enable hidden controls
      if (this.showHiddenDrawer) {
        if (this.getHiddenControls().length === 0) {
          Text(this.t('当前没有已隐藏的按键', 'No hidden controls'))
            .fontSize(11)
            .fontColor('#8A94A8')
            .width('100%')
        } else {
          Flex({ wrap: FlexWrap.Wrap }) {
            ForEach(this.getHiddenControls(), (hiddenCtrl: TouchControlItem) => {
              Button(`+ ${this.lang === 'zh' ? hiddenCtrl.nameZh : hiddenCtrl.nameEn} (${hiddenCtrl.label})`)
                .fontSize(11)
                .height(26)
                .margin({ right: 6, bottom: 6 })
                .backgroundColor('#253348')
                .fontColor('#E2E6EE')
                .borderRadius(5)
                .onClick(() => {
                  hiddenCtrl.visible = true;
                  this.selectedId = hiddenCtrl.id;
                  this.editTick++;
                  this.onSaveConfig();
                })
            }, (hc: TouchControlItem) => `${hc.id}-${this.editTick}`)
          }
          .width('100%')
        }
      }
    }
    .width('92%')
    .constraintSize({ maxWidth: 680 })
    .padding({ left: 12, right: 12, top: 8, bottom: 8 })
    .backgroundColor('#E8141821')
    .border({ width: 1, color: '#D99B4E', radius: 10 })
    .margin({ top: this.isToolbarAtBottom() ? 0 : 10, bottom: this.isToolbarAtBottom() ? 10 : 0 })
    .onTouch((e: TouchEvent) => {
      e.stopPropagation();
    })
  }

  build() {
    Stack({ alignContent: this.isToolbarAtBottom() ? Alignment.Bottom : Alignment.Top }) {
      // Full-screen touch canvas rendering all visible virtual controls
      Stack() {
        ForEach(this.config.controls, (ctrl: TouchControlItem) => {
          if (ctrl.visible) {
            if (ctrl.kind === 'stick_left' || ctrl.kind === 'stick_right') {
              this.renderStick(ctrl)
            } else if (ctrl.kind === 'dpad') {
              this.renderDpad(ctrl)
            } else {
              this.renderButton(ctrl)
            }
          }
        }, (c: TouchControlItem) => `${c.id}-${c.visible}-${c.x.toFixed(3)}-${c.y.toFixed(3)}-${c.scale.toFixed(2)}-${c.opacity.toFixed(2)}-${this.configVersion}-${this.editTick}-${this.editMode}`)
      }
      .width('100%')
      .height('100%')
      .backgroundColor(this.editMode ? '#44000000' : Color.Transparent)
      .onAreaChange((_oldVal: Area, newVal: Area) => {
        const w = Number(newVal.width);
        const h = Number(newVal.height);
        if (w > 10 && h > 10) {
          this.containerW = w;
          this.containerH = h;
        }
      })
      .onTouch((event: TouchEvent) => {
        if (this.editMode) {
          this.handleEditTouch(event);
        } else {
          this.handlePlayTouch(event);
        }
      })

      if (this.editMode) {
        this.renderEditorToolbar()
      }
    }
    .width('100%')
    .height('100%')
  }
}
