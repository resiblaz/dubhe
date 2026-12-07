import fs from 'node:fs';
import path from 'node:path';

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

export function listRecentFiles(rootDir, extension, maxAgeMs, maxFiles = 80, nameMatch = null) {
  const results = [];
  if (!fs.existsSync(rootDir)) return results;
  const cutoff = Date.now() - maxAgeMs;

  const walk = (dir, depth) => {
    if (depth > 6) return;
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
      } else if (entry.isFile() && entry.name.endsWith(extension) && (!nameMatch || entry.name === nameMatch)) {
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
  return results.slice(0, maxFiles);
}

export async function listRecentFilesAsync(rootDir, extension, maxAgeMs, maxFiles = 80, nameMatch = null) {
  const results = [];
  const cutoff = Date.now() - maxAgeMs;

  const walk = async (dir, depth) => {
    if (depth > 6) return;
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
      } else if (entry.isFile() && entry.name.endsWith(extension) && (!nameMatch || entry.name === nameMatch)) {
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
  return results.slice(0, maxFiles);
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

export function estimateTokenCostUsd(provider, model, { input = 0, output = 0, cacheRead = 0, cacheWrite = 0 } = {}) {
  const m = String(model || '').toLowerCase();
  const p = String(provider || '').toLowerCase();

  if (p === 'claude') {
    let rates = { in: 3.0, out: 15.0, cr: 0.3, cw: 3.75 }; // Sonnet default
    if (m.includes('opus')) {
      rates = { in: 15.0, out: 75.0, cr: 1.5, cw: 18.75 };
    } else if (m.includes('haiku')) {
      rates = { in: 0.8, out: 4.0, cr: 0.08, cw: 1.0 };
    }
    return (input * rates.in + output * rates.out + cacheRead * rates.cr + cacheWrite * rates.cw) / 1e6;
  }

  if (p === 'codex') {
    let rates = { in: 2.5, out: 10.0, cr: 0.25 };
    if (m.includes('mini') || m.includes('nano')) {
      rates = { in: 0.4, out: 1.6, cr: 0.04 };
    } else if (m.includes('o3') || m.includes('pro')) {
      rates = { in: 10.0, out: 40.0, cr: 1.0 };
    }
    const nonCached = Math.max(0, input - cacheRead);
    return (nonCached * rates.in + cacheRead * rates.cr + output * rates.out) / 1e6;
  }

  // Antigravity (agy) / Gemini models
  let rates = { in: 1.25, out: 10.0, cr: 0.125 };
  if (m.includes('flash') || m.includes('lite')) {
    rates = { in: 0.3, out: 2.5, cr: 0.03 };
  }
  return (input * rates.in + cacheRead * rates.cr + output * rates.out) / 1e6;
}

export function roundUsd(value) {
  return Math.round((Number(value) || 0) * 100) / 100;
}

export function parseCodexTokenLines(lines, fallbackMtimeMs, fallbackModel = '') {
  const events = [];
  const deltas = [];
  let contextWindow = 0;
  let sessionRateLimits = null;
  let rateLimitsUpdatedAt = 0;
  let lastTs = fallbackMtimeMs;
  let activeModel = fallbackModel;
  let prev = null;

  for (const line of lines) {
    if (!line) continue;
    const isTurnCtx = line.includes('"turn_context"') || line.includes('"session_meta"');
    const isToken = line.includes('"token_count"') || line.includes('"rate_limits"');
    if (!isTurnCtx && !isToken) continue;

    let obj;
    try {
      obj = JSON.parse(line);
    } catch {
      continue;
    }

    if (obj?.type === 'turn_context' || obj?.type === 'session_meta') {
      const m = obj?.payload?.model || obj?.payload?.collaboration_mode?.settings?.model;
      if (typeof m === 'string' && m.trim()) {
        activeModel = m.trim();
      }
      continue;
    }

    const payload = obj?.payload;
    if (!payload || payload.type !== 'token_count') continue;
    const ts = parseTimestampMs(obj.timestamp, fallbackMtimeMs);
    if (ts > lastTs) lastTs = ts;

    if (payload.info?.total_token_usage) {
      const u = payload.info.total_token_usage;
      const input = Number(u.input_tokens || 0);
      const output = Number(u.output_tokens || 0);
      const cached = Number(u.cached_input_tokens || 0);
      const cacheWrite = Number(u.cache_write_input_tokens || 0);
      const total = Number(u.total_tokens || input + output);
      const ev = { ts, model: activeModel, input, output, cached, cacheWrite, total };
      events.push(ev);

      if (!prev || total < prev.total) {
        deltas.push({
          ts,
          model: activeModel,
          input,
          output,
          cacheRead: cached,
          cacheWrite,
          total,
        });
      } else {
        const dIn = Math.max(0, input - prev.input);
        const dOut = Math.max(0, output - prev.output);
        const dCr = Math.max(0, cached - prev.cached);
        const dCw = Math.max(0, cacheWrite - prev.cacheWrite);
        const dTot = Math.max(0, total - prev.total);
        if (dTot > 0 || dIn > 0 || dOut > 0) {
          deltas.push({
            ts,
            model: activeModel,
            input: dIn,
            output: dOut,
            cacheRead: dCr,
            cacheWrite: dCw,
            total: dTot,
          });
        }
      }
      prev = ev;
    }

    if (payload.info?.model_context_window) {
      contextWindow = Number(payload.info.model_context_window || 0);
    }
    if (payload.rate_limits && typeof payload.rate_limits === 'object') {
      sessionRateLimits = payload.rate_limits;
      rateLimitsUpdatedAt = ts;
    }
  }
  return { events, deltas, contextWindow, sessionRateLimits, rateLimitsUpdatedAt, lastTs, sessionModel: activeModel };
}

export function parseClaudeUsageLines(lines, fallbackMtimeMs, fallbackModel = '') {
  const entries = [];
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
    const usage = obj?.message?.usage;
    if (!usage || typeof usage !== 'object') continue;
    const input = Number(usage.input_tokens || 0);
    const output = Number(usage.output_tokens || 0);
    const cacheRead = Number(usage.cache_read_input_tokens || 0);
    const cacheWrite = Number(usage.cache_creation_input_tokens || 0);
    const total = input + output + cacheRead + cacheWrite;
    const ts = parseTimestampMs(obj.timestamp, fallbackMtimeMs);
    const model = obj?.message?.model ? String(obj.message.model) : sessionModel;
    if (obj?.message?.model) sessionModel = String(obj.message.model);
    if (ts > sessionUpdatedAt) sessionUpdatedAt = ts;
    entries.push({ model, input, output, cacheRead, cacheWrite, total, ts });
  }
  return { entries, sessionModel, sessionUpdatedAt };
}

export function parseAgyTranscriptLines(lines, fallbackMtimeMs, fallbackModel = '') {
  const entries = [];
  let sessionModel = fallbackModel;
  let sessionUpdatedAt = fallbackMtimeMs;
  for (const line of lines) {
    if (!line || (!line.includes('"input_tokens"') && !line.includes('"output_tokens"'))) continue;
    let obj;
    try {
      obj = JSON.parse(line);
    } catch {
      continue;
    }
    if (typeof obj.input_tokens !== 'number' && typeof obj.output_tokens !== 'number') continue;
    const input = Number(obj.input_tokens || 0);
    const output = Number(obj.output_tokens || 0);
    const cacheRead = Number(obj.cache_read_tokens || 0);
    const total = input + output + cacheRead;
    if (total <= 0) continue;
    const ts = parseTimestampMs(obj.created_at ?? obj.timestamp, fallbackMtimeMs);
    const model = typeof obj.model === 'string' && obj.model.trim() ? obj.model.trim() : sessionModel;
    if (model) sessionModel = model;
    if (ts > sessionUpdatedAt) sessionUpdatedAt = ts;
    entries.push({ model: model || 'antigravity', input, output, cacheRead, cacheWrite: 0, total, ts });
  }
  return { entries, sessionModel, sessionUpdatedAt };
}
