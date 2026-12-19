import { UIAbility, Want, AbilityConstant, application } from '@kit.AbilityKit';
import { deviceInfo } from '@kit.BasicServicesKit';
import { fileIo as fs } from '@kit.CoreFileKit';
import { window } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';
import ohosBridge from 'libohos_bridge.so';

const DOMAIN = 0xD001100;
const TAG = 'OHOSBridge';
const ASSET_PACK_COUNT = 6;

interface ModEntryConfig {
  id: string;
  name: string;
  enabled: boolean;
}

interface ModsConfigFile {
  version: number;
  mods: Array<ModEntryConfig>;
}

export default class GameAbility extends UIAbility {
  onCreate(want: Want, launchParam: AbilityConstant.LaunchParam): void {
    hilog.info(DOMAIN, TAG, 'GameAbility onCreate (resDir=%{public}s, filesDir=%{public}s)',
      this.context.resourceDir, this.context.filesDir);
    AppStorage.setOrCreate('filesDir', this.context.filesDir);
    AppStorage.setOrCreate('resourceDir', this.context.resourceDir);
    ohosBridge.setSandboxPaths(this.context.resourceDir, this.context.filesDir);
    void this.resolveAssetPacks();
  }

  private async resolveAssetPacks(): Promise<void> {
    const packDirs: Array<string> = [];
    try {
      // 1) High-priority enabled asset mods under <filesDir>/mods/<id>/aa/...
      const filesDir = this.context.filesDir;
      const modsCfgPath = `${filesDir}/mods-config.json`;
      try {
        if (fs.accessSync(modsCfgPath)) {
          const raw = fs.readTextSync(modsCfgPath);
          const cfg = JSON.parse(raw) as ModsConfigFile;
          if (cfg && Array.isArray(cfg.mods)) {
            for (let i = 0; i < cfg.mods.length; i++) {
              const mod = cfg.mods[i];
              if (!mod || !mod.enabled || !mod.id || mod.id.includes('/') || mod.id.includes('..')) {
                continue;
              }
              const modRoot = `${filesDir}/mods/${mod.id}`;
              const modAa = `${modRoot}/aa`;
              if (fs.accessSync(modAa)) {
                packDirs.push(modRoot);
                hilog.info(DOMAIN, TAG, 'Mounted enabled asset mod [%{public}s] -> %{public}s', mod.name, modRoot);
              }
            }
          }
        }
      } catch (err) {
        hilog.warn(DOMAIN, TAG, 'Failed to load mods-config.json: %{public}s', String(err));
      }

      // 2) Incremental game patch override directory (<filesDir>/aa_override/aa/...)
      const patchRoot = `${filesDir}/aa_override`;
      try {
        if (fs.accessSync(`${patchRoot}/aa`)) {
          packDirs.push(patchRoot);
          hilog.info(DOMAIN, TAG, 'Mounted incremental aa_override -> %{public}s', patchRoot);
        }
      } catch (_e) {
        // Optional override directory not present.
      }

      // 3) Base multi-HSP asset packs (assets_pack_1..6)
      for (let i = 1; i <= ASSET_PACK_COUNT; i++) {
        const modName = `assets_pack_${i}`;
        try {
          const modCtx = await application.createModuleContext(this.context, modName);
          if (modCtx.resourceDir && modCtx.resourceDir.length > 0) {
            packDirs.push(modCtx.resourceDir);
            hilog.info(DOMAIN, TAG, 'Resolved %{public}s resourceDir=%{public}s', modName, modCtx.resourceDir);
          } else {
            hilog.warn(DOMAIN, TAG, 'Resolved %{public}s with empty resourceDir', modName);
          }
        } catch (err) {
          hilog.warn(DOMAIN, TAG, 'createModuleContext failed for %{public}s: %{public}s', modName, String(err));
        }
      }
    } finally {
      hilog.info(DOMAIN, TAG, 'Registering %{public}d asset/mod pack dir(s) with native host', packDirs.length);
      ohosBridge.setAssetPackDirs(packDirs);
    }
  }

  private async applyImmersiveWindow(win: window.Window, afterContentLoaded: boolean): Promise<void> {
    const dt = (deviceInfo.deviceType || '').toLowerCase();
    const isMobile = (dt === 'phone' || dt === 'tablet');
    if (isMobile) {
      await win.setPreferredOrientation(window.Orientation.AUTO_ROTATION_LANDSCAPE).catch(() => {});
    }
    await win.setWindowLayoutFullScreen(true).catch(() => {});
    await win.setWindowKeepScreenOn(true).catch(() => {});
    if (afterContentLoaded) {
      try {
        win.setWindowBackgroundColor('#000000');
      } catch (_e) {
        // Ignore on window modes that do not allow background color override.
      }
    }
    // Call setSpecificSystemBarEnabled sequentially after setWindowLayoutFullScreen resolves
    // so status bar, 3-button nav bar, and bottom navigationIndicator pill all hide reliably.
    await win.setSpecificSystemBarEnabled('status', false, false).catch(() => {});
    await win.setSpecificSystemBarEnabled('navigation', false, false).catch(() => {});
    await win.setSpecificSystemBarEnabled('navigationIndicator', false, false).catch(() => {});
    await win.setWindowSystemBarProperties({
      statusBarColor: '#000000',
      navigationBarColor: '#000000',
      statusBarContentColor: '#FFFFFF',
      navigationBarContentColor: '#FFFFFF',
    }).catch(() => {});
  }

  onWindowStageCreate(windowStage: window.WindowStage): void {
    hilog.info(DOMAIN, TAG, 'GameAbility onWindowStageCreate');
    let cachedWin: window.Window | undefined = undefined;
    windowStage.getMainWindow((err, win) => {
      if (!err && win) {
        cachedWin = win;
        AppStorage.setOrCreate('mainWindow', win);
        void this.applyImmersiveWindow(win, false);
        try {
          win.on('windowEvent', (ev: window.WindowEventType) => {
            if (ev === window.WindowEventType.WINDOW_ACTIVE) {
              void this.applyImmersiveWindow(win, true);
              ohosBridge.setWindowFocused(true);
            } else if (ev === window.WindowEventType.WINDOW_INACTIVE ||
                       ev === window.WindowEventType.WINDOW_HIDDEN) {
              ohosBridge.setWindowFocused(false);
            }
          });
        } catch (e) {
          hilog.warn(DOMAIN, TAG, 'windowEvent hook warning: %{public}s', String(e));
        }
      }
    });
    windowStage.loadContent('pages/Index', (err) => {
      if (err.code) {
        hilog.error(DOMAIN, TAG, 'Failed to load Index: %{public}s', JSON.stringify(err));
        return;
      }
      if (cachedWin) {
        void this.applyImmersiveWindow(cachedWin, true);
      } else {
        windowStage.getMainWindow((wErr, win) => {
          if (!wErr && win) {
            AppStorage.setOrCreate('mainWindow', win);
            void this.applyImmersiveWindow(win, true);
          }
        });
      }
    });
  }

  onForeground(): void {
    ohosBridge.onResume();
  }

  onBackground(): void {
    ohosBridge.onPause();
  }
}
