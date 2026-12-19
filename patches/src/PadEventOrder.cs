#if UNITY_ANDROID && !UNITY_EDITOR
using System;
using UnityEngine;
using UnityEngine.InputSystem;
using UnityEngine.InputSystem.LowLevel;
using UnityEngine.InputSystem.Utilities;

public static class PadEventOrder
{
    const string Tag = "[PadEventOrder] ";
    static readonly FourCC s_Format = new FourCC('A', 'G', 'C', ' ');

    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.BeforeSceneLoad)]
    static void Bootstrap()
    {
        InputSystem.onEvent += (eventPtr, device) => OnEvent(eventPtr, device);
        Debug.Log(Tag + "on");
    }

    static unsafe void OnEvent(InputEventPtr eventPtr, InputDevice device)
    {
        if (device.stateBlock.format != s_Format || eventPtr.handled) return;
        if (!eventPtr.IsA<StateEvent>() || StateEvent.From(eventPtr)->stateFormat != s_Format) return;
        double last = device.lastUpdateTime;
        double time = eventPtr.time;
        if (time >= last) return;
        try
        {
            TriggerClick.Rewrite(eventPtr, device);
            InputState.Change(device, eventPtr);
            eventPtr.handled = true;
        }
        catch (Exception e)
        {
            Debug.LogWarning(Tag + e);
        }
    }
}
#endif
