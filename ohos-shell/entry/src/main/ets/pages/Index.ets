import { common, bundleManager, Want } from '@kit.AbilityKit';
import { deviceInfo, pasteboard } from '@kit.BasicServicesKit';
import { fileIo as fs, picker } from '@kit.CoreFileKit';
import { window, display, LengthMetrics } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';
import ohosBridge from 'libohos_bridge.so';
import {
  SaveSlotInfo,
  SnapshotInfo,
  listSaveSlots,
  listSnapshots,
  exportSlotDat,
  importSlotDat,
  deleteSaveSlot,
  exportFullBackupZip,
  importFullBackup,
  restoreSnapshot,
  formatTimestamp,
  formatFileSize,
} from '../utils/SaveManager';
import {
  ModItem,
  CompiledModItem,
  loadModsConfig,
  loadCompiledMods,
  setCompiledBepInExEnabled,
  importModPackage,
  setModEnabled,
  moveModPriority,
  deleteMod,
} from '../utils/ModManager';
import {
  AssetDownloadController,
  AssetsCheckSummary,
  DownloadPhase,
  DownloadProgressEvent,
  PackCheckItem,
  checkAssetsStatus,
  clearAllDownloadedAssets,
  formatBytesHuman,
  getFreeSpaceBytes,
  importLocalAssetZips,
  registerVfsPacks,
} from '../utils/AssetDownloader';
import {
  TouchControlsConfig,
  TouchMoveMode,
  applyMoveModeVisibility,
  clampNum,
  cloneTouchConfig,
  createDefaultControls,
  createDefaultTouchConfig,
  findControlById,
  isTabletDevice,
  loadTouchConfig,
  saveTouchConfig,
} from '../utils/TouchLayoutManager';
import { VirtualGamepadOverlay } from '../components/VirtualGamepadOverlay';

const LOG_DOMAIN = 0xD001100;
const LOG_TAG = 'SilksongUI';

// HarmonyOS MultimodalInput key codes
const KEYCODE_VOLUME_UP = 16;
const KEYCODE_VOLUME_DOWN = 17;
const KEYCODE_VOLUME_MUTE = 22;
const KEYCODE_ALT_LEFT = 2045;
const KEYCODE_ALT_RIGHT = 2046;
const KEYCODE_ENTER = 2054;
const KEYCODE_ESCAPE = 2070;
const KEYCODE_F10 = 2099;
const KEYCODE_F11 = 2100;

type UiLang = 'zh' | 'en';

interface OverlayConfig {
  resScale: number;
  fpsCap: number;
  vsyncEnabled?: boolean;
  wideAspect: boolean;
  skipIntro: boolean;
  perfOverlay: boolean;
  lang?: string;
  mirrorId?: string;
  customMirrorUrl?: string;
}

interface NativeStatusInfo {
  state: string;
  width: number;
  height: number;
  fps: number;
  frames: number;
  pads: number;
  physicalPads?: number;
  vfsFiles: number;
  vfsOverrides: number;
}

@Component
struct OverlayOptionChip {
  @Prop chipText: string = '';
  @Prop selected: boolean = false;
  onSelect: () => void = () => {};

  build() {
    Button(this.chipText)
      .fontSize(13)
      .height(34)
      .padding({ left: 14, right: 14 })
      .backgroundColor(this.selected ? '#D99B4E' : '#242B3A')
      .fontColor(this.selected ? '#11141B' : '#DFE5F0')
      .fontWeight(this.selected ? FontWeight.Bold : FontWeight.Medium)
      .border({ width: 1, color: this.selected ? '#F0B96B' : '#333D52', radius: 8 })
      .onClick(() => {
        this.onSelect();
      })
  }
}

@Component
struct OverlayTabPill {
  @Prop tabTitle: string = '';
  @Prop tabActive: boolean = false;
  onSelect: () => void = () => {};

  build() {
    Button(this.tabTitle)
      .fontSize(12)
      .height(34)
      .padding({ left: 12, right: 12 })
      .backgroundColor(this.tabActive ? '#D99B4E' : Color.Transparent)
      .fontColor(this.tabActive ? '#11141B' : '#B5C0D4')
      .fontWeight(this.tabActive ? FontWeight.Bold : FontWeight.Medium)
      .borderRadius(9)
      .onClick(() => {
        this.onSelect();
      })
  }
}

@Entry
@Component
struct Index {
  @State showOverlay: boolean = false;
  @State activeTab: number = 0; // 0: Display, 1: Touch, 2: Saves, 3: Mods, 4: Assets, 5: System/Logs, 6: About
  @State lang: UiLang = 'zh';
  @State statusText: string = '';
  @State vfsOverrides: number = 0;
  @State resScale: number = 75;
  @State fpsCap: number = 120;
  @State vsyncEnabled: boolean = false;
  @State maxDisplayHz: number = 120;
  @State wideAspect: boolean = true;
  @State skipIntro: boolean = false;
  @State perfOverlay: boolean = false;
  @State isFullscreen: boolean = true;

  // Virtual touch gamepad state
  @State touchConfig: TouchControlsConfig = createDefaultTouchConfig();
  @State touchConfigVersion: number = 0;
  @State touchEditMode: boolean = false;
  @State physicalPadCount: number = 0;

  // Save manager state
  @State saveSlots: Array<SaveSlotInfo> = [];
  @State snapshots: Array<SnapshotInfo> = [];
  @State saveMessage: string = '';
  @State savesDirty: boolean = false;
  @State saveBusy: boolean = false;

  // Mod manager state
  @State compiledMods: Array<CompiledModItem> = [];
  @State mods: Array<ModItem> = [];
  @State modMessage: string = '';
  @State modsDirty: boolean = false;
  @State modBusy: boolean = false;

  // Launcher & remote assets state
  @State assetsReady: boolean = false;
  @State assetSummary: AssetsCheckSummary | null = null;
  @State freeSpaceBytes: number = 0;
  @State selectedMirror: string = 'atomgit';
  @State customMirrorUrl: string = '';
  @State dlPhase: DownloadPhase = 'idle';
  @State dlBusy: boolean = false;
  @State dlMessage: string = '';
  @State dlPackFilename: string = '';
  @State dlPackIndex: number = 0;
  @State dlTotalPacks: number = 0;
  @State dlPackDone: number = 0;
  @State dlPackTotal: number = 0;
  @State dlOverallDone: number = 0;
  @State dlOverallTotal: number = 0;
  @State dlSpeedBps: number = 0;
  @State assetTabMessage: string = '';
  @State assetVerifyBusy: boolean = false;
  @State confirmClearAssets: boolean = false;

  // System diagnostics, logs & about state
  @State logMinLevel: number = 0; // 0: ALL, 1: INFO+, 2: WARN+, 3: ERROR
  @State systemLogsText: string = '';
  @State systemLogLineCount: number = 0;
  @State systemMessage: string = '';
  @State diagSummaryText: string = '';
  @State appVersionName: string = '2.0.2';
  @State appVersionCode: number = 2000002;
  @State appBundleName: string = 'com.silksong.harmonyos';
  @State deviceModelName: string = 'HarmonyOS Device';
  @State deviceOsVersion: string = 'HarmonyOS';
  @State aboutMessage: string = '';

  private altPressed: boolean = false;
  private consumedKeyUps: Set<number> = new Set<number>();
  private statusTimerId: number = -1;
  private downloadCtrl: AssetDownloadController = new AssetDownloadController();
  private overlayContentScroller: Scroller = new Scroller();

  private t(zh: string, en: string): string {
    return this.lang === 'zh' ? zh : en;
  }

  private detectDisplayMaxRefreshRate(): number {
    let maxHz = 120;
    try {
      const disp = display.getDefaultDisplaySync();
      if (disp) {
        let detected = 0;
        if (typeof disp.refreshRate === 'number' && disp.refreshRate >= 30 && disp.refreshRate <= 240) {
          detected = Math.round(disp.refreshRate);
        }
        const supported = disp.supportedRefreshRates;
        if (supported && supported.length > 0) {
          for (let i = 0; i < supported.length; i++) {
            const hz = Math.round(supported[i]);
            if (hz >= 30 && hz <= 240 && hz > detected) {
              detected = hz;
            }
          }
        }
        if (detected >= 30) {
          maxHz = detected;
        }
      }
    } catch (e) {
      hilog.warn(LOG_DOMAIN, LOG_TAG, 'Failed to query display refresh rate: %{public}s', String(e));
    }
    return maxHz;
  }

  aboutToAppear(): void {
    this.loadAppAndDeviceInfo();
    this.maxDisplayHz = this.detectDisplayMaxRefreshRate();
    ohosBridge.setDisplayRefreshRate(this.maxDisplayHz);
    ohosBridge.appendUiLog(1, `Startup device=${this.deviceModelName} os=${this.deviceOsVersion} maxHz=${this.maxDisplayHz} v=${this.appVersionName}`);
    this.loadConfig();
    this.touchConfig = loadTouchConfig(this.getFilesDir());
    this.touchConfigVersion++;
    this.physicalPadCount = ohosBridge.getPhysicalGamepadCount();
    ohosBridge.setFpsCap(this.fpsCap);
    ohosBridge.setVsyncEnabled(this.vsyncEnabled);
    ohosBridge.registerVideoSettingsCallback((fps: number, vsync: number, resScale: number) => {
      const normFps = (fps <= 0) ? -1 : Math.max(30, Math.min(240, Math.round(fps)));
      const normVsync = vsync !== 0;
      this.fpsCap = normFps;
      this.vsyncEnabled = normVsync;
      if (resScale >= 25 && resScale <= 100) {
        this.resScale = Math.round(resScale);
      }
      this.persistOverlayConfigOnly();
    });
    ohosBridge.registerOverlayToggleCallback(() => {
      if (this.assetsReady) {
        this.toggleOverlay();
      }
    });
    ohosBridge.registerQuitCallback(() => {
      this.exitToRestart();
    });
    ohosBridge.registerPhysicalPadCallback((cnt: number) => {
      this.physicalPadCount = cnt;
      this.syncVirtualGamepadState();
    });
    const summary = this.refreshAssetsState(false);
    if (summary.ready) {
      registerVfsPacks(this.getFilesDir());
      this.assetsReady = true;
    } else {
      this.assetsReady = false;
      ohosBridge.setPointerVisible(true);
      this.refreshFreeSpace();
    }
    this.syncVirtualGamepadState();
    const win = this.getMainWindowSync();
    if (win) {
      this.bindWindowListener(win);
    } else {
      const ctx = this.getUIContext()?.getHostContext() as common.UIAbilityContext | undefined;
      if (ctx) {
        window.getLastWindow(ctx).then((lastWin) => {
          AppStorage.setOrCreate('mainWindow', lastWin);
          this.bindWindowListener(lastWin);
        }).catch(() => {
          // Ignore if window isn't ready yet.
        });
      }
    }
  }

  private bindWindowListener(win: window.Window): void {
    this.syncWindowStatus(win);
    try {
      win.on('windowStatusChange', () => {
        this.syncWindowStatus(win);
      });
    } catch (_e) {
      // Ignore on devices that do not support windowStatusChange.
    }
  }

  aboutToDisappear(): void {
    this.stopStatusPolling();
    this.downloadCtrl.cancel();
  }

  private getHostContext(): common.UIAbilityContext | undefined {
    return this.getUIContext()?.getHostContext() as common.UIAbilityContext | undefined;
  }

  private getFilesDir(): string {
    const stored = AppStorage.get<string>('filesDir');
    if (stored && stored.length > 0) {
      return stored;
    }
    const ctx = this.getHostContext();
    return ctx ? ctx.filesDir : '';
  }

  private getResourceDir(): string {
    const stored = AppStorage.get<string>('resourceDir');
    if (stored && stored.length > 0) {
      return stored;
    }
    const ctx = this.getHostContext();
    return ctx ? ctx.resourceDir : '';
  }

  private getCacheDir(): string {
    const stored = AppStorage.get<string>('cacheDir');
    if (stored && stored.length > 0) {
      return stored;
    }
    const ctx = this.getHostContext();
    return ctx ? ctx.cacheDir : '';
  }

  private refreshAssetsState(deepVerify: boolean = false): AssetsCheckSummary {
    const summary = checkAssetsStatus(
      this.getResourceDir(),
      this.getFilesDir(),
      this.getCacheDir(),
      deepVerify
    );
    this.assetSummary = summary;
    if (summary.manifest) {
      this.dlTotalPacks = summary.manifest.packs.length;
      this.dlOverallTotal = summary.manifest.totalZipBytes;
      let doneBytes = 0;
      for (let i = 0; i < summary.items.length; i++) {
        const it = summary.items[i];
        if (it.status === 'installed') {
          doneBytes += it.pack.sizeBytes;
        } else {
          doneBytes += it.partialBytes;
        }
      }
      this.dlOverallDone = doneBytes;
    }
    return summary;
  }

  private refreshFreeSpace(): void {
    const dir = this.getFilesDir();
    if (!dir) {
      return;
    }
    getFreeSpaceBytes(dir).then((bytes: number) => {
      this.freeSpaceBytes = bytes;
    }).catch(() => {});
  }

  private enterGameAfterAssetsReady(): void {
    registerVfsPacks(this.getFilesDir());
    this.dlBusy = false;
    this.dlPhase = 'done';
    this.assetsReady = true;
    this.syncVirtualGamepadState();
  }

  private isTouchLayerVisible(): boolean {
    if (!this.assetsReady) {
      return false;
    }
    if (this.touchEditMode) {
      return true;
    }
    if (!this.touchConfig.enabled) {
      return false;
    }
    if (this.touchConfig.autoHideOnPhysicalPad && this.physicalPadCount > 0) {
      return false;
    }
    return true;
  }

  private isVirtualGamepadActive(): boolean {
    if (!this.assetsReady || !this.touchConfig.enabled) {
      return false;
    }
    if (this.touchConfig.autoHideOnPhysicalPad && this.physicalPadCount > 0) {
      return false;
    }
    return true;
  }

  private syncVirtualGamepadState(): void {
    ohosBridge.setVirtualGamepadEnabled(this.isVirtualGamepadActive());
  }

  private persistTouchConfig(): void {
    saveTouchConfig(this.getFilesDir(), this.touchConfig);
    this.touchConfig = cloneTouchConfig(this.touchConfig);
    this.touchConfigVersion++;
    this.syncVirtualGamepadState();
  }

  private isControlVisible(id: string): boolean {
    const ctrl = findControlById(this.touchConfig, id);
    return ctrl !== null && ctrl.visible;
  }

  private setControlVisible(id: string, visible: boolean): void {
    const ctrl = findControlById(this.touchConfig, id);
    if (ctrl) {
      ctrl.visible = visible;
      this.persistTouchConfig();
    }
  }

  private enterTouchLayoutEditor(): void {
    if (!this.touchConfig.enabled) {
      this.touchConfig.enabled = true;
    }
    this.showOverlay = false;
    this.stopStatusPolling();
    this.touchEditMode = true;
    ohosBridge.releaseVirtualGamepadInputs();
    ohosBridge.setOverlayOpen(true);
    this.persistTouchConfig();
  }

  private exitTouchLayoutEditor(): void {
    this.touchEditMode = false;
    this.persistTouchConfig();
    ohosBridge.setOverlayOpen(this.showOverlay);
  }

