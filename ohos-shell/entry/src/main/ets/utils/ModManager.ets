import { common } from '@kit.AbilityKit';
import { BusinessError, zlib } from '@kit.BasicServicesKit';
import { fileIo as fs, picker } from '@kit.CoreFileKit';
import { formatTimestamp } from './SaveManager';

export interface ModItem {
  id: string;
  name: string;
  enabled: boolean;
  fileCount: number;
  addedAt: string;
}

export interface ModsConfig {
  version: number;
  mods: Array<ModItem>;
}

export interface ModOpResult {
  ok: boolean;
  cancelled: boolean;
  item: ModItem | null;
  detail: string;
}

export interface CompiledModItem {
  kind: 'bepinex' | 'csharp';
  assembly: string;
  file: string;
  name: string;
  version: string;
  guid: string;
  status: string;
  patched: number;
  issues: Array<string>;
  enabled: boolean;
}

interface RawCompiledBepInExEntry {
  assembly?: string;
  file?: string;
  name?: string;
  version?: string;
  guid?: string;
  status?: string;
  patched?: number;
  issues?: Array<string>;
}

interface RawCompiledModsManifest {
  version?: number;
  bepinex?: Array<RawCompiledBepInExEntry>;
  csharp?: Array<string>;
}

const COPY_CHUNK_BYTES = 256 * 1024;

function ensureDir(dirPath: string): void {
  if (!fs.accessSync(dirPath)) {
    fs.mkdirSync(dirPath, true);
  }
}

function removeRecursive(targetPath: string): void {
  if (!fs.accessSync(targetPath)) {
    return;
  }
  const st = fs.statSync(targetPath);
  if (st.isDirectory()) {
    const names = fs.listFileSync(targetPath);
    for (let i = 0; i < names.length; i++) {
      removeRecursive(`${targetPath}/${names[i]}`);
    }
    fs.rmdirSync(targetPath);
  } else {
    fs.unlinkSync(targetPath);
  }
}

function copyFileFdToFd(srcFd: number, dstFd: number): void {
  const buf = new ArrayBuffer(COPY_CHUNK_BYTES);
  while (true) {
    const n = fs.readSync(srcFd, buf);
    if (n <= 0) {
      break;
    }
    fs.writeSync(dstFd, buf, { length: n });
  }
}

