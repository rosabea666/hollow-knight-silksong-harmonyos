#if UNITY_ANDROID && !UNITY_EDITOR
using UnityEngine;

public static class ResolutionConfigurator
{
    const string PREF_FRAME_CAP = "VidTFR";
    const string PREF_VSYNC = "VidVSync";

    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.BeforeSceneLoad)]
    static void Apply()
    {
        ApplyFrameRate();
        PinLandscape();
        RestoreChosenResolution();
        HarmonyOverlaySync.Install();
    }

    static void PinLandscape()
    {
        try
        {
            Screen.autorotateToPortrait = false;
            Screen.autorotateToPortraitUpsideDown = false;
            Screen.autorotateToLandscapeLeft = true;
            Screen.autorotateToLandscapeRight = true;
            Screen.orientation = ScreenOrientation.AutoRotation;
            Debug.Log("[ResolutionConfigurator] orientation pinned to landscape");
        }
        catch (System.Exception ex)
        {
            Debug.LogWarning("[ResolutionConfigurator] couldn't pin orientation: " + ex.Message);
        }
    }

    static int LargestAcceptedCap()
    {
        int max = 0;
        foreach (var r in Screen.resolutions)
        {
            int hz = (int)Mathf.Round((float)r.refreshRateRatio.value);
            if (hz > max) max = hz;
        }
        if (max <= 0) max = (int)Mathf.Round((float)Screen.currentResolution.refreshRateRatio.value);
        if (max <= 0) max = 120;
        return max > 120 ? max : 120;
    }

    [System.Runtime.InteropServices.DllImport("ohand")]
    static extern int ohand_get_display_refresh_rate();

    public static int EffectiveTargetFrameRate(int logicalCap, int vsync)
    {
        // CRITICAL: On Android libunity.so, Application.targetFrameRate = -1 defaults to
        // 30 FPS (and QualitySettings.vSyncCount is ignored on mobile)! Never pass -1.
        // Always set Unity's targetFrameRate to the device's native max refresh rate
        // (e.g. 120Hz) so VSync ON / Uncapped run at full panel refresh rate, while
        // numeric caps (30/60/90Hz) are paced accurately by native HGM + unity_main_loop.
        int maxHz = 120;
        try
        {
            int reported = ohand_get_display_refresh_rate();
            if (reported >= 30 && reported <= 240) maxHz = reported;
        }
        catch (System.Exception)
        {
        }
        if (vsync != 0 || logicalCap <= 0)
        {
            return maxHz;
        }
        return Mathf.Clamp(maxHz, 60, 240);
    }

    static void ApplyFrameRate()
    {
        try
        {
            int cap = SilksongPatches.Settings.GetInt("fps", 0);
            int vsync = SilksongPatches.Settings.GetInt("vsync", -1);
            int stored = PlayerPrefs.GetInt(PREF_FRAME_CAP, -999);
            int storedVsync = PlayerPrefs.GetInt(PREF_VSYNC, 0);

            int target;
            if (cap != 0)
            {
                target = (cap < 0) ? -1 : Mathf.Clamp(cap, 30, 240);
            }
            else if (stored != -999)
            {
                target = (stored <= 0) ? -1 : Mathf.Clamp(stored, 30, 240);
            }
            else
            {
                target = LargestAcceptedCap();
            }

            int effVsync = (vsync >= 0) ? (vsync != 0 ? 1 : 0) : (storedVsync != 0 ? 1 : 0);
            if (target > 0) effVsync = 0;

            if (stored != target)
            {
                PlayerPrefs.SetInt(PREF_FRAME_CAP, target);
                Debug.Log($"[ResolutionConfigurator] frame cap {stored} -> {target}");
            }
            if (storedVsync != effVsync)
            {
                PlayerPrefs.SetInt(PREF_VSYNC, effVsync);
            }
            PlayerPrefs.Save();

            int effective = EffectiveTargetFrameRate(target, effVsync);
            QualitySettings.vSyncCount = effVsync;
            Application.targetFrameRate = effective;
        }
        catch (System.Exception ex)
        {
            Debug.LogWarning("[ResolutionConfigurator] couldn't set frame rate: " + ex.Message);
        }
    }

    public static void SetLiveVideoSettings(int fps, int vsync)
    {
        try
        {
            int target = (fps <= 0) ? -1 : Mathf.Clamp(fps, 30, 240);
            int effVsync = (vsync != 0) ? 1 : 0;
            if (target > 0) effVsync = 0;

            int effective = EffectiveTargetFrameRate(target, effVsync);
            QualitySettings.vSyncCount = effVsync;
            Application.targetFrameRate = effective;

            PlayerPrefs.SetInt(PREF_FRAME_CAP, target);
            PlayerPrefs.SetInt(PREF_VSYNC, effVsync);
            PlayerPrefs.Save();

            var gm = GameManager.instance;
            if (gm != null && gm.gameSettings != null)
            {
                gm.gameSettings.targetFrameRate = target;
                gm.gameSettings.vSync = effVsync;
            }

            // Refresh open in-game Video Menu widgets if currently visible.
            var frameCaps = Resources.FindObjectsOfTypeAll<UnityEngine.UI.MenuFrameCapSetting>();
            for (int i = 0; i < frameCaps.Length; i++)
            {
                if (frameCaps[i] != null && frameCaps[i].gameObject.scene.IsValid() && frameCaps[i].isActiveAndEnabled)
                {
                    frameCaps[i].RefreshValueFromGameSettings();
                }
            }
            var ui = UIManager.instance;
            if (ui != null && ui.vsyncOption != null && ui.vsyncOption.isActiveAndEnabled)
            {
                ui.vsyncOption.RefreshValueFromGameSettings();
            }

            Debug.Log($"[ResolutionConfigurator] live video -> fps={target} vsync={effVsync} (targetFrameRate={effective})");
        }
        catch (System.Exception ex)
        {
            Debug.LogWarning("[ResolutionConfigurator] live video error: " + ex.Message);
        }
    }

    public static void SetLiveFrameCap(int fps)
    {
        SetLiveVideoSettings(fps, 0);
    }

    public static void SetLiveResolutionScale(int percent)
    {
        try
        {
            int pct = Mathf.Clamp(percent, 25, 100);
            if (!ResolutionMenuOptions.TryWindow(out int winLong, out int winShort))
                return;
            int targetShort = (pct >= 100) ? winShort : Mathf.Max(240, (Mathf.RoundToInt(winShort * (pct / 100f)) / 2) * 2);
            targetShort = Mathf.Min(targetShort, winShort);
            int longSide = ResolutionMenuOptions.WidthFor(winLong, winShort, targetShort);
            // Remember 0 when at 100% so ResolutionGuard tracks live window resizes automatically.
            ResolutionChoice.Remember((pct >= 100) ? 0 : targetShort);
            if (Screen.width != longSide || Screen.height != targetShort)
            {
                Debug.Log($"[ResolutionConfigurator] live res_scale={pct}% -> {longSide}x{targetShort} (window {winLong}x{winShort})");
                Screen.SetResolution(longSide, targetShort, true);
            }
        }
        catch (System.Exception ex)
        {
            Debug.LogWarning("[ResolutionConfigurator] live res_scale error: " + ex.Message);
        }
    }

    static void RestoreChosenResolution()
    {
        try
        {
            ResolutionGuard.Install();
            ResolutionMenuOptions.Install();

            int resScale = SilksongPatches.Settings.GetInt("res_scale", 100);
            if (resScale >= 100 || resScale <= 0)
            {
                ResolutionChoice.Remember(0);
                Debug.Log($"[ResolutionConfigurator] native window size {Screen.width}x{Screen.height} (res_scale=100%)");
                return;
            }
            int chosen = ResolutionChoice.ShortSide;
            if (resScale > 0 && resScale < 100 && ResolutionMenuOptions.TryWindow(out int wl0, out int ws0))
            {
                chosen = Mathf.Max(240, (Mathf.RoundToInt(ws0 * (resScale / 100f)) / 2) * 2);
                ResolutionChoice.Remember(chosen);
            }
            if (chosen <= 0)
            {
                Debug.Log($"[ResolutionConfigurator] native window size {Screen.width}x{Screen.height}");
                return;
            }

            if (!ResolutionMenuOptions.TryWindow(out int winLong, out int winShort))
                return;

            int shortSide = Mathf.Min(chosen, winShort);
            int longSide = ResolutionMenuOptions.WidthFor(winLong, winShort, shortSide);
            if (longSide == Screen.width && shortSide == Screen.height) return;

            Screen.SetResolution(longSide, shortSide, true);
            Debug.Log($"[ResolutionConfigurator] restoring {longSide}x{shortSide}");
        }
        catch (System.Exception ex)
        {
            Debug.LogWarning("[ResolutionConfigurator] couldn't restore resolution: " + ex.Message);
        }
    }
}

