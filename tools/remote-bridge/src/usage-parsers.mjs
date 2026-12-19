import fs from 'node:fs';
import path from 'node:path';
import readline from 'node:readline';
import { StringDecoder } from 'node:string_decoder';
import zlib from 'node:zlib';

const MAX_SANE_TOKENS = 1_000_000_000;

function saneTok(value) {
  const n = Number(value);
  if (!Number.isFinite(n) || n <= 0 || n > MAX_SANE_TOKENS) return 0;
  return Math.trunc(n);
}

function matchesFileName(fileName, nameMatch) {
  if (!nameMatch) return true;
  if (typeof nameMatch === 'function') return Boolean(nameMatch(fileName));
  if (Array.isArray(nameMatch)) return nameMatch.includes(fileName);
  if (nameMatch instanceof Set) return nameMatch.has(fileName);
  return fileName === nameMatch;
}

export function readJsonSafe(filePath) {
  try {
    if (!fs.existsSync(filePath)) return null;
    return JSON.parse(fs.readFileSync(filePath, 'utf8'));
  } catch {
    return null;
  }
}

export function writeJsonAtomic(filePath, obj) {
  fs.mkdirSync(path.dirname(filePath), { recursive: true });
  const tmp = `${filePath}.${process.pid}.tmp`;
  fs.writeFileSync(tmp, JSON.stringify(obj, null, 2) + '\n', 'utf8');
  fs.renameSync(tmp, filePath);
}

export function listRecentFiles(rootDir, extension, maxAgeMs, maxFiles = 2000, nameMatch = null, maxDepth = 8) {
  const results = [];
  if (!fs.existsSync(rootDir)) return results;
  const cutoff = Date.now() - maxAgeMs;

  const walk = (dir, depth) => {
    if (depth > maxDepth) return;
    let entries;
    try {
      entries = fs.readdirSync(dir, { withFileTypes: true });
    } catch {
      return;
    }
    for (const entry of entries) {
      const full = path.join(dir, entry.name);
      if (entry.isDirectory()) {
        walk(full, depth + 1);
      } else if (entry.isFile() && entry.name.endsWith(extension) && matchesFileName(entry.name, nameMatch)) {
        try {
          const stat = fs.statSync(full);
          if (stat.mtimeMs >= cutoff) {
            results.push({ path: full, mtimeMs: stat.mtimeMs, size: stat.size });
          }
        } catch {
          // ignore transient files
        }
      }
    }
  };

  walk(rootDir, 0);
  results.sort((a, b) => b.mtimeMs - a.mtimeMs);
  return maxFiles > 0 ? results.slice(0, maxFiles) : results;
}

export async function listRecentFilesAsync(rootDir, extension, maxAgeMs, maxFiles = 2000, nameMatch = null, maxDepth = 8) {
  const results = [];
  const cutoff = Date.now() - maxAgeMs;

  const walk = async (dir, depth) => {
    if (depth > maxDepth) return;
    let entries;
    try {
      entries = await fs.promises.readdir(dir, { withFileTypes: true });
    } catch {
      return;
    }
    for (const entry of entries) {
      const full = path.join(dir, entry.name);
      if (entry.isDirectory()) {
        await walk(full, depth + 1);
      } else if (entry.isFile() && entry.name.endsWith(extension) && matchesFileName(entry.name, nameMatch)) {
        try {
          const stat = await fs.promises.stat(full);
          if (stat.mtimeMs >= cutoff) {
            results.push({ path: full, mtimeMs: stat.mtimeMs, size: stat.size });
          }
        } catch {
          // ignore transient files
        }
      }
    }
  };

  await walk(rootDir, 0);
  results.sort((a, b) => b.mtimeMs - a.mtimeMs);
  return maxFiles > 0 ? results.slice(0, maxFiles) : results;
}

export function startOfTodayMs(nowMs = Date.now()) {
  const now = new Date(nowMs);
  now.setHours(0, 0, 0, 0);
  return now.getTime();
}

export function floorToHourMs(tsMs) {
  const d = new Date(tsMs);
  d.setMinutes(0, 0, 0);
  return d.getTime();
}

export function pad2(n) {
  return String(n).padStart(2, '0');
}

