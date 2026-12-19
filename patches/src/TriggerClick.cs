#if UNITY_ANDROID && !UNITY_EDITOR
using System;
using UnityEngine;
using UnityEngine.InputSystem;
using UnityEngine.InputSystem.Controls;
using UnityEngine.InputSystem.LowLevel;
using UnityEngine.InputSystem.Utilities;

public static class TriggerClick
{
    const string Tag = "[TriggerClick] ";
    public const int LeftKey = 104;
    public const int RightKey = 105;

    static readonly FourCC s_Format = new FourCC('A', 'G', 'C', ' ');

    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.BeforeSceneLoad)]
    static void Bootstrap()
    {
        InputSystem.onEvent += (eventPtr, device) => OnEvent(eventPtr, device);
        Debug.Log(Tag + "on");
    }

    public static bool Applies(InputDevice device)
        => device is Gamepad && device.stateBlock.format == s_Format;

    static void OnEvent(InputEventPtr eventPtr, InputDevice device)
    {
        if (!Applies(device)) return;
        try { Rewrite(eventPtr, device); }
        catch (Exception e) { Debug.LogWarning(Tag + e); }
    }

    public static void Rewrite(InputEventPtr eventPtr, InputDevice device)
    {
        if (!Applies(device)) return;
        var pad = (Gamepad)device;
        if (IsClickDown(eventPtr, LeftKey, out bool l) && l) Pull(pad.leftTrigger, eventPtr);
        if (IsClickDown(eventPtr, RightKey, out bool r) && r) Pull(pad.rightTrigger, eventPtr);
    }

    static void Pull(ButtonControl trigger, InputEventPtr eventPtr)
    {
        if (trigger == null) return;
        if (trigger.ReadValueFromEvent(eventPtr, out float value) && value >= 1f) return;
        trigger.WriteValueIntoEvent(1f, eventPtr);
    }

    public static unsafe bool IsClickDown(InputEventPtr eventPtr, int key, out bool down)
    {
        down = false;
        byte* state;
        uint offset, size;
        if (eventPtr.IsA<StateEvent>())
        {
            StateEvent* e = StateEvent.From(eventPtr);
            if (e->stateFormat != s_Format) return false;
            state = (byte*)e->state;
            offset = 0;
            size = e->stateSizeInBytes;
        }
        else if (eventPtr.IsA<DeltaStateEvent>())
        {
            DeltaStateEvent* e = DeltaStateEvent.From(eventPtr);
            if (e->stateFormat != s_Format) return false;
            state = (byte*)e->deltaState;
            offset = e->stateOffset;
            size = e->deltaStateSizeInBytes;
        }
        else return false;

        uint at = (uint)key / 8;
        if (at < offset || at >= offset + size) return false;
        down = (state[at - offset] & (1 << (key % 8))) != 0;
        return true;
    }

    public static bool IsClickDown(InputDevice device, int key)
    {
        using (StateEvent.From(device, out InputEventPtr eventPtr))
            return IsClickDown(eventPtr, key, out bool down) && down;
    }
}
#endif