static class ResolutionChoice
{
    const string Pref = "SilksongOhosResShort";
    const int Floor = 240;
    static int _shortSide = -1;

    public static int ShortSide
    {
        get
        {
            if (_shortSide < 0)
            {
                try { _shortSide = PlayerPrefs.GetInt(Pref, 0); }
                catch { _shortSide = 0; }
            }
            return _shortSide;
        }
    }

    public static void Remember(int shortSide)
    {
        if ((shortSide != 0 && shortSide < Floor) || shortSide == ShortSide) return;
        _shortSide = shortSide;
        try
        {
            PlayerPrefs.SetInt(Pref, shortSide);
            PlayerPrefs.Save();
        }
        catch (System.Exception e)
        {
            Debug.LogWarning("[ResolutionChoice] couldn't store resolution: " + e.Message);
        }
    }
}

static class AndroidWindow
{
    static bool _dead;
    static int _sdk = -1;

    public static bool TrySize(out int width, out int height)
    {
        width = 0;
        height = 0;
        if (_dead) return false;

        try
        {
            using (var player = new AndroidJavaClass("com.unity3d.player.UnityPlayer"))
            using (var activity = player.GetStatic<AndroidJavaObject>("currentActivity"))
            {
                if (activity == null) return false;
                if (Sdk() >= 30 && FromMetrics(activity, out width, out height)) return true;
                if (FromDisplay(activity, out width, out height)) return true;
            }
        }
        catch (System.Exception e)
        {
            _dead = true;
            Debug.LogWarning("[AndroidWindow] falling back to Screen size: " + e.Message);
        }

        width = 0;
        height = 0;
        return false;
    }