export function parseTimestampMs(value, fallbackMs = 0) {
  if (typeof value === 'number' && Number.isFinite(value)) {
    return value > 1e12 ? value : value * 1000;
  }
  if (typeof value === 'string' && value.trim()) {
    const parsed = Date.parse(value);
    if (!Number.isNaN(parsed)) return parsed;
  }
  return fallbackMs;
}

export function readLinesFiltered(filePath, predicate = null) {
  const lines = [];
  let fd = null;
  try {
    fd = fs.openSync(filePath, 'r');
    const buf = Buffer.allocUnsafe(65536);
    const decoder = new StringDecoder('utf8');
    let leftover = '';
    while (true) {
      const bytesRead = fs.readSync(fd, buf, 0, buf.length, null);
      if (bytesRead <= 0) break;
      const chunk = leftover + decoder.write(buf.subarray(0, bytesRead));
      let start = 0;
      while (true) {
        const nl = chunk.indexOf('\n', start);
        if (nl === -1) break;
        const end = nl > start && chunk.charCodeAt(nl - 1) === 13 ? nl - 1 : nl;
        const line = chunk.slice(start, end);
        if (line && (!predicate || predicate(line))) {
          lines.push(line);
        }
        start = nl + 1;
      }
      leftover = chunk.slice(start);
    }
    const tail = leftover + decoder.end();
    if (tail) {
      const clean = tail.endsWith('\r') ? tail.slice(0, -1) : tail;
      if (clean && (!predicate || predicate(clean))) {
        lines.push(clean);
      }
    }
    return lines;
  } catch {
    return [];
  } finally {
    if (fd !== null) {
      try {
        fs.closeSync(fd);
      } catch {
        // ignore
      }
    }
  }
}

export async function readLinesFilteredAsync(filePath, predicate = null) {
  const lines = [];
  try {
    const stream = fs.createReadStream(filePath, { encoding: 'utf8', highWaterMark: 65536 });
    const rl = readline.createInterface({ input: stream, crlfDelay: Infinity });
    for await (const line of rl) {
      if (line && (!predicate || predicate(line))) {
        lines.push(line);
      }
    }
    return lines;
  } catch {
    return [];
  }
}

export function readTailLines(filePath, maxBytes = 1024 * 1024) {
  try {
    const stat = fs.statSync(filePath);
    const readSize = Math.min(stat.size, maxBytes);
    if (readSize <= 0) return [];
    const fd = fs.openSync(filePath, 'r');
    try {
      const buf = Buffer.alloc(readSize);
      fs.readSync(fd, buf, 0, readSize, stat.size - readSize);
      return buf.toString('utf8').split(/\r?\n/);
    } finally {
      fs.closeSync(fd);
    }
  } catch {
    return [];
  }
}

export async function readTailLinesAsync(filePath, maxBytes = 1024 * 1024) {
  let handle = null;
  try {
    const stat = await fs.promises.stat(filePath);
    const readSize = Math.min(stat.size, maxBytes);
    if (readSize <= 0) return [];
    handle = await fs.promises.open(filePath, 'r');
    const buf = Buffer.alloc(readSize);
    await handle.read(buf, 0, readSize, stat.size - readSize);
    return buf.toString('utf8').split(/\r?\n/);
  } catch {
    return [];
  } finally {
    if (handle) {
      await handle.close().catch(() => {});
    }
  }
}

