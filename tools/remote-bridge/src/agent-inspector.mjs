import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

function readJsonSafe(filePath) {
  try {
    if (!fs.existsSync(filePath)) return null;
    return JSON.parse(fs.readFileSync(filePath, 'utf8'));
  } catch {
    return null;
  }
}

function writeJsonAtomic(filePath, obj) {
  fs.mkdirSync(path.dirname(filePath), { recursive: true });
  const tmp = `${filePath}.${process.pid}.tmp`;
  fs.writeFileSync(tmp, JSON.stringify(obj, null, 2) + '\n', 'utf8');
  fs.renameSync(tmp, filePath);
}

function listRecentFiles(rootDir, extension, maxAgeMs, maxFiles = 80, nameMatch = null) {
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

async function listRecentFilesAsync(rootDir, extension, maxAgeMs, maxFiles = 80, nameMatch = null) {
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

function startOfTodayMs(nowMs = Date.now()) {
  const now = new Date(nowMs);
  now.setHours(0, 0, 0, 0);
  return now.getTime();
}

function floorToHourMs(tsMs) {
  const d = new Date(tsMs);
  d.setMinutes(0, 0, 0);
  return d.getTime();
}

function pad2(n) {
  return String(n).padStart(2, '0');
}

function parseTimestampMs(value, fallbackMs = 0) {
  if (typeof value === 'number' && Number.isFinite(value)) {
    return value > 1e12 ? value : value * 1000;
  }
  if (typeof value === 'string' && value.trim()) {
    const parsed = Date.parse(value);
    if (!Number.isNaN(parsed)) return parsed;
  }
  return fallbackMs;
}

function readTailLines(filePath, maxBytes = 1024 * 1024) {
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

async function readTailLinesAsync(filePath, maxBytes = 1024 * 1024) {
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

function roundUsd(value) {
  return Math.round((Number(value) || 0) * 100) / 100;
}

function parseCodexTokenLines(lines, fallbackMtimeMs, fallbackModel = '') {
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

function parseClaudeUsageLines(lines, fallbackMtimeMs, fallbackModel = '') {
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

function parseAgyTranscriptLines(lines, fallbackMtimeMs, fallbackModel = '') {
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

export class AgentInspector {
  constructor(options = {}) {
    const home = options.homeDir || os.homedir();
    this.claudeDir = options.claudeDir || path.join(home, '.claude');
    this.codexDir = options.codexDir || path.join(home, '.codex');
    this.agyDir = options.agyDir || path.join(home, '.gemini', 'antigravity-cli');
    this.usageCacheTtlMs = options.usageCacheTtlMs ?? 5000;
    this._fileCache = new Map(); // path -> { mtimeMs, size, parsed }
    this._lastUsageSummary = null;
    this._lastUsageAt = 0;
    this._usagePromise = null;
  }

  getModelsConfig() {
    return {
      claude: this._readClaudeModelConfig(),
      codex: this._readCodexModelConfig(),
      agy: this._readAgyModelConfig(),
      updatedAt: Date.now(),
    };
  }

  updateModelConfig({ agent, model, reasoningEffort }) {
    const cleanAgent = String(agent || '').toLowerCase().trim();
    const cleanModel = String(model || '').trim();
    if (!cleanModel || cleanModel.length > 128 || /[\r\n]/.test(cleanModel)) {
      const err = new Error('Model name must be 1..128 single-line characters.');
      err.status = 400;
      throw err;
    }

    if (cleanAgent === 'claude') {
      const settingsPath = path.join(this.claudeDir, 'settings.json');
      const existing = readJsonSafe(settingsPath) || {};
      if (existing.env && typeof existing.env === 'object' && Object.prototype.hasOwnProperty.call(existing.env, 'ANTHROPIC_MODEL')) {
        existing.env.ANTHROPIC_MODEL = cleanModel;
      } else {
        existing.model = cleanModel;
      }
      writeJsonAtomic(settingsPath, existing);
      return this._readClaudeModelConfig();
    }

    if (cleanAgent === 'codex') {
      const configPath = path.join(this.codexDir, 'config.toml');
      fs.mkdirSync(this.codexDir, { recursive: true });
      const raw = fs.existsSync(configPath) ? fs.readFileSync(configPath, 'utf8') : '';
      let updated = this._upsertTomlTopLevelKey(raw, 'model', cleanModel);
      if (reasoningEffort !== undefined && String(reasoningEffort).trim()) {
        const cleanEffort = String(reasoningEffort).trim();
        if (!['low', 'medium', 'high', 'xhigh', 'max'].includes(cleanEffort)) {
          const err = new Error('reasoningEffort must be one of: low, medium, high, xhigh, max');
          err.status = 400;
          throw err;
        }
        updated = this._upsertTomlTopLevelKey(updated, 'model_reasoning_effort', cleanEffort);
      }
      const tmp = `${configPath}.${process.pid}.tmp`;
      fs.writeFileSync(tmp, updated, 'utf8');
      fs.renameSync(tmp, configPath);
      return this._readCodexModelConfig();
    }

    if (cleanAgent === 'agy' || cleanAgent === 'antigravity') {
      const settingsPath = path.join(this.agyDir, 'settings.json');
      const existing = readJsonSafe(settingsPath) || {};
      existing.model = cleanModel;
      writeJsonAtomic(settingsPath, existing);
      return this._readAgyModelConfig();
    }

    const err = new Error(`Unsupported agent: ${agent}`);
    err.status = 400;
    throw err;
  }

  getUsageSummary({ force = false } = {}) {
    const now = Date.now();
    if (!force && this._lastUsageSummary && this.usageCacheTtlMs > 0 && now - this._lastUsageAt < this.usageCacheTtlMs) {
      return this._lastUsageSummary;
    }
    const claudeRaw = this._readClaudeUsage(now);
    const codexRaw = this._readCodexUsage(now);
    const agyRaw = this._readAgyUsage(now);
    const summary = this._composeSummary(claudeRaw, codexRaw, agyRaw, now);
    this._lastUsageSummary = summary;
    this._lastUsageAt = now;
    return summary;
  }

  async getUsageSummaryAsync({ force = false } = {}) {
    const now = Date.now();
    if (!force && this._lastUsageSummary && this.usageCacheTtlMs > 0 && now - this._lastUsageAt < this.usageCacheTtlMs) {
      return this._lastUsageSummary;
    }
    if (this._usagePromise) {
      return this._usagePromise;
    }
    this._usagePromise = (async () => {
      const tsNow = Date.now();
      const [claudeRaw, codexRaw, agyRaw] = await Promise.all([
        this._readClaudeUsageAsync(tsNow),
        this._readCodexUsageAsync(tsNow),
        this._readAgyUsageAsync(tsNow),
      ]);
      const summary = this._composeSummary(claudeRaw, codexRaw, agyRaw, tsNow);
      this._lastUsageSummary = summary;
      this._lastUsageAt = summary.updatedAt;
      return summary;
    })().finally(() => {
      this._usagePromise = null;
    });
    return this._usagePromise;
  }

  _composeSummary(claudeRaw, codexRaw, agyRaw, nowMs) {
    const currentHourStart = floorToHourMs(nowMs);
    const oldest24hStart = currentHourStart - 23 * 3600 * 1000;
    const todayStart = startOfTodayMs(nowMs);
    const oldest7dStart = todayStart - 6 * 24 * 3600 * 1000;
    const dayNames = ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'];

    const buckets24h = Array.from({ length: 24 }, (_, idx) => {
      const startMs = oldest24hStart + idx * 3600 * 1000;
      const d = new Date(startMs);
      return {
        startMs,
        label: `${pad2(d.getHours())}:00`,
        claude: 0,
        codex: 0,
        agy: 0,
        total: 0,
      };
    });

    const buckets7d = Array.from({ length: 7 }, (_, idx) => {
      const startMs = oldest7dStart + idx * 24 * 3600 * 1000;
      const d = new Date(startMs);
      return {
        startMs,
        label: dayNames[d.getDay()],
        dateLabel: `${pad2(d.getMonth() + 1)}/${pad2(d.getDate())}`,
        claude: 0,
        codex: 0,
        agy: 0,
        total: 0,
      };
    });

    const models24hMap = new Map();
    const models7dMap = new Map();

    const recordModel = (map, provider, modelName, ev, costUsd) => {
      const cleanModel = String(modelName || '').trim() || provider;
      const key = `${provider}::${cleanModel}`;
      let entry = map.get(key);
      if (!entry) {
        entry = {
          model: cleanModel,
          provider,
          totalTokens: 0,
          inputTokens: 0,
          outputTokens: 0,
          cacheReadTokens: 0,
          cacheWriteTokens: 0,
          estimatedCostUsd: 0,
        };
        map.set(key, entry);
      }
      entry.totalTokens += ev.total;
      entry.inputTokens += ev.input;
      entry.outputTokens += ev.output;
      entry.cacheReadTokens += ev.cacheRead;
      entry.cacheWriteTokens += ev.cacheWrite;
      entry.estimatedCostUsd += costUsd;
    };

    const ingestEvents = (provider, events) => {
      for (const ev of events) {
        if (!ev || ev.total <= 0) continue;
        const costUsd = estimateTokenCostUsd(provider, ev.model, ev);

        if (ev.ts >= oldest24hStart) {
          const hourIdx = Math.floor((ev.ts - oldest24hStart) / (3600 * 1000));
          if (hourIdx >= 0 && hourIdx < 24) {
            buckets24h[hourIdx][provider] += ev.total;
            buckets24h[hourIdx].total += ev.total;
          }
          recordModel(models24hMap, provider, ev.model, ev, costUsd);
        }

        if (ev.ts >= oldest7dStart) {
          const dayIdx = Math.floor((ev.ts - oldest7dStart) / (24 * 3600 * 1000));
          if (dayIdx >= 0 && dayIdx < 7) {
            buckets7d[dayIdx][provider] += ev.total;
            buckets7d[dayIdx].total += ev.total;
          }
          recordModel(models7dMap, provider, ev.model, ev, costUsd);
        }
      }
    };

    ingestEvents('claude', claudeRaw.timelineEvents);
    ingestEvents('codex', codexRaw.timelineEvents);
    ingestEvents('agy', agyRaw.timelineEvents);

    const finalizeModels = (map) =>
      Array.from(map.values())
        .sort((a, b) => b.totalTokens - a.totalTokens)
        .slice(0, 12)
        .map((m) => ({ ...m, estimatedCostUsd: roundUsd(m.estimatedCostUsd) }));

    const claude = claudeRaw.summary;
    const codex = codexRaw.summary;
    const agy = agyRaw.summary;

    const totalPromptWeek =
      (claude.week.inputTokens + claude.week.cacheReadTokens + claude.week.cacheWriteTokens) +
      codex.week.inputTokens +
      (agy.week.inputTokens + agy.week.cacheReadTokens);
    const totalCacheReadWeek =
      claude.week.cacheReadTokens + codex.week.cacheReadTokens + agy.week.cacheReadTokens;

    return {
      claude,
      codex,
      agy,
      buckets24h,
      buckets7d,
      models24h: finalizeModels(models24hMap),
      models7d: finalizeModels(models7dMap),
      totals: {
        last24hTokens: claude.last24h.totalTokens + codex.last24h.totalTokens + agy.last24h.totalTokens,
        weekTokens: claude.week.totalTokens + codex.week.totalTokens + agy.week.totalTokens,
        estimatedCost24hUsd: roundUsd(claude.estimatedCost24hUsd + codex.estimatedCost24hUsd + agy.estimatedCost24hUsd),
        estimatedCostWeekUsd: roundUsd(claude.estimatedCostWeekUsd + codex.estimatedCostWeekUsd + agy.estimatedCostWeekUsd),
        cacheHitPercent: totalPromptWeek > 0 ? Math.round((totalCacheReadWeek / totalPromptWeek) * 100) : 0,
      },
      updatedAt: nowMs,
    };
  }

  async _getCachedFileParseAsync(file, parser) {
    const cached = this._fileCache.get(file.path);
    if (cached && cached.mtimeMs === file.mtimeMs && cached.size === file.size) {
      return cached.parsed;
    }
    const parsed = await parser(file);
    this._fileCache.set(file.path, { mtimeMs: file.mtimeMs, size: file.size, parsed });
    if (this._fileCache.size > 256) {
      const oldestKey = this._fileCache.keys().next().value;
      if (oldestKey) this._fileCache.delete(oldestKey);
    }
    return parsed;
  }

  _getCachedFileParse(file, parser) {
    const cached = this._fileCache.get(file.path);
    if (cached && cached.mtimeMs === file.mtimeMs && cached.size === file.size) {
      return cached.parsed;
    }
    const parsed = parser(file);
    this._fileCache.set(file.path, { mtimeMs: file.mtimeMs, size: file.size, parsed });
    if (this._fileCache.size > 256) {
      const oldestKey = this._fileCache.keys().next().value;
      if (oldestKey) this._fileCache.delete(oldestKey);
    }
    return parsed;
  }

  _readClaudeModelConfig() {
    const settingsPath = path.join(this.claudeDir, 'settings.json');
    const settings = readJsonSafe(settingsPath) || {};
    const env = settings.env && typeof settings.env === 'object' ? settings.env : {};
    const currentModel = String(env.ANTHROPIC_MODEL || settings.model || '');

    const candidates = new Set();
    if (currentModel) candidates.add(currentModel);
    for (const key of [
      'ANTHROPIC_DEFAULT_OPUS_MODEL',
      'ANTHROPIC_DEFAULT_SONNET_MODEL',
      'ANTHROPIC_DEFAULT_HAIKU_MODEL',
    ]) {
      if (typeof env[key] === 'string' && env[key].trim()) {
        candidates.add(env[key].trim());
      }
    }
    for (const alias of ['opus', 'sonnet', 'haiku']) {
      candidates.add(alias);
    }

    return {
      agent: 'claude',
      currentModel,
      availableModels: Array.from(candidates),
      supportsLiveSwitch: true,
      liveSwitchHint: '/model <model>',
    };
  }

  _readCodexModelConfig() {
    const configPath = path.join(this.codexDir, 'config.toml');
    const raw = fs.existsSync(configPath) ? fs.readFileSync(configPath, 'utf8') : '';
    const currentModel = this._readTomlTopLevelKey(raw, 'model');
    const reasoningEffort = this._readTomlTopLevelKey(raw, 'model_reasoning_effort');

    const candidates = new Set();
    if (currentModel) candidates.add(currentModel);
    for (const preset of ['gpt-5.4', 'gpt-5.3-codex', 'o3']) {
      candidates.add(preset);
    }

    return {
      agent: 'codex',
      currentModel,
      reasoningEffort,
      availableReasoningEfforts: ['low', 'medium', 'high', 'xhigh', 'max'],
      availableModels: Array.from(candidates),
      supportsLiveSwitch: true,
      liveSwitchHint: '/model <model>',
    };
  }

  _readAgyModelConfig() {
    const settingsPath = path.join(this.agyDir, 'settings.json');
    const settings = readJsonSafe(settingsPath) || {};
    const currentModel = String(settings.model || '');

    const candidates = new Set();
    if (currentModel) candidates.add(currentModel);
    for (const preset of ['Gemini 2.5 Pro', 'Gemini 2.5 Flash']) {
      candidates.add(preset);
    }

    return {
      agent: 'agy',
      currentModel,
      availableModels: Array.from(candidates),
      supportsLiveSwitch: true,
      liveSwitchHint: '/model <model>',
    };
  }

  _readTomlTopLevelKey(raw, key) {
    const lines = raw.split(/\r?\n/);
    const regex = new RegExp(`^\\s*${key}\\s*=\\s*"([^"]*)"`);
    for (const line of lines) {
      if (/^\s*\[/.test(line)) break; // Stop at first [section]
      const m = line.match(regex);
      if (m) return m[1];
    }
    return '';
  }

  _upsertTomlTopLevelKey(raw, key, value) {
    const escaped = value.replaceAll('\\', '\\\\').replaceAll('"', '\\"');
    const newline = raw.includes('\r\n') ? '\r\n' : '\n';
    const lines = raw ? raw.split(/\r?\n/) : [];
    const regex = new RegExp(`^\\s*${key}\\s*=`);
    let firstSectionIndex = lines.length;

    for (let i = 0; i < lines.length; i++) {
      if (/^\s*\[/.test(lines[i])) {
        firstSectionIndex = i;
        break;
      }
      if (regex.test(lines[i])) {
        lines[i] = `${key} = "${escaped}"`;
        return lines.join(newline);
      }
    }

    lines.splice(firstSectionIndex, 0, `${key} = "${escaped}"`);
    return lines.join(newline);
  }

  _aggregateClaudeParsed(parsedList, modelCfg, nowMs) {
    const todayStart = startOfTodayMs(nowMs);
    const cutoff24h = nowMs - 24 * 3600 * 1000;
    const cutoff7d = nowMs - 7 * 24 * 3600 * 1000;

    const today = { inputTokens: 0, outputTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, turns: 0 };
    const last24h = { inputTokens: 0, outputTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, turns: 0 };
    const week = { inputTokens: 0, outputTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, turns: 0 };
    const timelineEvents = [];
    let latestSession = null;
    let cost24h = 0;
    let costWeek = 0;
    let sessions7d = 0;
    let latestUpdatedAt = 0;

    for (const parsed of parsedList) {
      let sessionTokens = 0;
      let hasWeekEvent = false;
      for (const e of parsed.entries) {
        if (e.ts < cutoff7d) continue;
        hasWeekEvent = true;
        if (e.ts > latestUpdatedAt) latestUpdatedAt = e.ts;
        const model = e.model || parsed.sessionModel || modelCfg.currentModel || 'claude';
        const cost = estimateTokenCostUsd('claude', model, e);

        week.inputTokens += e.input;
        week.outputTokens += e.output;
        week.cacheReadTokens += e.cacheRead;
        week.cacheWriteTokens += e.cacheWrite;
        week.totalTokens += e.total;
        week.turns += 1;
        costWeek += cost;

        if (e.ts >= cutoff24h) {
          last24h.inputTokens += e.input;
          last24h.outputTokens += e.output;
          last24h.cacheReadTokens += e.cacheRead;
          last24h.cacheWriteTokens += e.cacheWrite;
          last24h.totalTokens += e.total;
          last24h.turns += 1;
          cost24h += cost;
        }

        if (e.ts >= todayStart) {
          today.inputTokens += e.input;
          today.outputTokens += e.output;
          today.cacheReadTokens += e.cacheRead;
          today.cacheWriteTokens += e.cacheWrite;
          today.totalTokens += e.total;
          today.turns += 1;
        }
        sessionTokens += e.total;
        timelineEvents.push({ ...e, model });
      }
      if (hasWeekEvent) sessions7d += 1;

      if (!latestSession && parsed.entries.length > 0) {
        latestSession = {
          model: parsed.sessionModel || modelCfg.currentModel,
          totalTokens: sessionTokens,
          turns: parsed.entries.length,
          updatedAt: parsed.sessionUpdatedAt,
        };
      }
    }

    const promptTotal = week.inputTokens + week.cacheReadTokens + week.cacheWriteTokens;
    const cacheHitPercent = promptTotal > 0 ? Math.round((week.cacheReadTokens / promptTotal) * 100) : 0;

    return {
      timelineEvents,
      summary: {
        agent: 'claude',
        currentModel: latestSession?.model || modelCfg.currentModel,
        today,
        last24h,
        week,
        latestSession,
        rateLimits: null,
        estimatedCost24hUsd: roundUsd(cost24h),
        estimatedCostWeekUsd: roundUsd(costWeek),
        cacheHitPercent,
        sessions7d,
        turns7d: week.turns,
        updatedAt: latestUpdatedAt || latestSession?.updatedAt || 0,
      },
    };
  }

  _readClaudeUsage(nowMs = Date.now()) {
    const modelCfg = this._readClaudeModelConfig();
    const projectsDir = path.join(this.claudeDir, 'projects');
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const files = listRecentFiles(projectsDir, '.jsonl', sevenDaysMs, 80);
    const parsedList = files.map((file) =>
      this._getCachedFileParse(file, (f) => parseClaudeUsageLines(readTailLines(f.path, 1024 * 1024), f.mtimeMs, modelCfg.currentModel))
    );
    return this._aggregateClaudeParsed(parsedList, modelCfg, nowMs);
  }

  async _readClaudeUsageAsync(nowMs = Date.now()) {
    const modelCfg = this._readClaudeModelConfig();
    const projectsDir = path.join(this.claudeDir, 'projects');
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const files = await listRecentFilesAsync(projectsDir, '.jsonl', sevenDaysMs, 80);
    const parsedList = [];
    for (const file of files) {
      parsedList.push(
        await this._getCachedFileParseAsync(file, async (f) =>
          parseClaudeUsageLines(await readTailLinesAsync(f.path, 1024 * 1024), f.mtimeMs, modelCfg.currentModel)
        )
      );
    }
    return this._aggregateClaudeParsed(parsedList, modelCfg, nowMs);
  }

  _aggregateCodexParsed(parsedList, modelCfg, nowMs) {
    const todayStart = startOfTodayMs(nowMs);
    const cutoff24h = nowMs - 24 * 3600 * 1000;
    const cutoff7d = nowMs - 7 * 24 * 3600 * 1000;

    const today = { inputTokens: 0, outputTokens: 0, cacheReadTokens: 0, totalTokens: 0, sessions: 0 };
    const last24h = { inputTokens: 0, outputTokens: 0, cacheReadTokens: 0, totalTokens: 0, sessions: 0 };
    const week = { inputTokens: 0, outputTokens: 0, cacheReadTokens: 0, totalTokens: 0, sessions: 0 };
    const timelineEvents = [];
    let latestSession = null;
    let latestRateLimits = null;
    let latestRateLimitsUpdatedAt = 0;
    let latestUpdatedAt = 0;
    let cost24h = 0;
    let costWeek = 0;

    for (const parsed of parsedList) {
      const { events, deltas, contextWindow, sessionRateLimits, rateLimitsUpdatedAt, lastTs, sessionModel } = parsed;
      const lastEvent = events.length > 0 ? events[events.length - 1] : null;
      const effectiveModel = sessionModel || modelCfg.currentModel || 'codex';

      if (lastEvent) {
        if (lastTs > latestUpdatedAt) latestUpdatedAt = lastTs;
        week.inputTokens += lastEvent.input;
        week.outputTokens += lastEvent.output;
        week.cacheReadTokens += lastEvent.cached;
        week.totalTokens += lastEvent.total;
        week.sessions += 1;

        // Compute only today's delta for multi-day resumed sessions instead of counting cumulative history.
        if (lastEvent.ts >= todayStart) {
          let preToday = null;
          for (const ev of events) {
            if (ev.ts < todayStart) preToday = ev;
          }
          const baseInput = preToday ? preToday.input : 0;
          const baseOutput = preToday ? preToday.output : 0;
          const baseCached = preToday ? preToday.cached : 0;
          const baseTotal = preToday ? preToday.total : 0;
          today.inputTokens += Math.max(0, lastEvent.input - baseInput);
          today.outputTokens += Math.max(0, lastEvent.output - baseOutput);
          today.cacheReadTokens += Math.max(0, lastEvent.cached - baseCached);
          today.totalTokens += Math.max(0, lastEvent.total - baseTotal);
          today.sessions += 1;
        }

        let had24h = false;
        for (const d of deltas) {
          if (d.ts < cutoff7d) continue;
          const model = d.model || effectiveModel;
          const cost = estimateTokenCostUsd('codex', model, d);
          costWeek += cost;
          if (d.ts >= cutoff24h) {
            had24h = true;
            last24h.inputTokens += d.input;
            last24h.outputTokens += d.output;
            last24h.cacheReadTokens += d.cacheRead;
            last24h.totalTokens += d.total;
            cost24h += cost;
          }
          timelineEvents.push({ ...d, model });
        }
        if (had24h) last24h.sessions += 1;

        if (!latestSession) {
          latestSession = {
            model: effectiveModel,
            totalTokens: lastEvent.total,
            inputTokens: lastEvent.input,
            outputTokens: lastEvent.output,
            contextWindow,
            updatedAt: lastTs,
          };
        }
      }

      if (!latestRateLimits && sessionRateLimits) {
        latestRateLimits = this._normalizeCodexRateLimits(sessionRateLimits);
        latestRateLimitsUpdatedAt = rateLimitsUpdatedAt || lastTs;
      }
    }

    const cacheHitPercent = week.inputTokens > 0 ? Math.round((week.cacheReadTokens / week.inputTokens) * 100) : 0;

    return {
      timelineEvents,
      summary: {
        agent: 'codex',
        currentModel: latestSession?.model || modelCfg.currentModel,
        reasoningEffort: modelCfg.reasoningEffort,
        today,
        last24h,
        week,
        latestSession,
        rateLimits: latestRateLimits,
        rateLimitsUpdatedAt: latestRateLimitsUpdatedAt,
        estimatedCost24hUsd: roundUsd(cost24h),
        estimatedCostWeekUsd: roundUsd(costWeek),
        cacheHitPercent,
        sessions7d: week.sessions,
        turns7d: timelineEvents.length,
        updatedAt: latestUpdatedAt || latestRateLimitsUpdatedAt || 0,
      },
    };
  }

  _readCodexUsage(nowMs = Date.now()) {
    const modelCfg = this._readCodexModelConfig();
    const sessionsDir = path.join(this.codexDir, 'sessions');
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const files = listRecentFiles(sessionsDir, '.jsonl', sevenDaysMs, 80);
    const parsedList = files.map((file) =>
      this._getCachedFileParse(file, (f) => parseCodexTokenLines(readTailLines(f.path, 1024 * 1024), f.mtimeMs, modelCfg.currentModel))
    );
    return this._aggregateCodexParsed(parsedList, modelCfg, nowMs);
  }

  async _readCodexUsageAsync(nowMs = Date.now()) {
    const modelCfg = this._readCodexModelConfig();
    const sessionsDir = path.join(this.codexDir, 'sessions');
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const files = await listRecentFilesAsync(sessionsDir, '.jsonl', sevenDaysMs, 80);
    const parsedList = [];
    for (const file of files) {
      parsedList.push(
        await this._getCachedFileParseAsync(file, async (f) =>
          parseCodexTokenLines(await readTailLinesAsync(f.path, 1024 * 1024), f.mtimeMs, modelCfg.currentModel)
        )
      );
    }
    return this._aggregateCodexParsed(parsedList, modelCfg, nowMs);
  }

  _normalizeCodexRateLimits(raw) {
    const normWindow = (w) => {
      if (!w || typeof w !== 'object') return null;
      return {
        usedPercent: Number(w.used_percent ?? w.usedPercent ?? 0),
        windowMinutes: Number(w.window_minutes ?? w.windowMinutes ?? 0),
        resetsAt: w.resets_at ?? w.resetsAt ?? null,
      };
    };
    return {
      primary: normWindow(raw.primary),
      secondary: normWindow(raw.secondary),
    };
  }

  _aggregateAgyParsed(parsedTranscripts, historyCounts, modelCfg, nowMs) {
    const todayStart = startOfTodayMs(nowMs);
    const cutoff24h = nowMs - 24 * 3600 * 1000;
    const cutoff7d = nowMs - 7 * 24 * 3600 * 1000;

    const today = { inputTokens: 0, outputTokens: 0, cacheReadTokens: 0, totalTokens: 0, turns: 0 };
    const last24h = { inputTokens: 0, outputTokens: 0, cacheReadTokens: 0, totalTokens: 0, turns: 0 };
    const week = { inputTokens: 0, outputTokens: 0, cacheReadTokens: 0, totalTokens: 0, turns: 0 };
    const timelineEvents = [];
    let latestModel = modelCfg.currentModel;
    let latestSessionTokens = 0;
    let latestUpdatedAt = historyCounts.lastActiveAt || 0;
    let cost24h = 0;
    let costWeek = 0;
    let sessions7d = 0;

    for (const parsed of parsedTranscripts) {
      let sessionTokens = 0;
      let hasWeekEvent = false;
      for (const e of parsed.entries) {
        if (e.ts < cutoff7d) continue;
        hasWeekEvent = true;
        if (e.ts > latestUpdatedAt) latestUpdatedAt = e.ts;
        const model = e.model || parsed.sessionModel || modelCfg.currentModel || 'antigravity';
        const cost = estimateTokenCostUsd('agy', model, e);

        week.inputTokens += e.input;
        week.outputTokens += e.output;
        week.cacheReadTokens += e.cacheRead;
        week.totalTokens += e.total;
        week.turns += 1;
        costWeek += cost;

        if (e.ts >= cutoff24h) {
          last24h.inputTokens += e.input;
          last24h.outputTokens += e.output;
          last24h.cacheReadTokens += e.cacheRead;
          last24h.totalTokens += e.total;
          last24h.turns += 1;
          cost24h += cost;
        }
        if (e.ts >= todayStart) {
          today.inputTokens += e.input;
          today.outputTokens += e.output;
          today.cacheReadTokens += e.cacheRead;
          today.totalTokens += e.total;
          today.turns += 1;
        }
        sessionTokens += e.total;
        timelineEvents.push({ ...e, model });
      }
      if (hasWeekEvent) {
        sessions7d += 1;
        if (latestSessionTokens === 0) {
          latestSessionTokens = sessionTokens;
          if (parsed.sessionModel) latestModel = parsed.sessionModel;
        }
      }
    }

    // Preserve history.jsonl turn counts when transcript.jsonl files are absent.
    if (week.turns === 0 && historyCounts.totalRecentTurns > 0) {
      today.turns = historyCounts.todayTurns;
      last24h.turns = historyCounts.todayTurns;
      week.turns = historyCounts.totalRecentTurns;
    }

    const promptTotal = week.inputTokens + week.cacheReadTokens;
    const cacheHitPercent = promptTotal > 0 ? Math.round((week.cacheReadTokens / promptTotal) * 100) : 0;

    return {
      timelineEvents,
      summary: {
        agent: 'agy',
        currentModel: latestModel || modelCfg.currentModel,
        today,
        last24h,
        week,
        latestSession: latestUpdatedAt
          ? { model: latestModel || modelCfg.currentModel, totalTokens: latestSessionTokens, updatedAt: latestUpdatedAt }
          : null,
        rateLimits: null,
        estimatedCost24hUsd: roundUsd(cost24h),
        estimatedCostWeekUsd: roundUsd(costWeek),
        cacheHitPercent,
        sessions7d,
        turns7d: week.turns,
        updatedAt: latestUpdatedAt,
      },
    };
  }

  _readAgyHistoryFallback(todayStart) {
    const historyPath = path.join(this.agyDir, 'history.jsonl');
    let todayTurns = 0;
    let totalRecentTurns = 0;
    let lastActiveAt = 0;
    if (fs.existsSync(historyPath)) {
      try {
        lastActiveAt = fs.statSync(historyPath).mtimeMs;
      } catch {
        // ignore
      }
      const lines = readTailLines(historyPath, 128 * 1024);
      for (const line of lines) {
        if (!line.trim()) continue;
        totalRecentTurns += 1;
        try {
          const obj = JSON.parse(line);
          const ts = parseTimestampMs(obj.timestamp ?? obj.createdAt ?? obj.time, 0);
          if (ts >= todayStart) todayTurns += 1;
          if (ts > lastActiveAt) lastActiveAt = ts;
        } catch {
          // non-JSON history lines still count
        }
      }
    }
    return { todayTurns, totalRecentTurns, lastActiveAt };
  }

  async _readAgyHistoryFallbackAsync(todayStart) {
    const historyPath = path.join(this.agyDir, 'history.jsonl');
    let todayTurns = 0;
    let totalRecentTurns = 0;
    let lastActiveAt = 0;
    try {
      const stat = await fs.promises.stat(historyPath);
      lastActiveAt = stat.mtimeMs;
      const lines = await readTailLinesAsync(historyPath, 128 * 1024);
      for (const line of lines) {
        if (!line.trim()) continue;
        totalRecentTurns += 1;
        try {
          const obj = JSON.parse(line);
          const ts = parseTimestampMs(obj.timestamp ?? obj.createdAt ?? obj.time, 0);
          if (ts >= todayStart) todayTurns += 1;
          if (ts > lastActiveAt) lastActiveAt = ts;
        } catch {
          // non-JSON history lines still count
        }
      }
    } catch {
      // history.jsonl absent
    }
    return { todayTurns, totalRecentTurns, lastActiveAt };
  }

  _readAgyUsage(nowMs = Date.now()) {
    const modelCfg = this._readAgyModelConfig();
    const brainDir = path.join(this.agyDir, 'brain');
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const files = listRecentFiles(brainDir, '.jsonl', sevenDaysMs, 80, 'transcript.jsonl');
    const parsedTranscripts = files.map((file) =>
      this._getCachedFileParse(file, (f) => parseAgyTranscriptLines(readTailLines(f.path, 1536 * 1024), f.mtimeMs, modelCfg.currentModel))
    );
    const historyCounts = this._readAgyHistoryFallback(startOfTodayMs(nowMs));
    return this._aggregateAgyParsed(parsedTranscripts, historyCounts, modelCfg, nowMs);
  }

  async _readAgyUsageAsync(nowMs = Date.now()) {
    const modelCfg = this._readAgyModelConfig();
    const brainDir = path.join(this.agyDir, 'brain');
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const files = await listRecentFilesAsync(brainDir, '.jsonl', sevenDaysMs, 80, 'transcript.jsonl');
    const parsedTranscripts = [];
    for (const file of files) {
      parsedTranscripts.push(
        await this._getCachedFileParseAsync(file, async (f) =>
          parseAgyTranscriptLines(await readTailLinesAsync(f.path, 1536 * 1024), f.mtimeMs, modelCfg.currentModel)
        )
      );
    }
    const historyCounts = await this._readAgyHistoryFallbackAsync(startOfTodayMs(nowMs));
    return this._aggregateAgyParsed(parsedTranscripts, historyCounts, modelCfg, nowMs);
  }
}
