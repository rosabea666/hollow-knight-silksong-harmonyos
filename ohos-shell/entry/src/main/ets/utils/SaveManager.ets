import { common } from '@kit.AbilityKit';
import { BusinessError, zlib } from '@kit.BasicServicesKit';
import { fileIo as fs, picker } from '@kit.CoreFileKit';
import { util } from '@kit.ArkTS';

export interface SaveSlotInfo {
  slot: number;
  exists: boolean;
  sizeBytes: number;
  mtimeMs: number;
  restoreCount: number;
  hasVersionBackup: boolean;
}

export interface SnapshotInfo {
  id: string;
  label: string;
  createdAt: string;
  fileCount: number;
}

export interface SaveOpResult {
  ok: boolean;
  cancelled: boolean;
  count: number;
  detail: string;
}

interface SnapshotMeta {
  id: string;
  label: string;
  createdAt: string;
  fileCount: number;
}

interface LegacySaveFileEntry {
  relPath: string;
  b64: string;
}

interface LegacySaveArchive {
  version: number;
  exportedAt: string;
  files: Array<LegacySaveFileEntry>;
}

const MAX_SNAPSHOTS = 8;
const COPY_CHUNK_BYTES = 256 * 1024;

function pad2(n: number): string {
  return n < 10 ? `0${n}` : `${n}`;
}

export function formatTimestamp(ms: number): string {
  if (ms <= 0) {
    return '-';
  }
  const d = new Date(ms);
  return `${d.getFullYear()}-${pad2(d.getMonth() + 1)}-${pad2(d.getDate())} ${pad2(d.getHours())}:${pad2(d.getMinutes())}`;
}

export function formatFileSize(bytes: number): string {
  if (bytes <= 0) {
    return '0 B';
  }
  if (bytes < 1024) {
    return `${bytes} B`;
  }
  return `${(bytes / 1024).toFixed(1)} KB`;
}

function makeCompactTimestamp(): string {
  const d = new Date();
  return `${d.getFullYear()}${pad2(d.getMonth() + 1)}${pad2(d.getDate())}_${pad2(d.getHours())}${pad2(d.getMinutes())}${pad2(d.getSeconds())}`;
}

function ensureDir(dirPath: string): void {
  if (!fs.accessSync(dirPath)) {
    fs.mkdirSync(dirPath, true);
  }
}

