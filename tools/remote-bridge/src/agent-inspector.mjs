import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {
  agyLinePreFilter,
  claudeLinePreFilter,
  claudeSessionKey,
  codexLinePreFilter,
  estimateTokenCostUsd,
  floorToHourMs,
  isBetterClaudeEntry,
  listRecentFiles,
  listRecentFilesAsync,
  pad2,
  parseAgyTranscriptLines,
  parseClaudeUsageLines,
  parseCodexTokenLines,
  parseDshProjCacheJson,
  parseDshSessionZstdBuffer,
  parseTimestampMs,
  readJsonSafe,
  readLinesFiltered,
  readLinesFilteredAsync,
  readTailLines,
  readTailLinesAsync,
  roundUsd,
  startOfTodayMs,
  writeJsonAtomic,
} from './usage-parsers.mjs';

export { estimateTokenCostUsd };

export class AgentInspector {
  constructor(options = {}) {
    const home = options.homeDir || os.homedir();
    this.claudeDir = options.claudeDir || path.join(home, '.claude');
    this.codexDir = options.codexDir || path.join(home, '.codex');
    this.agyDir = options.agyDir || path.join(home, '.gemini', 'antigravity-cli');
    this.dshDir = options.dshDir || (options.homeDir ? path.join(home, '.dsh') : (process.env.DSH_HOME || path.join(home, '.dsh')));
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
      dsh: this._readDshModelConfig(),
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
    const dshRaw = this._readDshUsage(now);
    const summary = this._composeSummary(claudeRaw, codexRaw, agyRaw, dshRaw, now);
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
      const [claudeRaw, codexRaw, agyRaw, dshRaw] = await Promise.all([
        this._readClaudeUsageAsync(tsNow),
        this._readCodexUsageAsync(tsNow),
        this._readAgyUsageAsync(tsNow),
        this._readDshUsageAsync(tsNow),
      ]);
      const summary = this._composeSummary(claudeRaw, codexRaw, agyRaw, dshRaw, tsNow);
      this._lastUsageSummary = summary;
      this._lastUsageAt = summary.updatedAt;
      return summary;
    })().finally(() => {
      this._usagePromise = null;
    });
    return this._usagePromise;
  }

  _composeSummary(claudeRaw, codexRaw, agyRaw, dshRaw, nowMs) {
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
        dsh: 0,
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
        dsh: 0,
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
          reasoningTokens: 0,
          cacheReadTokens: 0,
          cacheWriteTokens: 0,
          estimatedCostUsd: 0,
        };
        map.set(key, entry);
      }
      entry.totalTokens += ev.total;
      entry.inputTokens += ev.input;
      entry.outputTokens += ev.output;
      entry.reasoningTokens += ev.reasoning || 0;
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
    ingestEvents('dsh', dshRaw.timelineEvents);

    const finalizeModels = (map) =>
      Array.from(map.values())
        .sort((a, b) => b.totalTokens - a.totalTokens)
        .slice(0, 12)
        .map((m) => ({ ...m, estimatedCostUsd: roundUsd(m.estimatedCostUsd) }));

    const claude = claudeRaw.summary;
    const codex = codexRaw.summary;
    const agy = agyRaw.summary;
    const dsh = dshRaw.summary;

    const totalPromptWeek =
      (claude.week.inputTokens + claude.week.cacheReadTokens + claude.week.cacheWriteTokens) +
      (codex.week.inputTokens + codex.week.cacheReadTokens + (codex.week.cacheWriteTokens || 0)) +
      (agy.week.inputTokens + agy.week.cacheReadTokens + (agy.week.cacheWriteTokens || 0)) +
      (dsh.week.inputTokens + dsh.week.cacheReadTokens + (dsh.week.cacheWriteTokens || 0));
    const totalCacheReadWeek =
      claude.week.cacheReadTokens + codex.week.cacheReadTokens + agy.week.cacheReadTokens + dsh.week.cacheReadTokens;

    return {
      claude,
      codex,
      agy,
      dsh,
      buckets24h,
      buckets7d,
      models24h: finalizeModels(models24hMap),
      models7d: finalizeModels(models7dMap),
      totals: {
        last24hTokens: claude.last24h.totalTokens + codex.last24h.totalTokens + agy.last24h.totalTokens + dsh.last24h.totalTokens,
        weekTokens: claude.week.totalTokens + codex.week.totalTokens + agy.week.totalTokens + dsh.week.totalTokens,
        estimatedCost24hUsd: roundUsd(claude.estimatedCost24hUsd + codex.estimatedCost24hUsd + agy.estimatedCost24hUsd + dsh.estimatedCost24hUsd),
        estimatedCostWeekUsd: roundUsd(claude.estimatedCostWeekUsd + codex.estimatedCostWeekUsd + agy.estimatedCostWeekUsd + dsh.estimatedCostWeekUsd),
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
    if (this._fileCache.size > 4096) {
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
    if (this._fileCache.size > 4096) {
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

  _readDshModelConfig() {
    const candidates = ['deepseek-flash', 'deepseek-v4-pro', 'deepseek-chat', 'deepseek-reasoner'];
    return {
      agent: 'dsh',
      currentModel: '',
      availableModels: candidates,
      supportsLiveSwitch: false,
      liveSwitchHint: '/model',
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

    const today = { inputTokens: 0, outputTokens: 0, reasoningTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, turns: 0 };
    const last24h = { inputTokens: 0, outputTokens: 0, reasoningTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, turns: 0 };
    const week = { inputTokens: 0, outputTokens: 0, reasoningTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, turns: 0 };
    const timelineEvents = [];
    let latestSession = null;
    let cost24h = 0;
    let costWeek = 0;
    const weekSessionKeys = new Set();
    let latestUpdatedAt = 0;

    // Cross-file global message.id deduplication (keep highest output+reasoning, tie-break highest total).
    const deduped = [];
    const globalMsgIdToIndex = new Map();
    for (const parsed of parsedList) {
      const sessionKey = parsed.sessionKey || '';
      for (const e of parsed.entries) {
        const model = e.model || parsed.sessionModel || modelCfg.currentModel || 'claude';
        const wrapped = { ...e, model, sessionKey, sessionUpdatedAt: parsed.sessionUpdatedAt };
        if (e.msgId) {
          const existingIdx = globalMsgIdToIndex.get(e.msgId);
          if (existingIdx !== undefined) {
            if (isBetterClaudeEntry(wrapped, deduped[existingIdx])) {
              deduped[existingIdx] = wrapped;
            }
            continue;
          }
          globalMsgIdToIndex.set(e.msgId, deduped.length);
        }
        deduped.push(wrapped);
      }
    }

    const sessionTotals = new Map();
    const sessionTurns = new Map();
    const sessionLatest = new Map();

    for (const e of deduped) {
      if (e.ts < cutoff7d) continue;
      if (e.ts > latestUpdatedAt) latestUpdatedAt = e.ts;
      const cost = estimateTokenCostUsd('claude', e.model, e);

      week.inputTokens += e.input;
      week.outputTokens += e.output;
      week.reasoningTokens += e.reasoning || 0;
      week.cacheReadTokens += e.cacheRead;
      week.cacheWriteTokens += e.cacheWrite;
      week.totalTokens += e.total;
      week.turns += 1;
      costWeek += cost;

      if (e.ts >= cutoff24h) {
        last24h.inputTokens += e.input;
        last24h.outputTokens += e.output;
        last24h.reasoningTokens += e.reasoning || 0;
        last24h.cacheReadTokens += e.cacheRead;
        last24h.cacheWriteTokens += e.cacheWrite;
        last24h.totalTokens += e.total;
        last24h.turns += 1;
        cost24h += cost;
      }

      if (e.ts >= todayStart) {
        today.inputTokens += e.input;
        today.outputTokens += e.output;
        today.reasoningTokens += e.reasoning || 0;
        today.cacheReadTokens += e.cacheRead;
        today.cacheWriteTokens += e.cacheWrite;
        today.totalTokens += e.total;
        today.turns += 1;
      }

      const sk = e.sessionKey || `anon:${deduped.indexOf(e)}`;
      weekSessionKeys.add(sk);
      sessionTotals.set(sk, (sessionTotals.get(sk) || 0) + e.total);
      sessionTurns.set(sk, (sessionTurns.get(sk) || 0) + 1);
      const prevMeta = sessionLatest.get(sk);
      if (!prevMeta || e.ts >= prevMeta.updatedAt) {
        sessionLatest.set(sk, { model: e.model, updatedAt: e.ts });
      }
      timelineEvents.push(e);
    }

    for (const [sk, meta] of sessionLatest.entries()) {
      if (!latestSession || meta.updatedAt > latestSession.updatedAt) {
        latestSession = {
          model: meta.model || modelCfg.currentModel,
          totalTokens: sessionTotals.get(sk) || 0,
          turns: sessionTurns.get(sk) || 0,
          updatedAt: meta.updatedAt,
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
        sessions7d: weekSessionKeys.size,
        turns7d: week.turns,
        updatedAt: latestUpdatedAt || latestSession?.updatedAt || 0,
      },
    };
  }

  _readClaudeUsage(nowMs = Date.now()) {
    const modelCfg = this._readClaudeModelConfig();
    const projectsDir = path.join(this.claudeDir, 'projects');
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const files = listRecentFiles(projectsDir, '.jsonl', sevenDaysMs, 2000, null, 8);
    const parsedList = files.map((file) =>
      this._getCachedFileParse(file, (f) => ({
        ...parseClaudeUsageLines(readLinesFiltered(f.path, claudeLinePreFilter), f.mtimeMs, modelCfg.currentModel),
        sessionKey: claudeSessionKey(f.path),
      }))
    );
    return this._aggregateClaudeParsed(parsedList, modelCfg, nowMs);
  }

  async _readClaudeUsageAsync(nowMs = Date.now()) {
    const modelCfg = this._readClaudeModelConfig();
    const projectsDir = path.join(this.claudeDir, 'projects');
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const files = await listRecentFilesAsync(projectsDir, '.jsonl', sevenDaysMs, 2000, null, 8);
    const parsedList = [];
    for (const file of files) {
      parsedList.push(
        await this._getCachedFileParseAsync(file, async (f) => ({
          ...parseClaudeUsageLines(await readLinesFilteredAsync(f.path, claudeLinePreFilter), f.mtimeMs, modelCfg.currentModel),
          sessionKey: claudeSessionKey(f.path),
        }))
      );
    }
    return this._aggregateClaudeParsed(parsedList, modelCfg, nowMs);
  }

  _aggregateCodexParsed(parsedList, modelCfg, nowMs) {
    const todayStart = startOfTodayMs(nowMs);
    const cutoff24h = nowMs - 24 * 3600 * 1000;
    const cutoff7d = nowMs - 7 * 24 * 3600 * 1000;

    const today = { inputTokens: 0, outputTokens: 0, reasoningTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, sessions: 0 };
    const last24h = { inputTokens: 0, outputTokens: 0, reasoningTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, sessions: 0 };
    const week = { inputTokens: 0, outputTokens: 0, reasoningTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, sessions: 0 };
    const timelineEvents = [];
    const seenResponseIds = new Set();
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

      if (sessionRateLimits) {
        const rlTs = rateLimitsUpdatedAt || lastTs || 0;
        if (!latestRateLimits || rlTs >= latestRateLimitsUpdatedAt) {
          latestRateLimits = this._normalizeCodexRateLimits(sessionRateLimits);
          latestRateLimitsUpdatedAt = rlTs;
        }
      }

      let hadWeek = false;
      let had24h = false;
      let hadToday = false;
      let sessionMaxTs = 0;

      for (const d of deltas) {
        if (d.responseId) {
          if (seenResponseIds.has(d.responseId)) continue;
          seenResponseIds.add(d.responseId);
        }
        if (d.ts < cutoff7d) continue;
        hadWeek = true;
        if (d.ts > sessionMaxTs) sessionMaxTs = d.ts;
        if (d.ts > latestUpdatedAt) latestUpdatedAt = d.ts;

        const model = d.model || effectiveModel;
        const cost = estimateTokenCostUsd('codex', model, d);

        week.inputTokens += d.input;
        week.outputTokens += d.output;
        week.reasoningTokens += d.reasoning || 0;
        week.cacheReadTokens += d.cacheRead;
        week.cacheWriteTokens += d.cacheWrite || 0;
        week.totalTokens += d.total;
        costWeek += cost;

        if (d.ts >= cutoff24h) {
          had24h = true;
          last24h.inputTokens += d.input;
          last24h.outputTokens += d.output;
          last24h.reasoningTokens += d.reasoning || 0;
          last24h.cacheReadTokens += d.cacheRead;
          last24h.cacheWriteTokens += d.cacheWrite || 0;
          last24h.totalTokens += d.total;
          cost24h += cost;
        }

        if (d.ts >= todayStart) {
          hadToday = true;
          today.inputTokens += d.input;
          today.outputTokens += d.output;
          today.reasoningTokens += d.reasoning || 0;
          today.cacheReadTokens += d.cacheRead;
          today.cacheWriteTokens += d.cacheWrite || 0;
          today.totalTokens += d.total;
        }

        timelineEvents.push({ ...d, model });
      }

      if (hadWeek) week.sessions += 1;
      if (had24h) last24h.sessions += 1;
      if (hadToday) today.sessions += 1;

      if (lastEvent && (!latestSession || (sessionMaxTs || lastTs) > latestSession.updatedAt)) {
        latestSession = {
          model: effectiveModel,
          totalTokens: lastEvent.total,
          inputTokens: lastEvent.input,
          outputTokens: lastEvent.output,
          contextWindow,
          updatedAt: sessionMaxTs || lastTs,
        };
      }
    }

    const promptTotal = week.inputTokens + week.cacheWriteTokens + week.cacheReadTokens;
    const cacheHitPercent = promptTotal > 0 ? Math.round((week.cacheReadTokens / promptTotal) * 100) : 0;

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

  _mergeFileLists(lists) {
    const byPath = new Map();
    for (const list of lists) {
      for (const f of list) {
        if (!byPath.has(f.path)) byPath.set(f.path, f);
      }
    }
    return Array.from(byPath.values()).sort((a, b) => b.mtimeMs - a.mtimeMs);
  }

  _readCodexUsage(nowMs = Date.now()) {
    const modelCfg = this._readCodexModelConfig();
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const files = this._mergeFileLists([
      listRecentFiles(path.join(this.codexDir, 'sessions'), '.jsonl', sevenDaysMs, 2000, null, 8),
      listRecentFiles(path.join(this.codexDir, 'archived_sessions'), '.jsonl', sevenDaysMs, 2000, null, 8),
    ]);
    const parsedList = files.map((file) =>
      this._getCachedFileParse(file, (f) =>
        parseCodexTokenLines(readLinesFiltered(f.path, codexLinePreFilter), f.mtimeMs, modelCfg.currentModel)
      )
    );
    return this._aggregateCodexParsed(parsedList, modelCfg, nowMs);
  }

  async _readCodexUsageAsync(nowMs = Date.now()) {
    const modelCfg = this._readCodexModelConfig();
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const [activeFiles, archivedFiles] = await Promise.all([
      listRecentFilesAsync(path.join(this.codexDir, 'sessions'), '.jsonl', sevenDaysMs, 2000, null, 8),
      listRecentFilesAsync(path.join(this.codexDir, 'archived_sessions'), '.jsonl', sevenDaysMs, 2000, null, 8),
    ]);
    const files = this._mergeFileLists([activeFiles, archivedFiles]);
    const parsedList = [];
    for (const file of files) {
      parsedList.push(
        await this._getCachedFileParseAsync(file, async (f) =>
          parseCodexTokenLines(await readLinesFilteredAsync(f.path, codexLinePreFilter), f.mtimeMs, modelCfg.currentModel)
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

    const today = { inputTokens: 0, outputTokens: 0, reasoningTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, turns: 0 };
    const last24h = { inputTokens: 0, outputTokens: 0, reasoningTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, turns: 0 };
    const week = { inputTokens: 0, outputTokens: 0, reasoningTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, turns: 0 };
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
        week.reasoningTokens += e.reasoning || 0;
        week.cacheReadTokens += e.cacheRead;
        week.cacheWriteTokens += e.cacheWrite || 0;
        week.totalTokens += e.total;
        week.turns += 1;
        costWeek += cost;

        if (e.ts >= cutoff24h) {
          last24h.inputTokens += e.input;
          last24h.outputTokens += e.output;
          last24h.reasoningTokens += e.reasoning || 0;
          last24h.cacheReadTokens += e.cacheRead;
          last24h.cacheWriteTokens += e.cacheWrite || 0;
          last24h.totalTokens += e.total;
          last24h.turns += 1;
          cost24h += cost;
        }
        if (e.ts >= todayStart) {
          today.inputTokens += e.input;
          today.outputTokens += e.output;
          today.reasoningTokens += e.reasoning || 0;
          today.cacheReadTokens += e.cacheRead;
          today.cacheWriteTokens += e.cacheWrite || 0;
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

    const promptTotal = week.inputTokens + week.cacheWriteTokens + week.cacheReadTokens;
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

  _selectPreferredAgyTranscripts(files) {
    // When both transcript_full.jsonl and transcript.jsonl exist in the same conversation dir, prefer transcript_full.jsonl.
    const byDir = new Map();
    for (const f of files) {
      const dir = path.dirname(f.path);
      const isFull = path.basename(f.path) === 'transcript_full.jsonl';
      const existing = byDir.get(dir);
      if (!existing || (isFull && path.basename(existing.path) !== 'transcript_full.jsonl')) {
        byDir.set(dir, f);
      }
    }
    return Array.from(byDir.values()).sort((a, b) => b.mtimeMs - a.mtimeMs);
  }

  _readAgyUsage(nowMs = Date.now()) {
    const modelCfg = this._readAgyModelConfig();
    const brainDir = path.join(this.agyDir, 'brain');
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const rawFiles = listRecentFiles(brainDir, '.jsonl', sevenDaysMs, 2000, ['transcript_full.jsonl', 'transcript.jsonl'], 8);
    const files = this._selectPreferredAgyTranscripts(rawFiles);
    const parsedTranscripts = files.map((file) =>
      this._getCachedFileParse(file, (f) =>
        parseAgyTranscriptLines(readLinesFiltered(f.path, agyLinePreFilter), f.mtimeMs, modelCfg.currentModel)
      )
    );
    const historyCounts = this._readAgyHistoryFallback(startOfTodayMs(nowMs));
    return this._aggregateAgyParsed(parsedTranscripts, historyCounts, modelCfg, nowMs);
  }

  async _readAgyUsageAsync(nowMs = Date.now()) {
    const modelCfg = this._readAgyModelConfig();
    const brainDir = path.join(this.agyDir, 'brain');
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const rawFiles = await listRecentFilesAsync(brainDir, '.jsonl', sevenDaysMs, 2000, ['transcript_full.jsonl', 'transcript.jsonl'], 8);
    const files = this._selectPreferredAgyTranscripts(rawFiles);
    const parsedTranscripts = [];
    for (const file of files) {
      parsedTranscripts.push(
        await this._getCachedFileParseAsync(file, async (f) =>
          parseAgyTranscriptLines(await readLinesFilteredAsync(f.path, agyLinePreFilter), f.mtimeMs, modelCfg.currentModel)
        )
      );
    }
    const historyCounts = await this._readAgyHistoryFallbackAsync(startOfTodayMs(nowMs));
    return this._aggregateAgyParsed(parsedTranscripts, historyCounts, modelCfg, nowMs);
  }

  _selectPreferredDshZstdFiles(files) {
    // Prefer session.v4.jsonl.zstd over older session.jsonl.zstd within the same session UUID folder.
    const bySession = new Map();
    for (const f of files) {
      const base = path.basename(f.path).toLowerCase();
      if (!base.startsWith('session') || !base.endsWith('.jsonl.zstd')) continue;
      const sessionUuid = path.basename(path.dirname(f.path)).toLowerCase();
      if (!sessionUuid) continue;
      const isV4 = base === 'session.v4.jsonl.zstd';
      const existing = bySession.get(sessionUuid);
      if (!existing || (isV4 && path.basename(existing.path).toLowerCase() !== 'session.v4.jsonl.zstd') || f.mtimeMs > existing.mtimeMs) {
        bySession.set(sessionUuid, { ...f, sessionUuid });
      }
    }
    return Array.from(bySession.values()).sort((a, b) => b.mtimeMs - a.mtimeMs);
  }

  _aggregateDshParsed(parsedSessions, nowMs) {
    const todayStart = startOfTodayMs(nowMs);
    const cutoff24h = nowMs - 24 * 3600 * 1000;
    const cutoff7d = nowMs - 7 * 24 * 3600 * 1000;

    const today = { inputTokens: 0, outputTokens: 0, reasoningTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, turns: 0 };
    const last24h = { inputTokens: 0, outputTokens: 0, reasoningTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, turns: 0 };
    const week = { inputTokens: 0, outputTokens: 0, reasoningTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0, totalTokens: 0, turns: 0 };
    const timelineEvents = [];
    let latestModel = '';
    let latestSession = null;
    let latestUpdatedAt = 0;
    let cost24h = 0;
    let costWeek = 0;
    let sessions7d = 0;

    for (const parsed of parsedSessions) {
      let sessionTokens = 0;
      let sessionMaxTs = 0;
      let hasWeekEvent = false;
      const weekDistinctTurns = new Set();
      const dayDistinctTurns = new Set();
      const todayDistinctTurns = new Set();
      let weekFallbackTurns = 0;
      let dayFallbackTurns = 0;
      let todayFallbackTurns = 0;

      for (const e of parsed.entries) {
        if (e.ts < cutoff7d || e.total <= 0) continue;
        hasWeekEvent = true;
        if (e.ts > sessionMaxTs) sessionMaxTs = e.ts;
        if (e.ts > latestUpdatedAt) {
          latestUpdatedAt = e.ts;
          if (e.model) latestModel = e.model;
        }
        const model = e.model || parsed.sessionModel || 'deepseek';
        const cost = estimateTokenCostUsd('dsh', model, e);

        week.inputTokens += e.input;
        week.outputTokens += e.output;
        week.reasoningTokens += e.reasoning || 0;
        week.cacheReadTokens += e.cacheRead;
        week.cacheWriteTokens += e.cacheWrite || 0;
        week.totalTokens += e.total;
        if (e.turn !== null && e.turn !== undefined) weekDistinctTurns.add(e.turn);
        else weekFallbackTurns += e.turns || 1;
        costWeek += cost;

        if (e.ts >= cutoff24h) {
          last24h.inputTokens += e.input;
          last24h.outputTokens += e.output;
          last24h.reasoningTokens += e.reasoning || 0;
          last24h.cacheReadTokens += e.cacheRead;
          last24h.cacheWriteTokens += e.cacheWrite || 0;
          last24h.totalTokens += e.total;
          if (e.turn !== null && e.turn !== undefined) dayDistinctTurns.add(e.turn);
          else dayFallbackTurns += e.turns || 1;
          cost24h += cost;
        }

        if (e.ts >= todayStart) {
          today.inputTokens += e.input;
          today.outputTokens += e.output;
          today.reasoningTokens += e.reasoning || 0;
          today.cacheReadTokens += e.cacheRead;
          today.cacheWriteTokens += e.cacheWrite || 0;
          today.totalTokens += e.total;
          if (e.turn !== null && e.turn !== undefined) todayDistinctTurns.add(e.turn);
          else todayFallbackTurns += e.turns || 1;
        }

        sessionTokens += e.total;
        timelineEvents.push({ ...e, model });
      }

      if (hasWeekEvent) {
        sessions7d += 1;
        const sTurnsWeek = weekDistinctTurns.size > 0 ? weekDistinctTurns.size : weekFallbackTurns;
        const sTurns24h = dayDistinctTurns.size > 0 ? dayDistinctTurns.size : dayFallbackTurns;
        const sTurnsToday = todayDistinctTurns.size > 0 ? todayDistinctTurns.size : todayFallbackTurns;
        week.turns += sTurnsWeek;
        last24h.turns += sTurns24h;
        today.turns += sTurnsToday;

        if (!latestSession || sessionMaxTs > latestSession.updatedAt) {
          latestSession = {
            model: parsed.sessionModel || latestModel || 'deepseek',
            totalTokens: sessionTokens,
            turns: sTurnsWeek,
            updatedAt: sessionMaxTs,
          };
        }
      }
    }

    const promptTotal = week.inputTokens + week.cacheWriteTokens + week.cacheReadTokens;
    const cacheHitPercent = promptTotal > 0 ? Math.round((week.cacheReadTokens / promptTotal) * 100) : 0;

    return {
      timelineEvents,
      summary: {
        agent: 'dsh',
        currentModel: latestSession?.model || latestModel,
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
        updatedAt: latestUpdatedAt,
      },
    };
  }

  _readDshUsage(nowMs = Date.now()) {
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const sessionsDir = path.join(this.dshDir, 'sessions');
    const rawZstdFiles = listRecentFiles(sessionsDir, '.jsonl.zstd', sevenDaysMs, 2000, null, 4);
    const zstdFiles = this._selectPreferredDshZstdFiles(rawZstdFiles);

    const parsedSessions = [];
    const coveredUuids = new Set();
    for (const file of zstdFiles) {
      const parsed = this._getCachedFileParse(file, (f) => {
        try {
          return parseDshSessionZstdBuffer(fs.readFileSync(f.path), f.mtimeMs);
        } catch {
          return { entries: [], sessionModel: '', sessionUpdatedAt: f.mtimeMs };
        }
      });
      if (parsed.entries.length > 0) {
        coveredUuids.add(file.sessionUuid);
        parsedSessions.push(parsed);
      }
    }

    const projCacheDir = path.join(this.dshDir, 'storages', 'session_projcache', 'sessions');
    const projFiles = listRecentFiles(projCacheDir, '.json', sevenDaysMs, 2000, null, 0);
    for (const file of projFiles) {
      const uuid = path.basename(file.path, '.json').toLowerCase();
      if (coveredUuids.has(uuid)) continue;
      const parsed = this._getCachedFileParse(file, (f) => parseDshProjCacheJson(readJsonSafe(f.path), f.mtimeMs));
      if (parsed.entries.length > 0) {
        coveredUuids.add(uuid);
        parsedSessions.push(parsed);
      }
    }

    return this._aggregateDshParsed(parsedSessions, nowMs);
  }

  async _readDshUsageAsync(nowMs = Date.now()) {
    const sevenDaysMs = 7 * 24 * 3600 * 1000;
    const sessionsDir = path.join(this.dshDir, 'sessions');
    const projCacheDir = path.join(this.dshDir, 'storages', 'session_projcache', 'sessions');
    const [rawZstdFiles, projFiles] = await Promise.all([
      listRecentFilesAsync(sessionsDir, '.jsonl.zstd', sevenDaysMs, 2000, null, 4),
      listRecentFilesAsync(projCacheDir, '.json', sevenDaysMs, 2000, null, 0),
    ]);
    const zstdFiles = this._selectPreferredDshZstdFiles(rawZstdFiles);

    const parsedSessions = [];
    const coveredUuids = new Set();
    for (const file of zstdFiles) {
      const parsed = await this._getCachedFileParseAsync(file, async (f) => {
        try {
          return parseDshSessionZstdBuffer(await fs.promises.readFile(f.path), f.mtimeMs);
        } catch {
          return { entries: [], sessionModel: '', sessionUpdatedAt: f.mtimeMs };
        }
      });
      if (parsed.entries.length > 0) {
        coveredUuids.add(file.sessionUuid);
        parsedSessions.push(parsed);
      }
    }

    for (const file of projFiles) {
      const uuid = path.basename(file.path, '.json').toLowerCase();
      if (coveredUuids.has(uuid)) continue;
      const parsed = await this._getCachedFileParseAsync(file, async (f) => {
        try {
          const raw = await fs.promises.readFile(f.path, 'utf8');
          return parseDshProjCacheJson(JSON.parse(raw), f.mtimeMs);
        } catch {
          return { entries: [], sessionModel: '', sessionUpdatedAt: f.mtimeMs };
        }
      });
      if (parsed.entries.length > 0) {
        coveredUuids.add(uuid);
        parsedSessions.push(parsed);
      }
    }

    return this._aggregateDshParsed(parsedSessions, nowMs);
  }
}
