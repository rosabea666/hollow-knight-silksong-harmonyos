import { UIAbility, Want, AbilityConstant } from '@kit.AbilityKit';
import { deviceInfo } from '@kit.BasicServicesKit';
import { window } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';
import ohosBridge from 'libohos_bridge.so';
import { checkAssetsStatus, registerVfsPacks } from '../utils/AssetDownloader';

const DOMAIN = 0xD001100;
const TAG = 'OHOSBridge';

export default class GameAbility extends UIAbility {
  onCreate(want: Want, launchParam: AbilityConstant.LaunchParam): void {
    hilog.info(DOMAIN, TAG, 'GameAbility onCreate (resDir=%{public}s, filesDir=%{public}s, cacheDir=%{public}s)',
      this.context.resourceDir, this.context.filesDir, this.context.cacheDir);
    AppStorage.setOrCreate('filesDir', this.context.filesDir);
    AppStorage.setOrCreate('resourceDir', this.context.resourceDir);
    AppStorage.setOrCreate('cacheDir', this.context.cacheDir);
    ohosBridge.setSandboxPaths(this.context.resourceDir, this.context.filesDir);

    // If remote assets are already extracted and match the baked manifest,
    // pre-register VFS immediately for zero-latency offline launch.
    // Otherwise, Index.ets displays the launcher UI and calls registerVfsPacks()
    // right before mounting the game XComponent.
    const status = checkAssetsStatus(this.context.resourceDir, this.context.filesDir, this.context.cacheDir, false);
    if (status.ready) {
      registerVfsPacks(this.context.filesDir);
    } else {
      hilog.info(DOMAIN, TAG, 'Assets pending (%{public}d/%{public}d installed); deferring VFS mount to Launcher UI',
        status.installedCount, status.totalCount);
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
