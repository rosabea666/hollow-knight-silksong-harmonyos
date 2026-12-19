using System;
using System.Collections.Generic;
using System.IO;
using UnityEngine;

namespace SilksongPatches
{
    public static class Settings
    {
        const string FileName = "game-settings.txt";
        static Dictionary<string, string> _values;

        static Dictionary<string, string> Values
        {
            get
            {
                if (_values != null) return _values;
                _values = new Dictionary<string, string>(StringComparer.Ordinal);
                try
                {
                    string path = SettingsPath;
                    if (File.Exists(path))
                    {
                        foreach (string line in File.ReadAllLines(path))
                        {
                            int eq = line.IndexOf('=');
                            if (eq <= 0) continue;
                            _values[line.Substring(0, eq).Trim()] = line.Substring(eq + 1).Trim();
                        }
                    }
                    else
                    {
                        Debug.Log("[SilksongPatches] no settings at " + path + "; using HarmonyOS defaults");
                    }
                }
                catch (Exception e)
                {
                    Debug.LogError("[SilksongPatches] could not read settings: " + e);
                }
                return _values;
            }
        }

        public static string SettingsPath
        {
            get { return Path.Combine(Application.persistentDataPath, FileName); }
        }

        public static void Reload()
        {
            _values = null;
        }

        public static bool GetBool(string key, bool fallback = false)
        {
            string v;
            if (!Values.TryGetValue(key, out v)) return fallback;
            return v == "true" || v == "1";
        }

        public static string GetString(string key, string fallback = null)
        {
            string v;
            return Values.TryGetValue(key, out v) ? v : fallback;
        }

        public static int GetInt(string key, int fallback = 0)
        {
            string v;
            int parsed;
            if (Values.TryGetValue(key, out v) && int.TryParse(v, out parsed)) return parsed;
            return fallback;
        }

        public static string Describe()
        {
            if (Values.Count == 0) return "(defaults)";
            var parts = new List<string>();
            foreach (var kv in Values) parts.Add(kv.Key + "=" + kv.Value);
            parts.Sort(StringComparer.Ordinal);
            return string.Join(" ", parts.ToArray());
        }
    }
}
