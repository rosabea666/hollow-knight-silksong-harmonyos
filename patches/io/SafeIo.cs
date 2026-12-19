using System;
using System.IO;
using UnityEngine;

public static class SafeIo
{
    static volatile bool _replaceUnusable;
    static volatile bool _forced;
    static volatile bool _forcedKnown;

    static bool Forced
    {
        get
        {
            if (_forcedKnown) return _forced;
            try
            {
                _forced = File.Exists(Path.Combine(Application.persistentDataPath, "force-rename-saves"));
            }
            catch
            {
                _forced = false;
            }
            _forcedKnown = true;
            return _forced;
        }
    }

    public static void Replace(string source, string destination, string backup)
    {
        Replace(source, destination, backup, false);
    }

    public static void Replace(string source, string destination, string backup, bool ignoreMetadataErrors)
    {
        Exception primary = null;

        if (!_replaceUnusable && !Forced)
        {
            try
            {
                File.Replace(source, destination, backup, ignoreMetadataErrors);
                return;
            }
            catch (Exception e)
            {
                primary = e;
                _replaceUnusable = true;
                Debug.LogWarning("[SafeIo] File.Replace unavailable (" + e.GetType().Name + ": " + e.Message + "), using rename fallback.");
            }
        }

        try
        {
            ReplaceByRename(source, destination, backup);
        }
        catch (Exception fallbackFailure)
        {
            if (primary == null) throw;
            Debug.LogError("[SafeIo] Rename fallback also failed: " + fallbackFailure);
            throw primary;
        }
    }

    static void ReplaceByRename(string source, string destination, string backup)
    {
        if (!File.Exists(destination))
        {
            File.Move(source, destination);
            return;
        }

        bool movedAside = false;
        if (backup != null)
        {
            if (File.Exists(backup)) File.Delete(backup);
            File.Move(destination, backup);
            movedAside = true;
        }
        else
        {
            File.Delete(destination);
        }

        try
        {
            File.Move(source, destination);
        }
        catch
        {
            if (movedAside)
            {
                try
                {
                    if (!File.Exists(destination)) File.Move(backup, destination);
                }
                catch (Exception restoreFailure)
                {
                    Debug.LogError("[SafeIo] Failed to restore " + destination + ": " + restoreFailure);
                }
            }
            throw;
        }
    }
}
