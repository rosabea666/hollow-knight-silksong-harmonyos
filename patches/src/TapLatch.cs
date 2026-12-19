#if UNITY_ANDROID && !UNITY_EDITOR
using System;
using System.Collections.Generic;
using System.IO;
using UnityEngine;
using UnityEngine.InputSystem;
using UnityEngine.InputSystem.Controls;
using UnityEngine.InputSystem.LowLevel;

public static class TapLatch
{
    const string Tag = "[TapLatch] ";
    const string OFF_FILE = "tap_latch_off";

    sealed class Button
    {
        public ButtonControl Control;
        public int ClickKey = -1;
        public float HatSign;
        public Button Opposite;
        public bool Physical;
        public bool AtStart;
        public int Changes;
        public bool Forced;
        public bool ForcedTo;
    }

    static readonly Dictionary<int, Button[]> s_Pads = new Dictionary<int, Button[]>();
    static int s_Frame = -1;

    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.BeforeSceneLoad)]
    static void Bootstrap()
    {
        if (File.Exists(Path.Combine(Application.persistentDataPath, OFF_FILE)))
        {
            Debug.Log(Tag + "off");
            return;
        }
        InputSystem.onBeforeUpdate += BeforeUpdate;
        InputSystem.onEvent += (eventPtr, device) => OnEvent(eventPtr, device);
        InputSystem.onAfterUpdate += AfterUpdate;
        Debug.Log(Tag + "on");
    }

    static Button[] Track(Gamepad pad)
    {
        ButtonControl[] controls =
        {
            pad.buttonSouth, pad.buttonEast, pad.buttonWest, pad.buttonNorth,
            pad.leftShoulder, pad.rightShoulder, pad.leftStickButton, pad.rightStickButton,
            pad.startButton, pad.selectButton,
        };
        var buttons = new List<Button>(controls.Length);
        foreach (ButtonControl c in controls)
        {
            if (c == null) continue;
            buttons.Add(new Button { Control = c, Physical = c.isPressed });
        }
        if (TriggerClick.Applies(pad))
        {
            if (pad.leftTrigger != null)
                buttons.Add(new Button { Control = pad.leftTrigger, ClickKey = TriggerClick.LeftKey,
                                         Physical = TriggerClick.IsClickDown(pad, TriggerClick.LeftKey) });
            if (pad.rightTrigger != null)
                buttons.Add(new Button { Control = pad.rightTrigger, ClickKey = TriggerClick.RightKey,
                                         Physical = TriggerClick.IsClickDown(pad, TriggerClick.RightKey) });
        }
        if (pad.dpad != null)
        {
            TrackDpad(buttons, pad.dpad.left, pad.dpad.right);
            TrackDpad(buttons, pad.dpad.up, pad.dpad.down);
        }
        return buttons.ToArray();
    }

    static void TrackDpad(List<Button> buttons, ButtonControl negative, ButtonControl positive)
    {
        if (negative == null || positive == null) return;
        if (negative.stateBlock.sizeInBits == 1 && positive.stateBlock.sizeInBits == 1)
        {
            buttons.Add(new Button { Control = negative, Physical = negative.isPressed });
            buttons.Add(new Button { Control = positive, Physical = positive.isPressed });
            return;
        }
        if (negative.stateBlock.format != InputStateBlock.FormatFloat
            || positive.stateBlock.format != InputStateBlock.FormatFloat
            || negative.stateBlock.byteOffset != positive.stateBlock.byteOffset) return;
        var n = new Button { Control = negative, HatSign = -1f, Physical = negative.isPressed };
        var p = new Button { Control = positive, HatSign = 1f, Physical = positive.isPressed };
        n.Opposite = p;
        p.Opposite = n;
        buttons.Add(n);
        buttons.Add(p);
    }

    static void BeforeUpdate()
    {
        if (InputState.currentUpdateType != InputUpdateType.Dynamic) return;
        if (Time.frameCount == s_Frame) return;
        s_Frame = Time.frameCount;
        try
        {
            var pads = Gamepad.all;
            for (int i = 0; i < pads.Count; i++)
            {
                Gamepad pad = pads[i];
                if (!s_Pads.TryGetValue(pad.deviceId, out Button[] buttons))
                    s_Pads[pad.deviceId] = buttons = Track(pad);

                foreach (Button b in buttons)
                {
                    b.AtStart = b.Forced ? b.ForcedTo : b.Physical;
                    if (b.Forced)
                    {
                        b.Forced = false;
                        Show(b);
                    }
                    b.Changes = 0;
                }
            }
        }
        catch (Exception e)
        {
            Debug.LogWarning(Tag + e);
        }
    }

    static bool Shown(Button b) => b.Forced ? b.ForcedTo : b.Physical;

    static void Show(Button b)
    {
        if (b.Opposite == null)
        {
            Set(b.Control, Shown(b));
            return;
        }
        float hat = Shown(b) ? b.HatSign : Shown(b.Opposite) ? b.Opposite.HatSign : 0f;
        SetFloat(b.Control, hat);
    }

    static void Set(ButtonControl control, bool pressed)
    {
        InputDevice device = control.device;
        using (StateEvent.From(device, out InputEventPtr eventPtr))
        {
            control.WriteValueIntoEvent(pressed ? 1f : 0f, eventPtr);
            InputState.Change(device, eventPtr);
        }
    }

    static unsafe void SetFloat(InputControl control, float value)
    {
        InputDevice device = control.device;
        using (StateEvent.From(device, out InputEventPtr eventPtr))
        {
            StateEvent* e = StateEvent.From(eventPtr);
            byte* state = (byte*)e->state;
            *(float*)(state + (control.stateBlock.byteOffset - device.stateBlock.byteOffset)) = value;
            InputState.Change(device, eventPtr);
        }
    }

    static void OnEvent(InputEventPtr eventPtr, InputDevice device)
    {
        if (!(device is Gamepad)) return;
        if (!eventPtr.IsA<StateEvent>() && !eventPtr.IsA<DeltaStateEvent>()) return;
        if (!s_Pads.TryGetValue(device.deviceId, out Button[] buttons)) return;

        foreach (Button b in buttons)
        {
            bool pressed;
            if (b.ClickKey >= 0)
            {
                if (!TriggerClick.IsClickDown(eventPtr, b.ClickKey, out pressed)) continue;
            }
            else
            {
                if (!b.Control.ReadValueFromEvent(eventPtr, out float value)) continue;
                pressed = b.Control.IsValueConsideredPressed(value);
            }
            if (pressed == b.Physical) continue;
            b.Physical = pressed;
            b.Changes++;
        }
    }

    static void AfterUpdate()
    {
        if (InputState.currentUpdateType != InputUpdateType.Dynamic) return;
        try
        {
            foreach (Button[] buttons in s_Pads.Values)
            {
                foreach (Button b in buttons)
                {
                    if (b.Forced || b.Changes == 0 || b.Physical != b.AtStart) continue;
                    b.Forced = true;
                    b.ForcedTo = !b.AtStart;
                    Show(b);
                }
            }
        }
        catch (Exception e)
        {
            Debug.LogWarning(Tag + e);
        }
    }
}
#endif
