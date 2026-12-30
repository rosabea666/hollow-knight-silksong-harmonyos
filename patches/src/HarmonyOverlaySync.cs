#if UNITY_ANDROID && !UNITY_EDITOR
using System;
using System.IO;
using System.Reflection;
using UnityEngine;
using UnityEngine.InputSystem;

// Clean HarmonyOS runtime sync for F10 ArkUI settings + live save-slot cache refresh + optional FPS HUD.
public class HarmonyOverlaySync : MonoBehaviour
{
    static HarmonyOverlaySync _instance;

    DateTime _lastWriteUtc = DateTime.MinValue;
    DateTime _lastSaveTokenUtc = DateTime.MinValue;
    bool _saveTokenInitialized;
    float _nextPollTime;
    float _nextGameVideoPollTime;
    int _resScale = 100;
    int _fpsCap = 120;
    int _vsync = 0;
    bool _wideAspect = true;
    bool _perfHud = false;
    bool _gsObserved = false;
    int _lastGsFps = 120;
    int _lastGsVsync = 0;
    int _lastWinLong;
    int _lastWinShort;
    bool _hasLastCursor;
    bool _lastCursorVisible;

    [System.Runtime.InteropServices.DllImport("ohand")]
    static extern void ohand_set_cursor_visible(int visible);

    [System.Runtime.InteropServices.DllImport("ohand")]
    static extern void ohand_set_video_settings(int fps, int vsync, int resScale);

    public static void NotifyInGameResolutionScale(int pct)
    {
        if (_instance == null) return;
        int clamped = Mathf.Clamp(pct, 25, 100);
        if (_instance._resScale == clamped) return;
        _instance._resScale = clamped;
        try
        {
            ohand_set_video_settings(_instance._fpsCap, _instance._vsync, clamped);
            Debug.Log($"[HarmonyOverlaySync] In-game resolution synced to overlay: {clamped}%");
        }
        catch (Exception)
        {
        }
    }

    int _frames;
    float _elapsed;
    float _fpsDisplay;
    float _frameMsDisplay;
    GUIStyle _hudStyle;
    GUIStyle _bgStyle;

    public static void Install()
    {
        if (_instance != null) return;
        var go = new GameObject("__HarmonyOverlaySync__");
        DontDestroyOnLoad(go);
        _instance = go.AddComponent<HarmonyOverlaySync>();
    }

    void Awake()
    {
        PollAndApply(force: true);
    }

    void Update()
    {
        bool curVis = Cursor.visible;
        if (!_hasLastCursor || curVis != _lastCursorVisible)
        {
            _hasLastCursor = true;
            _lastCursorVisible = curVis;
            try
            {
                ohand_set_cursor_visible(curVis ? 1 : 0);
            }
            catch (Exception)
            {
            }
        }

        if (_perfHud)
        {
            _frames++;
            _elapsed += Time.unscaledDeltaTime;
            if (_elapsed >= 0.5f)
            {
                _fpsDisplay = _frames / _elapsed;
                _frameMsDisplay = (_elapsed / Mathf.Max(_frames, 1)) * 1000f;
                _frames = 0;
                _elapsed = 0f;
            }
        }

        if (ResolutionMenuOptions.TryWindow(out int wl, out int ws))
        {
            if (wl != _lastWinLong || ws != _lastWinShort)
            {
                bool hadPrev = _lastWinLong > 0 && _lastWinShort > 0;
                _lastWinLong = wl;
                _lastWinShort = ws;
                if (hadPrev)
                {
                    ResolutionConfigurator.SetLiveResolutionScale(_resScale);
                }
            }
        }

        if (Time.unscaledTime >= _nextGameVideoPollTime)
        {
            _nextGameVideoPollTime = Time.unscaledTime + 0.25f;
            PollInGameVideoSettings();
        }

        // Guard against Android libunity.so's default targetFrameRate == -1 -> 30 FPS trap
        // whenever the game re-applies VSync=On / FrameCap=Off across scene loads.
        if (Application.targetFrameRate <= 0)
        {
            Application.targetFrameRate = ResolutionConfigurator.EffectiveTargetFrameRate(_fpsCap, _vsync);
        }

        if (Time.unscaledTime < _nextPollTime) return;
        _nextPollTime = Time.unscaledTime + 0.5f;
        PollAndApply(force: false);
        PollSaveReloadToken();
    }