export function estimateTokenCostUsd(
  provider,
  model,
  { input = 0, output = 0, reasoning = 0, cacheRead = 0, cacheWrite = 0 } = {}
) {
  const m = String(model || '').toLowerCase();
  const p = String(provider || '').toLowerCase();
  const totalOutput = Number(output || 0) + Number(reasoning || 0);

  if (p === 'dsh' || m.includes('deepseek')) {
    const rates = { in: 0.28, cr: 0.028, cw: 0.28, out: 0.42 };
    return (input * rates.in + cacheRead * rates.cr + cacheWrite * rates.cw + totalOutput * rates.out) / 1e6;
  }

  if (p === 'claude' || (p === 'agy' && m.includes('claude'))) {
    let rates = { in: 3.0, out: 15.0, cr: 0.3, cw: 3.75 }; // Sonnet default
    if (m.includes('opus')) {
      rates = { in: 15.0, out: 75.0, cr: 1.5, cw: 18.75 };
    } else if (m.includes('haiku')) {
      rates = { in: 0.8, out: 4.0, cr: 0.08, cw: 1.0 };
    }
    return (input * rates.in + totalOutput * rates.out + cacheRead * rates.cr + cacheWrite * rates.cw) / 1e6;
  }

  if (p === 'codex') {
    let rates = { in: 2.5, out: 10.0, cr: 0.25 };
    if (m.includes('mini') || m.includes('nano')) {
      rates = { in: 0.4, out: 1.6, cr: 0.04 };
    } else if (m.includes('o3') || m.includes('pro')) {
      rates = { in: 10.0, out: 40.0, cr: 1.0 };
    }
    return (input * rates.in + cacheRead * rates.cr + totalOutput * rates.out) / 1e6;
  }

  // Antigravity (agy) / Gemini models
  let rates = { in: 1.25, out: 10.0, cr: 0.125, cw: 1.25 };
  if (m.includes('flash') || m.includes('lite') || m.includes('hydrogen')) {
    rates = { in: 0.3, out: 2.5, cr: 0.03, cw: 0.3 };
  }
  return (input * rates.in + cacheRead * rates.cr + cacheWrite * rates.cw + totalOutput * rates.out) / 1e6;
}

export function roundUsd(value) {
  return Math.round((Number(value) || 0) * 100) / 100;
}

export function claudeSessionKey(filePath) {
  const norm = String(filePath || '').replaceAll('\\', '/');
  const marker = '/subagents/';
  const idx = norm.lastIndexOf(marker);
  if (idx > 0) {
    const parentPath = norm.slice(0, idx);
    const slash = parentPath.lastIndexOf('/');
    const parentName = slash >= 0 ? parentPath.slice(slash + 1) : parentPath;
    if (parentName) return parentName;
  }
  const base = path.basename(norm);
  return base.endsWith('.jsonl') ? base.slice(0, -6) : base;
}

export function codexLinePreFilter(line) {
  return (
    line.includes('"turn_context"') ||
    line.includes('"session_meta"') ||
    line.includes('"thread_settings_applied"') ||
    line.includes('"token_usage_record"') ||
    line.includes('"token_count"') ||
    line.includes('"rate_limits"')
  );
}

export function claudeLinePreFilter(line) {
  return line.includes('"usage"');
}

export function agyLinePreFilter(line) {
  return line.includes('"input_tokens"') || line.includes('"output_tokens"') || line.includes('"cache_read_tokens"');
}

function extractCodexRawUsage(u) {
  if (!u || typeof u !== 'object') return null;
  const rawIn = saneTok(u.input_tokens);
  const cacheRead = Math.min(saneTok(u.cached_input_tokens), rawIn);
  const cacheWrite = saneTok(u.cache_write_input_tokens);
  const rawOut = saneTok(u.output_tokens);
  const reasoning = Math.min(saneTok(u.reasoning_output_tokens), rawOut);
  const totalRaw = saneTok(u.total_tokens) || rawIn + cacheWrite + rawOut;
  return { rawIn, cacheRead, cacheWrite, rawOut, reasoning, totalRaw };
}

function normalizeCodexDelta(rawIn, cacheRead, cacheWrite, rawOut, reasoning) {
  const clampedCr = Math.min(cacheRead, rawIn);
  const input = rawIn - clampedCr;
  const clampedReasoning = Math.min(reasoning, rawOut);
  const output = rawOut - clampedReasoning;
  const total = input + cacheWrite + clampedCr + output + clampedReasoning;
  return { input, cacheRead: clampedCr, cacheWrite, output, reasoning: clampedReasoning, total };
}