    static int Sdk()
    {
        if (_sdk >= 0) return _sdk;
        try
        {
            using (var version = new AndroidJavaClass("android.os.Build$VERSION"))
                _sdk = version.GetStatic<int>("SDK_INT");
        }
        catch { _sdk = 0; }
        return _sdk;
    }

    static bool FromMetrics(AndroidJavaObject activity, out int width, out int height)
    {
        width = 0;
        height = 0;
        using (var wm = activity.Call<AndroidJavaObject>("getWindowManager"))
        {
            if (wm == null) return false;
            using (var metrics = wm.Call<AndroidJavaObject>("getCurrentWindowMetrics"))
            {
                if (metrics == null) return false;
                using (var bounds = metrics.Call<AndroidJavaObject>("getBounds"))
                {
                    if (bounds == null) return false;
                    width = bounds.Call<int>("width");
                    height = bounds.Call<int>("height");
                }
            }
        }
        return width > 0 && height > 0;
    }

    static bool FromDisplay(AndroidJavaObject activity, out int width, out int height)
    {
        width = 0;
        height = 0;
        using (var wm = activity.Call<AndroidJavaObject>("getWindowManager"))
        {
            if (wm == null) return false;
            using (var display = wm.Call<AndroidJavaObject>("getDefaultDisplay"))
            {
                if (display == null) return false;
                using (var point = new AndroidJavaObject("android.graphics.Point"))
                {
                    display.Call("getRealSize", point);
                    width = point.Get<int>("x");
                    height = point.Get<int>("y");
                }
            }
        }
        return width > 0 && height > 0;
    }
}

public class ResolutionMenuOptions : MonoBehaviour
{
    const float CHECK_SECONDS = 0.25f;
    static readonly int[] ShortSides = { 1440, 1200, 1080, 900, 810, 720, 600, 540 };
    const int MaxEntries = 12;

    static ResolutionMenuOptions _instance;
    static System.Reflection.FieldInfo _field;
    static bool _lookedUp;
    static bool _warned;
    static float _lastOpen = -9999f;

    float _next;
    UnityEngine.UI.MenuResolutionSetting _opt;

    public static bool PlayerIsChoosing(float graceSeconds)
        => Time.unscaledTime - _lastOpen <= graceSeconds;

    public static void Install()
    {
        if (_instance != null) return;
        var go = new GameObject("__ResolutionMenuOptions__");
        DontDestroyOnLoad(go);
        _instance = go.AddComponent<ResolutionMenuOptions>();
    }

