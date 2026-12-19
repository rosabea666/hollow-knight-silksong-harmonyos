#if UNITY_ANDROID && !UNITY_EDITOR
using System;
using System.Reflection;
using InControl;
using UnityEngine;

public class GamepadCommandAlias : MonoBehaviour
{
    const string Tag = "[GamepadCommandAlias] ";
    const BindingFlags Priv = BindingFlags.NonPublic | BindingFlags.Instance;

    static readonly PropertyInfo ByTargetProperty = typeof(InputDevice).GetProperty("ControlsByTarget", Priv);
    static readonly FieldInfo ByTargetField = typeof(InputDevice).GetField("<ControlsByTarget>k__BackingField", Priv);

    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.AfterSceneLoad)]
    static void Bootstrap()
    {
        var go = new GameObject("GamepadCommandAlias");
        DontDestroyOnLoad(go);
        go.AddComponent<GamepadCommandAlias>();
    }

    void Update()
    {
        if (!InputManager.IsSetup) return;
        InputManager.OnDeviceAttached += Alias;
        InputManager.OnReset += OnInControlReset;
        foreach (InputDevice device in InputManager.Devices) Alias(device);
        enabled = false;
    }

    void OnInControlReset() => enabled = true;

    static void Alias(InputDevice device)
    {
        try
        {
            InputDeviceStyle style = device.DeviceStyle;
            int left = Alias(device, style.LeftCommandControl(), InputControlType.Select);
            int right = Alias(device, style.RightCommandControl(), InputControlType.Start);
            if (left + right > 0)
                Debug.Log(Tag + "'" + device.Name + "' (" + style + "): Select=" + style.LeftCommandControl() + ", Start=" + style.RightCommandControl());
        }
        catch (Exception e)
        {
            Debug.LogWarning(Tag + e);
        }
    }

    static int Alias(InputDevice device, InputControlType source, InputControlType target)
    {
        if (source == target || !device.HasControl(source) || device.HasControl(target)) return 0;
        InputControl[] byTarget = ControlsByTarget(device);
        if (byTarget == null) return 0;
        byTarget[(int)target] = byTarget[(int)source];
        return 1;
    }

    static InputControl[] ControlsByTarget(InputDevice device)
    {
        if (ByTargetProperty != null) return (InputControl[])ByTargetProperty.GetValue(device, null);
        if (ByTargetField != null) return (InputControl[])ByTargetField.GetValue(device);
        return null;
    }
}
#endif