export function parseCodexTokenLines(lines, fallbackMtimeMs, fallbackModel = '') {
  const events = [];
  const deltas = [];
  let contextWindow = 0;
  let sessionRateLimits = null;
  let rateLimitsUpdatedAt = 0;
  let lastTs = fallbackMtimeMs;
  let activeModel = fallbackModel;
  let sessionThreadId = '';
  let pendingUsageRecord = null;
  const seenResponseIds = new Set();
  let prevTotal = null;
  let lastSnapKey = '';

  for (const line of lines) {
    if (!line || !codexLinePreFilter(line)) continue;

    let obj;
    try {
      obj = JSON.parse(line);
    } catch {
      continue;
    }

    const type = obj?.type;
    const payload = obj?.payload;

    if (type === 'session_meta') {
      if (!sessionThreadId && typeof payload?.id === 'string' && payload.id.trim()) {
        sessionThreadId = payload.id.trim();
      }
      const m = payload?.model || payload?.collaboration_mode?.settings?.model;
      if (typeof m === 'string' && m.trim()) activeModel = m.trim();
      continue;
    }

    if (type === 'turn_context' || type === 'thread_settings_applied') {
      const m = payload?.model || payload?.collaboration_mode?.settings?.model || payload?.settings?.model;
      if (typeof m === 'string' && m.trim()) activeModel = m.trim();
      continue;
    }

    if (type === 'token_usage_record' || payload?.type === 'token_usage_record') {
      const src = type === 'token_usage_record' ? (payload || obj) : payload;
      const responseId = typeof src?.response_id === 'string' ? src.response_id.trim() : '';
      const threadId = typeof src?.thread_id === 'string' ? src.thread_id.trim() : '';
      const m = src?.model;
      if (typeof m === 'string' && m.trim()) activeModel = m.trim();
      pendingUsageRecord = { responseId, threadId };
      continue;
    }

    if (!payload || payload.type !== 'token_count') continue;
    const ts = parseTimestampMs(obj.timestamp, fallbackMtimeMs);
    if (ts > lastTs) lastTs = ts;

    if (payload.info?.model_context_window) {
      contextWindow = Number(payload.info.model_context_window || 0);
    }
    if (payload.rate_limits && typeof payload.rate_limits === 'object') {
      if (!sessionRateLimits || ts >= rateLimitsUpdatedAt) {
        sessionRateLimits = payload.rate_limits;
        rateLimitsUpdatedAt = ts;
      }
    }

    const totU = extractCodexRawUsage(payload.info?.total_token_usage);
    const lastU = extractCodexRawUsage(payload.info?.last_token_usage);
    const rec = pendingUsageRecord;
    pendingUsageRecord = null;

    if (!totU && !lastU) continue;

    // Duplicate snapshot suppression: identical (total, last) pair emitted back-to-back.
    const snapKey = `${totU ? `${totU.rawIn}:${totU.cacheRead}:${totU.cacheWrite}:${totU.rawOut}:${totU.reasoning}` : ''}|${
      lastU ? `${lastU.rawIn}:${lastU.cacheRead}:${lastU.cacheWrite}:${lastU.rawOut}:${lastU.reasoning}` : ''
    }`;
    if (snapKey && snapKey === lastSnapKey) {
      continue;
    }
    lastSnapKey = snapKey;

    let skipEmit = false;
    let responseId = '';
    if (rec) {
      if (sessionThreadId && rec.threadId && rec.threadId !== sessionThreadId) {
        skipEmit = true;
      }
      if (rec.responseId) {
        responseId = rec.responseId;
        if (seenResponseIds.has(rec.responseId)) {
          skipEmit = true;
        } else if (!skipEmit) {
          seenResponseIds.add(rec.responseId);
        }
      }
    }

    let delta = null;
    if (lastU && (lastU.rawIn > 0 || lastU.rawOut > 0 || lastU.cacheWrite > 0)) {
      delta = normalizeCodexDelta(lastU.rawIn, lastU.cacheRead, lastU.cacheWrite, lastU.rawOut, lastU.reasoning);
    } else if (totU) {
      if (!prevTotal || totU.totalRaw < prevTotal.totalRaw) {
        delta = normalizeCodexDelta(totU.rawIn, totU.cacheRead, totU.cacheWrite, totU.rawOut, totU.reasoning);
      } else {
        const dIn = Math.max(0, totU.rawIn - prevTotal.rawIn);
        const dCr = Math.max(0, totU.cacheRead - prevTotal.cacheRead);
        const dCw = Math.max(0, totU.cacheWrite - prevTotal.cacheWrite);
        const dOut = Math.max(0, totU.rawOut - prevTotal.rawOut);
        const dReas = Math.max(0, totU.reasoning - prevTotal.reasoning);
        delta = normalizeCodexDelta(dIn, dCr, dCw, dOut, dReas);
      }
    }

    if (totU) {
      if (!prevTotal || totU.totalRaw >= prevTotal.totalRaw) {
        prevTotal = totU;
      } else {
        // Monotonic reset (new turn/session counter reset)
        prevTotal = totU;
      }
      const normTot = normalizeCodexDelta(totU.rawIn, totU.cacheRead, totU.cacheWrite, totU.rawOut, totU.reasoning);
      events.push({
        ts,
        model: activeModel,
        input: normTot.input,
        output: normTot.output,
        reasoning: normTot.reasoning,
        cached: normTot.cacheRead,
        cacheWrite: normTot.cacheWrite,
        total: normTot.total,
      });
    }

    if (!skipEmit && delta && delta.total > 0) {
      deltas.push({
        ts,
        model: activeModel,
        responseId,
        input: delta.input,
        output: delta.output,
        reasoning: delta.reasoning,
        cacheRead: delta.cacheRead,
        cacheWrite: delta.cacheWrite,
        total: delta.total,
      });
    }
  }
  return { events, deltas, contextWindow, sessionRateLimits, rateLimitsUpdatedAt, lastTs, sessionModel: activeModel };
}

