import { common } from '@kit.AbilityKit';
import { BusinessError, zlib } from '@kit.BasicServicesKit';
import { cryptoFramework } from '@kit.CryptoArchitectureKit';
import { fileIo as fs, picker, statfs } from '@kit.CoreFileKit';
import { http } from '@kit.NetworkKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import ohosBridge from 'libohos_bridge.so';

const LOG_DOMAIN = 0xD001100;
const LOG_TAG = 'AssetDownloader';
const HASH_CHUNK_BYTES = 512 * 1024;
const COPY_CHUNK_BYTES = 512 * 1024;
const STALL_TIMEOUT_MS = 25000;
const EXTRA_SPACE_MARGIN_BYTES = 256 * 1024 * 1024;

export interface AssetMirror {
  id: string;
  name: string;
  nameEn: string;
  baseUrl: string;
}

export interface AssetPackInfo {
  id: string;
  filename: string;
  sizeBytes: number;
  unpackedBytes: number;
  fileCount: number;
  sha256: string;
  files: Array<string>;
}

export interface AssetManifest {
  schemaVersion: number;
  assetVersion: string;
  contentHash: string;
  gameVersion: string;
  unityVersion: string;
  astcBlock: string;
  bundleCompression: string;
  totalFiles: number;
  totalUnpackedBytes: number;
  totalZipBytes: number;
  mirrors: Array<AssetMirror>;
  packs: Array<AssetPackInfo>;
}

export interface InstalledPackRecord {
  id: string;
  sha256: string;
  fileCount: number;
  unpackedBytes: number;
  installedAt: string;
  files: Array<string>;
}

export interface InstalledAssetsState {
  schemaVersion: number;
  assetVersion: string;
  contentHash: string;
  packs: Array<InstalledPackRecord>;
}

export type PackInstallStatus = 'installed' | 'pending' | 'partial' | 'missing_files';

export interface PackCheckItem {
  pack: AssetPackInfo;
  status: PackInstallStatus;
  partialBytes: number;
  missingFileCount: number;
}

export interface AssetsCheckSummary {
  manifest: AssetManifest | null;
  ready: boolean;
  installedCount: number;
  totalCount: number;
  remainingDownloadBytes: number;
  remainingUnpackedBytes: number;
  installedUnpackedBytes: number;
  maxPendingPackBytes: number;
  items: Array<PackCheckItem>;
  error: string;
}

export type DownloadPhase = 'idle' | 'downloading' | 'verifying' | 'extracting' | 'done' | 'paused' | 'error';

export interface DownloadProgressEvent {
  phase: DownloadPhase;
  packIndex: number;
  totalPacks: number;
  packId: string;
  packFilename: string;
  mirrorName: string;
  packBytesDone: number;
  packBytesTotal: number;
  overallBytesDone: number;
  overallBytesTotal: number;
  speedBytesPerSec: number;
  message: string;
}

export interface ImportAssetsResult {
  ok: boolean;
  cancelled: boolean;
  importedCount: number;
  skippedCount: number;
  unmatchedFiles: Array<string>;
  detail: string;
}

interface ModEntryLite {
  id: string;
  name: string;
  enabled: boolean;
}

interface ModsConfigLite {
  version: number;
  mods: Array<ModEntryLite>;
}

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

