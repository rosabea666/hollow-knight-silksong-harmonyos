#if UNITY_ANDROID && !UNITY_EDITOR
using UnityEngine;

public class IntroSkipper : MonoBehaviour
{
    const string KEY_SKIP_INTRO = "skip_intro";
    static readonly int LoadingIconHash = Animator.StringToHash("LoadingIcon");
    const float FastForwardSpeed = 10f;
    const float MaxWaitSeconds = 30f;

    bool _engaged;
    float _bootTime;

    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.AfterSceneLoad)]
    static void Boot()
    {
        if (!SilksongPatches.Settings.GetBool(KEY_SKIP_INTRO, false))
        {
            Debug.Log("[IntroSkip] disabled (skip_intro off)");
            return;
        }
        var go = new GameObject("__IntroSkipper__");
        DontDestroyOnLoad(go);
        go.AddComponent<IntroSkipper>();
        Debug.Log("[IntroSkip] enabled");
    }

    void Awake() => _bootTime = Time.realtimeSinceStartup;

    void Update()
    {
        var sm = Object.FindAnyObjectByType<StartManager>();
        if (sm == null)
        {
            if (_engaged || Time.realtimeSinceStartup - _bootTime > MaxWaitSeconds)
            {
                if (!_engaged) Debug.Log("[IntroSkip] StartManager timeout; standing down");
                Destroy(gameObject);
            }
            return;
        }

        var anim = sm.startManagerAnimator;
        if (anim == null) return;

        if (!_engaged)
        {
            _engaged = true;
            Debug.Log("[IntroSkip] StartManager found -> LoadingIcon");
        }

        if (anim.GetCurrentAnimatorStateInfo(0).shortNameHash == LoadingIconHash)
        {
            if (!Mathf.Approximately(anim.speed, 1f)) anim.speed = 1f;
            return;
        }

        anim.Play(LoadingIconHash, 0, 0f);
        anim.speed = FastForwardSpeed;
    }
}
#endif