export function isBetterClaudeEntry(candidate, existing) {
  const candOut = (candidate.output || 0) + (candidate.reasoning || 0);
  const existOut = (existing.output || 0) + (existing.reasoning || 0);
  if (candOut !== existOut) return candOut > existOut;
  return (candidate.total || 0) > (existing.total || 0);
}

export function parseClaudeUsageLines(lines, fallbackMtimeMs, fallbackModel = '') {
  const entries = [];
  const msgIdToIndex = new Map();
  let sessionModel = fallbackModel;
  let sessionUpdatedAt = fallbackMtimeMs;

  for (const line of lines) {
    if (!line || !line.includes('"usage"')) continue;
    let obj;
    try {
      obj = JSON.parse(line);
    } catch {
      continue;
    }
    if (typeof obj?.type === 'string' && obj.type && obj.type !== 'assistant') continue;
    const usage = obj?.message?.usage;
    if (!usage || typeof usage !== 'object') continue;

    const rawModel = obj?.message?.model ? String(obj.message.model).trim() : '';
    if (rawModel && (rawModel === '<synthetic>' || rawModel.toLowerCase().includes('synthetic'))) {
      continue;
    }

    const input = saneTok(usage.input_tokens);
    const rawOutput = saneTok(usage.output_tokens);
    const thinking = saneTok(usage.output_tokens_details?.thinking_tokens);
    const reasoning = thinking;
    const output = rawOutput >= thinking ? rawOutput - thinking : rawOutput;
    const cacheRead = saneTok(usage.cache_read_input_tokens);
    const cacheWrite = saneTok(usage.cache_creation_input_tokens);
    const total = input + output + reasoning + cacheRead + cacheWrite;
    if (total <= 0) continue;

    const ts = parseTimestampMs(obj.timestamp, fallbackMtimeMs);
    const model = rawModel || sessionModel;
    if (rawModel) sessionModel = rawModel;
    if (ts > sessionUpdatedAt) sessionUpdatedAt = ts;

    const msgId = typeof obj?.message?.id === 'string' ? obj.message.id.trim() : '';
    const entry = { msgId, model, input, output, reasoning, cacheRead, cacheWrite, total, ts };

    if (msgId) {
      const existingIdx = msgIdToIndex.get(msgId);
      if (existingIdx !== undefined) {
        if (isBetterClaudeEntry(entry, entries[existingIdx])) {
          entries[existingIdx] = entry;
        }
        continue;
      }
      msgIdToIndex.set(msgId, entries.length);
    }
    entries.push(entry);
  }
  return { entries, sessionModel, sessionUpdatedAt };
}