    void Update()
    {
        if (Time.unscaledTime < _next) return;
        _next = Time.unscaledTime + CHECK_SECONDS;

        try
        {
            if (_opt == null)
            {
                var found = Resources.FindObjectsOfTypeAll<UnityEngine.UI.MenuResolutionSetting>();
                for (int i = 0; i < found.Length; i++)
                {
                    if (found[i] == null || !found[i].gameObject.scene.IsValid()) continue;
                    _opt = found[i];
                    break;
                }
            }
            var opt = _opt;
            if (opt == null || !opt.isActiveAndEnabled) return;
            _lastOpen = Time.unscaledTime;

            var field = Field();
            if (field == null) return;

            var wanted = BuildList(opt.currentRes);
            if (wanted == null || wanted.Length == 0) return;
            if (Same(field.GetValue(opt) as Resolution[], wanted)) return;

            field.SetValue(opt, wanted);
            opt.RefreshCurrentIndex();
            opt.PushUpdateOptionList();
            opt.SetOptionTo(opt.selectedOptionIndex);
        }
        catch (System.Exception e)
        {
            if (_warned) return;
            _warned = true;
            Debug.LogWarning("[ResolutionMenuOptions] leaving stock list: " + e.Message);
        }
    }

    static bool Same(Resolution[] a, Resolution[] b)
    {
        if (a == null || b == null || a.Length != b.Length) return false;
        for (int i = 0; i < a.Length; i++)
            if (a[i].width != b[i].width || a[i].height != b[i].height) return false;
        return true;
    }

    static System.Reflection.FieldInfo Field()
    {
        if (_lookedUp) return _field;
        _lookedUp = true;
        _field = typeof(UnityEngine.UI.MenuResolutionSetting).GetField(
            "availableResolutions",
            System.Reflection.BindingFlags.NonPublic | System.Reflection.BindingFlags.Instance);
        return _field;
    }

    public static bool TryWindow(out int longSide, out int shortSide)
    {
        if (AndroidWindow.TrySize(out int ww, out int wh))
        {
            longSide = Mathf.Max(ww, wh);
            shortSide = Mathf.Min(ww, wh);
            return longSide > 0 && shortSide > 0;
        }

        longSide = 0;
        shortSide = 0;
        foreach (var m in Screen.resolutions)
        {
            int lo = Mathf.Max(m.width, m.height);
            int sh = Mathf.Min(m.width, m.height);
            if (lo > longSide) { longSide = lo; shortSide = sh; }
        }
        var c = Screen.currentResolution;
        int clo = Mathf.Max(c.width, c.height), csh = Mathf.Min(c.width, c.height);
        if (clo > longSide) { longSide = clo; shortSide = csh; }
        return longSide > 0 && shortSide > 0;
    }

    public static int WidthFor(int longSide, int shortSide, int targetShort)
    {
        int w = Mathf.RoundToInt((float)longSide * targetShort / Mathf.Max(shortSide, 1));
        if ((w & 1) != 0) w++;
        return w;
    }

    static Resolution[] BuildList(Resolution current)
    {
        if (!TryWindow(out int winLong, out int winShort)) return null;
        var sizes = new System.Collections.Generic.List<Resolution>();
        AddSize(sizes, winLong, winShort, current);
        AddSize(sizes, Screen.width, Screen.height, current);

        for (int i = 0; i < ShortSides.Length; i++)
        {
            int target = ShortSides[i];
            if (target >= winShort) continue;
            int w = WidthFor(winLong, winShort, target);
            if (TooClose(sizes, w, target)) continue;
            AddSize(sizes, w, target, current);
        }
        sizes.Sort((a, b) => (b.width * b.height).CompareTo(a.width * a.height));
        if (sizes.Count > MaxEntries) sizes.RemoveRange(MaxEntries, sizes.Count - MaxEntries);
        return sizes.ToArray();
    }

    static bool TooClose(System.Collections.Generic.List<Resolution> list, int width, int height)
    {
        const float Tolerance = 0.03f;
        for (int i = 0; i < list.Count; i++)
        {
            float dw = Mathf.Abs(list[i].width - width) / (float)Mathf.Max(list[i].width, 1);
            float dh = Mathf.Abs(list[i].height - height) / (float)Mathf.Max(list[i].height, 1);
            if (dw < Tolerance && dh < Tolerance) return true;
        }
        return false;
    }