function writeAtomicText(targetPath: string, content: string): void {
  const tmpPath = `${targetPath}.tmp`;
  const f = fs.openSync(tmpPath, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
  try {
    fs.writeSync(f.fd, content);
  } finally {
    fs.closeSync(f.fd);
  }
  fs.renameSync(tmpPath, targetPath);
}

function bytesToHex(bytes: Uint8Array): string {
  const hexChars = '0123456789abcdef';
  let out = '';
  for (let i = 0; i < bytes.length; i++) {
    const b = bytes[i];
    out += hexChars.charAt((b >>> 4) & 0x0f);
    out += hexChars.charAt(b & 0x0f);
  }
  return out;
}

export function formatBytesHuman(bytes: number): string {
  if (bytes <= 0) {
    return '0 B';
  }
  const gb = 1024 * 1024 * 1024;
  const mb = 1024 * 1024;
  if (bytes >= gb) {
    return `${(bytes / gb).toFixed(2)} GB`;
  }
  if (bytes >= mb) {
    return `${(bytes / mb).toFixed(1)} MB`;
  }
  if (bytes >= 1024) {
    return `${(bytes / 1024).toFixed(1)} KB`;
  }
  return `${bytes} B`;
}

export function loadBakedManifest(resourceDir: string): AssetManifest | null {
  if (!resourceDir) {
    return null;
  }
  const path = `${resourceDir}/assets-manifest.json`;
  try {
    if (!fs.accessSync(path)) {
      return null;
    }
    const raw = fs.readTextSync(path);
    const parsed = JSON.parse(raw) as AssetManifest;
    if (!parsed || !Array.isArray(parsed.packs)) {
      return null;
    }
    return parsed;
  } catch (e) {
    hilog.error(LOG_DOMAIN, LOG_TAG, 'Failed to read assets-manifest.json: %{public}s', String(e));
    return null;
  }
}

export function loadInstalledState(filesDir: string): InstalledAssetsState {
  const empty: InstalledAssetsState = {
    schemaVersion: 1,
    assetVersion: '',
    contentHash: '',
    packs: [],
  };
  if (!filesDir) {
    return empty;
  }
  const statePath = `${filesDir}/.assets-state.json`;
  try {
    if (!fs.accessSync(statePath)) {
      return empty;
    }
    const parsed = JSON.parse(fs.readTextSync(statePath)) as InstalledAssetsState;
    if (parsed && Array.isArray(parsed.packs)) {
      return parsed;
    }
  } catch (e) {
    hilog.warn(LOG_DOMAIN, LOG_TAG, 'Failed to parse .assets-state.json: %{public}s', String(e));
  }
  return empty;
}

export function saveInstalledState(filesDir: string, state: InstalledAssetsState): void {
  writeAtomicText(`${filesDir}/.assets-state.json`, JSON.stringify(state, null, 2));
}

function findInstalledRecord(state: InstalledAssetsState, packId: string): InstalledPackRecord | null {
  for (let i = 0; i < state.packs.length; i++) {
    if (state.packs[i].id === packId) {
      return state.packs[i];
    }
  }
  return null;
}

function upsertInstalledRecord(state: InstalledAssetsState, rec: InstalledPackRecord): void {
  for (let i = 0; i < state.packs.length; i++) {
    if (state.packs[i].id === rec.id) {
      state.packs[i] = rec;
      return;
    }
  }
  state.packs.push(rec);
}

function getPartialZipPath(cacheDir: string, filename: string): string {
  return `${cacheDir}/asset_dl/${filename}.part`;
}

function getFileSizeSafe(path: string): number {
  try {
    if (fs.accessSync(path)) {
      return fs.statSync(path).size;
    }
  } catch (_e) {
    // Ignore
  }
  return 0;
}

export function checkAssetsStatus(
  resourceDir: string,
  filesDir: string,
  cacheDir: string,
  deepVerifyFiles: boolean
): AssetsCheckSummary {
  const manifest = loadBakedManifest(resourceDir);
  if (!manifest) {
    return {
      manifest: null,
      ready: false,
      installedCount: 0,
      totalCount: 0,
      remainingDownloadBytes: 0,
      remainingUnpackedBytes: 0,
      installedUnpackedBytes: 0,
      maxPendingPackBytes: 0,
      items: [],
      error: 'assets-manifest.json not found in app resources',
    };
  }

  const state = loadInstalledState(filesDir);
  const aaDir = `${filesDir}/aa`;
  const aaExists = filesDir.length > 0 && fs.accessSync(aaDir);

  const items: Array<PackCheckItem> = [];
  let installedCount = 0;
  let remainingDownloadBytes = 0;
  let remainingUnpackedBytes = 0;
  let installedUnpackedBytes = 0;
  let maxPendingPackBytes = 0;

  for (let i = 0; i < manifest.packs.length; i++) {
    const pack = manifest.packs[i];
    const rec = findInstalledRecord(state, pack.id);
    const hashMatched = rec !== null && rec.sha256 === pack.sha256 && aaExists;

    let missingFileCount = 0;
    if (hashMatched) {
      if (deepVerifyFiles) {
        for (let fIdx = 0; fIdx < pack.files.length; fIdx++) {
          if (!fs.accessSync(`${aaDir}/${pack.files[fIdx]}`)) {
            missingFileCount++;
          }
        }
      } else if (pack.files.length > 0) {
        // Fast startup sanity check: verify first and last expected file exist
        const firstPath = `${aaDir}/${pack.files[0]}`;
        const lastPath = `${aaDir}/${pack.files[pack.files.length - 1]}`;
        if (!fs.accessSync(firstPath) || !fs.accessSync(lastPath)) {
          missingFileCount = 1;
        }
      }
    }

    if (hashMatched && missingFileCount === 0) {
      installedCount++;
      installedUnpackedBytes += pack.unpackedBytes;
      items.push({
        pack: pack,
        status: 'installed',
        partialBytes: 0,
        missingFileCount: 0,
      });
    } else {
      const partPath = cacheDir ? getPartialZipPath(cacheDir, pack.filename) : '';
      const partBytes = partPath ? Math.min(getFileSizeSafe(partPath), pack.sizeBytes) : 0;
      const status: PackInstallStatus = missingFileCount > 0
        ? 'missing_files'
        : (partBytes > 0 ? 'partial' : 'pending');
      remainingDownloadBytes += Math.max(0, pack.sizeBytes - partBytes);
      remainingUnpackedBytes += pack.unpackedBytes;
      if (pack.sizeBytes > maxPendingPackBytes) {
        maxPendingPackBytes = pack.sizeBytes;
      }
      items.push({
        pack: pack,
        status: status,
        partialBytes: partBytes,
        missingFileCount: missingFileCount,
      });
    }
  }

  return {
    manifest: manifest,
    ready: manifest.packs.length > 0 && installedCount === manifest.packs.length,
    installedCount: installedCount,
    totalCount: manifest.packs.length,
    remainingDownloadBytes: remainingDownloadBytes,
    remainingUnpackedBytes: remainingUnpackedBytes,
    installedUnpackedBytes: installedUnpackedBytes,
    maxPendingPackBytes: maxPendingPackBytes,
    items: items,
    error: '',
  };
}

export async function getFreeSpaceBytes(dirPath: string): Promise<number> {
  if (!dirPath) {
    return 0;
  }
  try {
    return await statfs.getFreeSize(dirPath);
  } catch (e) {
    hilog.warn(LOG_DOMAIN, LOG_TAG, 'statfs.getFreeSize failed: %{public}s', String(e));
    return 0;
  }
}

export async function computeFileSha256(filePath: string): Promise<string> {
  const md = cryptoFramework.createMd('SHA256');
  const file = fs.openSync(filePath, fs.OpenMode.READ_ONLY);
  try {
    const buf = new ArrayBuffer(HASH_CHUNK_BYTES);
    let offset = 0;
    while (true) {
      const n = await fs.read(file.fd, buf, { offset: offset, length: HASH_CHUNK_BYTES });
      if (n <= 0) {
        break;
      }
      offset += n;
      const slice = new Uint8Array(buf, 0, n);
      const copy = new Uint8Array(n);
      copy.set(slice);
      await md.update({ data: copy });
    }
  } finally {
    fs.closeSync(file.fd);
  }
  const digestBlob = await md.digest();
  return bytesToHex(digestBlob.data);
}

function cleanupRemovedPackFiles(filesDir: string, oldRecord: InstalledPackRecord | null, newPack: AssetPackInfo): void {
  if (!oldRecord || !Array.isArray(oldRecord.files) || oldRecord.files.length === 0) {
    return;
  }
  const nextSet = new Set<string>();
  for (let i = 0; i < newPack.files.length; i++) {
    nextSet.add(newPack.files[i]);
  }
  const aaDir = `${filesDir}/aa`;
  for (let i = 0; i < oldRecord.files.length; i++) {
    const rel = oldRecord.files[i];
    if (!nextSet.has(rel)) {
      const full = `${aaDir}/${rel}`;
      try {
        if (fs.accessSync(full)) {
          fs.unlinkSync(full);
        }
      } catch (_e) {
        // Ignore cleanup failures for already-missing files.
      }
    }
  }
}

async function installVerifiedZipPack(
  zipPath: string,
  pack: AssetPackInfo,
  manifest: AssetManifest,
  filesDir: string
): Promise<void> {
  const state = loadInstalledState(filesDir);
  const oldRec = findInstalledRecord(state, pack.id);
  ensureDir(`${filesDir}/aa`);

  // Entries inside assets_pack_N.zip are stored as `aa/StandaloneLinux64/...`,
  // so extracting into `filesDir` writes directly to `<filesDir>/aa/...`.
  await zlib.decompressFile(zipPath, filesDir, {});

  cleanupRemovedPackFiles(filesDir, oldRec, pack);

  const rec: InstalledPackRecord = {
    id: pack.id,
    sha256: pack.sha256,
    fileCount: pack.fileCount,
    unpackedBytes: pack.unpackedBytes,
    installedAt: new Date().toISOString(),
    files: pack.files,
  };
  upsertInstalledRecord(state, rec);
  state.assetVersion = manifest.assetVersion;
  state.contentHash = manifest.contentHash;
  saveInstalledState(filesDir, state);
}

export function registerVfsPacks(filesDir: string): number {
  const packDirs: Array<string> = [];
  if (!filesDir) {
    ohosBridge.setAssetPackDirs(packDirs);
    return 0;
  }

  // 1) High-priority enabled asset mods under <filesDir>/mods/<id>/aa/...
  const modsCfgPath = `${filesDir}/mods-config.json`;
  try {
    if (fs.accessSync(modsCfgPath)) {
      const raw = fs.readTextSync(modsCfgPath);
      const cfg = JSON.parse(raw) as ModsConfigLite;
      if (cfg && Array.isArray(cfg.mods)) {
        for (let i = 0; i < cfg.mods.length; i++) {
          const mod = cfg.mods[i];
          if (!mod || !mod.enabled || !mod.id || mod.id.includes('/') || mod.id.includes('..')) {
            continue;
          }
          const modRoot = `${filesDir}/mods/${mod.id}`;
          if (fs.accessSync(`${modRoot}/aa`)) {
            packDirs.push(modRoot);
            hilog.info(LOG_DOMAIN, LOG_TAG, 'Mounted enabled asset mod [%{public}s] -> %{public}s', mod.name, modRoot);
          }
        }
      }
    }
  } catch (err) {
    hilog.warn(LOG_DOMAIN, LOG_TAG, 'Failed to read mods-config.json: %{public}s', String(err));
  }

  // 2) Incremental patch override directory (<filesDir>/aa_override/aa/...)
  const patchRoot = `${filesDir}/aa_override`;
  try {
    if (fs.accessSync(`${patchRoot}/aa`)) {
      packDirs.push(patchRoot);
      hilog.info(LOG_DOMAIN, LOG_TAG, 'Mounted aa_override -> %{public}s', patchRoot);
    }
  } catch (_e) {
    // Optional override directory not present.
  }

  // 3) Base sandbox downloaded assets (<filesDir>/aa/...)
  try {
    if (fs.accessSync(`${filesDir}/aa`)) {
      packDirs.push(filesDir);
      hilog.info(LOG_DOMAIN, LOG_TAG, 'Mounted sandbox base assets -> %{public}s/aa', filesDir);
    }
  } catch (_e) {
    // Base assets not extracted yet.
  }

  hilog.info(LOG_DOMAIN, LOG_TAG, 'Registering %{public}d VFS pack dir(s) with native host', packDirs.length);
  ohosBridge.setAssetPackDirs(packDirs);
  return packDirs.length;
}

export function clearAllDownloadedAssets(filesDir: string, cacheDir: string): void {
  if (filesDir) {
    try {
      removeRecursive(`${filesDir}/aa`);
    } catch (_e) {
      // Ignore
    }
    try {
      const statePath = `${filesDir}/.assets-state.json`;
      if (fs.accessSync(statePath)) {
        fs.unlinkSync(statePath);
      }
    } catch (_e) {
      // Ignore
    }
  }
  if (cacheDir) {
    try {
      removeRecursive(`${cacheDir}/asset_dl`);
    } catch (_e) {
      // Ignore
    }
  }
}

function normalizeBaseUrl(raw: string): string {
  let trimmed = raw.trim();
  while (trimmed.endsWith('/')) {
    trimmed = trimmed.substring(0, trimmed.length - 1);
  }
  return trimmed;
}

function headerHasContentRange(headerObj: Object): boolean {
  try {
    const json = JSON.stringify(headerObj).toLowerCase();
    return json.indexOf('"content-range"') >= 0;
  } catch (_e) {
    return false;
  }
}

class StreamDownloadState {
  fileHandle: fs.File | null = null;
  writeError: Error | null = null;
  writeOffset: number = 0;
  serverHonoredRange: boolean = false;
  receivedFirstChunk: boolean = false;
  stalled: boolean = false;
}

export class AssetDownloadController {
  private cancelled: boolean = false;
  private activeReq: http.HttpRequest | null = null;
  private stallTimerId: number = -1;

  public cancel(): void {
    this.cancelled = true;
    this.clearStallTimer();
    if (this.activeReq !== null) {
      try {
        this.activeReq.destroy();
      } catch (_e) {
        // Ignore
      }
      this.activeReq = null;
    }
  }

  private clearStallTimer(): void {
    if (this.stallTimerId !== -1) {
      clearTimeout(this.stallTimerId);
      this.stallTimerId = -1;
    }
  }

  private buildMirrorQueue(
    manifest: AssetManifest,
    preferredMirrorId: string,
    customBaseUrl: string
  ): Array<AssetMirror> {
    const queue: Array<AssetMirror> = [];
    if (preferredMirrorId === 'custom') {
      const norm = normalizeBaseUrl(customBaseUrl);
      if (norm.length > 0) {
        queue.push({
          id: 'custom',
          name: '自定义源',
          nameEn: 'Custom URL',
          baseUrl: norm,
        });
      }
      return queue;
    }

    for (let i = 0; i < manifest.mirrors.length; i++) {
      if (manifest.mirrors[i].id === preferredMirrorId) {
        queue.push(manifest.mirrors[i]);
      }
    }
    for (let i = 0; i < manifest.mirrors.length; i++) {
      if (manifest.mirrors[i].id !== preferredMirrorId) {
        queue.push(manifest.mirrors[i]);
      }
    }
    return queue;
  }

  private async downloadSinglePackFromUrl(
    url: string,
    partPath: string,
    expectedSize: number,
    onChunkProgress: (writtenBytes: number, speedBps: number) => void
  ): Promise<void> {
    const existingBytes = getFileSizeSafe(partPath);
    if (existingBytes === expectedSize && expectedSize > 0) {
      onChunkProgress(expectedSize, 0);
      return;
    }
    if (existingBytes > expectedSize) {
      try {
        fs.unlinkSync(partPath);
      } catch (_e) {
        // Ignore
      }
    }

    const startOffset = getFileSizeSafe(partPath);
    const dl = new StreamDownloadState();
    dl.writeOffset = startOffset;

    const req = http.createHttp();
    this.activeReq = req;

    let lastSpeedTime = Date.now();
    let lastSpeedBytes = startOffset;
    let currentSpeed = 0;

    const resetStallTimer = (): void => {
      this.clearStallTimer();
      this.stallTimerId = setTimeout(() => {
        dl.stalled = true;
        try {
          req.destroy();
        } catch (_e) {
          // Ignore
        }
      }, STALL_TIMEOUT_MS);
    };

    try {
      req.on('headersReceive', (header: Object) => {
        if (startOffset > 0 && headerHasContentRange(header)) {
          dl.serverHonoredRange = true;
        }
      });

      req.on('dataReceive', (data: ArrayBuffer) => {
        if (this.cancelled || dl.writeError !== null) {
          return;
        }
        resetStallTimer();
        try {
          if (!dl.receivedFirstChunk) {
            dl.receivedFirstChunk = true;
            if (startOffset > 0 && dl.serverHonoredRange) {
              dl.fileHandle = fs.openSync(partPath, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE);
              dl.writeOffset = startOffset;
            } else {
              dl.fileHandle = fs.openSync(partPath, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
              dl.writeOffset = 0;
              lastSpeedBytes = 0;
            }
          }
          if (dl.fileHandle !== null && data.byteLength > 0) {
            fs.writeSync(dl.fileHandle.fd, data, { offset: dl.writeOffset, length: data.byteLength });
            dl.writeOffset += data.byteLength;
            const now = Date.now();
            const dt = now - lastSpeedTime;
            if (dt >= 400) {
              currentSpeed = Math.max(0, Math.round(((dl.writeOffset - lastSpeedBytes) * 1000) / dt));
              lastSpeedTime = now;
              lastSpeedBytes = dl.writeOffset;
              onChunkProgress(dl.writeOffset, currentSpeed);
            }
          }
        } catch (e) {
          dl.writeError = new Error(String(e));
          try {
            req.destroy();
          } catch (_d) {
            // Ignore
          }
        }
      });

      const options: http.HttpRequestOptions = {
        method: http.RequestMethod.GET,
        connectTimeout: 20000,
        readTimeout: 0,
        usingCache: false,
      };
      if (startOffset > 0) {
        options.resumeFrom = startOffset;
      }

      resetStallTimer();
      const statusCode = await req.requestInStream(url, options);
      this.clearStallTimer();

      if (this.cancelled) {
        throw new Error('CANCELLED');
      }
      if (dl.stalled) {
        throw new Error('Download stalled (timeout waiting for data)');
      }
      if (dl.writeError !== null) {
        throw dl.writeError;
      }
      if (statusCode === 416) {
        try {
          if (fs.accessSync(partPath)) {
            fs.unlinkSync(partPath);
          }
        } catch (_e) {
          // Ignore
        }
        throw new Error('HTTP 416 Range Not Satisfiable (reset partial file)');
      }
      if (statusCode !== 200 && statusCode !== 206) {
        throw new Error(`HTTP ${statusCode}`);
      }
      onChunkProgress(dl.writeOffset, currentSpeed);
    } finally {
      this.clearStallTimer();
      if (dl.fileHandle !== null) {
        try {
          fs.closeSync(dl.fileHandle.fd);
        } catch (_e) {
          // Ignore
        }
      }
      try {
        req.off('dataReceive');
        req.off('headersReceive');
        req.destroy();
      } catch (_e) {
        // Ignore
      }
      if (this.activeReq === req) {
        this.activeReq = null;
      }
    }

    const finalSize = getFileSizeSafe(partPath);
    if (finalSize !== expectedSize) {
      throw new Error(`Incomplete download (${finalSize}/${expectedSize} bytes)`);
    }
  }

  public async downloadAllPending(
    manifest: AssetManifest,
    filesDir: string,
    cacheDir: string,
    preferredMirrorId: string,
    customBaseUrl: string,
    lang: 'zh' | 'en',
    onProgress: (ev: DownloadProgressEvent) => void
  ): Promise<boolean> {
    this.cancelled = false;
    const mirrorQueue = this.buildMirrorQueue(manifest, preferredMirrorId, customBaseUrl);
    if (mirrorQueue.length === 0) {
      onProgress({
        phase: 'error',
        packIndex: 0,
        totalPacks: manifest.packs.length,
        packId: '',
        packFilename: '',
        mirrorName: '',
        packBytesDone: 0,
        packBytesTotal: 0,
        overallBytesDone: 0,
        overallBytesTotal: manifest.totalZipBytes,
        speedBytesPerSec: 0,
        message: lang === 'zh' ? '请先填写有效的自定义镜像地址（如 http://192.168.1.x:8765）' : 'Please enter a valid custom mirror URL',
      });
      return false;
    }

    const summary = checkAssetsStatus(
      `${filesDir}/../resfile_unused`,
      filesDir,
      cacheDir,
      false
    );
    // Compute completed baseline directly from manifest + installed state
    const installedState = loadInstalledState(filesDir);
    const pendingPacks: Array<AssetPackInfo> = [];
    let completedZipBytes = 0;
    let remainingUnpacked = 0;
    let maxPendingZip = 0;

    for (let i = 0; i < manifest.packs.length; i++) {
      const p = manifest.packs[i];
      const rec = findInstalledRecord(installedState, p.id);
      const aaDir = `${filesDir}/aa`;
      let ok = rec !== null && rec.sha256 === p.sha256 && fs.accessSync(aaDir);
      if (ok && p.files.length > 0) {
        ok = fs.accessSync(`${aaDir}/${p.files[0]}`) && fs.accessSync(`${aaDir}/${p.files[p.files.length - 1]}`);
      }
      if (ok) {
        completedZipBytes += p.sizeBytes;
      } else {
        pendingPacks.push(p);
        remainingUnpacked += p.unpackedBytes;
        if (p.sizeBytes > maxPendingZip) {
          maxPendingZip = p.sizeBytes;
        }
      }
    }
    void summary;

    if (pendingPacks.length === 0) {
      onProgress({
        phase: 'done',
        packIndex: manifest.packs.length,
        totalPacks: manifest.packs.length,
        packId: '',
        packFilename: '',
        mirrorName: '',
        packBytesDone: 0,
        packBytesTotal: 0,
        overallBytesDone: manifest.totalZipBytes,
        overallBytesTotal: manifest.totalZipBytes,
        speedBytesPerSec: 0,
        message: lang === 'zh' ? '资源包已全部就绪' : 'All asset packs are ready',
      });
      return true;
    }

    const freeBytes = await getFreeSpaceBytes(filesDir);
    const neededBytes = remainingUnpacked + maxPendingZip + EXTRA_SPACE_MARGIN_BYTES;
    if (freeBytes > 0 && freeBytes < neededBytes) {
      onProgress({
        phase: 'error',
        packIndex: manifest.packs.length - pendingPacks.length,
        totalPacks: manifest.packs.length,
        packId: pendingPacks[0].id,
        packFilename: pendingPacks[0].filename,
        mirrorName: '',
        packBytesDone: 0,
        packBytesTotal: pendingPacks[0].sizeBytes,
        overallBytesDone: completedZipBytes,
        overallBytesTotal: manifest.totalZipBytes,
        speedBytesPerSec: 0,
        message: lang === 'zh'
          ? `存储空间不足：当前剩余 ${formatBytesHuman(freeBytes)}，至少需要 ${formatBytesHuman(neededBytes)}`
          : `Insufficient storage: ${formatBytesHuman(freeBytes)} free, need at least ${formatBytesHuman(neededBytes)}`,
      });
      return false;
    }

    const dlDir = `${cacheDir}/asset_dl`;
    ensureDir(dlDir);

    let doneCount = manifest.packs.length - pendingPacks.length;

    for (let idx = 0; idx < pendingPacks.length; idx++) {
      if (this.cancelled) {
        onProgress({
          phase: 'paused',
          packIndex: doneCount,
          totalPacks: manifest.packs.length,
          packId: pendingPacks[idx].id,
          packFilename: pendingPacks[idx].filename,
          mirrorName: '',
          packBytesDone: getFileSizeSafe(getPartialZipPath(cacheDir, pendingPacks[idx].filename)),
          packBytesTotal: pendingPacks[idx].sizeBytes,
          overallBytesDone: completedZipBytes,
          overallBytesTotal: manifest.totalZipBytes,
          speedBytesPerSec: 0,
          message: lang === 'zh' ? '已暂停下载（保留断点，可随时继续）' : 'Download paused (resume point saved)',
        });
        return false;
      }

      const pack = pendingPacks[idx];
      const partPath = getPartialZipPath(cacheDir, pack.filename);
      let packDownloaded = false;
      let lastErrMsg = '';
      let usedMirrorLabel = '';

      for (let mIdx = 0; mIdx < mirrorQueue.length && !packDownloaded; mIdx++) {
        const mirror = mirrorQueue[mIdx];
        usedMirrorLabel = lang === 'zh' ? mirror.name : mirror.nameEn;
        const url = `${normalizeBaseUrl(mirror.baseUrl)}/${pack.filename}`;

        for (let attempt = 1; attempt <= 2 && !packDownloaded; attempt++) {
          if (this.cancelled) {
            break;
          }
          const initialPart = Math.min(getFileSizeSafe(partPath), pack.sizeBytes);
          onProgress({
            phase: 'downloading',
            packIndex: doneCount + 1,
            totalPacks: manifest.packs.length,
            packId: pack.id,
            packFilename: pack.filename,
            mirrorName: usedMirrorLabel,
            packBytesDone: initialPart,
            packBytesTotal: pack.sizeBytes,
            overallBytesDone: completedZipBytes + initialPart,
            overallBytesTotal: manifest.totalZipBytes,
            speedBytesPerSec: 0,
            message: lang === 'zh'
              ? `正在下载 ${pack.filename}（${usedMirrorLabel}${attempt > 1 ? ` · 重试 ${attempt}` : ''}）`
              : `Downloading ${pack.filename} (${usedMirrorLabel}${attempt > 1 ? ` · retry ${attempt}` : ''})`,
          });

          try {
            await this.downloadSinglePackFromUrl(url, partPath, pack.sizeBytes, (written: number, speed: number) => {
              onProgress({
                phase: 'downloading',
                packIndex: doneCount + 1,
                totalPacks: manifest.packs.length,
                packId: pack.id,
                packFilename: pack.filename,
                mirrorName: usedMirrorLabel,
                packBytesDone: written,
                packBytesTotal: pack.sizeBytes,
                overallBytesDone: completedZipBytes + written,
                overallBytesTotal: manifest.totalZipBytes,
                speedBytesPerSec: speed,
                message: lang === 'zh'
                  ? `正在下载 ${pack.filename}（${usedMirrorLabel}）`
                  : `Downloading ${pack.filename} (${usedMirrorLabel})`,
              });
            });

            // Verify SHA-256
            onProgress({
              phase: 'verifying',
              packIndex: doneCount + 1,
              totalPacks: manifest.packs.length,
              packId: pack.id,
              packFilename: pack.filename,
              mirrorName: usedMirrorLabel,
              packBytesDone: pack.sizeBytes,
              packBytesTotal: pack.sizeBytes,
              overallBytesDone: completedZipBytes + pack.sizeBytes,
              overallBytesTotal: manifest.totalZipBytes,
              speedBytesPerSec: 0,
              message: lang === 'zh'
                ? `正在校验 ${pack.filename} SHA-256...`
                : `Verifying ${pack.filename} SHA-256...`,
            });

            const actualSha = await computeFileSha256(partPath);
            if (actualSha.toLowerCase() !== pack.sha256.toLowerCase()) {
              try {
                fs.unlinkSync(partPath);
              } catch (_u) {
                // Ignore
              }
              throw new Error(`SHA-256 mismatch (got ${actualSha.substring(0, 12)}, expected ${pack.sha256.substring(0, 12)})`);
            }
            packDownloaded = true;
          } catch (e) {
            if (this.cancelled) {
              break;
            }
            const err = e as BusinessError;
            lastErrMsg = err.message ? `${err.code ?? ''} ${err.message}`.trim() : String(e);
            hilog.warn(LOG_DOMAIN, LOG_TAG, 'Download attempt %{public}d failed for %{public}s: %{public}s',
              attempt, url, lastErrMsg);
          }
        }
      }

      if (this.cancelled) {
        onProgress({
          phase: 'paused',
          packIndex: doneCount,
          totalPacks: manifest.packs.length,
          packId: pack.id,
          packFilename: pack.filename,
          mirrorName: usedMirrorLabel,
          packBytesDone: getFileSizeSafe(partPath),
          packBytesTotal: pack.sizeBytes,
          overallBytesDone: completedZipBytes + getFileSizeSafe(partPath),
          overallBytesTotal: manifest.totalZipBytes,
          speedBytesPerSec: 0,
          message: lang === 'zh' ? '已暂停下载（保留断点，可随时继续）' : 'Download paused (resume point saved)',
        });
        return false;
      }

      if (!packDownloaded) {
        onProgress({
          phase: 'error',
          packIndex: doneCount + 1,
          totalPacks: manifest.packs.length,
          packId: pack.id,
          packFilename: pack.filename,
          mirrorName: usedMirrorLabel,
          packBytesDone: getFileSizeSafe(partPath),
          packBytesTotal: pack.sizeBytes,
          overallBytesDone: completedZipBytes + getFileSizeSafe(partPath),
          overallBytesTotal: manifest.totalZipBytes,
          speedBytesPerSec: 0,
          message: lang === 'zh'
            ? `下载 ${pack.filename} 失败：${lastErrMsg}（可重试、切换镜像或本地导入）`
            : `Failed to download ${pack.filename}: ${lastErrMsg}`,
        });
        return false;
      }

      // Extract immediately and delete temporary archive to minimize peak storage overhead
      onProgress({
        phase: 'extracting',
        packIndex: doneCount + 1,
        totalPacks: manifest.packs.length,
        packId: pack.id,
        packFilename: pack.filename,
        mirrorName: usedMirrorLabel,
        packBytesDone: pack.sizeBytes,
        packBytesTotal: pack.sizeBytes,
        overallBytesDone: completedZipBytes + pack.sizeBytes,
        overallBytesTotal: manifest.totalZipBytes,
        speedBytesPerSec: 0,
        message: lang === 'zh'
          ? `正在解压 ${pack.filename}（${pack.fileCount} 个文件）...`
          : `Extracting ${pack.filename} (${pack.fileCount} files)...`,
      });

      try {
        await installVerifiedZipPack(partPath, pack, manifest, filesDir);
      } catch (e) {
        const err = e as BusinessError;
        const msg = err.message ? `${err.code ?? ''} ${err.message}`.trim() : String(e);
        onProgress({
          phase: 'error',
          packIndex: doneCount + 1,
          totalPacks: manifest.packs.length,
          packId: pack.id,
          packFilename: pack.filename,
          mirrorName: usedMirrorLabel,
          packBytesDone: pack.sizeBytes,
          packBytesTotal: pack.sizeBytes,
          overallBytesDone: completedZipBytes + pack.sizeBytes,
          overallBytesTotal: manifest.totalZipBytes,
          speedBytesPerSec: 0,
          message: lang === 'zh' ? `解压 ${pack.filename} 失败：${msg}` : `Failed to extract ${pack.filename}: ${msg}`,
        });
        return false;
      } finally {
        try {
          if (fs.accessSync(partPath)) {
            fs.unlinkSync(partPath);
          }
        } catch (_e) {
          // Ignore
        }
      }

      completedZipBytes += pack.sizeBytes;
      doneCount++;
    }

    onProgress({
      phase: 'done',
      packIndex: manifest.packs.length,
      totalPacks: manifest.packs.length,
      packId: '',
      packFilename: '',
      mirrorName: '',
      packBytesDone: 0,
      packBytesTotal: 0,
      overallBytesDone: manifest.totalZipBytes,
      overallBytesTotal: manifest.totalZipBytes,
      speedBytesPerSec: 0,
      message: lang === 'zh' ? '所有资源包已下载校验并解压完毕，正在进入游戏...' : 'All asset packs ready, launching game...',
    });
    return true;
  }
}

async function copyUriToFileAsync(srcUri: string, dstPath: string): Promise<void> {
  const src = fs.openSync(srcUri, fs.OpenMode.READ_ONLY);
  try {
    const dst = fs.openSync(dstPath, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
    try {
      const buf = new ArrayBuffer(COPY_CHUNK_BYTES);
      let offset = 0;
      while (true) {
        const n = await fs.read(src.fd, buf, { offset: offset, length: COPY_CHUNK_BYTES });
        if (n <= 0) {
          break;
        }
        await fs.write(dst.fd, buf, { offset: offset, length: n });
        offset += n;
      }
    } finally {
      fs.closeSync(dst.fd);
    }
  } finally {
    fs.closeSync(src.fd);
  }
}

export async function importLocalAssetZips(
  ctx: common.UIAbilityContext,
  manifest: AssetManifest,
  filesDir: string,
  cacheDir: string,
  lang: 'zh' | 'en',
  onStatus: (msg: string) => void
): Promise<ImportAssetsResult> {
  const dlDir = `${cacheDir}/asset_dl`;
  ensureDir(dlDir);
  const tmpZip = `${dlDir}/_local_import.zip`;

  try {
    const docPicker = new picker.DocumentViewPicker(ctx);
    const opts = new picker.DocumentSelectOptions();
    opts.maxSelectNumber = Math.max(12, manifest.packs.length + 2);
    opts.fileSuffixFilters = ['Silksong Asset Pack (.zip)|.zip'];
    const uris = await docPicker.select(opts);
    if (!uris || uris.length === 0) {
      return {
        ok: false,
        cancelled: true,
        importedCount: 0,
        skippedCount: 0,
        unmatchedFiles: [],
        detail: '',
      };
    }

    const state = loadInstalledState(filesDir);
    let importedCount = 0;
    let skippedCount = 0;
    const unmatched: Array<string> = [];

    for (let i = 0; i < uris.length; i++) {
      const uri = uris[i];
      const rawName = decodeURIComponent(uri.substring(uri.lastIndexOf('/') + 1));
      onStatus(lang === 'zh'
        ? `正在读取本地文件 (${i + 1}/${uris.length})：${rawName}...`
        : `Reading local file (${i + 1}/${uris.length}): ${rawName}...`);

      if (fs.accessSync(tmpZip)) {
        fs.unlinkSync(tmpZip);
      }
      await copyUriToFileAsync(uri, tmpZip);

      onStatus(lang === 'zh'
        ? `正在校验 SHA-256 (${i + 1}/${uris.length})：${rawName}...`
        : `Verifying SHA-256 (${i + 1}/${uris.length}): ${rawName}...`);
      const sha = await computeFileSha256(tmpZip);

      let matched: AssetPackInfo | null = null;
      for (let pIdx = 0; pIdx < manifest.packs.length; pIdx++) {
        if (manifest.packs[pIdx].sha256.toLowerCase() === sha.toLowerCase()) {
          matched = manifest.packs[pIdx];
          break;
        }
      }

      if (matched === null) {
        unmatched.push(rawName);
        if (fs.accessSync(tmpZip)) {
          fs.unlinkSync(tmpZip);
        }
        continue;
      }

      const existingRec = findInstalledRecord(state, matched.id);
      const aaDir = `${filesDir}/aa`;
      const alreadyOk = existingRec !== null &&
        existingRec.sha256 === matched.sha256 &&
        fs.accessSync(aaDir) &&
        (matched.files.length === 0 || fs.accessSync(`${aaDir}/${matched.files[0]}`));

      if (alreadyOk) {
        skippedCount++;
      } else {
        onStatus(lang === 'zh'
          ? `正在解压 ${matched.filename}（${matched.fileCount} 个文件）...`
          : `Extracting ${matched.filename} (${matched.fileCount} files)...`);
        await installVerifiedZipPack(tmpZip, matched, manifest, filesDir);
        importedCount++;
      }

      // Clean up any partial download for this pack too
      const partPath = getPartialZipPath(cacheDir, matched.filename);
      try {
        if (fs.accessSync(partPath)) {
          fs.unlinkSync(partPath);
        }
      } catch (_p) {
        // Ignore
      }
      if (fs.accessSync(tmpZip)) {
        fs.unlinkSync(tmpZip);
      }
    }

    return {
      ok: importedCount > 0 || skippedCount > 0,
      cancelled: false,
      importedCount: importedCount,
      skippedCount: skippedCount,
      unmatchedFiles: unmatched,
      detail: '',
    };
  } catch (e) {
    const err = e as BusinessError;
    return {
      ok: false,
      cancelled: false,
      importedCount: 0,
      skippedCount: 0,
      unmatchedFiles: [],
      detail: err.message ? `${err.code ?? ''} ${err.message}`.trim() : String(e),
    };
  } finally {
    try {
      if (fs.accessSync(tmpZip)) {
        fs.unlinkSync(tmpZip);
      }
    } catch (_e) {
      // Ignore
    }
  }
}