export function parseAgyTranscriptLines(lines, fallbackMtimeMs, fallbackModel = '') {
  const entries = [];
  const stepIndexToPos = new Map();
  let sessionModel = fallbackModel;
  let sessionUpdatedAt = fallbackMtimeMs;

  for (const line of lines) {
    if (!line || !agyLinePreFilter(line)) continue;
    let obj;
    try {
      obj = JSON.parse(line);
    } catch {
      continue;
    }
    if (typeof obj?.type === 'string' && obj.type && obj.type !== 'PLANNER_RESPONSE') continue;
    if (typeof obj?.status === 'string' && obj.status && obj.status !== 'DONE') continue;
    if (typeof obj.input_tokens !== 'number' && typeof obj.output_tokens !== 'number') continue;

    const input = saneTok(obj.input_tokens);
    const cacheRead = saneTok(obj.cache_read_tokens);
    const cacheWrite = saneTok(obj.cache_write_tokens);
    const rawOutput = saneTok(obj.output_tokens);
    const thinking = saneTok(obj.thinking_tokens ?? obj.reasoning_tokens);
    const reasoning = thinking;
    const output = thinking > 0 && rawOutput >= thinking ? rawOutput - thinking : rawOutput;
    const total = input + cacheWrite + cacheRead + output + reasoning;
    if (total <= 0) continue;

    const ts = parseTimestampMs(obj.created_at ?? obj.timestamp, fallbackMtimeMs);
    const model = typeof obj.model === 'string' && obj.model.trim() ? obj.model.trim() : sessionModel;
    if (model) sessionModel = model;
    if (ts > sessionUpdatedAt) sessionUpdatedAt = ts;

    const entry = { model: model || 'antigravity', input, output, reasoning, cacheRead, cacheWrite, total, ts };
    if (typeof obj.step_index === 'number' && Number.isFinite(obj.step_index)) {
      const existingPos = stepIndexToPos.get(obj.step_index);
      if (existingPos !== undefined) {
        if (entry.total >= entries[existingPos].total) {
          entries[existingPos] = entry;
        }
        continue;
      }
      stepIndexToPos.set(obj.step_index, entries.length);
    }
    entries.push(entry);
  }
  return { entries, sessionModel, sessionUpdatedAt };
}

const ZSTD_FRAME_MAGIC = Buffer.from([0x28, 0xb5, 0x2f, 0xfd]);
const MAX_ZSTD_DECOMPRESSED_BYTES = 64 * 1024 * 1024;

export function decompressConcatenatedZstd(buffer) {
  if (!Buffer.isBuffer(buffer) || buffer.length < 4 || typeof zlib.zstdDecompressSync !== 'function') {
    return null;
  }
  const offsets = [];
  let pos = 0;
  while ((pos = buffer.indexOf(ZSTD_FRAME_MAGIC, pos)) !== -1) {
    offsets.push(pos);
    pos += 4;
  }
  if (offsets.length === 0) {
    return null;
  }

  const chunks = [];
  let totalBytes = 0;
  let i = 0;
  while (i < offsets.length) {
    const start = offsets[i];
    let decompressed = false;
    for (let j = i + 1; j <= offsets.length; j += 1) {
      const end = j < offsets.length ? offsets[j] : buffer.length;
      try {
        const chunk = zlib.zstdDecompressSync(buffer.subarray(start, end));
        totalBytes += chunk.length;
        if (totalBytes > MAX_ZSTD_DECOMPRESSED_BYTES) {
          return Buffer.concat(chunks);
        }
        chunks.push(chunk);
        i = j;
        decompressed = true;
        break;
      } catch {
        // Either truncated frame or false-positive magic bytes inside compressed payload; try extending to next magic.
      }
    }
    if (!decompressed) {
      i += 1;
    }
  }
  return chunks.length > 0 ? Buffer.concat(chunks) : null;
}