  private async startOrResumeDownload(): Promise<void> {
    if (this.dlBusy) {
      return;
    }
    const summary = this.refreshAssetsState(false);
    if (!summary.manifest) {
      this.dlPhase = 'error';
      this.dlMessage = this.t(
        '安装包内未找到 assets-manifest.json，请重新构建安装包。',
        'assets-manifest.json not found in package.'
      );
      return;
    }
    if (summary.ready) {
      this.enterGameAfterAssetsReady();
      return;
    }
    this.persistConfig();
    this.dlBusy = true;
    this.dlPhase = 'downloading';
    this.dlMessage = this.t('正在准备下载队列...', 'Preparing download queue...');
    try {
      const ok = await this.downloadCtrl.downloadAllPending(
        summary.manifest,
        this.getFilesDir(),
        this.getCacheDir(),
        this.selectedMirror,
        this.customMirrorUrl,
        this.lang,
        (ev: DownloadProgressEvent) => {
          this.dlPhase = ev.phase;
          this.dlPackIndex = ev.packIndex;
          this.dlTotalPacks = ev.totalPacks;
          this.dlPackFilename = ev.packFilename;
          this.dlPackDone = ev.packBytesDone;
          this.dlPackTotal = ev.packBytesTotal;
          this.dlOverallDone = ev.overallBytesDone;
          this.dlOverallTotal = ev.overallBytesTotal;
          this.dlSpeedBps = ev.speedBytesPerSec;
          this.dlMessage = ev.message;
          if (ev.phase === 'extracting' || ev.phase === 'done') {
            this.refreshAssetsState(false);
            this.refreshFreeSpace();
          }
        }
      );
      const latest = this.refreshAssetsState(false);
      this.refreshFreeSpace();
      if (ok && latest.ready) {
        this.enterGameAfterAssetsReady();
      }
    } finally {
      this.dlBusy = false;
    }
  }

  private pauseDownload(): void {
    if (this.dlBusy) {
      this.downloadCtrl.cancel();
    }
  }

  private async onImportLocalAssetPacks(): Promise<void> {
    if (this.dlBusy) {
      return;
    }
    const ctx = this.getHostContext();
    const summary = this.refreshAssetsState(false);
    if (!ctx || !summary.manifest) {
      this.dlMessage = this.t('无法读取内置清单或文件选择器不可用', 'Manifest or picker unavailable');
      return;
    }
    this.dlBusy = true;
    this.dlPhase = 'extracting';
    try {
      const res = await importLocalAssetZips(
        ctx,
        summary.manifest,
        this.getFilesDir(),
        this.getCacheDir(),
        this.lang,
        (msg: string) => {
          this.dlMessage = msg;
        }
      );
      const latest = this.refreshAssetsState(false);
      this.refreshFreeSpace();
      if (res.cancelled) {
        this.dlPhase = 'idle';
        this.dlMessage = this.t('已取消本地导入。', 'Local import cancelled.');
      } else if (latest.ready) {
        this.dlPhase = 'done';
        this.dlMessage = this.t('本地资源包校验解压完成，正在进入游戏...', 'Local asset packs verified and extracted, launching...');
        this.enterGameAfterAssetsReady();
      } else if (res.ok) {
        this.dlPhase = 'idle';
        const extra = res.unmatchedFiles.length > 0
          ? this.t(`（${res.unmatchedFiles.length} 个文件哈希不匹配已跳过）`, ` (${res.unmatchedFiles.length} unmatched skipped)`)
          : '';
        this.dlMessage = this.t(
          `已导入 ${res.importedCount} 个分包，跳过 ${res.skippedCount} 个已安装分包${extra}；剩余 ${latest.totalCount - latest.installedCount} 个分包可继续导入或在线下载。`,
          `Imported ${res.importedCount}, skipped ${res.skippedCount}${extra}; ${latest.totalCount - latest.installedCount} pack(s) remaining.`
        );
      } else if (res.unmatchedFiles.length > 0) {
        this.dlPhase = 'error';
        this.dlMessage = this.t(
          `所选文件与当前版本清单 SHA-256 不匹配：${res.unmatchedFiles.join(', ')}`,
          `SHA-256 mismatch for: ${res.unmatchedFiles.join(', ')}`
        );
      } else {
        this.dlPhase = 'error';
        this.dlMessage = this.t(`本地导入失败：${res.detail}`, `Local import failed: ${res.detail}`);
      }
    } finally {
      this.dlBusy = false;
    }
  }

  private onDeepVerifyAssets(): void {
    if (this.assetVerifyBusy) {
      return;
    }
    this.assetVerifyBusy = true;
    try {
      const res = this.refreshAssetsState(true);
      this.refreshFreeSpace();
      if (res.ready) {
        this.assetTabMessage = this.t(
          `完整性校验通过：全部 ${res.totalCount} 个分包（${res.manifest?.totalFiles ?? 0} 个文件）均完好。`,
          `Verification passed: all ${res.totalCount} packs (${res.manifest?.totalFiles ?? 0} files) intact.`
        );
      } else {
        const broken = res.totalCount - res.installedCount;
        this.assetTabMessage = this.t(
          `检测到 ${broken} 个分包缺失或不完整，请点击「退出并进入修复下载」仅重下损坏分包。`,
          `Detected ${broken} incomplete pack(s). Tap "Exit & Repair" to re-download only missing packs.`
        );
      }
    } finally {
      this.assetVerifyBusy = false;
    }
  }

  private onClearAndRedownloadAssets(): void {
    clearAllDownloadedAssets(this.getFilesDir(), this.getCacheDir());
    this.confirmClearAssets = false;
    this.exitToRestart();
  }

  private getMainWindowSync(): window.Window | undefined {
    return AppStorage.get<window.Window>('mainWindow');
  }

  private syncWindowStatus(win: window.Window): void {
    try {
      const st = win.getWindowStatus();
      this.isFullscreen = (st === window.WindowStatusType.FULL_SCREEN ||
        st === window.WindowStatusType.MAXIMIZE);
    } catch (_e) {
      // Fallback for non-freeform environments.
    }
  }

  private localizeState(rawState: string): string {
    const lower = rawState.toLowerCase();
    if (lower.includes('running') || lower.includes('active')) {
      return this.t('运行中', 'Running');
    }
    if (lower.includes('pause')) {
      return this.t('已暂停', 'Paused');
    }
    if (lower.includes('start') || lower.includes('init') || lower.includes('load')) {
      return this.t('启动中', 'Starting');
    }
    return rawState;
  }

  private refreshStatus(): void {
    try {
      const raw = ohosBridge.getStatusJson();
      const info = JSON.parse(raw) as NativeStatusInfo;
      this.vfsOverrides = info.vfsOverrides || 0;
      const physPads = typeof info.physicalPads === 'number' ? info.physicalPads : info.pads;
      this.physicalPadCount = physPads;
      const stateLabel = this.localizeState(info.state || 'Running');
      const parts: Array<string> = [
        stateLabel,
        `${info.width}×${info.height}`,
        `${info.fps} FPS`,
        this.t(`物理手柄 ${physPads}`, `Pads: ${physPads}`),
      ];
      if (this.isVirtualGamepadActive()) {
        parts.push(this.t('触控手柄开', 'Touch Pad ON'));
      }
      if (this.compiledMods.length > 0) {
        let enabledCnt = 0;
        for (let i = 0; i < this.compiledMods.length; i++) {
          if (this.compiledMods[i].enabled) {
            enabledCnt++;
          }
        }
        parts.push(this.t(`代码模组 ${enabledCnt}/${this.compiledMods.length}`, `Code Mods: ${enabledCnt}/${this.compiledMods.length}`));
      }
      if (this.vfsOverrides > 0) {
        parts.push(this.t(`资产覆盖 ${this.vfsOverrides}`, `Overrides: ${this.vfsOverrides}`));
      }
      this.statusText = parts.join('  |  ');
    } catch (_e) {
      this.statusText = ohosBridge.getStatusSummary();
    }
  }

  private refreshSaves(): void {
    const dir = this.getFilesDir();
    if (!dir) {
      return;
    }
    this.saveSlots = listSaveSlots(dir);
    this.snapshots = listSnapshots(dir);
  }

  private refreshMods(): void {
    const dir = this.getFilesDir();
    const resDir = this.getResourceDir();
    this.compiledMods = loadCompiledMods(resDir, dir);
    if (!dir) {
      return;
    }
    this.mods = loadModsConfig(dir).mods;
  }

  private toggleOverlay(): void {
    this.altPressed = false;
    if (this.touchEditMode) {
      this.touchEditMode = false;
    }
    const win = this.getMainWindowSync();
    if (win) {
      this.syncWindowStatus(win);
    }
    this.showOverlay = !this.showOverlay;
    ohosBridge.setOverlayOpen(this.showOverlay);
    this.syncVirtualGamepadState();
    if (this.showOverlay) {
      this.refreshSaves();
      this.refreshMods();
      this.refreshAssetsState(false);
      this.refreshFreeSpace();
      this.refreshStatus();
      this.refreshSystemLogs();
      this.saveMessage = '';
      this.modMessage = '';
      this.assetTabMessage = '';
      this.systemMessage = '';
      this.aboutMessage = '';
      this.confirmClearAssets = false;
      this.startStatusPolling();
    } else {
      this.stopStatusPolling();
    }
  }

  private startStatusPolling(): void {
    this.stopStatusPolling();
    this.statusTimerId = setInterval(() => {
      if (this.showOverlay) {
        this.refreshStatus();
      }
    }, 500);
  }

  private stopStatusPolling(): void {
    if (this.statusTimerId !== -1) {
      clearInterval(this.statusTimerId);
      this.statusTimerId = -1;
    }
  }

  private loadConfig(): void {
    const dir = this.getFilesDir();
    if (!dir) {
      return;
    }
    const cfgPath = `${dir}/overlay-config.json`;
    try {
      if (fs.accessSync(cfgPath)) {
        const text = fs.readTextSync(cfgPath);
        const parsed = JSON.parse(text) as OverlayConfig;
        if (typeof parsed.resScale === 'number' && parsed.resScale >= 25 && parsed.resScale <= 100) {
          this.resScale = Math.round(parsed.resScale);
        }
        if (typeof parsed.fpsCap === 'number' && (parsed.fpsCap <= 0 || (parsed.fpsCap >= 30 && parsed.fpsCap <= 240))) {
          this.fpsCap = parsed.fpsCap <= 0 ? -1 : Math.round(parsed.fpsCap);
        }
        if (typeof parsed.vsyncEnabled === 'boolean') {
          this.vsyncEnabled = parsed.vsyncEnabled;
        }
        if (typeof parsed.wideAspect === 'boolean') {
          this.wideAspect = parsed.wideAspect;
        }
        if (typeof parsed.skipIntro === 'boolean') {
          this.skipIntro = parsed.skipIntro;
        }
        if (typeof parsed.perfOverlay === 'boolean') {
          this.perfOverlay = parsed.perfOverlay;
        }
        if (parsed.lang === 'zh' || parsed.lang === 'en') {
          this.lang = parsed.lang;
        }
        if (parsed.mirrorId === 'atomgit' || parsed.mirrorId === 'github' || parsed.mirrorId === 'custom') {
          this.selectedMirror = parsed.mirrorId;
        }
        if (typeof parsed.customMirrorUrl === 'string') {
          this.customMirrorUrl = parsed.customMirrorUrl;
        }
      } else {
        this.persistConfig();
      }
    } catch (e) {
      hilog.warn(LOG_DOMAIN, LOG_TAG, 'Failed to read overlay-config.json: %{public}s', String(e));
    }
  }

