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
    int _resScale = 100;
    int _fpsCap = 120;
    bool _wideAspect = true;
    bool _perfHud = false;
    int _lastWinLong;
    int _lastWinShort;
    bool _hasLastCursor;
    bool _lastCursorVisible;

    [System.Runtime.InteropServices.DllImport("ohand")]
    static extern void ohand_set_cursor_visible(int visible);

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

        if (Time.unscaledTime < _nextPollTime) return;
        _nextPollTime = Time.unscaledTime + 0.5f;
        PollAndApply(force: false);
        PollSaveReloadToken();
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
            bool newWide = SilksongPatches.Settings.GetBool("wide_aspect", true);
            bool newHud = SilksongPatches.Settings.GetBool("perf_overlay", false);

            if (force || newFps != _fpsCap)
            {
                _fpsCap = (newFps < 90) ? 60 : 120;
                ResolutionConfigurator.SetLiveFrameCap(_fpsCap);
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
        string txt = string.Format("{0:0.0} FPS ({1:0.0} ms) | {2}x{3} ({4}%) | {5}Hz | Pads:{6}",
            _fpsDisplay, _frameMsDisplay, Screen.width, Screen.height, _resScale, _fpsCap, padCount);

        float w = _hudStyle.fontSize * 28f;
        float h = _hudStyle.fontSize * 1.8f;
        GUI.Box(new Rect(12f, 12f, w, h), GUIContent.none, _bgStyle);
        GUI.Label(new Rect(12f, 12f, w, h), txt, _hudStyle);
    }
}
#endif