export function parseDshSessionLines(lines, fallbackMtimeMs, fallbackModel = '') {
  const entries = [];
  let sessionModel = fallbackModel || '';
  let sessionUpdatedAt = 0;

  for (const line of lines) {
    if (!line || !line.includes('"assistant/message"') || !line.includes('"usage"')) continue;
    let obj;
    try {
      obj = JSON.parse(line);
    } catch {
      continue;
    }
    if (obj?.type !== 'assistant/message') continue;
    const usage = obj?.data?.usage;
    if (!usage || typeof usage !== 'object') continue;

    // In DeepSeek Harness logs, inputTokens is already uncached input (verified against session_projcache totals).
    const input = saneTok(usage.inputTokens);
    const cacheRead = saneTok(usage.cacheReadTokens);
    const cacheWrite = saneTok(usage.cacheWriteTokens);
    const rawOut = saneTok(usage.outputTokens);
    const rawReasoning = saneTok(usage.reasoningTokens);
    const reasoning = Math.min(rawReasoning, rawOut);
    const output = rawOut - reasoning;
    const total = input + cacheWrite + cacheRead + output + reasoning;
    if (total <= 0) continue;

    const rawModel = typeof obj?.data?.message?.source?.model === 'string' ? obj.data.message.source.model.trim() : '';
    if (rawModel) sessionModel = rawModel;
    const ts = parseTimestampMs(obj.time ?? obj.timestamp, fallbackMtimeMs);
    if (ts > sessionUpdatedAt) sessionUpdatedAt = ts;

    const turn = typeof obj?.data?.turn === 'number' && Number.isFinite(obj.data.turn) ? obj.data.turn : null;
    entries.push({
      model: rawModel || sessionModel || 'deepseek',
      input,
      output,
      reasoning,
      cacheRead,
      cacheWrite,
      total,
      ts,
      turn,
      turns: 1,
    });
  }

  return {
    entries,
    sessionModel: sessionModel || fallbackModel || '',
    sessionUpdatedAt: sessionUpdatedAt || fallbackMtimeMs,
  };
}

export function parseDshSessionZstdBuffer(buffer, fallbackMtimeMs, fallbackModel = '') {
  const decompressed = decompressConcatenatedZstd(buffer);
  if (!decompressed || decompressed.length === 0) {
    return { entries: [], sessionModel: fallbackModel || '', sessionUpdatedAt: fallbackMtimeMs };
  }
  const text = decompressed.toString('utf8');
  return parseDshSessionLines(text.split(/\r?\n/), fallbackMtimeMs, fallbackModel);
}

export function parseDshProjCacheJson(obj, fallbackMtimeMs, fallbackModel = '') {
  const record = obj?.record;
  const rows = record?.rows;
  const totals = rows?.tokenUsage?.val?.totals;
  if (!totals || typeof totals !== 'object') {
    return { entries: [], sessionModel: fallbackModel || '', sessionUpdatedAt: fallbackMtimeMs };
  }

  const input = saneTok(totals.uncachedInputTokens);
  const cacheWrite = saneTok(totals.cacheWriteTokens);
  const cacheRead = saneTok(totals.cacheReadTokens);
  const rawOut = saneTok(totals.outputTokens);
  const rawReasoning = saneTok(totals.reasoningTokens);
  const reasoning = Math.min(rawReasoning, rawOut);
  const output = rawOut - reasoning;
  const total = input + cacheWrite + cacheRead + output + reasoning;
  if (total <= 0) {
    return { entries: [], sessionModel: fallbackModel || '', sessionUpdatedAt: fallbackMtimeMs };
  }

  const lastPromptAt = parseTimestampMs(rows?.sessionListMetadata?.val?.lastPromptAt, 0);
  const createdAt = parseTimestampMs(record?.identity?.createdAt, 0);
  const ts = lastPromptAt || createdAt || fallbackMtimeMs;

  const rawModel = typeof rows?.modelSelection?.val?.lastUsed?.model === 'string'
    ? rows.modelSelection.val.lastUsed.model.trim()
    : '';
  const model = rawModel || fallbackModel || 'deepseek';
  const lastTurn = Number(rows?.turnBoundary?.val?.lastTurn || 0);
  const turns = Number.isFinite(lastTurn) && lastTurn > 0 && lastTurn <= 100000 ? Math.trunc(lastTurn) : 1;

  return {
    entries: [{
      model,
      input,
      output,
      reasoning,
      cacheRead,
      cacheWrite,
      total,
      ts,
      turn: null,
      turns,
    }],
    sessionModel: model,
    sessionUpdatedAt: ts,
  };
}