  private writeAtomicText(targetPath: string, content: string): void {
    const tmpPath = `${targetPath}.tmp`;
    const file = fs.openSync(tmpPath, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
    try {
      fs.writeSync(file.fd, content);
    } finally {
      fs.closeSync(file.fd);
    }
    fs.renameSync(tmpPath, targetPath);
  }

  private persistOverlayConfigOnly(): void {
    const dir = this.getFilesDir();
    if (!dir) {
      return;
    }
    try {
      const cfg: OverlayConfig = {
        resScale: this.resScale,
        fpsCap: this.fpsCap,
        vsyncEnabled: this.vsyncEnabled,
        wideAspect: this.wideAspect,
        skipIntro: this.skipIntro,
        perfOverlay: this.perfOverlay,
        lang: this.lang,
        mirrorId: this.selectedMirror,
        customMirrorUrl: this.customMirrorUrl,
      };
      this.writeAtomicText(`${dir}/overlay-config.json`, JSON.stringify(cfg, null, 2));
    } catch (e) {
      hilog.warn(LOG_DOMAIN, LOG_TAG, 'Failed to persist overlay-config.json: %{public}s', String(e));
    }
  }

  private persistConfig(): void {
    const dir = this.getFilesDir();
    if (!dir) {
      return;
    }
    try {
      this.persistOverlayConfigOnly();

      const gameSettings = [
        `res_scale=${this.resScale}`,
        `fps=${this.fpsCap}`,
        `vsync=${this.vsyncEnabled ? 1 : 0}`,
        `wide_aspect=${this.wideAspect ? 1 : 0}`,
        `skip_intro=${this.skipIntro ? 1 : 0}`,
        `perf_overlay=${this.perfOverlay ? 1 : 0}`,
        ''
      ].join('\n');
      this.writeAtomicText(`${dir}/game-settings.txt`, gameSettings);
    } catch (e) {
      hilog.warn(LOG_DOMAIN, LOG_TAG, 'Failed to persist config: %{public}s', String(e));
    }
  }

  private async applySystemBarsHidden(win: window.Window, hide: boolean): Promise<void> {
    if (hide) {
      try {
        win.setWindowBackgroundColor('#000000');
      } catch (_e) {
        // Ignore on unsupported window states.
      }
      await win.setSpecificSystemBarEnabled('status', false, false).catch(() => {});
      await win.setSpecificSystemBarEnabled('navigation', false, false).catch(() => {});
      await win.setSpecificSystemBarEnabled('navigationIndicator', false, false).catch(() => {});
    } else {
      await win.setSpecificSystemBarEnabled('status', true, false).catch(() => {});
      await win.setSpecificSystemBarEnabled('navigation', true, false).catch(() => {});
      await win.setSpecificSystemBarEnabled('navigationIndicator', true, false).catch(() => {});
    }
  }

  private async toggleFullscreen(): Promise<void> {
    const ctx = this.getHostContext();
    let win = this.getMainWindowSync();
    if (!win && ctx) {
      try {
        win = await window.getLastWindow(ctx);
      } catch (_e) {
        return;
      }
    }
    if (!win) {
      return;
    }
    try {
      const st = win.getWindowStatus();
      const currentlyFull = (st === window.WindowStatusType.FULL_SCREEN ||
        st === window.WindowStatusType.MAXIMIZE);
      if (currentlyFull) {
        try {
          await win.recover();
          this.isFullscreen = false;
          return;
        } catch (_err) {
          await win.setWindowLayoutFullScreen(false);
          await this.applySystemBarsHidden(win, false);
          this.isFullscreen = false;
          return;
        }
      } else {
        try {
          await win.maximize(window.MaximizePresentation.ENTER_IMMERSIVE);
          await this.applySystemBarsHidden(win, true);
          this.isFullscreen = true;
          return;
        } catch (_err) {
          await win.setWindowLayoutFullScreen(true);
          await this.applySystemBarsHidden(win, true);
          this.isFullscreen = true;
          return;
        }
      }
    } catch (e) {
      hilog.warn(LOG_DOMAIN, LOG_TAG, 'toggleFullscreen failed: %{public}s', String(e));
    }
  }

  private async onImportSlot(slot: number): Promise<void> {
    if (this.saveBusy) {
      return;
    }
    const ctx = this.getHostContext();
    const dir = this.getFilesDir();
    if (!ctx || !dir) {
      this.saveMessage = this.t('沙箱目录不可用', 'Sandbox unavailable');
      return;
    }
    this.saveBusy = true;
    try {
      const res = await importSlotDat(ctx, dir, slot);
      if (res.cancelled) {
        this.saveMessage = this.t('已取消导入。', 'Import cancelled.');
      } else if (res.ok) {
        this.refreshSaves();
        this.savesDirty = true;
        this.saveMessage = this.t(
          `已直接覆盖槽位 ${slot}（原档已自动快照并清理旧缓存）。主菜单将自动刷新；若当前正在游玩该档，请点下方「直接退出游戏」重启，勿点游戏内「保存并退出」。`,
          `Slot ${slot} replaced (auto-snapshot saved). Title screen refreshes automatically; if currently in-game, use "Exit Game" below instead of in-game Save & Quit.`
        );
      } else {
        this.saveMessage = this.t(`导入失败：${res.detail}`, `Import failed: ${res.detail}`);
      }
    } finally {
      this.saveBusy = false;
    }
  }

  private onDeleteSlot(slot: number): void {
    if (this.saveBusy) {
      return;
    }
    const dir = this.getFilesDir();
    if (!dir) {
      this.saveMessage = this.t('沙箱目录不可用', 'Sandbox unavailable');
      return;
    }
    const res = deleteSaveSlot(dir, slot);
    this.refreshSaves();
    if (res.ok) {
      this.savesDirty = true;
      this.saveMessage = this.t(
        `已清空槽位 ${slot}（已自动保存回滚快照）。`,
        `Cleared slot ${slot} (auto-snapshot saved).`
      );
    } else {
      this.saveMessage = this.t(`清空失败：${res.detail}`, `Clear failed: ${res.detail}`);
    }
  }

  private async onExportSlot(slot: number): Promise<void> {
    if (this.saveBusy) {
      return;
    }
    const ctx = this.getHostContext();
    const dir = this.getFilesDir();
    if (!ctx || !dir) {
      this.saveMessage = this.t('沙箱目录不可用', 'Sandbox unavailable');
      return;
    }
    this.saveBusy = true;
    try {
      const res = await exportSlotDat(ctx, dir, slot);
      if (res.cancelled) {
        this.saveMessage = this.t('已取消导出。', 'Export cancelled.');
      } else if (res.ok) {
        this.saveMessage = this.t(
          `已导出 ${res.detail}，可直接放入 PC Steam/GOG 存档目录使用。`,
          `Exported ${res.detail} (directly compatible with PC Steam/GOG).`
        );
      } else {
        this.saveMessage = this.t(`导出失败：${res.detail}`, `Export failed: ${res.detail}`);
      }
    } finally {
      this.saveBusy = false;
    }
  }

  private async onExportFullZip(): Promise<void> {
    if (this.saveBusy) {
      return;
    }
    const ctx = this.getHostContext();
    const dir = this.getFilesDir();
    if (!ctx || !dir) {
      this.saveMessage = this.t('沙箱目录不可用', 'Sandbox unavailable');
      return;
    }
    this.saveBusy = true;
    this.saveMessage = this.t('正在打包完整存档与回溯点...', 'Compressing saves & restore points...');
    try {
      const res = await exportFullBackupZip(ctx, dir);
      if (res.cancelled) {
        this.saveMessage = this.t('已取消导出。', 'Export cancelled.');
      } else if (res.ok) {
        this.saveMessage = this.t(
          `已导出完整 ZIP 备份（共 ${res.count} 个文件，含自动回溯点）。`,
          `Exported full ZIP backup (${res.count} file(s), including Restore_Points).`
        );
      } else if (res.detail === 'no saves') {
        this.saveMessage = this.t('当前尚未生成任何存档文件。', 'No save files found yet.');
      } else {
        this.saveMessage = this.t(`打包失败：${res.detail}`, `Export failed: ${res.detail}`);
      }
    } finally {
      this.saveBusy = false;
    }
  }

  private async onImportFullArchive(): Promise<void> {
    if (this.saveBusy) {
      return;
    }
    const ctx = this.getHostContext();
    const dir = this.getFilesDir();
    if (!ctx || !dir) {
      this.saveMessage = this.t('沙箱目录不可用', 'Sandbox unavailable');
      return;
    }
    this.saveBusy = true;
    try {
      const res = await importFullBackup(ctx, dir);
      if (res.cancelled) {
        this.saveMessage = this.t('已取消导入。', 'Import cancelled.');
      } else if (res.ok) {
        this.refreshSaves();
        this.savesDirty = true;
        this.saveMessage = this.t(
          `已恢复 ${res.count} 个存档文件（覆盖前已自动创建快照）。主菜单将自动刷新；若当前在游戏中请直接退出重启。`,
          `Restored ${res.count} file(s) (auto-snapshot saved). Title refreshes automatically; if in-game, exit & relaunch.`
        );
      } else {
        this.saveMessage = this.t(`导入失败：${res.detail}`, `Import failed: ${res.detail}`);
      }
    } finally {
      this.saveBusy = false;
    }
  }

  private onRestoreSnapshot(snap: SnapshotInfo): void {
    if (this.saveBusy) {
      return;
    }
    const dir = this.getFilesDir();
    if (!dir) {
      return;
    }
    const res = restoreSnapshot(dir, snap.id);
    this.refreshSaves();
    if (res.ok) {
      this.savesDirty = true;
      this.saveMessage = this.t(
        `已回滚至快照 ${snap.createdAt}（${res.count} 个文件）。主菜单将自动刷新；若当前在游戏中请直接退出重启。`,
        `Rolled back to snapshot ${snap.createdAt} (${res.count} file(s)). Title refreshes automatically; if in-game, exit & relaunch.`
      );
    } else {
      this.saveMessage = this.t(`回滚失败：${res.detail}`, `Rollback failed: ${res.detail}`);
    }
  }

  private async onImportMod(): Promise<void> {
    if (this.modBusy) {
      return;
    }
    const ctx = this.getHostContext();
    const dir = this.getFilesDir();
    if (!ctx || !dir) {
      this.modMessage = this.t('沙箱目录不可用', 'Sandbox unavailable');
      return;
    }
    this.modBusy = true;
    this.modMessage = this.t('正在导入并整理资产模组...', 'Importing asset mod...');
    try {
      const res = await importModPackage(ctx, dir);
      if (res.cancelled) {
        this.modMessage = this.t('已取消导入。', 'Import cancelled.');
      } else if (res.ok && res.item) {
        this.refreshMods();
        this.modsDirty = true;
        this.modMessage = this.t(
          `已导入模组「${res.item.name}」（${res.item.fileCount} 个资产文件），重启游戏后生效。`,
          `Imported mod "${res.item.name}" (${res.item.fileCount} file(s)). Restart game to apply.`
        );
      } else {
        this.modMessage = this.t(`模组导入失败：${res.detail}`, `Mod import failed: ${res.detail}`);
      }
    } finally {
      this.modBusy = false;
    }
  }

  private exitToRestart(): void {
    const ctx = this.getHostContext();
    if (ctx) {
      ctx.terminateSelf().catch(() => {
        try {
          ctx.getApplicationContext().killAllProcesses().catch(() => {});
        } catch (_e) {
          // Ignore killAllProcesses fallback errors.
        }
      });
    }
  }

  private handleGameKey(event: KeyEvent): boolean {
    if (!this.assetsReady) {
      return false;
    }
    if (event.keyCode === KEYCODE_VOLUME_UP ||
        event.keyCode === KEYCODE_VOLUME_DOWN ||
        event.keyCode === KEYCODE_VOLUME_MUTE) {
      return false;
    }

    if (event.keyCode === KEYCODE_ALT_LEFT || event.keyCode === KEYCODE_ALT_RIGHT) {
      this.altPressed = (event.type === KeyType.Down);
    }

    if (event.type === KeyType.Down) {
      if (event.keyCode === KEYCODE_F10) {
        this.consumedKeyUps.add(event.keyCode);
        this.toggleOverlay();
        return true;
      }
      if (event.keyCode === KEYCODE_F11 || (this.altPressed && event.keyCode === KEYCODE_ENTER)) {
        this.consumedKeyUps.add(event.keyCode);
        void this.toggleFullscreen();
        return true;
      }
      if ((this.showOverlay || this.touchEditMode) && event.keyCode === KEYCODE_ESCAPE) {
        this.consumedKeyUps.add(event.keyCode);
        if (this.touchEditMode) {
          this.exitTouchLayoutEditor();
        } else {
          this.toggleOverlay();
        }
        return true;
      }
    } else if (event.type === KeyType.Up && this.consumedKeyUps.has(event.keyCode)) {
      this.consumedKeyUps.delete(event.keyCode);
      return true;
    }

    if (this.showOverlay) {
      return true;
    }

    if (event.type === KeyType.Down || event.type === KeyType.Up) {
      ohosBridge.onKeyEvent(event.type === KeyType.Down ? 0 : 1, event.keyCode, 0);
    }
    return true;
  }

  private loadAppAndDeviceInfo(): void {
    try {
      const bInfo = bundleManager.getBundleInfoForSelfSync(bundleManager.BundleFlag.GET_BUNDLE_INFO_DEFAULT);
      if (bInfo) {
        if (bInfo.versionName) {
          this.appVersionName = bInfo.versionName;
        }
        if (bInfo.versionCode > 0) {
          this.appVersionCode = bInfo.versionCode;
        }
        if (bInfo.name) {
          this.appBundleName = bInfo.name;
        }
      }
    } catch (_e) {
      // Keep fallback metadata.
    }
    try {
      this.deviceModelName = deviceInfo.marketName || deviceInfo.productModel || 'HarmonyOS Device';
      this.deviceOsVersion = deviceInfo.osFullName || deviceInfo.displayVersion || 'HarmonyOS';
    } catch (_e) {
      // Keep fallback device info.
    }
  }

  private refreshSystemLogs(): void {
    try {
      const raw = ohosBridge.getRecentLogs(this.logMinLevel);
      this.systemLogsText = raw;
      if (raw.length === 0) {
        this.systemLogLineCount = 0;
      } else {
        this.systemLogLineCount = raw.split('\n').length;
      }
    } catch (e) {
      this.systemLogsText = '';
      this.systemLogLineCount = 0;
      this.systemMessage = this.t(`读取日志失败：${String(e)}`, `Failed to read logs: ${String(e)}`);
    }
  }

  private runSystemDiagnostics(): void {
    this.refreshStatus();
    const summary = this.refreshAssetsState(false);
    this.refreshFreeSpace();
    const fpsDesc = this.fpsCap <= 0 ? 'Uncapped' : `${this.fpsCap}Hz`;
    const report = [
      `Device: ${this.deviceModelName} (${this.deviceOsVersion})`,
      `Display: Max ${this.maxDisplayHz}Hz | Scale=${this.resScale}% | Cap=${fpsDesc} | VSync=${this.vsyncEnabled ? 'ON' : 'OFF'}`,
      `Assets: ${summary.installedCount}/${summary.totalCount} packs ready=${summary.ready} | Free=${formatBytesHuman(this.freeSpaceBytes)}`,
      `Runtime: ${this.statusText}`,
    ].join('\n');
    this.diagSummaryText = report;
    ohosBridge.appendUiLog(1, `[Diagnostics] ${report.replace(/\n/g, ' ; ')}`);
    this.refreshSystemLogs();
    this.systemMessage = this.t('运行诊断完成，已同步写入系统日志。', 'Diagnostics complete and written to system log.');
  }

  private clearTempDownloadCache(): void {
    const cacheDir = this.getCacheDir();
    if (!cacheDir) {
      this.systemMessage = this.t('缓存目录不可用', 'Cache directory unavailable');
      return;
    }
    let removed = 0;
    try {
      if (fs.accessSync(cacheDir)) {
        const entries: Array<string> = fs.listFileSync(cacheDir);
        for (let i = 0; i < entries.length; i++) {
          const full = `${cacheDir}/${entries[i]}`;
          try {
            const st = fs.statSync(full);
            if (st.isDirectory()) {
              fs.rmdirSync(full);
            } else {
              fs.unlinkSync(full);
            }
            removed++;
          } catch (_err) {
            // Skip busy cache files.
          }
        }
      }
      this.refreshFreeSpace();
      ohosBridge.appendUiLog(1, `Cleared ${removed} temporary cache entry(s)`);
      this.refreshSystemLogs();
      this.systemMessage = this.t(`已清理 ${removed} 个临时缓存项。`, `Cleared ${removed} temporary cache item(s).`);
    } catch (e) {
      this.systemMessage = this.t(`清理缓存失败：${String(e)}`, `Cache cleanup failed: ${String(e)}`);
    }
  }

  private copyTextToClipboard(text: string, okMsg: string, forAbout: boolean = false): void {
    try {
      const data = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, text);
      const sysPb = pasteboard.getSystemPasteboard();
      sysPb.setData(data).then(() => {
        if (forAbout) {
          this.aboutMessage = okMsg;
        } else {
          this.systemMessage = okMsg;
        }
      }).catch((e: Error) => {
        const errText = this.t(`复制失败：${String(e)}`, `Copy failed: ${String(e)}`);
        if (forAbout) {
          this.aboutMessage = errText;
        } else {
          this.systemMessage = errText;
        }
      });
    } catch (e) {
      const errText = this.t(`复制失败：${String(e)}`, `Copy failed: ${String(e)}`);
      if (forAbout) {
        this.aboutMessage = errText;
      } else {
        this.systemMessage = errText;
      }
    }
  }