    void PollInGameVideoSettings()
    {
        try
        {
            var gm = GameManager.instance;
            if (gm == null || gm.gameSettings == null) return;
            var gs = gm.gameSettings;
            int gsFps = (gs.targetFrameRate <= 0) ? -1 : Mathf.Clamp(gs.targetFrameRate, 30, 240);
            int gsVsync = (gs.vSync != 0) ? 1 : 0;

            if (!_gsObserved)
            {
                _gsObserved = true;
                _lastGsFps = gsFps;
                _lastGsVsync = gsVsync;
                // Ensure HarmonyOS HGM & LTPO headroom match the game's loaded settings.
                ApplyGameChoiceToRuntimeAndOhos(gsFps, gsVsync, notifyOverlay: false);
                return;
            }

            if (gsFps != _lastGsFps || gsVsync != _lastGsVsync)
            {
                _lastGsFps = gsFps;
                _lastGsVsync = gsVsync;
                ApplyGameChoiceToRuntimeAndOhos(gsFps, gsVsync, notifyOverlay: true);
            }
        }
        catch (Exception e)
        {
            Debug.LogWarning("[HarmonyOverlaySync] PollInGameVideoSettings error: " + e.Message);
        }
    }

    void ApplyGameChoiceToRuntimeAndOhos(int logicalFps, int vsync, bool notifyOverlay)
    {
        _fpsCap = logicalFps;
        _vsync = vsync;
        int effective = ResolutionConfigurator.EffectiveTargetFrameRate(logicalFps, vsync);
        if (QualitySettings.vSyncCount != vsync) QualitySettings.vSyncCount = vsync;
        if (Application.targetFrameRate != effective) Application.targetFrameRate = effective;
        try
        {
            if (notifyOverlay)
            {
                ohand_set_video_settings(logicalFps, vsync, _resScale);
                Debug.Log($"[HarmonyOverlaySync] In-game video -> OHOS HGM/Overlay: fps={logicalFps} vsync={vsync} (targetFrameRate={effective})");
            }
        }
        catch (Exception)
        {
        }
    }

    void PollSaveReloadToken()
    {
        try
        {
            string tokenPath = Path.Combine(Application.persistentDataPath, "save-reload.token");
            bool exists = File.Exists(tokenPath);
            DateTime mtime = exists ? File.GetLastWriteTimeUtc(tokenPath) : DateTime.MinValue;
            if (!_saveTokenInitialized)
            {
                _saveTokenInitialized = true;
                _lastSaveTokenUtc = mtime;
                return;
            }
            if (!exists || mtime == _lastSaveTokenUtc) return;
            _lastSaveTokenUtc = mtime;
            InvalidateSaveSlotCaches();
        }
        catch (Exception e)
        {
            Debug.LogWarning("[HarmonyOverlaySync] save-reload poll error: " + e.Message);
        }
    }