function copyUriToPath(srcUri: string, dstPath: string): void {
  const src = fs.openSync(srcUri, fs.OpenMode.READ_ONLY);
  try {
    const dst = fs.openSync(dstPath, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
    try {
      copyFileFdToFd(src.fd, dst.fd);
    } finally {
      fs.closeSync(dst.fd);
    }
  } finally {
    fs.closeSync(src.fd);
  }
}

function copyFilePath(srcPath: string, dstPath: string): void {
  const src = fs.openSync(srcPath, fs.OpenMode.READ_ONLY);
  try {
    const dst = fs.openSync(dstPath, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
    try {
      copyFileFdToFd(src.fd, dst.fd);
    } finally {
      fs.closeSync(dst.fd);
    }
  } finally {
    fs.closeSync(src.fd);
  }
}

function copyDirRecursive(srcDir: string, dstDir: string): number {
  if (!fs.accessSync(srcDir)) {
    return 0;
  }
  ensureDir(dstDir);
  let count = 0;
  const names = fs.listFileSync(srcDir);
  for (let i = 0; i < names.length; i++) {
    const name = names[i];
    const srcPath = `${srcDir}/${name}`;
    const dstPath = `${dstDir}/${name}`;
    const st = fs.statSync(srcPath);
    if (st.isDirectory()) {
      count += copyDirRecursive(srcPath, dstPath);
    } else {
      copyFilePath(srcPath, dstPath);
      count++;
    }
  }
  return count;
}

function countFilesRecursive(dirPath: string): number {
  if (!fs.accessSync(dirPath)) {
    return 0;
  }
  let count = 0;
  const names = fs.listFileSync(dirPath);
  for (let i = 0; i < names.length; i++) {
    const p = `${dirPath}/${names[i]}`;
    if (fs.statSync(p).isDirectory()) {
      count += countFilesRecursive(p);
    } else {
      count++;
    }
  }
  return count;
}

function writeTextAtomic(targetPath: string, content: string): void {
  const tmpPath = `${targetPath}.tmp`;
  const f = fs.openSync(tmpPath, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
  try {
    fs.writeSync(f.fd, content);
  } finally {
    fs.closeSync(f.fd);
  }
  fs.renameSync(tmpPath, targetPath);
}

function sanitizeModId(baseName: string): string {
  const stem = baseName.replace(/\.(zip|bundle)$/i, '');
  const safe = stem.replace(/[^A-Za-z0-9_-]/g, '_').replace(/_+/g, '_').slice(0, 32);
  const stamp = `${Date.now()}`.slice(-6);
  return `${safe || 'mod'}_${stamp}`;
}

export function loadModsConfig(filesDir: string): ModsConfig {
  const cfgPath = `${filesDir}/mods-config.json`;
  const fallback: ModsConfig = { version: 1, mods: [] };
  try {
    if (!fs.accessSync(cfgPath)) {
      return fallback;
    }
    const parsed = JSON.parse(fs.readTextSync(cfgPath)) as ModsConfig;
    if (!parsed || !Array.isArray(parsed.mods)) {
      return fallback;
    }
    const cleaned: Array<ModItem> = [];
    for (let i = 0; i < parsed.mods.length; i++) {
      const m = parsed.mods[i];
      if (!m || !m.id) {
        continue;
      }
      const modAa = `${filesDir}/mods/${m.id}/aa`;
      if (!fs.accessSync(modAa)) {
        continue;
      }
      cleaned.push({
        id: m.id,
        name: m.name || m.id,
        enabled: !!m.enabled,
        fileCount: m.fileCount > 0 ? m.fileCount : countFilesRecursive(modAa),
        addedAt: m.addedAt || '-',
      });
    }
    return { version: 1, mods: cleaned };
  } catch (_e) {
    return fallback;
  }
}

export function saveModsConfig(filesDir: string, cfg: ModsConfig): void {
  writeTextAtomic(`${filesDir}/mods-config.json`, JSON.stringify(cfg, null, 2));
}

function normalizeExtractedMod(extractDir: string, targetAaDir: string): number {
  ensureDir(targetAaDir);
  let root = extractDir;
  const topNames = fs.listFileSync(extractDir);
  if (topNames.length === 1) {
    const onlyPath = `${extractDir}/${topNames[0]}`;
    if (fs.statSync(onlyPath).isDirectory() &&
        topNames[0] !== 'aa' &&
        topNames[0] !== 'StandaloneLinux64') {
      root = onlyPath;
    }
  }

  // Case 1: archive contains `aa/...`
  const aaSub = `${root}/aa`;
  if (fs.accessSync(aaSub) && fs.statSync(aaSub).isDirectory()) {
    return copyDirRecursive(aaSub, targetAaDir);
  }

  // Case 2: archive contains `StandaloneLinux64/...` or `catalog.bin` directly
  const linuxSub = `${root}/StandaloneLinux64`;
  if ((fs.accessSync(linuxSub) && fs.statSync(linuxSub).isDirectory()) ||
      fs.accessSync(`${root}/catalog.bin`)) {
    return copyDirRecursive(root, targetAaDir);
  }

  // Case 3: flat `.bundle` files -> place into `aa/StandaloneLinux64/`
  let count = 0;
  const bundleDir = `${targetAaDir}/StandaloneLinux64`;
  const names = fs.listFileSync(root);
  for (let i = 0; i < names.length; i++) {
    const n = names[i];
    const p = `${root}/${n}`;
    if (fs.statSync(p).isDirectory()) {
      count += copyDirRecursive(p, `${targetAaDir}/${n}`);
    } else if (n.endsWith('.bundle')) {
      ensureDir(bundleDir);
      copyFilePath(p, `${bundleDir}/${n}`);
      count++;
    } else {
      copyFilePath(p, `${targetAaDir}/${n}`);
      count++;
    }
  }
  return count;
}

export async function importModPackage(ctx: common.UIAbilityContext, filesDir: string): Promise<ModOpResult> {
  const tmpZip = `${filesDir}/_tmp_mod_import.zip`;
  const extractDir = `${filesDir}/_tmp_mod_extract`;
  try {
    const docPicker = new picker.DocumentViewPicker(ctx);
    const selectOpts = new picker.DocumentSelectOptions();
    selectOpts.maxSelectNumber = 1;
    selectOpts.fileSuffixFilters = ['Asset Mod (.zip,.bundle)|.zip,.bundle'];
    const uris = await docPicker.select(selectOpts);
    if (!uris || uris.length === 0) {
      return { ok: false, cancelled: true, item: null, detail: '' };
    }

    const uriStr = uris[0];
    const rawName = decodeURIComponent(uriStr.substring(uriStr.lastIndexOf('/') + 1));
    const displayName = rawName.replace(/\.(zip|bundle)$/i, '') || 'Asset Mod';
    const modId = sanitizeModId(rawName);
    const modAaDir = `${filesDir}/mods/${modId}/aa`;
    ensureDir(modAaDir);

    let fileCount = 0;
    if (rawName.toLowerCase().endsWith('.bundle')) {
      const bundleDir = `${modAaDir}/StandaloneLinux64`;
      ensureDir(bundleDir);
      const safeFile = rawName.replace(/[^A-Za-z0-9._-]/g, '_');
      copyUriToPath(uriStr, `${bundleDir}/${safeFile}`);
      fileCount = 1;
    } else {
      removeRecursive(extractDir);
      if (fs.accessSync(tmpZip)) {
        fs.unlinkSync(tmpZip);
      }
      ensureDir(extractDir);
      copyUriToPath(uriStr, tmpZip);
      await zlib.decompressFile(tmpZip, extractDir, {});
      fileCount = normalizeExtractedMod(extractDir, modAaDir);
    }

    if (fileCount === 0) {
      removeRecursive(`${filesDir}/mods/${modId}`);
      return { ok: false, cancelled: false, item: null, detail: 'empty mod package' };
    }

    const cfg = loadModsConfig(filesDir);
    const item: ModItem = {
      id: modId,
      name: displayName,
      enabled: true,
      fileCount: fileCount,
      addedAt: formatTimestamp(Date.now()),
    };
    // Insert newly imported mod at top priority
    cfg.mods.unshift(item);
    saveModsConfig(filesDir, cfg);
    return { ok: true, cancelled: false, item: item, detail: displayName };
  } catch (e) {
    const err = e as BusinessError;
    return { ok: false, cancelled: false, item: null, detail: `${err.code ?? ''} ${err.message ?? String(e)}` };
  } finally {
    try {
      removeRecursive(extractDir);
      if (fs.accessSync(tmpZip)) {
        fs.unlinkSync(tmpZip);
      }
    } catch (_e) {
      // Ignore cleanup failures.
    }
  }
}

export function setModEnabled(filesDir: string, modId: string, enabled: boolean): Array<ModItem> {
  const cfg = loadModsConfig(filesDir);
  for (let i = 0; i < cfg.mods.length; i++) {
    if (cfg.mods[i].id === modId) {
      cfg.mods[i].enabled = enabled;
      break;
    }
  }
  saveModsConfig(filesDir, cfg);
  return cfg.mods;
}

export function moveModPriority(filesDir: string, modId: string, delta: number): Array<ModItem> {
  const cfg = loadModsConfig(filesDir);
  const idx = cfg.mods.findIndex((m: ModItem) => m.id === modId);
  const next = idx + delta;
  if (idx >= 0 && next >= 0 && next < cfg.mods.length) {
    const tmp = cfg.mods[idx];
    cfg.mods[idx] = cfg.mods[next];
    cfg.mods[next] = tmp;
    saveModsConfig(filesDir, cfg);
  }
  return cfg.mods;
}

export function deleteMod(filesDir: string, modId: string): Array<ModItem> {
  if (modId && !modId.includes('/') && !modId.includes('..')) {
    try {
      removeRecursive(`${filesDir}/mods/${modId}`);
    } catch (_e) {
      // Ignore removal errors.
    }
  }
  const cfg = loadModsConfig(filesDir);
  cfg.mods = cfg.mods.filter((m: ModItem) => m.id !== modId);
  saveModsConfig(filesDir, cfg);
  return cfg.mods;
}

function readDisabledBepInExAssemblies(filesDir: string): Set<string> {
  const disabled = new Set<string>();
  const path = `${filesDir}/bepinex/disabled-assemblies.txt`;
  try {
    if (!fs.accessSync(path)) {
      return disabled;
    }
    const text = fs.readTextSync(path);
    const lines = text.split(/\r?\n/);
    for (let i = 0; i < lines.length; i++) {
      const name = lines[i].trim();
      if (name.length > 0) {
        disabled.add(name.toLowerCase());
      }
    }
  } catch (_e) {
    // Default to all enabled if unreadable.
  }
  return disabled;
}

export function loadCompiledMods(resourceDir: string, filesDir: string): Array<CompiledModItem> {
  const result: Array<CompiledModItem> = [];
  if (!resourceDir) {
    return result;
  }
  const manifestPath = `${resourceDir}/compiled_mods.json`;
  try {
    if (!fs.accessSync(manifestPath)) {
      return result;
    }
    const parsed = JSON.parse(fs.readTextSync(manifestPath)) as RawCompiledModsManifest;
    const disabled = filesDir ? readDisabledBepInExAssemblies(filesDir) : new Set<string>();

    if (parsed && Array.isArray(parsed.bepinex)) {
      for (let i = 0; i < parsed.bepinex.length; i++) {
        const entry = parsed.bepinex[i];
        if (!entry) {
          continue;
        }
        const asm = (entry.assembly || '').trim();
        const fileName = (entry.file || (asm ? `${asm}.dll` : '')).trim();
        const displayName = (entry.name || asm || fileName || 'BepInEx Mod').trim();
        const issues: Array<string> = Array.isArray(entry.issues) ? entry.issues : [];
        const isDisabled = asm.length > 0 && disabled.has(asm.toLowerCase());
        result.push({
          kind: 'bepinex',
          assembly: asm,
          file: fileName,
          name: displayName,
          version: (entry.version || '').trim(),
          guid: (entry.guid || '').trim(),
          status: (entry.status || 'Ok').trim(),
          patched: typeof entry.patched === 'number' ? entry.patched : 0,
          issues: issues,
          enabled: !isDisabled,
        });
      }
    }

    if (parsed && Array.isArray(parsed.csharp)) {
      for (let i = 0; i < parsed.csharp.length; i++) {
        const csName = (parsed.csharp[i] || '').trim();
        if (!csName) {
          continue;
        }
        result.push({
          kind: 'csharp',
          assembly: 'SilksongUserMods',
          file: csName,
          name: csName,
          version: '',
          guid: '',
          status: 'C#',
          patched: 0,
          issues: [],
          enabled: true,
        });
      }
    }
  } catch (_e) {
    // Ignore malformed manifest.
  }
  return result;
}

export function setCompiledBepInExEnabled(
  resourceDir: string,
  filesDir: string,
  assemblyName: string,
  enabled: boolean
): Array<CompiledModItem> {
  if (filesDir && assemblyName) {
    try {
      const bepinexDir = `${filesDir}/bepinex`;
      ensureDir(bepinexDir);
      const disabledPath = `${bepinexDir}/disabled-assemblies.txt`;
      const keep: Array<string> = [];
      const targetLower = assemblyName.toLowerCase();
      if (fs.accessSync(disabledPath)) {
        const lines = fs.readTextSync(disabledPath).split(/\r?\n/);
        for (let i = 0; i < lines.length; i++) {
          const line = lines[i].trim();
          if (line.length > 0 && line.toLowerCase() !== targetLower) {
            keep.push(line);
          }
        }
      }
      if (!enabled) {
        keep.push(assemblyName);
      }
      const content = keep.length > 0 ? `${keep.join('\n')}\n` : '';
      writeTextAtomic(disabledPath, content);
    } catch (_e) {
      // Ignore write failures; next refresh reflects disk state.
    }
  }
  return loadCompiledMods(resourceDir, filesDir);
}