  private async exportSystemLogs(): Promise<void> {
    const ctx = this.getHostContext();
    if (!ctx) {
      this.systemMessage = this.t('上下文不可用', 'Context unavailable');
      return;
    }
    try {
      this.refreshSystemLogs();
      const docPicker = new picker.DocumentViewPicker(ctx);
      const saveOpts = new picker.DocumentSaveOptions();
      const now = new Date();
      const pad = (n: number): string => (n < 10 ? `0${n}` : `${n}`);
      const stamp = `${now.getFullYear()}${pad(now.getMonth() + 1)}${pad(now.getDate())}_${pad(now.getHours())}${pad(now.getMinutes())}${pad(now.getSeconds())}`;
      saveOpts.newFileNames = [`silksong_ohos_${stamp}.log`];
      const uris: Array<string> = await docPicker.save(saveOpts);
      if (!uris || uris.length === 0) {
        this.systemMessage = this.t('已取消导出日志。', 'Log export cancelled.');
        return;
      }
      const header = [
        '=== Hollow Knight: Silksong HarmonyOS Runtime Log ===',
        `App: ${this.appBundleName} v${this.appVersionName} (${this.appVersionCode})`,
        `Device: ${this.deviceModelName} | OS: ${this.deviceOsVersion}`,
        `Display: Max ${this.maxDisplayHz}Hz | Scale=${this.resScale}% | FPSCap=${this.fpsCap} | VSync=${this.vsyncEnabled ? 1 : 0}`,
        `Status: ${this.statusText}`,
        '=====================================================',
        '',
      ].join('\n');
      const content = header + (this.systemLogsText || '(no logs recorded)');
      const file = fs.openSync(uris[0], fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
      try {
        fs.writeSync(file.fd, content);
      } finally {
        fs.closeSync(file.fd);
      }
      this.systemMessage = this.t('日志已导出成功，可直接发送用于问题排查。', 'Runtime log exported successfully.');
    } catch (e) {
      this.systemMessage = this.t(`导出日志失败：${String(e)}`, `Log export failed: ${String(e)}`);
    }
  }

  private openExternalUrl(url: string, label: string): void {
    const ctx = this.getHostContext();
    if (!ctx) {
      this.copyTextToClipboard(url, this.t(`已复制 ${label} 链接`, `Copied ${label} link`), true);
      return;
    }
    const want: Want = {
      action: 'ohos.want.action.viewData',
      entities: ['entity.system.browsable'],
      uri: url,
    };
    ctx.startAbility(want).then(() => {
      this.aboutMessage = this.t(`已打开 ${label}`, `Opened ${label}`);
    }).catch(() => {
      this.copyTextToClipboard(
        url,
        this.t(`未能自动拉起浏览器，已复制 ${label} 链接：${url}`, `Copied ${label} URL: ${url}`),
        true
      );
    });
  }

  private switchOverlayTab(index: number): void {
    this.activeTab = index;
    try {
      this.overlayContentScroller.scrollEdge(Edge.Top);
    } catch (_e) {
      // Ignore if scroller is not attached yet.
    }
    if (index === 2) {
      this.refreshSaves();
    } else if (index === 3) {
      this.refreshMods();
    } else if (index === 4) {
      this.refreshAssetsState(false);
      this.refreshFreeSpace();
    } else if (index === 5) {
      this.refreshStatus();
      this.refreshFreeSpace();
      this.refreshSystemLogs();
    }
  }

  @Builder
  private touchControlsTab() {
    Column({ space: 12 }) {
      // Master toggle
      Row() {
        Column({ space: 2 }) {
          Text(this.t('开启虚拟触控手柄', 'Enable Virtual Touch Gamepad'))
            .fontSize(14)
            .fontColor('#E2E6EE')
          Text(
            this.touchConfig.enabled && this.touchConfig.autoHideOnPhysicalPad && this.physicalPadCount > 0
              ? this.t('已检测到物理手柄，当前自动隐藏触控层', 'Physical gamepad detected; touch overlay auto-hidden')
              : this.t('在画面上叠加模拟手柄触控层（关闭后恢复三指呼出面板）', 'Overlay virtual gamepad controls (3-finger tap restores when off)')
          )
            .fontSize(11)
            .fontColor(
              this.touchConfig.enabled && this.touchConfig.autoHideOnPhysicalPad && this.physicalPadCount > 0
                ? '#E8C382'
                : '#8A94A8'
            )
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)

        Toggle({ type: ToggleType.Switch, isOn: this.touchConfig.enabled })
          .selectedColor('#D99B4E')
          .onChange((isOn: boolean) => {
            this.touchConfig.enabled = isOn;
            this.persistTouchConfig();
          })
      }
      .width('100%')

      // Auto-hide when physical controller connected
      Row() {
        Column({ space: 2 }) {
          Text(this.t('接入物理手柄时自动隐藏', 'Auto-Hide on Physical Gamepad'))
            .fontSize(14)
            .fontColor('#E2E6EE')
          Text(this.t(`当前已连接物理手柄：${this.physicalPadCount}`, `Connected physical gamepads: ${this.physicalPadCount}`))
            .fontSize(11)
            .fontColor('#8A94A8')
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)

        Toggle({ type: ToggleType.Switch, isOn: this.touchConfig.autoHideOnPhysicalPad })
          .selectedColor('#D99B4E')
          .onChange((isOn: boolean) => {
            this.touchConfig.autoHideOnPhysicalPad = isOn;
            this.persistTouchConfig();
          })
      }
      .width('100%')

      // Left movement mode
      Column({ space: 6 }) {
        Text(this.t('左侧移动控制模式', 'Left Movement Mode'))
          .fontSize(13)
          .fontColor('#E2E6EE')
          .width('100%')

        Row({ space: 8 }) {
          OverlayOptionChip({
            chipText: this.t('固定摇杆', 'Fixed Stick'),
            selected: this.touchConfig.moveMode === 'fixed_stick',
            onSelect: () => {
              applyMoveModeVisibility(this.touchConfig, 'fixed_stick');
              this.persistTouchConfig();
            }
          })
          OverlayOptionChip({
            chipText: this.t('浮动摇杆', 'Floating Stick'),
            selected: this.touchConfig.moveMode === 'floating_stick',
            onSelect: () => {
              applyMoveModeVisibility(this.touchConfig, 'floating_stick');
              this.persistTouchConfig();
            }
          })
          OverlayOptionChip({
            chipText: this.t('十字方向键', 'D-Pad'),
            selected: this.touchConfig.moveMode === 'dpad',
            onSelect: () => {
              applyMoveModeVisibility(this.touchConfig, 'dpad');
              this.persistTouchConfig();
            }
          })
        }
        .width('100%')
      }
      .width('100%')

      // Optional controls quick toggles
      Column({ space: 6 }) {
        Text(this.t('附加按键快速开关（也可在布局编辑器逐键调整）', 'Optional Controls (or customize per-button in Editor)'))
          .fontSize(12)
          .fontColor('#9CA6B8')
          .width('100%')

        Row({ space: 8 }) {
          OverlayOptionChip({
            chipText: this.t('十字键 D-Pad', 'D-Pad'),
            selected: this.isControlVisible('dpad'),
            onSelect: () => {
              this.setControlVisible('dpad', !this.isControlVisible('dpad'));
            }
          })
          OverlayOptionChip({
            chipText: this.t('右摇杆 R', 'Right Stick'),
            selected: this.isControlVisible('right_stick'),
            onSelect: () => {
              this.setControlVisible('right_stick', !this.isControlVisible('right_stick'));
            }
          })
          OverlayOptionChip({
            chipText: 'L3',
            selected: this.isControlVisible('btn_l3'),
            onSelect: () => {
              this.setControlVisible('btn_l3', !this.isControlVisible('btn_l3'));
            }
          })
          OverlayOptionChip({
            chipText: 'R3',
            selected: this.isControlVisible('btn_r3'),
            onSelect: () => {
              this.setControlVisible('btn_r3', !this.isControlVisible('btn_r3'));
            }
          })
        }
        .width('100%')
      }
      .width('100%')

      Divider().color('#272E3C')

      // Global Opacity
      Row({ space: 8 }) {
        Text(this.t('整体透明度', 'Opacity')).fontSize(13).fontColor('#E2E6EE').width(96)
        Slider({
          value: Math.round(this.touchConfig.globalOpacity * 100),
          min: 25,
          max: 100,
          step: 5,
        })
          .layoutWeight(1)
          .selectedColor('#D99B4E')
          .trackColor('#353F52')
          .onChange((val: number) => {
            this.touchConfig.globalOpacity = clampNum(val / 100, 0.25, 1.0);
            this.persistTouchConfig();
          })
        Text(`${Math.round(this.touchConfig.globalOpacity * 100)}%`)
          .fontSize(12)
          .fontColor('#E8C382')
          .width(42)
          .textAlign(TextAlign.End)
      }
      .width('100%')

      // Global Scale
      Row({ space: 8 }) {
        Text(this.t('整体大小', 'Scale')).fontSize(13).fontColor('#E2E6EE').width(96)
        Slider({
          value: Math.round(this.touchConfig.globalScale * 100),
          min: 70,
          max: 140,
          step: 5,
        })
          .layoutWeight(1)
          .selectedColor('#D99B4E')
          .trackColor('#353F52')
          .onChange((val: number) => {
            this.touchConfig.globalScale = clampNum(val / 100, 0.7, 1.4);
            this.persistTouchConfig();
          })
        Text(`${Math.round(this.touchConfig.globalScale * 100)}%`)
          .fontSize(12)
          .fontColor('#E8C382')
          .width(42)
          .textAlign(TextAlign.End)
      }
      .width('100%')

      // Stick Deadzone
      Row({ space: 8 }) {
        Text(this.t('摇杆死区', 'Deadzone')).fontSize(13).fontColor('#E2E6EE').width(96)
        Slider({
          value: Math.round(this.touchConfig.stickDeadzone * 100),
          min: 5,
          max: 35,
          step: 1,
        })
          .layoutWeight(1)
          .selectedColor('#D99B4E')
          .trackColor('#353F52')
          .onChange((val: number) => {
            this.touchConfig.stickDeadzone = clampNum(val / 100, 0.05, 0.35);
            this.persistTouchConfig();
          })
        Text(`${Math.round(this.touchConfig.stickDeadzone * 100)}%`)
          .fontSize(12)
          .fontColor('#E8C382')
          .width(42)
          .textAlign(TextAlign.End)
      }
      .width('100%')

      // Haptic feedback
      Row() {
        Column({ space: 2 }) {
          Text(this.t('按键轻震动反馈', 'Haptic Vibration Feedback'))
            .fontSize(14)
            .fontColor('#E2E6EE')
          Text(this.t('按下虚拟按键或拨动十字键时触发短促轻触震动', 'Short crisp vibration on virtual button press'))
            .fontSize(11)
            .fontColor('#8A94A8')
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)

        Toggle({ type: ToggleType.Switch, isOn: this.touchConfig.hapticEnabled })
          .selectedColor('#D99B4E')
          .onChange((isOn: boolean) => {
            this.touchConfig.hapticEnabled = isOn;
            this.persistTouchConfig();
          })
      }
      .width('100%')

      Divider().color('#272E3C')

      // Layout editor & reset actions
      Row({ space: 10 }) {
        Button(this.t('编辑按键布局（拖拽 / 逐键调节）', 'Edit Layout (Drag & Customize)'))
          .fontSize(13)
          .fontWeight(FontWeight.Bold)
          .height(38)
          .layoutWeight(1)
          .backgroundColor('#D99B4E')
          .fontColor('#11141B')
          .borderRadius(7)
          .onClick(() => {
            this.enterTouchLayoutEditor();
          })

        Button(this.t('恢复默认布局', 'Reset Layout'))
          .fontSize(13)
          .height(38)
          .backgroundColor('#283449')
          .fontColor('#E2E6EE')
          .borderRadius(7)
          .onClick(() => {
            this.touchConfig.controls = createDefaultControls(isTabletDevice());
            applyMoveModeVisibility(this.touchConfig, this.touchConfig.moveMode);
            this.persistTouchConfig();
          })
      }
      .width('100%')
    }
    .width('100%')
  }

  @Builder
  private displayPerfTab() {
    Column({ space: 12 }) {
      // Card 1: Graphics & Frame Rate (Bidirectional Sync)
      Column({ space: 12 }) {
        Row({ space: 8 }) {
          Text(this.t('画面与帧率', 'Graphics & Frame Rate'))
            .fontSize(13)
            .fontWeight(FontWeight.Bold)
            .fontColor('#E8C382')
            .layoutWeight(1)
          Text(this.t(`与游戏菜单双向同步 · 最高 ${this.maxDisplayHz}Hz`, `2-Way Sync · Max ${this.maxDisplayHz}Hz`))
            .fontSize(11)
            .fontColor('#9BB2D4')
            .backgroundColor('#222B3D')
            .borderRadius(6)
            .padding({ left: 8, right: 8, top: 3, bottom: 3 })
        }
        .width('100%')

        // Resolution Scale
        Column({ space: 8 }) {
          Row() {
            Text(this.t('渲染分辨率缩放', 'Render Resolution Scale'))
              .fontSize(14)
              .fontColor('#EAEFF8')
              .layoutWeight(1)
            Text(`${this.resScale}%`)
              .fontSize(12)
              .fontWeight(FontWeight.Medium)
              .fontColor('#E8C382')
          }
          .width('100%')

          Flex({ wrap: FlexWrap.Wrap, space: { main: LengthMetrics.vp(8), cross: LengthMetrics.vp(8) } }) {
            OverlayOptionChip({
              chipText: '50%',
              selected: this.resScale === 50,
              onSelect: () => {
                this.resScale = 50;
                ohosBridge.appendUiLog(1, 'Overlay set resScale=50%');
                this.persistConfig();
              }
            })
            OverlayOptionChip({
              chipText: '75%',
              selected: this.resScale === 75,
              onSelect: () => {
                this.resScale = 75;
                ohosBridge.appendUiLog(1, 'Overlay set resScale=75%');
                this.persistConfig();
              }
            })
            OverlayOptionChip({
              chipText: '100%',
              selected: this.resScale === 100,
              onSelect: () => {
                this.resScale = 100;
                ohosBridge.appendUiLog(1, 'Overlay set resScale=100%');
                this.persistConfig();
              }
            })
            if (this.resScale !== 50 && this.resScale !== 75 && this.resScale !== 100) {
              OverlayOptionChip({
                chipText: this.t(`自定义 ${this.resScale}%`, `Custom ${this.resScale}%`),
                selected: true,
                onSelect: () => {
                  // Keep custom resolution chosen in the in-game Video Menu.
                }
              })
            }
          }
          .width('100%')
        }
        .width('100%')

        Divider().color('#242D3F')

        // Frame Rate Cap
        Column({ space: 8 }) {
          Row() {
            Text(this.t('帧率上限', 'Frame Rate Cap'))
              .fontSize(14)
              .fontColor('#EAEFF8')
              .layoutWeight(1)
            Text(this.fpsCap <= 0 ? this.t('不限', 'Uncapped') : `${this.fpsCap} Hz`)
              .fontSize(12)
              .fontWeight(FontWeight.Medium)
              .fontColor('#E8C382')
          }
          .width('100%')

          Flex({ wrap: FlexWrap.Wrap, space: { main: LengthMetrics.vp(8), cross: LengthMetrics.vp(8) } }) {
            OverlayOptionChip({
              chipText: this.t('不限', 'Off'),
              selected: this.fpsCap <= 0,
              onSelect: () => {
                this.fpsCap = -1;
                ohosBridge.setFpsCap(-1);
                ohosBridge.appendUiLog(1, 'Overlay set fpsCap=Uncapped (-1)');
                this.persistConfig();
              }
            })
            OverlayOptionChip({
              chipText: '30 Hz',
              selected: this.fpsCap === 30,
              onSelect: () => {
                this.fpsCap = 30;
                this.vsyncEnabled = false;
                ohosBridge.setVsyncEnabled(false);
                ohosBridge.setFpsCap(30);
                ohosBridge.appendUiLog(1, 'Overlay set fpsCap=30Hz vsync=0');
                this.persistConfig();
              }
            })
            OverlayOptionChip({
              chipText: '60 Hz',
              selected: this.fpsCap === 60,
              onSelect: () => {
                this.fpsCap = 60;
                this.vsyncEnabled = false;
                ohosBridge.setVsyncEnabled(false);
                ohosBridge.setFpsCap(60);
                ohosBridge.appendUiLog(1, 'Overlay set fpsCap=60Hz vsync=0');
                this.persistConfig();
              }
            })
            if (this.maxDisplayHz >= 90) {
              OverlayOptionChip({
                chipText: '90 Hz',
                selected: this.fpsCap === 90,
                onSelect: () => {
                  this.fpsCap = 90;
                  this.vsyncEnabled = false;
                  ohosBridge.setVsyncEnabled(false);
                  ohosBridge.setFpsCap(90);
                  ohosBridge.appendUiLog(1, 'Overlay set fpsCap=90Hz vsync=0');
                  this.persistConfig();
                }
              })
            }
            if (this.maxDisplayHz >= 120) {
              OverlayOptionChip({
                chipText: '120 Hz',
                selected: this.fpsCap === 120,
                onSelect: () => {
                  this.fpsCap = 120;
                  this.vsyncEnabled = false;
                  ohosBridge.setVsyncEnabled(false);
                  ohosBridge.setFpsCap(120);
                  ohosBridge.appendUiLog(1, 'Overlay set fpsCap=120Hz vsync=0');
                  this.persistConfig();
                }
              })
            }
            if (this.maxDisplayHz >= 144) {
              OverlayOptionChip({
                chipText: '144 Hz',
                selected: this.fpsCap === 144,
                onSelect: () => {
                  this.fpsCap = 144;
                  this.vsyncEnabled = false;
                  ohosBridge.setVsyncEnabled(false);
                  ohosBridge.setFpsCap(144);
                  ohosBridge.appendUiLog(1, 'Overlay set fpsCap=144Hz vsync=0');
                  this.persistConfig();
                }
              })
            }
          }
          .width('100%')
        }
        .width('100%')

        Divider().color('#242D3F')

        // VSync Toggle
        Row({ space: 12 }) {
          Column({ space: 3 }) {
            Text(this.t('垂直同步 (VSync)', 'Vertical Sync (VSync)'))
              .fontSize(14)
              .fontColor('#EAEFF8')
            Text(this.t('按屏幕最高刷新率同步输出，减少画面撕裂；开启时自动取消固定帧率上限', 'Syncs to native refresh rate to avoid tearing; disables numeric FPS cap'))
              .fontSize(11)
              .fontColor('#8A96AB')
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)

          Toggle({ type: ToggleType.Switch, isOn: this.vsyncEnabled })
            .selectedColor('#D99B4E')
            .onChange((isOn: boolean) => {
              this.vsyncEnabled = isOn;
              ohosBridge.setVsyncEnabled(isOn);
              if (isOn) {
                this.fpsCap = -1;
                ohosBridge.setFpsCap(-1);
              }
              this.persistConfig();
            })
        }
        .width('100%')
      }
      .width('100%')
      .padding(14)
      .backgroundColor('#181E2B')
      .border({ width: 1, color: '#263044', radius: 12 })

      // Card 2: Window & Aspect Ratio
      Column({ space: 12 }) {
        Text(this.t('窗口与显示适配', 'Window & Display'))
          .fontSize(13)
          .fontWeight(FontWeight.Bold)
          .fontColor('#E8C382')
          .width('100%')

        Row({ space: 12 }) {
          Column({ space: 3 }) {
            Text(this.t('窗口模式', 'Window Mode'))
              .fontSize(14)
              .fontColor('#EAEFF8')
            Text(this.isFullscreen
              ? this.t('当前：全屏沉浸模式', 'Current: Fullscreen Immersive')
              : this.t('当前：自由窗口模式', 'Current: Windowed Mode'))
              .fontSize(11)
              .fontColor('#8A96AB')
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)

          Button(this.isFullscreen
            ? this.t('切换窗口 (F11)', 'Windowed (F11)')
            : this.t('切换全屏 (F11)', 'Fullscreen (F11)'))
            .fontSize(12)
            .fontWeight(FontWeight.Medium)
            .height(34)
            .padding({ left: 14, right: 14 })
            .backgroundColor('#273145')
            .fontColor('#EAEFF8')
            .border({ width: 1, color: '#384660', radius: 8 })
            .onClick(() => {
              void this.toggleFullscreen();
            })
        }
        .width('100%')

        Divider().color('#242D3F')

        Row({ space: 12 }) {
          Column({ space: 3 }) {
            Text(this.t('宽屏 / 全面屏比例自适应', 'Native Wide Aspect'))
              .fontSize(14)
              .fontColor('#EAEFF8')
            Text(this.t('消除手机全面屏、3:2 平板与 PC/2in1 窗口黑边', 'Removes letterbox bars on phones, 3:2 tablets & PC/2in1'))
              .fontSize(11)
              .fontColor('#8A96AB')
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)

          Toggle({ type: ToggleType.Switch, isOn: this.wideAspect })
            .selectedColor('#D99B4E')
            .onChange((isOn: boolean) => {
              this.wideAspect = isOn;
              this.persistConfig();
            })
        }
        .width('100%')
      }
      .width('100%')
      .padding(14)
      .backgroundColor('#181E2B')
      .border({ width: 1, color: '#263044', radius: 12 })

      // Card 3: Diagnostics & Startup
      Column({ space: 12 }) {
        Text(this.t('性能监控与启动', 'Diagnostics & Startup'))
          .fontSize(13)
          .fontWeight(FontWeight.Bold)
          .fontColor('#E8C382')
          .width('100%')

        Row({ space: 12 }) {
          Column({ space: 3 }) {
            Text(this.t('显示实时性能监控 HUD', 'Show Performance HUD'))
              .fontSize(14)
              .fontColor('#EAEFF8')
            Text(this.t('屏幕左上角显示实时 FPS、帧耗时与渲染分辨率', 'Overlay live FPS, frame time & resolution in corner'))
              .fontSize(11)
              .fontColor('#8A96AB')
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)

          Toggle({ type: ToggleType.Switch, isOn: this.perfOverlay })
            .selectedColor('#D99B4E')
            .onChange((isOn: boolean) => {
              this.perfOverlay = isOn;
              this.persistConfig();
            })
        }
        .width('100%')

        Divider().color('#242D3F')

        Row({ space: 12 }) {
          Column({ space: 3 }) {
            Text(this.t('跳过开场 Logo（下次启动生效）', 'Skip Intro Logos (Next Boot)'))
              .fontSize(14)
              .fontColor('#EAEFF8')
            Text(this.t('加速启动直达主菜单', 'Faster boot straight to title screen'))
              .fontSize(11)
              .fontColor('#8A96AB')
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)

          Toggle({ type: ToggleType.Switch, isOn: this.skipIntro })
            .selectedColor('#D99B4E')
            .onChange((isOn: boolean) => {
              this.skipIntro = isOn;
              this.persistConfig();
            })
        }
        .width('100%')
      }
      .width('100%')
      .padding(14)
      .backgroundColor('#181E2B')
      .border({ width: 1, color: '#263044', radius: 12 })
    }
    .width('100%')
  }

  @Builder
  private savesTab() {
    Column({ space: 12 }) {
      Text(this.t(
        '与 PC Steam / GOG 版存档 100% 互通。每次导入替换前均会自动生成回滚快照。',
        '100% binary-compatible with PC Steam/GOG saves. Auto-snapshots are created before overwrites.'
      ))
        .fontSize(12)
        .fontColor('#9AA5B8')
        .width('100%')

      // 4 Save Slots
      Column({ space: 8 }) {
        ForEach(this.saveSlots, (info: SaveSlotInfo) => {
          Row({ space: 8 }) {
            Column({ space: 3 }) {
              Row({ space: 6 }) {
                Text(this.t(`存档槽位 ${info.slot}`, `Slot ${info.slot}`))
                  .fontSize(14)
                  .fontWeight(FontWeight.Bold)
                  .fontColor('#FFFFFF')
                Text(info.exists ? this.t('已占用', 'Active') : this.t('空槽位', 'Empty'))
                  .fontSize(11)
                  .fontColor(info.exists ? '#11141B' : '#9AA5B8')
                  .backgroundColor(info.exists ? '#7BC48F' : '#2A3140')
                  .borderRadius(4)
                  .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                if (info.restoreCount > 0) {
                  Text(this.t(`回溯点 ${info.restoreCount}`, `RP: ${info.restoreCount}`))
                    .fontSize(11)
                    .fontColor('#D9B982')
                    .backgroundColor('#2E271E')
                    .borderRadius(4)
                    .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                }
              }

              Text(info.exists
                ? `${formatFileSize(info.sizeBytes)}  ·  ${formatTimestamp(info.mtimeMs)}`
                : this.t('尚无存档数据，可直接导入 PC 的 .dat 文件', 'No save yet; import any PC .dat into this slot'))
                .fontSize(11)
                .fontColor('#96A0B2')
            }
            .layoutWeight(1)
            .alignItems(HorizontalAlign.Start)

            Button(this.t('导入 .dat', 'Import'))
              .fontSize(12)
              .height(30)
              .backgroundColor('#374B6E')
              .fontColor('#FFFFFF')
              .borderRadius(6)
              .enabled(!this.saveBusy)
              .onClick(() => {
                void this.onImportSlot(info.slot);
              })

            Button(this.t('导出 .dat', 'Export'))
              .fontSize(12)
              .height(30)
              .backgroundColor(info.exists ? '#2D5A4C' : '#252B36')
              .fontColor(info.exists ? '#FFFFFF' : '#6A7385')
              .borderRadius(6)
              .enabled(info.exists && !this.saveBusy)
              .onClick(() => {
                void this.onExportSlot(info.slot);
              })

            if (info.exists) {
              Button(this.t('清', 'Del'))
                .fontSize(11)
                .height(30)
                .backgroundColor('#5B2A2A')
                .fontColor('#F5B8B8')
                .borderRadius(6)
                .enabled(!this.saveBusy)
                .onClick(() => {
                  this.onDeleteSlot(info.slot);
                })
            }
          }
          .width('100%')
          .padding({ left: 10, right: 10, top: 8, bottom: 8 })
          .backgroundColor('#1B202C')
          .border({ width: 1, color: '#2B3344', radius: 8 })
        }, (info: SaveSlotInfo) => `slot-${info.slot}-${info.exists}-${info.mtimeMs}-${info.restoreCount}`)
      }
      .width('100%')

      // Full Backup / Restore Actions
      Row({ space: 8 }) {
        Button(this.t('导出全量备份 (.zip)', 'Export Full (.zip)'))
          .fontSize(12)
          .height(34)
          .layoutWeight(1)
          .backgroundColor('#2D5A4C')
          .fontColor('#FFFFFF')
          .borderRadius(6)
          .enabled(!this.saveBusy)
          .onClick(() => {
            void this.onExportFullZip();
          })

        Button(this.t('导入备份 (.zip / .json)', 'Import (.zip / .json)'))
          .fontSize(12)
          .height(34)
          .layoutWeight(1)
          .backgroundColor('#374B6E')
          .fontColor('#FFFFFF')
          .borderRadius(6)
          .enabled(!this.saveBusy)
          .onClick(() => {
            void this.onImportFullArchive();
          })

        Button(this.t('刷新', 'Refresh'))
          .fontSize(12)
          .height(34)
          .backgroundColor('#2B3240')
          .fontColor('#E2E6EE')
          .borderRadius(6)
          .onClick(() => {
            this.refreshSaves();
          })
      }
      .width('100%')

      if (this.savesDirty) {
        Button(this.t('直接退出游戏（不覆盖刚导入的存档）', 'Exit Game Now (Apply Imported Save)'))
          .fontSize(12)
          .height(34)
          .width('100%')
          .backgroundColor('#9E4637')
          .fontColor('#FFFFFF')
          .borderRadius(6)
          .onClick(() => {
            this.exitToRestart();
          })
      }

      if (this.saveMessage.length > 0) {
        Text(this.saveMessage)
          .fontSize(12)
          .fontColor('#F0C87A')
          .width('100%')
      }

      // Automatic Rollback Snapshots
      if (this.snapshots.length > 0) {
        Divider().color('#272E3C')
        Column({ space: 6 }) {
          Text(this.t('自动回滚快照（防误覆保护）', 'Auto-Rollback Snapshots'))
            .fontSize(13)
            .fontWeight(FontWeight.Medium)
            .fontColor('#DCE2EE')
            .width('100%')

          ForEach(this.snapshots.slice(0, 4), (snap: SnapshotInfo) => {
            Row({ space: 8 }) {
              Column({ space: 2 }) {
                Text(snap.label).fontSize(12).fontColor('#E2E6EE')
                Text(`${snap.createdAt}  ·  ${this.t(`${snap.fileCount} 个文件`, `${snap.fileCount} files`)}`)
                  .fontSize(11).fontColor('#8A94A8')
              }
              .layoutWeight(1)
              .alignItems(HorizontalAlign.Start)

              Button(this.t('恢复', 'Restore'))
                .fontSize(12)
                .height(28)
                .backgroundColor('#59432A')
                .fontColor('#F7D79E')
                .borderRadius(5)
                .enabled(!this.saveBusy)
                .onClick(() => {
                  this.onRestoreSnapshot(snap);
                })
            }
            .width('100%')
            .padding({ left: 10, right: 10, top: 6, bottom: 6 })
            .backgroundColor('#191E29')
            .borderRadius(6)
          }, (snap: SnapshotInfo) => snap.id)
        }
        .width('100%')
      }
    }
    .width('100%')
  }

  @Builder
  private modsTab() {
    Column({ space: 12 }) {
      // Section 1: PC-compiled Static Code Mods (BepInEx / C#)
      Column({ space: 6 }) {
        Row({ space: 8 }) {
          Text(this.t(
            `PC 静态编织模组（${this.compiledMods.length} 个）`,
            `PC-Compiled Code Mods (${this.compiledMods.length})`
          ))
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor('#E8C382')
            .layoutWeight(1)

          if (this.modsDirty) {
            Button(this.t('退出游戏以重启', 'Exit to Restart'))
              .fontSize(12)
              .height(30)
              .backgroundColor('#9E4637')
              .fontColor('#FFFFFF')
              .borderRadius(6)
              .onClick(() => {
                this.exitToRestart();
              })
          }
        }
        .width('100%')

        Text(this.t(
          '通过 PC 端 mods/bepinex/ 静态织入 libil2cpp.so。BepInEx 插件可在此直接开关（重启生效，无需重编）。',
          'Statically woven into libil2cpp.so from PC mods/bepinex/. Toggle BepInEx plugins below (restart to apply, no rebuild needed).'
        ))
          .fontSize(11)
          .fontColor('#949FB2')
          .width('100%')

        if (this.compiledMods.length === 0) {
          Column({ space: 3 }) {
            Text(this.t('当前安装包未编入 PC 代码模组', 'No PC-compiled code mods in this build'))
              .fontSize(12)
              .fontColor('#8B95A8')
            Text(this.t('在 PC 端将 N 网 BepInEx .dll 放入 mods/bepinex/ 后增量重编 entry.hap 即可', 'Drop BepInEx .dll files into mods/bepinex/ on PC and rebuild entry.hap'))
              .fontSize(11)
              .fontColor('#6E7788')
          }
          .width('100%')
          .padding({ top: 12, bottom: 12, left: 10, right: 10 })
          .backgroundColor('#191E29')
          .borderRadius(8)
        } else {
          Column({ space: 8 }) {
            ForEach(this.compiledMods, (cmod: CompiledModItem) => {
              Column({ space: 4 }) {
                Row({ space: 8 }) {
                  Column({ space: 3 }) {
                    Row({ space: 6 }) {
                      Text(cmod.version.length > 0 ? `${cmod.name} v${cmod.version}` : cmod.name)
                        .fontSize(13)
                        .fontWeight(FontWeight.Medium)
                        .fontColor(cmod.enabled ? '#FFFFFF' : '#858E9E')
                        .maxLines(1)
                        .textOverflow({ overflow: TextOverflow.Ellipsis })
                      Text(cmod.status)
                        .fontSize(10)
                        .fontColor(cmod.status === 'Ok' ? '#11141B' : (cmod.status === 'Partial' ? '#11141B' : '#DCE6FF'))
                        .backgroundColor(cmod.status === 'Ok' ? '#7BC48F' : (cmod.status === 'Partial' ? '#E5B85C' : '#35496B'))
                        .borderRadius(4)
                        .padding({ left: 5, right: 5, top: 1, bottom: 1 })
                      if (cmod.kind === 'bepinex' && cmod.patched > 0) {
                        Text(this.t(`${cmod.patched} 处补丁`, `${cmod.patched} patch(es)`))
                          .fontSize(10)
                          .fontColor('#D9B982')
                          .backgroundColor('#2E271E')
                          .borderRadius(4)
                          .padding({ left: 5, right: 5, top: 1, bottom: 1 })
                      }
                    }

                    Text(cmod.guid.length > 0 ? `${cmod.guid}  ·  ${cmod.file}` : cmod.file)
                      .fontSize(11)
                      .fontColor('#8A94A8')
                      .maxLines(1)
                      .textOverflow({ overflow: TextOverflow.Ellipsis })
                  }
                  .layoutWeight(1)
                  .alignItems(HorizontalAlign.Start)

                  if (cmod.kind === 'bepinex' && cmod.assembly.length > 0) {
                    Toggle({ type: ToggleType.Switch, isOn: cmod.enabled })
                      .selectedColor('#D99B4E')
                      .onChange((isOn: boolean) => {
                        const dir = this.getFilesDir();
                        const resDir = this.getResourceDir();
                        if (dir) {
                          this.compiledMods = setCompiledBepInExEnabled(resDir, dir, cmod.assembly, isOn);
                          this.modsDirty = true;
                          this.modMessage = this.t(
                            `已${isOn ? '启用' : '禁用'}「${cmod.name}」，重启游戏后生效。`,
                            `${isOn ? 'Enabled' : 'Disabled'} "${cmod.name}". Restart game to apply.`
                          );
                          this.refreshStatus();
                        }
                      })
                  }
                }
                .width('100%')

                if (cmod.issues.length > 0) {
                  Text(cmod.issues.join(' ; '))
                    .fontSize(10)
                    .fontColor('#E5B85C')
                    .width('100%')
                }
              }
              .width('100%')
              .padding({ left: 10, right: 10, top: 8, bottom: 8 })
              .backgroundColor('#1B202C')
              .border({ width: 1, color: '#2B3344', radius: 8 })
            }, (cmod: CompiledModItem) => `${cmod.kind}-${cmod.assembly}-${cmod.file}-${cmod.enabled}`)
          }
          .width('100%')
        }
      }
      .width('100%')
      .alignItems(HorizontalAlign.Start)

      Divider().color('#272E3C')

      // Section 2: Hot-swappable VFS Asset Mods
      Column({ space: 4 }) {
        Text(this.t(
          `热加载资产模组（当前生效覆盖：${this.vfsOverrides} 个文件）`,
          `Hot-Swappable Asset Mods (Active VFS overrides: ${this.vfsOverrides})`
        ))
          .fontSize(14)
          .fontWeight(FontWeight.Bold)
          .fontColor('#E8C382')
        Text(this.t(
          '支持免重包热加载资产类模组（.zip / .bundle / 汉化 / 贴图 / 音频），列表越靠上优先级越高。',
          'Supports hot-swappable asset mods (.zip / .bundle) with top-first priority.'
        ))
          .fontSize(11)
          .fontColor('#949FB2')
      }
      .width('100%')
      .alignItems(HorizontalAlign.Start)

      Row({ space: 10 }) {
        Button(this.t('导入资产模组 (.zip / .bundle)', 'Import Asset Mod (.zip / .bundle)'))
          .fontSize(13)
          .height(36)
          .layoutWeight(1)
          .backgroundColor('#374B6E')
          .fontColor('#FFFFFF')
          .borderRadius(6)
          .enabled(!this.modBusy)
          .onClick(() => {
            void this.onImportMod();
          })

        if (this.modsDirty) {
          Button(this.t('退出游戏以重启', 'Exit to Restart'))
            .fontSize(12)
            .height(36)
            .backgroundColor('#9E4637')
            .fontColor('#FFFFFF')
            .borderRadius(6)
            .onClick(() => {
              this.exitToRestart();
            })
        }
      }
      .width('100%')

      if (this.modsDirty) {
        Text(this.t(
          '模组状态已变更，请退出并重新启动游戏使其生效。',
          'Mod state changed. Restart the game to apply changes.'
        ))
          .fontSize(12)
          .fontColor('#F5B869')
          .width('100%')
      }

      if (this.modMessage.length > 0) {
        Text(this.modMessage)
          .fontSize(12)
          .fontColor('#8ED1A8')
          .width('100%')
      }

      if (this.mods.length === 0) {
        Column({ space: 4 }) {
          Text(this.t('暂未安装资产模组', 'No asset mods installed'))
            .fontSize(13)
            .fontColor('#8B95A8')
          Text(this.t('点击上方按钮可导入 .bundle 或包含 aa/ 的 .zip 资产包', 'Tap Import above to add a .bundle or .zip asset mod'))
            .fontSize(11)
            .fontColor('#6E7788')
        }
        .width('100%')
        .padding({ top: 18, bottom: 18 })
        .backgroundColor('#191E29')
        .borderRadius(8)
      } else {
        Column({ space: 8 }) {
          ForEach(this.mods, (mod: ModItem, idx: number) => {
            Row({ space: 8 }) {
              Text(`#${idx + 1}`)
                .fontSize(12)
                .fontWeight(FontWeight.Bold)
                .fontColor('#D99B4E')
                .width(26)

              Column({ space: 2 }) {
                Text(mod.name)
                  .fontSize(13)
                  .fontWeight(FontWeight.Medium)
                  .fontColor(mod.enabled ? '#FFFFFF' : '#858E9E')
                  .maxLines(1)
                  .textOverflow({ overflow: TextOverflow.Ellipsis })
                Text(`${this.t(`${mod.fileCount} 个文件`, `${mod.fileCount} files`)}  ·  ${mod.addedAt}`)
                  .fontSize(11)
                  .fontColor('#8A94A8')
              }
              .layoutWeight(1)
              .alignItems(HorizontalAlign.Start)

              Button('↑')
                .fontSize(12)
                .width(28)
                .height(28)
                .padding(0)
                .backgroundColor('#283040')
                .fontColor('#E2E6EE')
                .enabled(idx > 0)
                .onClick(() => {
                  const dir = this.getFilesDir();
                  if (dir) {
                    this.mods = moveModPriority(dir, mod.id, -1);
                    this.modsDirty = true;
                  }
                })

              Button('↓')
                .fontSize(12)
                .width(28)
                .height(28)
                .padding(0)
                .backgroundColor('#283040')
                .fontColor('#E2E6EE')
                .enabled(idx < this.mods.length - 1)
                .onClick(() => {
                  const dir = this.getFilesDir();
                  if (dir) {
                    this.mods = moveModPriority(dir, mod.id, 1);
                    this.modsDirty = true;
                  }
                })

              Toggle({ type: ToggleType.Switch, isOn: mod.enabled })
                .selectedColor('#D99B4E')
                .onChange((isOn: boolean) => {
                  const dir = this.getFilesDir();
                  if (dir) {
                    this.mods = setModEnabled(dir, mod.id, isOn);
                    this.modsDirty = true;
                  }
                })

              Button(this.t('删', 'Del'))
                .fontSize(11)
                .height(28)
                .backgroundColor('#5B2A2A')
                .fontColor('#F5B8B8')
                .borderRadius(5)
                .onClick(() => {
                  const dir = this.getFilesDir();
                  if (dir) {
                    this.mods = deleteMod(dir, mod.id);
                    this.modsDirty = true;
                    this.modMessage = this.t(`已删除模组「${mod.name}」`, `Deleted mod "${mod.name}"`);
                  }
                })
            }
            .width('100%')
            .padding({ left: 10, right: 10, top: 8, bottom: 8 })
            .backgroundColor('#1B202C')
            .border({ width: 1, color: '#2B3344', radius: 8 })
          }, (mod: ModItem, idx: number) => `${mod.id}-${idx}-${mod.enabled}`)
        }
        .width('100%')
      }
    }
    .width('100%')
  }

  private packStatusLabel(it: PackCheckItem): string {
    if (it.status === 'installed') {
      return this.t('已就绪', 'Ready');
    }
    if (it.status === 'missing_files') {
      return this.t(`缺失 ${it.missingFileCount} 个文件`, `${it.missingFileCount} missing`);
    }
    if (it.status === 'partial') {
      return this.t(`断点 ${formatBytesHuman(it.partialBytes)}`, `Resumable ${formatBytesHuman(it.partialBytes)}`);
    }
    return this.t('待下载', 'Pending');
  }

  private packStatusColor(it: PackCheckItem): string {
    if (it.status === 'installed') {
      return '#68D391';
    }
    if (it.status === 'missing_files') {
      return '#FC8181';
    }
    if (it.status === 'partial') {
      return '#E8C382';
    }
    return '#8A94A8';
  }

  @Builder
  private assetsTab() {
    Column({ space: 12 }) {
      Column({ space: 6 }) {
        Row() {
          Text(this.t('资源版本', 'Asset Version'))
            .fontSize(12)
            .fontColor('#8A94A8')
            .layoutWeight(1)
          Text(this.assetSummary?.manifest?.assetVersion || '-')
            .fontSize(12)
            .fontWeight(FontWeight.Medium)
            .fontColor('#E8C382')
        }
        .width('100%')

        Row() {
          Text(this.t('纹理与压缩', 'Texture & Compression'))
            .fontSize(12)
            .fontColor('#8A94A8')
            .layoutWeight(1)
          Text(`ASTC ${this.assetSummary?.manifest?.astcBlock || '4x4'} · ${(this.assetSummary?.manifest?.bundleCompression || 'lz4').toUpperCase()}`)
            .fontSize(12)
            .fontColor('#DCE2EE')
        }
        .width('100%')

        Row() {
          Text(this.t('已装分包 / 占用', 'Installed Packs / Size'))
            .fontSize(12)
            .fontColor('#8A94A8')
            .layoutWeight(1)
          Text(`${this.assetSummary?.installedCount ?? 0}/${this.assetSummary?.totalCount ?? 0}  (${formatBytesHuman(this.assetSummary?.installedUnpackedBytes ?? 0)})`)
            .fontSize(12)
            .fontColor('#DCE2EE')
        }
        .width('100%')

        Row() {
          Text(this.t('设备剩余空间', 'Device Free Space'))
            .fontSize(12)
            .fontColor('#8A94A8')
            .layoutWeight(1)
          Text(this.freeSpaceBytes > 0 ? formatBytesHuman(this.freeSpaceBytes) : '-')
            .fontSize(12)
            .fontColor('#DCE2EE')
        }
        .width('100%')
      }
      .width('100%')
      .padding(12)
      .backgroundColor('#1B202C')
      .border({ width: 1, color: '#2B3344', radius: 8 })

      Row({ space: 8 }) {
        Button(this.assetVerifyBusy
          ? this.t('正在校验...', 'Verifying...')
          : this.t('校验资源完整性', 'Verify Integrity'))
          .fontSize(13)
          .height(36)
          .layoutWeight(1)
          .backgroundColor('#2C4A6B')
          .fontColor('#FFFFFF')
          .borderRadius(6)
          .enabled(!this.assetVerifyBusy)
          .onClick(() => {
            this.onDeepVerifyAssets();
          })

        if (!this.confirmClearAssets) {
          Button(this.t('清除资源重下', 'Clear & Re-download'))
            .fontSize(13)
            .height(36)
            .layoutWeight(1)
            .backgroundColor('#5B2A2A')
            .fontColor('#F5B8B8')
            .borderRadius(6)
            .onClick(() => {
              this.confirmClearAssets = true;
            })
        } else {
          Button(this.t('确认清除并退出', 'Confirm Clear & Exit'))
            .fontSize(13)
            .height(36)
            .layoutWeight(1)
            .backgroundColor('#A82828')
            .fontColor('#FFFFFF')
            .fontWeight(FontWeight.Bold)
            .borderRadius(6)
            .onClick(() => {
              this.onClearAndRedownloadAssets();
            })
        }
      }
      .width('100%')

      if (this.confirmClearAssets) {
        Text(this.t(
          '警告：将删除沙箱内已解压的 ~3 GB 游戏资源并退出，下次打开将重新进入启动器下载（不会影响你的存档和 Mod）。',
          'Warning: Deletes extracted ~3 GB game assets and exits to re-download on next launch (saves & mods are kept).'
        ))
          .fontSize(11)
          .fontColor('#F5B8B8')
          .width('100%')
      }

      if (this.assetTabMessage.length > 0) {
        Column({ space: 8 }) {
          Text(this.assetTabMessage)
            .fontSize(12)
            .fontColor(this.assetSummary?.ready ? '#68D391' : '#F5C27A')
            .width('100%')

          if (this.assetSummary && !this.assetSummary.ready) {
            Button(this.t('退出并进入修复下载', 'Exit & Repair Missing Packs'))
              .fontSize(12)
              .height(32)
              .backgroundColor('#D99B4E')
              .fontColor('#11141B')
              .fontWeight(FontWeight.Bold)
              .borderRadius(6)
              .onClick(() => {
                this.exitToRestart();
              })
          }
        }
        .width('100%')
        .padding(10)
        .backgroundColor('#19202D')
        .border({ width: 1, color: '#2F3B52', radius: 8 })
      }
    }
    .width('100%')
  }

  @Builder
  private launcherScreen() {
    Stack({ alignContent: Alignment.Center }) {
      Scroll() {
        Column({ space: 14 }) {
          // Header
          Row({ space: 10 }) {
            Column({ space: 3 }) {
              Text(this.t('空洞骑士：丝之歌 — 鸿蒙启动器', 'Hollow Knight: Silksong — Launcher'))
                .fontSize(20)
                .fontWeight(FontWeight.Bold)
                .fontColor('#FFFFFF')
              Text(this.assetSummary?.manifest
                ? `${this.t('资源版本', 'Assets')}: ${this.assetSummary.manifest.assetVersion}  ·  ASTC ${this.assetSummary.manifest.astcBlock} / ${this.assetSummary.manifest.bundleCompression.toUpperCase()}`
                : this.t('未找到内置资源清单', 'Built-in asset manifest missing'))
                .fontSize(12)
                .fontColor('#9CA6B8')
            }
            .layoutWeight(1)
            .alignItems(HorizontalAlign.Start)

            Button(this.lang === 'zh' ? 'EN' : '中文')
              .fontSize(12)
              .height(32)
              .backgroundColor('#272E3E')
              .fontColor('#E8C382')
              .borderRadius(6)
              .onClick(() => {
                this.lang = this.lang === 'zh' ? 'en' : 'zh';
                this.persistConfig();
              })

            Button(this.t('退出', 'Exit'))
              .fontSize(12)
              .height(32)
              .backgroundColor('#353C4A')
              .fontColor('#FFFFFF')
              .borderRadius(6)
              .onClick(() => {
                this.pauseDownload();
                this.exitToRestart();
              })
          }
          .width('100%')

          Divider().color('#2B3240')

          // Summary metrics
          Row({ space: 10 }) {
            Column({ space: 3 }) {
              Text(this.t('资源进度', 'Packs Ready'))
                .fontSize(11)
                .fontColor('#8A94A8')
              Text(`${this.assetSummary?.installedCount ?? 0} / ${this.assetSummary?.totalCount ?? 0}`)
                .fontSize(16)
                .fontWeight(FontWeight.Bold)
                .fontColor('#FFFFFF')
            }
            .layoutWeight(1)
            .padding(10)
            .backgroundColor('#1B202C')
            .borderRadius(8)
            .alignItems(HorizontalAlign.Start)

            Column({ space: 3 }) {
              Text(this.t('待下载体积', 'Remaining'))
                .fontSize(11)
                .fontColor('#8A94A8')
              Text(formatBytesHuman(this.assetSummary?.remainingDownloadBytes ?? 0))
                .fontSize(16)
                .fontWeight(FontWeight.Bold)
                .fontColor('#E8C382')
            }
            .layoutWeight(1)
            .padding(10)
            .backgroundColor('#1B202C')
            .borderRadius(8)
            .alignItems(HorizontalAlign.Start)

            Column({ space: 3 }) {
              Text(this.t('设备剩余空间', 'Free Space'))
                .fontSize(11)
                .fontColor('#8A94A8')
              Text(this.freeSpaceBytes > 0 ? formatBytesHuman(this.freeSpaceBytes) : '...')
                .fontSize(16)
                .fontWeight(FontWeight.Bold)
                .fontColor((this.freeSpaceBytes > 0 && this.assetSummary &&
                  this.freeSpaceBytes < (this.assetSummary.remainingUnpackedBytes + this.assetSummary.maxPendingPackBytes + 256 * 1024 * 1024))
                  ? '#FC8181' : '#68D391')
            }
            .layoutWeight(1)
            .padding(10)
            .backgroundColor('#1B202C')
            .borderRadius(8)
            .alignItems(HorizontalAlign.Start)
          }
          .width('100%')

          // Mirror selector
          Column({ space: 8 }) {
            Text(this.t('下载镜像源（失败时自动切换备源）', 'Download Mirror (auto-fallback on failure)'))
              .fontSize(12)
              .fontColor('#9CA6B8')
              .width('100%')

            Row({ space: 8 }) {
              OverlayOptionChip({
                chipText: this.t('AtomGit (国内高速)', 'AtomGit (China)'),
                selected: this.selectedMirror === 'atomgit',
                onSelect: () => {
                  this.selectedMirror = 'atomgit';
                  this.persistConfig();
                }
              })
              OverlayOptionChip({
                chipText: this.t('GitHub (国际备源)', 'GitHub (Global)'),
                selected: this.selectedMirror === 'github',
                onSelect: () => {
                  this.selectedMirror = 'github';
                  this.persistConfig();
                }
              })
              OverlayOptionChip({
                chipText: this.t('自定义 URL', 'Custom URL'),
                selected: this.selectedMirror === 'custom',
                onSelect: () => {
                  this.selectedMirror = 'custom';
                  this.persistConfig();
                }
              })
            }
            .width('100%')

            if (this.selectedMirror === 'custom') {
              TextInput({
                text: this.customMirrorUrl,
                placeholder: this.t('输入资源基址，如 http://192.168.1.100:8765 或 http://127.0.0.1:8765', 'Base URL, e.g. http://192.168.1.100:8765')
              })
                .height(38)
                .fontSize(13)
                .fontColor('#FFFFFF')
                .placeholderColor('#6E7788')
                .backgroundColor('#1B202C')
                .border({ width: 1, color: '#384152', radius: 6 })
                .enabled(!this.dlBusy)
                .onChange((val: string) => {
                  this.customMirrorUrl = val;
                })
            }
          }
          .width('100%')

          // Progress card
          Column({ space: 8 }) {
            Row() {
              Text(this.dlMessage.length > 0
                ? this.dlMessage
                : this.t('首次游玩需下载并解压游戏资源包至应用沙箱（后续启动纯离线秒进）', 'Download & unpack game assets once into app sandbox (offline fast-launch thereafter)'))
                .fontSize(12)
                .fontColor(this.dlPhase === 'error' ? '#FC8181' : '#E2E6EE')
                .layoutWeight(1)
                .maxLines(2)
                .textOverflow({ overflow: TextOverflow.Ellipsis })

              if (this.dlBusy && this.dlSpeedBps > 0) {
                Text(`${formatBytesHuman(this.dlSpeedBps)}/s`)
                  .fontSize(12)
                  .fontWeight(FontWeight.Bold)
                  .fontColor('#68D391')
                  .margin({ left: 8 })
              }
            }
            .width('100%')

            if (this.dlPackTotal > 0 && (this.dlPhase === 'downloading' || this.dlPhase === 'verifying' || this.dlPhase === 'extracting')) {
              Row() {
                Text(`${this.dlPackFilename} (${this.dlPackIndex}/${this.dlTotalPacks})`)
                  .fontSize(11)
                  .fontColor('#9CA6B8')
                  .layoutWeight(1)
                Text(`${formatBytesHuman(this.dlPackDone)} / ${formatBytesHuman(this.dlPackTotal)}`)
                  .fontSize(11)
                  .fontColor('#9CA6B8')
              }
              .width('100%')

              Progress({
                value: Math.min(this.dlPackDone, this.dlPackTotal),
                total: Math.max(1, this.dlPackTotal),
                type: ProgressType.Linear,
              })
                .width('100%')
                .height(6)
                .color('#63B3ED')
                .backgroundColor('#262E3D')
            }

            if (this.dlOverallTotal > 0) {
              Row() {
                Text(this.t('总进度', 'Overall Progress'))
                  .fontSize(11)
                  .fontColor('#9CA6B8')
                  .layoutWeight(1)
                Text(`${formatBytesHuman(this.dlOverallDone)} / ${formatBytesHuman(this.dlOverallTotal)} (${Math.min(100, Math.round((this.dlOverallDone * 100) / this.dlOverallTotal))}%)`)
                  .fontSize(11)
                  .fontColor('#E8C382')
              }
              .width('100%')

              Progress({
                value: Math.min(this.dlOverallDone, this.dlOverallTotal),
                total: Math.max(1, this.dlOverallTotal),
                type: ProgressType.Linear,
              })
                .width('100%')
                .height(8)
                .color('#D99B4E')
                .backgroundColor('#262E3D')
            }
          }
          .width('100%')
          .padding(12)
          .backgroundColor('#1B202C')
          .border({ width: 1, color: '#2B3344', radius: 8 })

          // Primary actions
          Row({ space: 10 }) {
            if (!this.dlBusy) {
              Button(this.dlPhase === 'paused' || this.dlPhase === 'error'
                ? this.t('继续下载资源', 'Resume Download')
                : this.t('开始下载并启动游戏', 'Download & Launch'))
                .fontSize(14)
                .fontWeight(FontWeight.Bold)
                .height(42)
                .layoutWeight(1)
                .backgroundColor('#D99B4E')
                .fontColor('#11141B')
                .borderRadius(8)
                .enabled(this.assetSummary?.manifest !== null)
                .onClick(() => {
                  void this.startOrResumeDownload();
                })
            } else {
              Button(this.t('暂停下载（保留断点）', 'Pause (Keep Resume Point)'))
                .fontSize(14)
                .fontWeight(FontWeight.Bold)
                .height(42)
                .layoutWeight(1)
                .backgroundColor('#6B4423')
                .fontColor('#FFFFFF')
                .borderRadius(8)
                .onClick(() => {
                  this.pauseDownload();
                })
            }

            Button(this.t('从本地导入分包 (.zip)', 'Import Local .zip'))
              .fontSize(13)
              .height(42)
              .backgroundColor('#283449')
              .fontColor('#E2E6EE')
              .borderRadius(8)
              .enabled(!this.dlBusy && this.assetSummary?.manifest !== null)
              .onClick(() => {
                void this.onImportLocalAssetPacks();
              })
          }
          .width('100%')

          // Pack checklist
          if (this.assetSummary && this.assetSummary.items.length > 0) {
            Column({ space: 6 }) {
              ForEach(this.assetSummary.items, (item: PackCheckItem) => {
                Row({ space: 8 }) {
                  Text(item.pack.filename)
                    .fontSize(12)
                    .fontColor('#DCE2EE')
                    .layoutWeight(1)
                  Text(formatBytesHuman(item.pack.sizeBytes))
                    .fontSize(11)
                    .fontColor('#8A94A8')
                  Text(this.packStatusLabel(item))
                    .fontSize(11)
                    .fontWeight(FontWeight.Medium)
                    .fontColor(this.packStatusColor(item))
                    .width(96)
                    .textAlign(TextAlign.End)
                }
                .width('100%')
                .padding({ left: 10, right: 10, top: 6, bottom: 6 })
                .backgroundColor('#171C26')
                .borderRadius(6)
              }, (item: PackCheckItem) => `${item.pack.id}-${item.status}-${item.partialBytes}`)
            }
            .width('100%')
          }

          Text(this.t(
            '提示：每下载完 1 个分包会自动校验 SHA-256 并解压删除临时包，支持断点续传与离线混合导入。',
            'Tip: Each pack is SHA-256 verified, unpacked, and temp-cleaned immediately; supports resume and offline ZIP import.'
          ))
            .fontSize(11)
            .fontColor('#7D8799')
            .width('100%')
        }
        .padding(22)
      }
      .width('92%')
      .constraintSize({ maxWidth: 680, maxHeight: '92%' })
      .backgroundColor('#F2141821')
      .border({ width: 1, color: '#384152', radius: 14 })
    }
    .width('100%')
    .height('100%')
    .backgroundColor('#0B0E14')
  }

  @Builder
  private systemLogTab() {
    Column({ space: 12 }) {
      // Card 1: System & Diagnostics
      Column({ space: 10 }) {
        Row({ space: 8 }) {
          Text(this.t('系统与运行诊断', 'System & Diagnostics'))
            .fontSize(13)
            .fontWeight(FontWeight.Bold)
            .fontColor('#E8C382')
            .layoutWeight(1)
          Text(`${this.appBundleName} · v${this.appVersionName}`)
            .fontSize(11)
            .fontColor('#9BB2D4')
            .backgroundColor('#222B3D')
            .borderRadius(6)
            .padding({ left: 8, right: 8, top: 3, bottom: 3 })
        }
        .width('100%')

        // Diagnostic info rows
        Column({ space: 6 }) {
          Row() {
            Text(this.t('设备与系统', 'Device & OS')).fontSize(12).fontColor('#8A96AB').width(100)
            Text(`${this.deviceModelName} · ${this.deviceOsVersion}`)
              .fontSize(12)
              .fontColor('#EAEFF8')
              .layoutWeight(1)
              .textAlign(TextAlign.End)
          }
          .width('100%')

          Row() {
            Text(this.t('屏幕与画面', 'Display')).fontSize(12).fontColor('#8A96AB').width(100)
            Text(this.t(
              `最高 ${this.maxDisplayHz}Hz · 缩放 ${this.resScale}% · 帧率 ${this.fpsCap <= 0 ? '不限' : this.fpsCap + 'Hz'} · VSync ${this.vsyncEnabled ? '开' : '关'}`,
              `Max ${this.maxDisplayHz}Hz · Scale ${this.resScale}% · Cap ${this.fpsCap <= 0 ? 'Off' : this.fpsCap + 'Hz'} · VSync ${this.vsyncEnabled ? 'On' : 'Off'}`
            ))
              .fontSize(12)
              .fontColor('#EAEFF8')
              .layoutWeight(1)
              .textAlign(TextAlign.End)
          }
          .width('100%')

          Row() {
            Text(this.t('资源与存储', 'Assets & Disk')).fontSize(12).fontColor('#8A96AB').width(100)
            Text(this.t(
              `分包 ${this.assetSummary ? this.assetSummary.installedCount : 0}/${this.assetSummary ? this.assetSummary.totalCount : 0} · 剩余空间 ${formatBytesHuman(this.freeSpaceBytes)}`,
              `Packs ${this.assetSummary ? this.assetSummary.installedCount : 0}/${this.assetSummary ? this.assetSummary.totalCount : 0} · Free ${formatBytesHuman(this.freeSpaceBytes)}`
            ))
              .fontSize(12)
              .fontColor('#EAEFF8')
              .layoutWeight(1)
              .textAlign(TextAlign.End)
          }
          .width('100%')
        }
        .width('100%')
        .padding(10)
        .backgroundColor('#131823')
        .border({ width: 1, color: '#242D3F', radius: 8 })

        Flex({ wrap: FlexWrap.Wrap, space: { main: LengthMetrics.vp(8), cross: LengthMetrics.vp(8) } }) {
          Button(this.t('运行诊断', 'Run Diagnostics'))
            .fontSize(12)
            .fontWeight(FontWeight.Medium)
            .height(34)
            .padding({ left: 14, right: 14 })
            .backgroundColor('#D99B4E')
            .fontColor('#11141B')
            .borderRadius(8)
            .onClick(() => {
              this.runSystemDiagnostics();
            })

          Button(this.t('清理临时缓存', 'Clear Temp Cache'))
            .fontSize(12)
            .fontWeight(FontWeight.Medium)
            .height(34)
            .padding({ left: 14, right: 14 })
            .backgroundColor('#273145')
            .fontColor('#EAEFF8')
            .border({ width: 1, color: '#384660', radius: 8 })
            .onClick(() => {
              this.clearTempDownloadCache();
            })

          Button(this.t('退出并重启应用', 'Exit to Restart'))
            .fontSize(12)
            .fontWeight(FontWeight.Medium)
            .height(34)
            .padding({ left: 14, right: 14 })
            .backgroundColor('#3A2528')
            .fontColor('#F5B4B8')
            .border({ width: 1, color: '#5A343A', radius: 8 })
            .onClick(() => {
              this.exitToRestart();
            })
        }
        .width('100%')
      }
      .width('100%')
      .padding(14)
      .backgroundColor('#181E2B')
      .border({ width: 1, color: '#263044', radius: 12 })

      // Card 2: Runtime System Logs
      Column({ space: 10 }) {
        Row({ space: 8 }) {
          Text(this.t('系统日志', 'System Logs'))
            .fontSize(13)
            .fontWeight(FontWeight.Bold)
            .fontColor('#E8C382')
            .layoutWeight(1)
          Text(this.t(`共 ${this.systemLogLineCount} 条`, `${this.systemLogLineCount} lines`))
            .fontSize(11)
            .fontColor('#9BB2D4')
            .backgroundColor('#222B3D')
            .borderRadius(6)
            .padding({ left: 8, right: 8, top: 3, bottom: 3 })
        }
        .width('100%')

        // Level filter
        Flex({ wrap: FlexWrap.Wrap, space: { main: LengthMetrics.vp(8), cross: LengthMetrics.vp(8) } }) {
          OverlayOptionChip({
            chipText: this.t('全部', 'ALL'),
            selected: this.logMinLevel === 0,
            onSelect: () => {
              this.logMinLevel = 0;
              this.refreshSystemLogs();
            }
          })
          OverlayOptionChip({
            chipText: 'INFO+',
            selected: this.logMinLevel === 1,
            onSelect: () => {
              this.logMinLevel = 1;
              this.refreshSystemLogs();
            }
          })
          OverlayOptionChip({
            chipText: 'WARN+',
            selected: this.logMinLevel === 2,
            onSelect: () => {
              this.logMinLevel = 2;
              this.refreshSystemLogs();
            }
          })
          OverlayOptionChip({
            chipText: 'ERROR',
            selected: this.logMinLevel === 3,
            onSelect: () => {
              this.logMinLevel = 3;
              this.refreshSystemLogs();
            }
          })
        }
        .width('100%')

        // Log action buttons
        Flex({ wrap: FlexWrap.Wrap, space: { main: LengthMetrics.vp(8), cross: LengthMetrics.vp(8) } }) {
          Button(this.t('刷新日志', 'Refresh'))
            .fontSize(12)
            .height(32)
            .padding({ left: 12, right: 12 })
            .backgroundColor('#273145')
            .fontColor('#EAEFF8')
            .border({ width: 1, color: '#384660', radius: 7 })
            .onClick(() => {
              this.refreshSystemLogs();
              this.systemMessage = this.t('已刷新最新运行日志。', 'Logs refreshed.');
            })

          Button(this.t('复制日志', 'Copy All'))
            .fontSize(12)
            .height(32)
            .padding({ left: 12, right: 12 })
            .backgroundColor('#273145')
            .fontColor('#EAEFF8')
            .border({ width: 1, color: '#384660', radius: 7 })
            .onClick(() => {
              this.refreshSystemLogs();
              this.copyTextToClipboard(
                this.systemLogsText || '(empty)',
                this.t('已复制全部系统日志到剪贴板。', 'Copied system logs to clipboard.'),
                false
              );
            })

          Button(this.t('导出 .log 文件', 'Export .log'))
            .fontSize(12)
            .fontWeight(FontWeight.Medium)
            .height(32)
            .padding({ left: 12, right: 12 })
            .backgroundColor('#274736')
            .fontColor('#A8E6C3')
            .border({ width: 1, color: '#3B6E52', radius: 7 })
            .onClick(() => {
              void this.exportSystemLogs();
            })

          Button(this.t('清空', 'Clear'))
            .fontSize(12)
            .height(32)
            .padding({ left: 12, right: 12 })
            .backgroundColor('#2E2630')
            .fontColor('#D9A8B0')
            .border({ width: 1, color: '#4B3942', radius: 7 })
            .onClick(() => {
              ohosBridge.clearLogs();
              this.refreshSystemLogs();
              this.systemMessage = this.t('已清空内存日志缓冲。', 'Log buffer cleared.');
            })
        }
        .width('100%')

        if (this.systemMessage.length > 0) {
          Text(this.systemMessage)
            .fontSize(11)
            .fontColor('#E8C382')
            .width('100%')
        }

        // Scrollable terminal-style log viewport
        Scroll() {
          Text(this.systemLogsText.length > 0
            ? this.systemLogsText
            : this.t('暂无符合当前筛选条件的日志。可点击「运行诊断」或切换设置后刷新查看。', 'No matching logs yet. Run Diagnostics or adjust settings and tap Refresh.'))
            .fontSize(11)
            .fontColor('#C6D3E6')
            .lineHeight(17)
            .width('100%')
            .copyOption(CopyOptions.LocalDevice)
        }
        .width('100%')
        .height(210)
        .padding(10)
        .align(Alignment.TopStart)
        .backgroundColor('#0E121B')
        .border({ width: 1, color: '#263044', radius: 8 })
      }
      .width('100%')
      .padding(14)
      .backgroundColor('#181E2B')
      .border({ width: 1, color: '#263044', radius: 12 })
    }
    .width('100%')
  }

  @Builder
  private aboutTab() {
    Column({ space: 12 }) {
      // Version & Project Card
      Column({ space: 10 }) {
        Row({ space: 10 }) {
          Column({ space: 4 }) {
            Row({ space: 8 }) {
              Text(this.t(`关于 ${this.appVersionName}`, `About ${this.appVersionName}`))
                .fontSize(17)
                .fontWeight(FontWeight.Bold)
                .fontColor('#FFFFFF')
              Text(`Build ${this.appVersionCode}`)
                .fontSize(11)
                .fontColor('#E8C382')
                .backgroundColor('#2B261C')
                .border({ width: 1, color: '#52442A', radius: 6 })
                .padding({ left: 8, right: 8, top: 2, bottom: 2 })
            }
            Text(this.t(
              '空洞骑士：丝之歌 HarmonyOS 7 原生移植启动器（Route-B ARM64 + Vulkan）',
              'Hollow Knight: Silksong HarmonyOS 7 Native Launcher (Route-B ARM64 + Vulkan)'
            ))
              .fontSize(12)
              .fontColor('#9AA7BC')
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)
        }
        .width('100%')

        Row({ space: 8 }) {
          Button(this.t('GitHub 源码与更新', 'GitHub Repo'))
            .fontSize(12)
            .fontWeight(FontWeight.Medium)
            .height(36)
            .layoutWeight(1)
            .backgroundColor('#242D3F')
            .fontColor('#EAEFF8')
            .border({ width: 1, color: '#384660', radius: 8 })
            .onClick(() => {
              this.openExternalUrl('https://github.com/rosabea666/hollow-knight-silksong-harmonyos', 'GitHub');
            })

          Button(this.t('AtomGit 国内镜像', 'AtomGit Mirror'))
            .fontSize(12)
            .fontWeight(FontWeight.Medium)
            .height(36)
            .layoutWeight(1)
            .backgroundColor('#242D3F')
            .fontColor('#EAEFF8')
            .border({ width: 1, color: '#384660', radius: 8 })
            .onClick(() => {
              this.openExternalUrl('https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos', 'AtomGit');
            })
        }
        .width('100%')
      }
      .width('100%')
      .padding(14)
      .backgroundColor('#181E2B')
      .border({ width: 1, color: '#263044', radius: 12 })

      // Quick Action Cards: Steam Official & Issue Feedback
      Row({ space: 10 }) {
        Column({ space: 6 }) {
          Text(this.t('Steam 官方页面', 'Steam Store Page'))
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor('#FFFFFF')
            .width('100%')
          Text(this.t('游玩此移植版前请务必先购买支持 Steam 官方正版！', 'Please purchase and support the official Steam version first!'))
            .fontSize(11)
            .fontColor('#8A96AB')
            .width('100%')
        }
        .layoutWeight(1)
        .padding(12)
        .backgroundColor('#181E2B')
        .border({ width: 1, color: '#263044', radius: 12 })
        .onClick(() => {
          this.openExternalUrl('https://store.steampowered.com/app/1030300/Hollow_Knight_Silksong/', 'Steam');
        })

        Column({ space: 6 }) {
          Text(this.t('问题反馈 / Issues', 'Bug Report / Issues'))
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor('#FFFFFF')
            .width('100%')
          Text(this.t('提交设备兼容问题时建议附带「系统日志」导出的 .log 文件', 'Attach exported .log from System Logs when reporting issues'))
            .fontSize(11)
            .fontColor('#8A96AB')
            .width('100%')
        }
        .layoutWeight(1)
        .padding(12)
        .backgroundColor('#181E2B')
        .border({ width: 1, color: '#263044', radius: 12 })
        .onClick(() => {
          this.openExternalUrl('https://github.com/rosabea666/hollow-knight-silksong-harmonyos/issues', 'Issues');
        })
      }
      .width('100%')

      // Upstream License & Disclaimer Card (Clean-Room)
      Column({ space: 10 }) {
        Row({ space: 8 }) {
          Text('!')
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor('#11141B')
            .textAlign(TextAlign.Center)
            .width(20)
            .height(20)
            .backgroundColor('#6BC48D')
            .borderRadius(10)
          Text(this.t('上游版权与开源声明', 'Upstream License & Disclaimer'))
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor('#FFFFFF')
        }
        .width('100%')

        Text(this.t(
          '本启动器基于 Clean-Room 开源方案构建，参考并致谢上游开源项目 jakobkhansen/SilksongAndroid（MIT License），依 MIT 许可保留其版权与许可声明。\n本项目为非官方社区开源工程，与 Team Cherry 及 Unity Technologies 均无隶属关系，亦不代表其立场；仓库源码不含任何版权游戏资产，仅供已购买正版用户个人学习与测试。',
          'Built with a clean-room open-source architecture inspired by jakobkhansen/SilksongAndroid (MIT License).\nThis is an unofficial community open-source project not affiliated with Team Cherry or Unity Technologies. Source code contains no proprietary game assets and is intended for personal testing by owners of the official game.'
        ))
          .fontSize(12)
          .fontColor('#AEB9CC')
          .lineHeight(18)
          .width('100%')

        Row({ space: 8 }) {
          Button(this.t('上游 SilksongAndroid', 'Upstream SilksongAndroid'))
            .fontSize(12)
            .fontWeight(FontWeight.Medium)
            .height(34)
            .layoutWeight(1)
            .backgroundColor('#274736')
            .fontColor('#B8F0D0')
            .border({ width: 1, color: '#3B6E52', radius: 8 })
            .onClick(() => {
              this.openExternalUrl('https://github.com/jakobkhansen/SilksongAndroid', 'SilksongAndroid');
            })

          Button(this.t('Team Cherry 官网', 'Team Cherry'))
            .fontSize(12)
            .fontWeight(FontWeight.Medium)
            .height(34)
            .layoutWeight(1)
            .backgroundColor('#242D3F')
            .fontColor('#EAEFF8')
            .border({ width: 1, color: '#384660', radius: 8 })
            .onClick(() => {
              this.openExternalUrl('https://teamcherry.com.au/', 'Team Cherry');
            })
        }
        .width('100%')
      }
      .width('100%')
      .padding(14)
      .backgroundColor('#181E2B')
      .border({ width: 1, color: '#263044', radius: 12 })

      // Tech Stack & Credits
      Column({ space: 8 }) {
        Text(this.t('核心组件与致谢', 'Core Components & Credits'))
          .fontSize(13)
          .fontWeight(FontWeight.Bold)
          .fontColor('#E8C382')
          .width('100%')

        Row({ space: 8 }) {
          Column({ space: 3 }) {
            Text('SilksongAndroid & ModWeaver')
              .fontSize(13)
              .fontWeight(FontWeight.Medium)
              .fontColor('#EAEFF8')
              .width('100%')
            Text(this.t('Clean-Room 补丁思路与 BepInEx 5 静态织入工具链', 'Clean-room patches & BepInEx 5 static weaver'))
              .fontSize(11)
              .fontColor('#8A96AB')
              .width('100%')
          }
          .layoutWeight(1)
          .padding(10)
          .backgroundColor('#131823')
          .border({ width: 1, color: '#242D3F', radius: 8 })

          Column({ space: 3 }) {
            Text('HarmonyOS Route-B Bridge')
              .fontSize(13)
              .fontWeight(FontWeight.Medium)
              .fontColor('#EAEFF8')
              .width('100%')
            Text(this.t('Vulkan WSI · HGM LTPO · OHAudio · AVCodecKit · GameControllerKit', 'Vulkan WSI · HGM LTPO · OHAudio · AVCodecKit · GameControllerKit'))
              .fontSize(11)
              .fontColor('#8A96AB')
              .width('100%')
          }
          .layoutWeight(1)
          .padding(10)
          .backgroundColor('#131823')
          .border({ width: 1, color: '#242D3F', radius: 8 })
        }
        .width('100%')
      }
      .width('100%')
      .padding(14)
      .backgroundColor('#181E2B')
      .border({ width: 1, color: '#263044', radius: 12 })

      if (this.aboutMessage.length > 0) {
        Text(this.aboutMessage)
          .fontSize(11)
          .fontColor('#E8C382')
          .width('100%')
      }
    }
    .width('100%')
  }

  build() {
    Stack() {
      if (!this.assetsReady) {
        this.launcherScreen()
      } else {
        // Full-screen Vulkan game surface
        XComponent({
          id: 'silksong_game_surface',
          type: XComponentType.SURFACE,
          libraryname: 'ohos_bridge'
        })
          .width(LayoutPolicy.matchParent)
          .height(LayoutPolicy.matchParent)
          .backgroundColor('#000000')
          .ignoreLayoutSafeArea([LayoutSafeAreaType.SYSTEM], [LayoutSafeAreaEdge.ALL])
          .expandSafeArea([SafeAreaType.SYSTEM, SafeAreaType.CUTOUT],
            [SafeAreaEdge.TOP, SafeAreaEdge.BOTTOM, SafeAreaEdge.START, SafeAreaEdge.END])
          .focusable(true)
          .defaultFocus(true)
          .parallelGesture(
            TapGesture({ count: 1, fingers: 3 })
              .onAction(() => {
                if (!this.isTouchLayerVisible()) {
                  this.toggleOverlay();
                }
              })
          )

        // On-screen virtual touch gamepad overlay & WYSIWYG layout editor
        if (this.isTouchLayerVisible() && !this.showOverlay) {
          VirtualGamepadOverlay({
            config: $touchConfig,
            configVersion: this.touchConfigVersion,
            editMode: this.touchEditMode,
            lang: this.lang,
            onOpenOverlay: () => {
              this.toggleOverlay();
            },
            onSaveConfig: () => {
              this.persistTouchConfig();
            },
            onExitEditMode: () => {
              this.exitTouchLayoutEditor();
            },
          })
        }

        // Floating F10 / (LB+RB+Start) Configuration, Save, Mod & Asset Overlay
        if (this.showOverlay) {
          Stack({ alignContent: Alignment.Center }) {
            Column({ space: 12 }) {
              // Pinned Header (never shifts on tab switch)
              Row({ space: 10 }) {
                Column({ space: 5 }) {
                  Text(this.t('空洞骑士：丝之歌 · 控制面板', 'Hollow Knight: Silksong · Control Panel'))
                    .fontSize(18)
                    .fontWeight(FontWeight.Bold)
                    .fontColor('#FFFFFF')
                  Text(this.statusText)
                    .fontSize(11)
                    .fontColor('#A8B6CC')
                    .maxLines(1)
                    .textOverflow({ overflow: TextOverflow.Ellipsis })
                    .backgroundColor('#1B2230')
                    .border({ width: 1, color: '#293347', radius: 6 })
                    .padding({ left: 8, right: 8, top: 3, bottom: 3 })
                }
                .layoutWeight(1)
                .alignItems(HorizontalAlign.Start)

                Button(this.lang === 'zh' ? 'EN' : '中文')
                  .fontSize(12)
                  .fontWeight(FontWeight.Medium)
                  .height(34)
                  .padding({ left: 12, right: 12 })
                  .backgroundColor('#232B3C')
                  .fontColor('#E8C382')
                  .border({ width: 1, color: '#344059', radius: 8 })
                  .onClick(() => {
                    this.lang = this.lang === 'zh' ? 'en' : 'zh';
                    this.persistConfig();
                    this.refreshStatus();
                  })

                Button(this.t('关闭 (Esc)', 'Close (Esc)'))
                  .fontSize(12)
                  .fontWeight(FontWeight.Medium)
                  .height(34)
                  .padding({ left: 12, right: 12 })
                  .backgroundColor('#2E3647')
                  .fontColor('#FFFFFF')
                  .border({ width: 1, color: '#414C63', radius: 8 })
                  .onClick(() => {
                    this.toggleOverlay();
                  })
              }
              .width('100%')

              // Pinned Segmented Tab Bar (locked Y position across all 7 tabs)
              Scroll() {
                Row({ space: 4 }) {
                  OverlayTabPill({
                    tabTitle: this.t('显示与性能', 'Display'),
                    tabActive: this.activeTab === 0,
                    onSelect: () => {
                      this.switchOverlayTab(0);
                    }
                  })
                  OverlayTabPill({
                    tabTitle: this.t('触控手柄', 'Touch'),
                    tabActive: this.activeTab === 1,
                    onSelect: () => {
                      this.switchOverlayTab(1);
                    }
                  })
                  OverlayTabPill({
                    tabTitle: this.t('存档', 'Saves'),
                    tabActive: this.activeTab === 2,
                    onSelect: () => {
                      this.switchOverlayTab(2);
                    }
                  })
                  OverlayTabPill({
                    tabTitle: this.t('模组', 'Mods'),
                    tabActive: this.activeTab === 3,
                    onSelect: () => {
                      this.switchOverlayTab(3);
                    }
                  })
                  OverlayTabPill({
                    tabTitle: this.t('资源', 'Assets'),
                    tabActive: this.activeTab === 4,
                    onSelect: () => {
                      this.switchOverlayTab(4);
                    }
                  })
                  OverlayTabPill({
                    tabTitle: this.t('系统日志', 'Logs'),
                    tabActive: this.activeTab === 5,
                    onSelect: () => {
                      this.switchOverlayTab(5);
                    }
                  })
                  OverlayTabPill({
                    tabTitle: this.t('关于', 'About'),
                    tabActive: this.activeTab === 6,
                    onSelect: () => {
                      this.switchOverlayTab(6);
                    }
                  })
                }
              }
              .scrollable(ScrollDirection.Horizontal)
              .scrollBar(BarState.Off)
              .width('100%')
              .padding(4)
              .backgroundColor('#161B26')
              .border({ width: 1, color: '#262F42', radius: 12 })

              // Independently scrollable tab content viewport (fills fixed modal height)
              Scroll(this.overlayContentScroller) {
                Column() {
                  if (this.activeTab === 0) {
                    this.displayPerfTab()
                  } else if (this.activeTab === 1) {
                    this.touchControlsTab()
                  } else if (this.activeTab === 2) {
                    this.savesTab()
                  } else if (this.activeTab === 3) {
                    this.modsTab()
                  } else if (this.activeTab === 4) {
                    this.assetsTab()
                  } else if (this.activeTab === 5) {
                    this.systemLogTab()
                  } else {
                    this.aboutTab()
                  }
                }
                .width('100%')
                .padding({ right: 2 })
              }
              .layoutWeight(1)
              .width('100%')
              .align(Alignment.TopStart)
              .scrollBar(BarState.Auto)

              // Pinned Footer
              Text(this.t(
                '快捷键：F10 / LB+RB+Start / 三指轻点 呼出面板  ·  F11 / Alt+Enter 全屏  ·  Esc 关闭',
                'Shortcuts: F10 / LB+RB+Start / 3-Finger Tap = Menu  ·  F11 / Alt+Enter = Fullscreen  ·  Esc = Close'
              ))
                .fontSize(11)
                .fontColor('#7D899E')
                .width('100%')
                .textAlign(TextAlign.Center)
            }
            .padding(20)
            .width('92%')
            .height('86%')
            .constraintSize({ maxWidth: 680, maxHeight: 620 })
            .backgroundColor('#F5121620')
            .border({ width: 1, color: '#313B4F', radius: 16 })
            .shadow({ radius: 28, color: '#88000000', offsetX: 0, offsetY: 10 })
            .onClick(() => {
              // Absorb panel background clicks.
            })
          }
          .width('100%')
          .height('100%')
          .backgroundColor('#99000000')
          .onTouch((e: TouchEvent) => {
            e.stopPropagation();
          })
          .onMouse((e: MouseEvent) => {
            e.stopPropagation();
          })
          .onClick(() => {
            // Modal backdrop blocks clicks from reaching the game.
          })
        }
      }
    }
    .width(LayoutPolicy.matchParent)
    .height(LayoutPolicy.matchParent)
    .backgroundColor('#000000')
    .ignoreLayoutSafeArea([LayoutSafeAreaType.SYSTEM], [LayoutSafeAreaEdge.ALL])
    .expandSafeArea([SafeAreaType.SYSTEM, SafeAreaType.CUTOUT],
      [SafeAreaEdge.TOP, SafeAreaEdge.BOTTOM, SafeAreaEdge.START, SafeAreaEdge.END])
    .onKeyPreIme((event: KeyEvent): boolean => {
      return this.handleGameKey(event);
    })
    .onBlur(() => {
      this.altPressed = false;
    })
    .onKeyEvent((event: KeyEvent): boolean => {
      if (!this.assetsReady) {
        return false;
      }
      if (this.showOverlay) {
        return true;
      }
      return true;
    })
  }
}