    static void InvalidateSaveSlotCaches()
    {
        try
        {
            var buttons = Resources.FindObjectsOfTypeAll<UnityEngine.UI.SaveSlotButton>();
            if (buttons == null || buttons.Length == 0)
            {
                Debug.Log("[HarmonyOverlaySync] save-reload token changed (no SaveSlotButton loaded)");
                return;
            }
            var preloadField = typeof(UnityEngine.UI.SaveSlotButton).GetField(
                "preloadOperation", BindingFlags.NonPublic | BindingFlags.Instance);
            var gm = GameManager.instance;
            int cleared = 0;
            for (int i = 0; i < buttons.Length; i++)
            {
                var btn = buttons[i];
                if (btn == null || !btn.gameObject.scene.IsValid()) continue;
                try
                {
                    if (preloadField != null) preloadField.SetValue(btn, null);
                    btn.ClearCache();
                    if (gm != null && btn.gameObject.activeInHierarchy)
                    {
                        btn.Prepare(gm, true, false, true);
                    }
                    cleared++;
                }
                catch (Exception ex)
                {
                    Debug.LogWarning("[HarmonyOverlaySync] SaveSlotButton refresh error: " + ex.Message);
                }
            }
            Debug.Log($"[HarmonyOverlaySync] Invalidated & refreshed {cleared} SaveSlotButton cache(s)");
        }
        catch (Exception e)
        {
            Debug.LogWarning("[HarmonyOverlaySync] InvalidateSaveSlotCaches error: " + e.Message);
        }
    }

    void PollAndApply(bool force)
    {
        try
        {
            string path = SilksongPatches.Settings.SettingsPath;
            bool exists = File.Exists(path);
            DateTime mtime = exists ? File.GetLastWriteTimeUtc(path) : DateTime.MinValue;
            if (!force && mtime == _lastWriteUtc) return;
            _lastWriteUtc = mtime;

            if (!force) SilksongPatches.Settings.Reload();

            int newScale = SilksongPatches.Settings.GetInt("res_scale", 100);
            int newFps = SilksongPatches.Settings.GetInt("fps", 120);
            int newVsync = SilksongPatches.Settings.GetInt("vsync", 0) != 0 ? 1 : 0;
            bool newWide = SilksongPatches.Settings.GetBool("wide_aspect", true);
            bool newHud = SilksongPatches.Settings.GetBool("perf_overlay", false);

            int normFps = (newFps <= 0) ? -1 : Mathf.Clamp(newFps, 30, 240);
            if (normFps > 0) newVsync = 0;

            if (force || normFps != _fpsCap || newVsync != _vsync)
            {
                _fpsCap = normFps;
                _vsync = newVsync;
                _lastGsFps = normFps;
                _lastGsVsync = newVsync;
                ResolutionConfigurator.SetLiveVideoSettings(_fpsCap, _vsync);
            }
            if (force || newWide != _wideAspect)
            {
                _wideAspect = newWide;
                AspectGate.Apply(_wideAspect);
            }
            if (force || newScale != _resScale)
            {
                _resScale = Mathf.Clamp(newScale, 25, 100);
                ResolutionConfigurator.SetLiveResolutionScale(_resScale);
            }
            _perfHud = newHud;
        }
        catch (Exception e)
        {
            Debug.LogWarning("[HarmonyOverlaySync] poll error: " + e.Message);
        }
    }

    void OnGUI()
    {
        if (!_perfHud) return;
        if (_hudStyle == null)
        {
            _hudStyle = new GUIStyle(GUI.skin.label);
            _hudStyle.fontSize = Mathf.Clamp(Screen.height / 42, 16, 36);
            _hudStyle.normal.textColor = new Color(0.92f, 0.96f, 1.0f, 1.0f);
            _hudStyle.padding = new RectOffset(8, 8, 4, 4);

            _bgStyle = new GUIStyle(GUI.skin.box);
        }

        int padCount = Gamepad.all.Count;
        string fpsLabel = (_fpsCap <= 0) ? "Max" : (_fpsCap + "Hz");
        string vsyncLabel = (_vsync != 0) ? " VSync" : "";
        string txt = string.Format("{0:0.0} FPS ({1:0.0} ms) | {2}x{3} ({4}%) | {5}{6} | Pads:{7}",
            _fpsDisplay, _frameMsDisplay, Screen.width, Screen.height, _resScale, fpsLabel, vsyncLabel, padCount);

        float w = _hudStyle.fontSize * 28f;
        float h = _hudStyle.fontSize * 1.8f;
        GUI.Box(new Rect(12f, 12f, w, h), GUIContent.none, _bgStyle);
        GUI.Label(new Rect(12f, 12f, w, h), txt, _hudStyle);
    }
}
#endif
