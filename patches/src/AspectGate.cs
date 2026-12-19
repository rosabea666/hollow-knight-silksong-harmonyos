#if UNITY_ANDROID && !UNITY_EDITOR
using System;
using System.Reflection;
using UnityEngine;

public static class AspectGate
{
    const string GateTypeName = "SilksongAspectGate";
    const string FloorFieldName = "Floor";
    const string CeilingFieldName = "Ceiling";
    const string SETTING = "wide_aspect";

    const float FLOOR = 1.0f;
    const float CEILING = 3.0f;

    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.BeforeSceneLoad)]
    static void Apply()
    {
        Apply(SilksongPatches.Settings.GetBool(SETTING, true));
    }

    public static void Apply(bool wide)
    {
        try
        {
            Type gate = GateType();
            if (gate == null)
            {
                if (wide) Debug.LogWarning("[AspectGate] on, but " + GateTypeName + " was not woven");
                return;
            }

            // MatePad Edge native display is 3120x2080 (3:2 = 1.50:1), below stock 1.60:1 floor.
            float targetFloor = wide ? FLOOR : 1.60f;
            float targetCeiling = wide ? CEILING : 2.39f;

            bool floor = Set(gate, FloorFieldName, targetFloor);
            bool ceiling = Set(gate, CeilingFieldName, targetCeiling);
            if (!floor && !ceiling)
            {
                Debug.LogWarning("[AspectGate] failed to set fields on " + GateTypeName);
                return;
            }

            float aspect = Screen.width / (float)Mathf.Max(Screen.height, 1);
            Debug.Log($"[AspectGate] wide={wide}; range {targetFloor:0.00} - {targetCeiling:0.00} (screen {Screen.width}x{Screen.height}, {aspect:0.000}:1)");
        }
        catch (Exception e)
        {
            Debug.LogWarning("[AspectGate] keeping current range: " + e.Message);
        }
    }

    static bool Set(Type gate, string fieldName, float value)
    {
        FieldInfo field = gate.GetField(fieldName, BindingFlags.Public | BindingFlags.Static);
        if (field == null) return false;
        field.SetValue(null, value);
        return true;
    }

    static Type GateType()
    {
        Type type = Type.GetType(GateTypeName + ", Assembly-CSharp", false) ?? Type.GetType(GateTypeName, false);
        if (type != null) return type;
        foreach (var assembly in AppDomain.CurrentDomain.GetAssemblies())
        {
            type = assembly.GetType(GateTypeName, false);
            if (type != null) return type;
        }
        return null;
    }
}
#endif