    static void AddSize(System.Collections.Generic.List<Resolution> into, int width, int height, Resolution current)
    {
        if (width <= 0 || height <= 0) return;
        int w = Mathf.Max(width, height), h = Mathf.Min(width, height);
        for (int i = 0; i < into.Count; i++)
            if (into[i].width == w && into[i].height == h) return;
        into.Add(new Resolution { width = w, height = h, refreshRateRatio = current.refreshRateRatio });
    }
}

public class ResolutionGuard : MonoBehaviour
{
    const float CHECK_SECONDS = 0.5f;
    const float TOLERANCE = 0.02f;
    const float MENU_GRACE_SECONDS = 30f;
    const int MAX_ATTEMPTS = 3;
    const float RETRY_SECONDS = 2f;

    static ResolutionGuard _instance;
    float _next;
    bool _reported;
    int _forLong, _forShort, _forTarget;
    int _attempts;
    float _lastAttempt;
    bool _gaveUp;
    int _settledShort;

    public static void Install()
    {
        if (_instance != null) return;
        var go = new GameObject("__ResolutionGuard__");
        DontDestroyOnLoad(go);
        _instance = go.AddComponent<ResolutionGuard>();
    }

    void Update()
    {
        if (Time.unscaledTime < _next) return;
        _next = Time.unscaledTime + CHECK_SECONDS;

        if (!ResolutionMenuOptions.TryWindow(out int winLong, out int winShort)) return;

        if (!_reported)
        {
            _reported = true;
            Debug.Log($"[ResolutionGuard] window={winLong}x{winShort} render={Screen.width}x{Screen.height}");
        }

        int haveLong = Mathf.Max(Screen.width, Screen.height);
        int haveShort = Mathf.Max(Mathf.Min(Screen.width, Screen.height), 1);
        bool portrait = Screen.height > Screen.width;
        bool theirs = !portrait && ResolutionMenuOptions.PlayerIsChoosing(MENU_GRACE_SECONDS);

        if (theirs)
        {
            if (haveShort == _settledShort)
            {
                int prev = ResolutionChoice.ShortSide;
                ResolutionChoice.Remember(haveShort);
                if (prev != haveShort && winShort > 0)
                {
                    int pct = Mathf.Clamp(Mathf.RoundToInt(haveShort * 100f / winShort), 25, 100);
                    HarmonyOverlaySync.NotifyInGameResolutionScale(pct);
                }
            }
            _settledShort = haveShort;
        }
        else
        {
            _settledShort = 0;
        }

        int chosen = ResolutionChoice.ShortSide;
        int wanted = theirs ? haveShort : (chosen <= 0 ? winShort : chosen);
        int target = Mathf.Min(wanted, winShort);
        int longSide = ResolutionMenuOptions.WidthFor(winLong, winShort, target);

        float want = winLong / (float)winShort;
        float have = haveLong / (float)haveShort;
        bool wrongShape = Mathf.Abs(want - have) / want > TOLERANCE;

        if (!portrait && !wrongShape && haveShort == target)
        {
            _attempts = 0;
            _gaveUp = false;
            return;
        }

        if (winLong != _forLong || winShort != _forShort || target != _forTarget)
        {
            _forLong = winLong;
            _forShort = winShort;
            _forTarget = target;
            _attempts = 0;
            _gaveUp = false;
        }

        if (_attempts >= MAX_ATTEMPTS)
        {
            if (!_gaveUp)
            {
                _gaveUp = true;
                Debug.LogWarning($"[ResolutionGuard] {longSide}x{target} did not stick after {MAX_ATTEMPTS} tries");
            }
            return;
        }
        if (Time.unscaledTime - _lastAttempt < RETRY_SECONDS) return;

        _attempts++;
        _lastAttempt = Time.unscaledTime;
        Debug.Log($"[ResolutionGuard] Adjusting {Screen.width}x{Screen.height} -> {longSide}x{target} (window {winLong}x{winShort})");
        Screen.SetResolution(longSide, target, true);
    }
}

// FrameCapHolder kept as a no-op compatibility stub; HarmonyOverlaySync now
// handles bidirectional sync between the in-game Video Menu, F10 overlay, and HGM.
public class FrameCapHolder : MonoBehaviour
{
    public static void Install(int cap) { }
}
#endif
