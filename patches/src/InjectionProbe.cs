using UnityEngine;

namespace SilksongPatches
{
    public static class InjectionProbe
    {
        const string Tag = "[SilksongPatches] probe: ";

        [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.SubsystemRegistration)]
        public static void SubsystemRegistration()
        {
            Debug.Log(Tag + "SubsystemRegistration");
        }

        [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.AfterAssembliesLoaded)]
        public static void AfterAssembliesLoaded()
        {
            Debug.Log(Tag + "AfterAssembliesLoaded");
        }

        [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.BeforeSplashScreen)]
        public static void BeforeSplashScreen()
        {
            Debug.Log(Tag + "BeforeSplashScreen");
        }

        [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.BeforeSceneLoad)]
        public static void BeforeSceneLoad()
        {
            Debug.Log(Tag + "BeforeSceneLoad persistentDataPath=" + Application.persistentDataPath);
        }

        [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.AfterSceneLoad)]
        public static void AfterSceneLoad()
        {
            Debug.Log(Tag + "AfterSceneLoad -- injection works");
            Debug.Log(Tag + "settings: " + Settings.Describe());
        }
    }
}
