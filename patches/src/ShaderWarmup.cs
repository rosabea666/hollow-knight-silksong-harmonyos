#if UNITY_ANDROID && !UNITY_EDITOR
using System.Collections;
using UnityEngine;
using UnityEngine.SceneManagement;

public class ShaderWarmup : MonoBehaviour
{
    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.AfterSceneLoad)]
    static void Bootstrap()
    {
        var go = new GameObject("__ShaderWarmup__");
        DontDestroyOnLoad(go);
        go.AddComponent<ShaderWarmup>();
        Debug.Log("[ShaderWarmup] registered");
    }

    void OnEnable() => SceneManager.sceneLoaded += OnSceneLoaded;
    void OnDisable() => SceneManager.sceneLoaded -= OnSceneLoaded;

    void OnSceneLoaded(Scene s, LoadSceneMode m)
    {
        StartCoroutine(WarmAfterFrame(s.name));
    }

    static IEnumerator WarmAfterFrame(string sceneName)
    {
        yield return null;
        var sw = System.Diagnostics.Stopwatch.StartNew();
        Shader.WarmupAllShaders();
        var ms = sw.ElapsedMilliseconds;
        if (ms > 20)
            Debug.Log($"[ShaderWarmup] {sceneName}: WarmupAllShaders {ms}ms");
    }
}
#endif