function ensureParentDirs(baseDir: string, relPath: string): void {
  const parts = relPath.split('/');
  let cur = baseDir;
  for (let i = 0; i < parts.length - 1; i++) {
    const seg = parts[i];
    if (!seg || seg === '.' || seg === '..') {
      continue;
    }
    cur = `${cur}/${seg}`;
    ensureDir(cur);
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

function copyFileFdToFd(srcFd: number, dstFd: number): number {
  const buf = new ArrayBuffer(COPY_CHUNK_BYTES);
  let total = 0;
  while (true) {
    const n = fs.readSync(srcFd, buf);
    if (n <= 0) {
      break;
    }
    fs.writeSync(dstFd, buf, { length: n });
    total += n;
  }
  return total;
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
  let copied = 0;
  const names = fs.listFileSync(srcDir);
  for (let i = 0; i < names.length; i++) {
    const name = names[i];
    const srcPath = `${srcDir}/${name}`;
    const dstPath = `${dstDir}/${name}`;
    const st = fs.statSync(srcPath);
    if (st.isDirectory()) {
      copied += copyDirRecursive(srcPath, dstPath);
    } else {
      copyFilePath(srcPath, dstPath);
      copied++;
    }
  }
  return copied;
}

function readAllBytesFromUri(uri: string): Uint8Array {
  const f = fs.openSync(uri, fs.OpenMode.READ_ONLY);
  try {
    const st = fs.statSync(f.fd);
    const buf = new ArrayBuffer(st.size);
    if (st.size > 0) {
      fs.readSync(f.fd, buf);
    }
    return new Uint8Array(buf);
  } finally {
    fs.closeSync(f.fd);
  }
}

function writePathToUri(srcPath: string, dstUri: string): void {
  const src = fs.openSync(srcPath, fs.OpenMode.READ_ONLY);
  try {
    const dst = fs.openSync(dstUri, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
    try {
      copyFileFdToFd(src.fd, dst.fd);
    } finally {
      fs.closeSync(dst.fd);
    }
  } finally {
    fs.closeSync(src.fd);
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

function writeTextAtomic(targetPath: string, text: string): void {
  const tmpPath = `${targetPath}.tmp`;
  const f = fs.openSync(tmpPath, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
  try {
    fs.writeSync(f.fd, text);
  } finally {
    fs.closeSync(f.fd);
  }
  fs.renameSync(tmpPath, targetPath);
}

function safeUnlink(filePath: string): void {
  try {
    if (fs.accessSync(filePath)) {
      fs.unlinkSync(filePath);
    }
  } catch (_e) {
    // Ignore cleanup errors.
  }
}

function touchSaveReloadToken(filesDir: string): void {
  try {
    writeTextAtomic(`${filesDir}/save-reload.token`, `${Date.now()}_${Math.floor(Math.random() * 100000)}\n`);
  } catch (_e) {
    // Best-effort live cache invalidation signal.
  }
}

function cleanSlotAuxiliaryFiles(defaultDir: string, slot: number): void {
  const mainPrefix = `user${slot}.dat`;
  const verPrefix = `user${slot}_`;
  try {
    if (fs.accessSync(defaultDir)) {
      const names = fs.listFileSync(defaultDir);
      for (let i = 0; i < names.length; i++) {
        const n = names[i];
        if (n === `${mainPrefix}.new` ||
            n === `${mainPrefix}.bak` ||
            n.startsWith(`${mainPrefix}.bak`) ||
            (n.startsWith(verPrefix) && n.endsWith('.dat'))) {
          safeUnlink(`${defaultDir}/${n}`);
        }
      }
    }
  } catch (_e) {
    // Ignore auxiliary file cleanup errors.
  }
  try {
    removeRecursive(`${defaultDir}/Restore_Points${slot}`);
  } catch (_e) {
    // Ignore Restore_Points cleanup errors.
  }
}

function copyUriToPathAtomic(srcUri: string, dstPath: string): void {
  const tmpPath = `${dstPath}.import_tmp`;
  safeUnlink(tmpPath);
  copyUriToPath(srcUri, tmpPath);
  safeUnlink(dstPath);
  fs.renameSync(tmpPath, dstPath);
}

export function listSaveSlots(filesDir: string): Array<SaveSlotInfo> {
  const result: Array<SaveSlotInfo> = [];
  const defaultDir = `${filesDir}/default`;
  let defaultEntries: Array<string> = [];
  try {
    if (fs.accessSync(defaultDir)) {
      defaultEntries = fs.listFileSync(defaultDir);
    }
  } catch (_e) {
    defaultEntries = [];
  }

  for (let slot = 1; slot <= 4; slot++) {
    const mainFile = `${defaultDir}/user${slot}.dat`;
    let exists = false;
    let sizeBytes = 0;
    let mtimeMs = 0;
    try {
      if (fs.accessSync(mainFile)) {
        const st = fs.statSync(mainFile);
        exists = true;
        sizeBytes = st.size;
        mtimeMs = st.mtime * 1000;
      }
    } catch (_e) {
      exists = false;
    }

    let restoreCount = 0;
    const rpDir = `${defaultDir}/Restore_Points${slot}`;
    try {
      if (fs.accessSync(rpDir)) {
        const rpFiles = fs.listFileSync(rpDir);
        for (let i = 0; i < rpFiles.length; i++) {
          if (rpFiles[i].endsWith('.dat')) {
            restoreCount++;
          }
        }
      }
    } catch (_e) {
      restoreCount = 0;
    }

    let hasVersionBackup = false;
    const verPrefix = `user${slot}_`;
    for (let i = 0; i < defaultEntries.length; i++) {
      if (defaultEntries[i].startsWith(verPrefix) && defaultEntries[i].endsWith('.dat')) {
        hasVersionBackup = true;
        break;
      }
    }

    result.push({
      slot: slot,
      exists: exists,
      sizeBytes: sizeBytes,
      mtimeMs: mtimeMs,
      restoreCount: restoreCount,
      hasVersionBackup: hasVersionBackup,
    });
  }
  return result;
}

export function listSnapshots(filesDir: string): Array<SnapshotInfo> {
  const snapRoot = `${filesDir}/save_snapshots`;
  const list: Array<SnapshotInfo> = [];
  try {
    if (!fs.accessSync(snapRoot)) {
      return list;
    }
    const dirs = fs.listFileSync(snapRoot);
    for (let i = 0; i < dirs.length; i++) {
      const id = dirs[i];
      const metaPath = `${snapRoot}/${id}/meta.json`;
      if (!fs.accessSync(metaPath)) {
        continue;
      }
      try {
        const parsed = JSON.parse(fs.readTextSync(metaPath)) as SnapshotMeta;
        list.push({
          id: parsed.id || id,
          label: parsed.label || id,
          createdAt: parsed.createdAt || id,
          fileCount: parsed.fileCount || 0,
        });
      } catch (_e) {
        // Skip malformed snapshot entry.
      }
    }
  } catch (_e) {
    return list;
  }
  list.sort((a: SnapshotInfo, b: SnapshotInfo) => b.id.localeCompare(a.id));
  return list;
}

export function createAutoSnapshot(filesDir: string, label: string): SnapshotInfo | null {
  const defaultDir = `${filesDir}/default`;
  if (!fs.accessSync(defaultDir)) {
    return null;
  }
  const snapRoot = `${filesDir}/save_snapshots`;
  ensureDir(snapRoot);

  const id = `${makeCompactTimestamp()}_${Math.floor(Math.random() * 900 + 100)}`;
  const snapDir = `${snapRoot}/${id}`;
  const dataDir = `${snapDir}/default`;
  const copied = copyDirRecursive(defaultDir, dataDir);
  if (copied === 0) {
    removeRecursive(snapDir);
    return null;
  }

  const meta: SnapshotMeta = {
    id: id,
    label: label,
    createdAt: formatTimestamp(Date.now()),
    fileCount: copied,
  };
  writeTextAtomic(`${snapDir}/meta.json`, JSON.stringify(meta, null, 2));

  // Prune old snapshots beyond MAX_SNAPSHOTS
  const all = listSnapshots(filesDir);
  for (let i = MAX_SNAPSHOTS; i < all.length; i++) {
    try {
      removeRecursive(`${snapRoot}/${all[i].id}`);
    } catch (_e) {
      // Ignore prune failures.
    }
  }
  return meta;
}

export function restoreSnapshot(filesDir: string, snapshotId: string): SaveOpResult {
  if (!snapshotId || snapshotId.includes('/') || snapshotId.includes('..')) {
    return { ok: false, cancelled: false, count: 0, detail: 'invalid snapshot id' };
  }
  const srcData = `${filesDir}/save_snapshots/${snapshotId}/default`;
  if (!fs.accessSync(srcData)) {
    return { ok: false, cancelled: false, count: 0, detail: 'snapshot not found' };
  }
  try {
    createAutoSnapshot(filesDir, '恢复快照前自动备份');
    const defaultDir = `${filesDir}/default`;
    if (fs.accessSync(defaultDir)) {
      removeRecursive(defaultDir);
    }
    const count = copyDirRecursive(srcData, defaultDir);
    touchSaveReloadToken(filesDir);
    return { ok: true, cancelled: false, count: count, detail: snapshotId };
  } catch (e) {
    const err = e as BusinessError;
    return { ok: false, cancelled: false, count: 0, detail: `${err.code ?? ''} ${err.message ?? String(e)}` };
  }
}

export async function exportSlotDat(ctx: common.UIAbilityContext, filesDir: string, slot: number): Promise<SaveOpResult> {
  const srcPath = `${filesDir}/default/user${slot}.dat`;
  if (!fs.accessSync(srcPath)) {
    return { ok: false, cancelled: false, count: 0, detail: `user${slot}.dat not found` };
  }
  try {
    const docPicker = new picker.DocumentViewPicker(ctx);
    const saveOpts = new picker.DocumentSaveOptions();
    saveOpts.newFileNames = [`user${slot}.dat`];
    saveOpts.fileSuffixChoices = ['Silksong Save (.dat)|.dat'];
    const uris = await docPicker.save(saveOpts);
    if (!uris || uris.length === 0) {
      return { ok: false, cancelled: true, count: 0, detail: '' };
    }
    writePathToUri(srcPath, uris[0]);
    return { ok: true, cancelled: false, count: 1, detail: `user${slot}.dat` };
  } catch (e) {
    const err = e as BusinessError;
    return { ok: false, cancelled: false, count: 0, detail: `${err.code ?? ''} ${err.message ?? String(e)}` };
  }
}

export async function importSlotDat(ctx: common.UIAbilityContext, filesDir: string, slot: number): Promise<SaveOpResult> {
  try {
    const docPicker = new picker.DocumentViewPicker(ctx);
    const selectOpts = new picker.DocumentSelectOptions();
    selectOpts.maxSelectNumber = 1;
    selectOpts.fileSuffixFilters = ['Silksong Save (.dat)|.dat'];
    const uris = await docPicker.select(selectOpts);
    if (!uris || uris.length === 0) {
      return { ok: false, cancelled: true, count: 0, detail: '' };
    }

    const defaultDir = `${filesDir}/default`;
    ensureDir(defaultDir);
    const dstPath = `${defaultDir}/user${slot}.dat`;
    if (fs.accessSync(dstPath)) {
      createAutoSnapshot(filesDir, `替换槽位 ${slot} 前自动备份`);
    }

    // Replace atomically and remove stale backups/version copies/Restore_Points
    // belonging to the previous save in this slot (already preserved in auto-snapshot).
    copyUriToPathAtomic(uris[0], dstPath);
    cleanSlotAuxiliaryFiles(defaultDir, slot);
    touchSaveReloadToken(filesDir);

    return { ok: true, cancelled: false, count: 1, detail: `user${slot}.dat` };
  } catch (e) {
    const err = e as BusinessError;
    return { ok: false, cancelled: false, count: 0, detail: `${err.code ?? ''} ${err.message ?? String(e)}` };
  }
}

export function deleteSaveSlot(filesDir: string, slot: number): SaveOpResult {
  const defaultDir = `${filesDir}/default`;
  const dstPath = `${defaultDir}/user${slot}.dat`;
  try {
    if (!fs.accessSync(dstPath)) {
      cleanSlotAuxiliaryFiles(defaultDir, slot);
      touchSaveReloadToken(filesDir);
      return { ok: true, cancelled: false, count: 0, detail: `user${slot}.dat` };
    }
    createAutoSnapshot(filesDir, `清空槽位 ${slot} 前自动备份`);
    safeUnlink(dstPath);
    cleanSlotAuxiliaryFiles(defaultDir, slot);
    touchSaveReloadToken(filesDir);
    return { ok: true, cancelled: false, count: 1, detail: `user${slot}.dat` };
  } catch (e) {
    const err = e as BusinessError;
    return { ok: false, cancelled: false, count: 0, detail: `${err.code ?? ''} ${err.message ?? String(e)}` };
  }
}

export async function exportFullBackupZip(ctx: common.UIAbilityContext, filesDir: string): Promise<SaveOpResult> {
  const defaultDir = `${filesDir}/default`;
  if (!fs.accessSync(defaultDir)) {
    return { ok: false, cancelled: false, count: 0, detail: 'no saves' };
  }
  const stageDir = `${filesDir}/_tmp_save_export`;
  const tmpZip = `${filesDir}/_tmp_save_export.zip`;
  try {
    removeRecursive(stageDir);
    safeUnlink(tmpZip);
    ensureDir(stageDir);

    let fileCount = copyDirRecursive(defaultDir, `${stageDir}/default`);
    const rootNames = fs.listFileSync(filesDir);
    for (let i = 0; i < rootNames.length; i++) {
      const n = rootNames[i];
      if (n.startsWith('shared_prefs_') || n === 'game-settings.txt') {
        const p = `${filesDir}/${n}`;
        if (!fs.statSync(p).isDirectory()) {
          copyFilePath(p, `${stageDir}/${n}`);
          fileCount++;
        }
      }
    }

    if (fileCount === 0) {
      return { ok: false, cancelled: false, count: 0, detail: 'no saves' };
    }

    const zipOpts: zlib.Options = {
      level: zlib.CompressLevel.COMPRESS_LEVEL_DEFAULT_COMPRESSION,
      memLevel: zlib.MemLevel.MEM_LEVEL_DEFAULT,
      strategy: zlib.CompressStrategy.COMPRESS_STRATEGY_DEFAULT_STRATEGY,
    };
    await zlib.compressFile(stageDir, tmpZip, zipOpts);

    const docPicker = new picker.DocumentViewPicker(ctx);
    const saveOpts = new picker.DocumentSaveOptions();
    saveOpts.newFileNames = [`silksong_saves_${makeCompactTimestamp()}.zip`];
    saveOpts.fileSuffixChoices = ['ZIP Archive (.zip)|.zip'];
    const uris = await docPicker.save(saveOpts);
    if (!uris || uris.length === 0) {
      return { ok: false, cancelled: true, count: 0, detail: '' };
    }
    writePathToUri(tmpZip, uris[0]);
    return { ok: true, cancelled: false, count: fileCount, detail: 'zip' };
  } catch (e) {
    const err = e as BusinessError;
    return { ok: false, cancelled: false, count: 0, detail: `${err.code ?? ''} ${err.message ?? String(e)}` };
  } finally {
    try {
      removeRecursive(stageDir);
      safeUnlink(tmpZip);
    } catch (_e) {
      // Ignore cleanup failures.
    }
  }
}

function findEffectiveRoot(extractDir: string): string {
  const names = fs.listFileSync(extractDir);
  if (names.length === 1) {
    const only = `${extractDir}/${names[0]}`;
    if (fs.statSync(only).isDirectory() && names[0] !== 'default' && !names[0].startsWith('Restore_Points')) {
      return only;
    }
  }
  return extractDir;
}

export async function importFullBackup(ctx: common.UIAbilityContext, filesDir: string): Promise<SaveOpResult> {
  const tmpZip = `${filesDir}/_tmp_save_import.zip`;
  const extractDir = `${filesDir}/_tmp_save_import_dir`;
  try {
    const docPicker = new picker.DocumentViewPicker(ctx);
    const selectOpts = new picker.DocumentSelectOptions();
    selectOpts.maxSelectNumber = 1;
    selectOpts.fileSuffixFilters = ['Save Backup (.zip,.json)|.zip,.json'];
    const uris = await docPicker.select(selectOpts);
    if (!uris || uris.length === 0) {
      return { ok: false, cancelled: true, count: 0, detail: '' };
    }

    const uriStr = uris[0];
    const lowerUri = uriStr.toLowerCase();
    createAutoSnapshot(filesDir, '整包导入前自动备份');

    const defaultDir = `${filesDir}/default`;
    ensureDir(defaultDir);

    if (lowerUri.endsWith('.json')) {
      const rawBytes = readAllBytesFromUri(uriStr);
      const decoder = util.TextDecoder.create('utf-8');
      const archive = JSON.parse(decoder.decodeToString(rawBytes)) as LegacySaveArchive;
      if (!archive || !Array.isArray(archive.files)) {
        return { ok: false, cancelled: false, count: 0, detail: 'invalid json archive' };
      }
      const b64 = new util.Base64Helper();
      let restored = 0;
      for (let i = 0; i < archive.files.length; i++) {
        const item = archive.files[i];
        if (!item || !item.relPath || item.relPath.includes('..') || item.relPath.startsWith('/')) {
          continue;
        }
        ensureParentDirs(filesDir, item.relPath);
        const decoded = b64.decodeSync(item.b64);
        const dst = fs.openSync(`${filesDir}/${item.relPath}`,
          fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
        try {
          fs.writeSync(dst.fd, decoded.buffer);
        } finally {
          fs.closeSync(dst.fd);
        }
        restored++;
      }
      touchSaveReloadToken(filesDir);
      return { ok: true, cancelled: false, count: restored, detail: 'json' };
    }

    // Standard .zip backup (supports both our full backup zip and PC Steam save folder zip)
    removeRecursive(extractDir);
    safeUnlink(tmpZip);
    ensureDir(extractDir);
    copyUriToPath(uriStr, tmpZip);
    await zlib.decompressFile(tmpZip, extractDir, {});

    const root = findEffectiveRoot(extractDir);
    let restored = 0;
    const nestedDefault = `${root}/default`;
    if (fs.accessSync(nestedDefault) && fs.statSync(nestedDefault).isDirectory()) {
      restored += copyDirRecursive(nestedDefault, defaultDir);
      const topNames = fs.listFileSync(root);
      for (let i = 0; i < topNames.length; i++) {
        const n = topNames[i];
        if (n.startsWith('shared_prefs_') || n === 'game-settings.txt') {
          const p = `${root}/${n}`;
          if (!fs.statSync(p).isDirectory()) {
            copyFilePath(p, `${filesDir}/${n}`);
            restored++;
          }
        }
      }
    } else {
      // Treat zip root directly as a PC Steam/GOG save folder (user1.dat, shared.dat, Restore_Points1/, ...)
      restored += copyDirRecursive(root, defaultDir);
    }

    touchSaveReloadToken(filesDir);
    return { ok: true, cancelled: false, count: restored, detail: 'zip' };
  } catch (e) {
    const err = e as BusinessError;
    return { ok: false, cancelled: false, count: 0, detail: `${err.code ?? ''} ${err.message ?? String(e)}` };
  } finally {
    try {
      removeRecursive(extractDir);
      safeUnlink(tmpZip);
    } catch (_e) {
      // Ignore cleanup failures.
    }
  }
}
