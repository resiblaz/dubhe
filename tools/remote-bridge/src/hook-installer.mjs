import crypto from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const HOOK_MARKERS = ['winmux-hook.mjs', 'dubhe-bridge.exe', 'winmux-bridge.exe'];
const CODEX_BACKUP_PREFIX = '# winmux-backup-notify: ';
const CODEX_TRUST_BLOCK_BEGIN = '# winmux-codex-hook-trust begin';
const CODEX_TRUST_BLOCK_END = '# winmux-codex-hook-trust end';
const AGY_HOOK_NAME = 'winmux-agent-session';
const CODEX_SESSION_HOOK_SPECS = [
  { eventName: 'SessionStart', eventLabel: 'session_start', timeout: 10 },
  { eventName: 'UserPromptSubmit', eventLabel: 'user_prompt_submit', timeout: 10 },
  { eventName: 'PermissionRequest', eventLabel: 'permission_request', timeout: 10, matcher: '' },
  { eventName: 'Stop', eventLabel: 'stop', timeout: 10 },
  { eventName: 'SessionEnd', eventLabel: 'session_end', timeout: 10 },
];

function countBracketDelta(line) {
  let delta = 0;
  let inSingle = false;
  let inDouble = false;
  let escaped = false;
  for (let i = 0; i < line.length; i++) {
    const ch = line[i];
    if (escaped) {
      escaped = false;
      continue;
    }
    if (inDouble) {
      if (ch === '\\') escaped = true;
      else if (ch === '"') inDouble = false;
      continue;
    }
    if (inSingle) {
      if (ch === '\'') inSingle = false;
      continue;
    }
    if (ch === '#') break;
    if (ch === '"') inDouble = true;
    else if (ch === '\'') inSingle = true;
    else if (ch === '[') delta += 1;
    else if (ch === ']') delta -= 1;
  }
  return delta;
}

function findTopLevelCodexNotify(lines) {
  let firstTableIdx = -1;
  for (let i = 0; i < lines.length; i++) {
    const trimmed = lines[i].trim();
    if (trimmed.startsWith('[')) {
      firstTableIdx = i;
      break;
    }
    if (/^\s*notify\s*=/.test(lines[i])) {
      let end = i;
      let depth = countBracketDelta(lines[i]);
      while (depth > 0 && end + 1 < lines.length) {
        end += 1;
        depth += countBracketDelta(lines[end]);
      }
      return { start: i, end, firstTableIdx: -1 };
    }
  }
  return { start: -1, end: -1, firstTableIdx };
}

function isRunningAsSea() {
  const base = path.basename(process.execPath).toLowerCase();
  return Boolean(globalThis.__WINMUX_SEA__) || base === 'dubhe-bridge.exe' || base === 'winmux-bridge.exe';
}

export function resolveHookScriptPath() {
  if (isRunningAsSea()) {
    return process.execPath;
  }
  const srcDir = path.dirname(fileURLToPath(import.meta.url));
  return path.resolve(srcDir, '..', 'hooks', 'winmux-hook.mjs');
}

function writeAtomic(filePath, content) {
  fs.mkdirSync(path.dirname(filePath), { recursive: true });
  const tmp = `${filePath}.${process.pid}.${Date.now()}.tmp`;
  fs.writeFileSync(tmp, content, 'utf8');
  try {
    fs.renameSync(tmp, filePath);
  } catch {
    try {
      fs.copyFileSync(tmp, filePath);
    } finally {
      try {
        fs.unlinkSync(tmp);
      } catch {
        // ignore cleanup failure
      }
    }
  }
}

function quoteCmdPath(p) {
  return `"${String(p).replaceAll('"', '\\"')}"`;
}

function quotePowerShellSingle(p) {
  return `'${String(p).replaceAll("'", "''")}'`;
}

function stableJson(value) {
  if (Array.isArray(value)) {
    return `[${value.map((item) => stableJson(item)).join(',')}]`;
  }
  if (value && typeof value === 'object') {
    return `{${Object.keys(value)
      .sort()
      .map((key) => `${JSON.stringify(key)}:${stableJson(value[key])}`)
      .join(',')}}`;
  }
  return JSON.stringify(value);
}

export function computeCodexCommandHookHash({ eventLabel, matcher, command, timeout = 600, statusMessage }) {
  const handler = {
    async: false,
    command,
    timeout: Math.max(Number(timeout) || 600, 1),
    type: 'command',
  };
  if (statusMessage !== undefined) {
    handler.statusMessage = statusMessage;
  }
  const identity = {
    event_name: eventLabel,
    hooks: [handler],
  };
  if (matcher !== undefined) {
    identity.matcher = matcher;
  }
  return `sha256:${crypto.createHash('sha256').update(stableJson(identity)).digest('hex')}`;
}

function escapeTomlBasicString(value) {
  return String(value)
    .replaceAll('\\', '\\\\')
    .replaceAll('"', '\\"')
    .replaceAll('\b', '\\b')
    .replaceAll('\t', '\\t')
    .replaceAll('\n', '\\n')
    .replaceAll('\f', '\\f')
    .replaceAll('\r', '\\r');
}

function unescapeTomlBasicString(value) {
  let out = '';
  for (let i = 0; i < value.length; i++) {
    const ch = value[i];
    if (ch !== '\\' || i + 1 >= value.length) {
      out += ch;
      continue;
    }
    const next = value[++i];
    if (next === '\\') out += '\\';
    else if (next === '"') out += '"';
    else if (next === 'b') out += '\b';
    else if (next === 't') out += '\t';
    else if (next === 'n') out += '\n';
    else if (next === 'f') out += '\f';
    else if (next === 'r') out += '\r';
    else out += `\\${next}`;
  }
  return out;
}

function parseTomlHooksStateHeaderKey(line) {
  const trimmed = line.trim();
  const literalMatch = trimmed.match(/^\[hooks\.state\.'([^']+)'\]\s*(?:#.*)?$/);
  if (literalMatch) {
    return literalMatch[1];
  }
  const basicMatch = trimmed.match(/^\[hooks\.state\."((?:[^"\\]|\\.)+)"\]\s*(?:#.*)?$/);
  if (basicMatch) {
    return unescapeTomlBasicString(basicMatch[1]);
  }
  return null;
}

function removeManagedBlock(text, beginMarker, endMarker) {
  const lines = text.replace(/\r\n/g, '\n').split('\n');
  const out = [];
  let skipping = false;
  for (const line of lines) {
    if (line.trim() === beginMarker) {
      skipping = true;
      continue;
    }
    if (skipping) {
      if (line.trim() === endMarker) {
        skipping = false;
      }
      continue;
    }
    out.push(line);
  }
  return out.join('\n');
}

function findFeaturesTableSpan(lines) {
  for (let i = 0; i < lines.length; i++) {
    if (/^\s*\[features\]\s*(?:#.*)?$/.test(lines[i])) {
      let end = lines.length;
      for (let j = i + 1; j < lines.length; j++) {
        if (/^\s*\[[^\]]+\]\s*(?:#.*)?$/.test(lines[j])) {
          end = j;
          break;
        }
      }
      return { headerIdx: i, endIdx: end };
    }
  }
  return null;
}

function isCodexHooksFeatureEnabledInToml(tomlText) {
  const normalized = tomlText.replace(/\r\n/g, '\n');
  if (/^\s*features\.hooks\s*=\s*true\b/m.test(normalized)) {
    return true;
  }
  const lines = normalized.split('\n');
  const span = findFeaturesTableSpan(lines);
  if (!span) {
    return false;
  }
  for (let i = span.headerIdx + 1; i < span.endIdx; i++) {
    if (/^\s*hooks\s*=\s*true\b/.test(lines[i])) {
      return true;
    }
  }
  return false;
}

function ensureCodexHooksFeatureEnabled(tomlText) {
  const normalized = tomlText.replace(/\r\n/g, '\n');
  if (isCodexHooksFeatureEnabledInToml(normalized)) {
    return normalized;
  }

  const dottedFalse = /^(\s*)features\.hooks\s*=\s*false\b.*$/m;
  if (dottedFalse.test(normalized)) {
    return normalized.replace(dottedFalse, '$1features.hooks = true');
  }

  const lines = normalized.length > 0 ? normalized.split('\n') : [];
  const span = findFeaturesTableSpan(lines);
  if (span) {
    for (let i = span.headerIdx + 1; i < span.endIdx; i++) {
      if (/^\s*hooks\s*=\s*false\b/.test(lines[i])) {
        lines[i] = lines[i].replace(/^(\s*)hooks\s*=\s*false\b.*$/, '$1hooks = true');
        return lines.join('\n');
      }
    }
    lines.splice(span.headerIdx + 1, 0, 'hooks = true');
    return lines.join('\n');
  }

  const trimmed = normalized.replace(/\s+$/g, '');
  const prefix = trimmed ? `${trimmed}\n\n` : '';
  return `${prefix}[features]\nhooks = true\n`;
}

function collectWinmuxCodexTrustEntries(hooksDoc, hooksPath) {
  const hooksRoot = hooksDoc && typeof hooksDoc.hooks === 'object' && hooksDoc.hooks ? hooksDoc.hooks : {};
  const resolvedHooksPath = path.resolve(hooksPath);
  const entries = [];

  for (const spec of CODEX_SESSION_HOOK_SPECS) {
    const groups = Array.isArray(hooksRoot[spec.eventName]) ? hooksRoot[spec.eventName] : [];
    groups.forEach((group, groupIndex) => {
      const hooks = Array.isArray(group?.hooks) ? group.hooks : [];
      hooks.forEach((hook, hookIndex) => {
        if (!hook || !hasWinmuxHookMarker(hook.command)) {
          return;
        }
        const matcher = typeof group.matcher === 'string' ? group.matcher : undefined;
        const key = `${resolvedHooksPath}:${spec.eventLabel}:${groupIndex}:${hookIndex}`;
        const hash = computeCodexCommandHookHash({
          eventLabel: spec.eventLabel,
          matcher,
          command: hook.command,
          timeout: hook.timeout,
          statusMessage: typeof hook.statusMessage === 'string' ? hook.statusMessage : undefined,
        });
        entries.push({ key, hash });
      });
    });
  }

  return entries;
}

function parseTrustedHashesFromToml(tomlText) {
  const map = new Map();
  const lines = tomlText.replace(/\r\n/g, '\n').split('\n');
  let currentKey = null;
  for (const line of lines) {
    const trimmed = line.trim();
    if (trimmed.startsWith('[')) {
      currentKey = parseTomlHooksStateHeaderKey(trimmed);
      continue;
    }
    if (!currentKey) {
      continue;
    }
    const hashMatch = trimmed.match(/^trusted_hash\s*=\s*"([^"]+)"/) || trimmed.match(/^trusted_hash\s*=\s*'([^']+)'/);
    if (hashMatch) {
      map.set(currentKey, hashMatch[1]);
    }
  }
  return map;
}

function syncCodexHookTrustInConfigToml(existingToml, hooksDoc, hooksPath) {
  const cleaned = removeManagedBlock(existingToml, CODEX_TRUST_BLOCK_BEGIN, CODEX_TRUST_BLOCK_END);
  const withFeature = ensureCodexHooksFeatureEnabled(cleaned);
  const trustEntries = collectWinmuxCodexTrustEntries(hooksDoc, hooksPath);
  if (trustEntries.length === 0) {
    const trimmed = withFeature.replace(/\n*$/, '');
    return trimmed ? `${trimmed}\n` : '';
  }

  // Update any pre-existing [hooks.state.<key>] table in-place so we never emit duplicate TOML headers.
  const entryByKey = new Map(trustEntries.map((entry) => [entry.key, entry.hash]));
  const handledKeys = new Set();
  const lines = withFeature.split('\n');
  for (let i = 0; i < lines.length; i++) {
    const headerKey = parseTomlHooksStateHeaderKey(lines[i]);
    if (!headerKey || !entryByKey.has(headerKey)) {
      continue;
    }
    const expectedHash = entryByKey.get(headerKey);
    handledKeys.add(headerKey);
    let endIdx = lines.length;
    let updated = false;
    for (let j = i + 1; j < lines.length; j++) {
      if (/^\s*\[[^\]]+\]\s*(?:#.*)?$/.test(lines[j])) {
        endIdx = j;
        break;
      }
      if (/^\s*trusted_hash\s*=/.test(lines[j])) {
        lines[j] = `trusted_hash = "${expectedHash}"`;
        updated = true;
      }
    }
    if (!updated) {
      lines.splice(i + 1, 0, `trusted_hash = "${expectedHash}"`);
      i += 1;
    } else {
      i = endIdx - 1;
    }
  }

  const remaining = trustEntries.filter((entry) => !handledKeys.has(entry.key));
  const baseBody = lines.join('\n').replace(/\s+$/g, '');
  if (remaining.length === 0) {
    return baseBody ? `${baseBody}\n` : '';
  }

  const blockLines = [CODEX_TRUST_BLOCK_BEGIN];
  for (const entry of remaining) {
    blockLines.push(`[hooks.state."${escapeTomlBasicString(entry.key)}"]`);
    blockLines.push(`trusted_hash = "${entry.hash}"`);
  }
  blockLines.push(CODEX_TRUST_BLOCK_END);

  const separator = baseBody ? '\n\n' : '';
  return `${baseBody}${separator}${blockLines.join('\n')}\n`;
}

function isValidWindowsCodexHookCommand(command, platform) {
  if (typeof command !== 'string' || !command.trim()) {
    return false;
  }
  // On Windows, Codex runs command hooks via PowerShell; a leading double-quoted executable
  // path without `&` is parsed as a string literal and fails with a syntax error.
  if (platform === 'win32' && command.trim().startsWith('"')) {
    return false;
  }
  return true;
}

function hasWinmuxHookMarker(text) {
  return typeof text === 'string' && HOOK_MARKERS.some((marker) => text.includes(marker));
}

function isWinmuxHookEntry(entry) {
  if (!entry) return false;
  if (typeof entry === 'string') return hasWinmuxHookMarker(entry);
  if (hasWinmuxHookMarker(entry.command)) return true;
  if (Array.isArray(entry.hooks)) {
    return entry.hooks.some((h) => h && hasWinmuxHookMarker(h.command));
  }
  return false;
}

function readJsonSafe(filePath) {
  try {
    if (!fs.existsSync(filePath)) return {};
    const parsed = JSON.parse(fs.readFileSync(filePath, 'utf8'));
    return parsed && typeof parsed === 'object' && !Array.isArray(parsed) ? parsed : {};
  } catch {
    return {};
  }
}

function isCommandOnPath(names) {
  const rawPath = process.env.PATH || process.env.Path || '';
  if (!rawPath) return false;
  for (const rawEntry of rawPath.split(path.delimiter)) {
    const dir = rawEntry.trim().replace(/^"|"$/g, '');
    if (!dir) continue;
    for (const name of names) {
      try {
        if (fs.existsSync(path.join(dir, name))) return true;
      } catch {
        // ignore invalid PATH segments
      }
    }
  }
  return false;
}

export class HookInstaller {
  constructor(options = {}) {
    this.homeDir = options.homeDir || os.homedir();
    this.claudeSettingsPath = options.claudeSettingsPath || path.join(this.homeDir, '.claude', 'settings.json');
    this.codexConfigPath = options.codexConfigPath || path.join(this.homeDir, '.codex', 'config.toml');
    this.codexHooksPath = options.codexHooksPath || path.join(this.homeDir, '.codex', 'hooks.json');
    this.agyHooksPath = options.agyHooksPath || path.join(this.homeDir, '.gemini', 'config', 'hooks.json');
    this.hookScriptPath = options.hookScriptPath || resolveHookScriptPath();
    this.platform = options.platform || process.platform;
  }

  _isStandaloneExe() {
    return this.hookScriptPath.toLowerCase().endsWith('.exe');
  }

  _buildCommand(subcommand, eventName) {
    const seaMode = this._isStandaloneExe();
    return seaMode
      ? `${quoteCmdPath(this.hookScriptPath)} hook ${subcommand} ${eventName}`
      : `node ${quoteCmdPath(this.hookScriptPath)} ${subcommand} ${eventName}`;
  }

  _buildCodexHookCommand(eventName) {
    const seaMode = this._isStandaloneExe();
    if (this.platform === 'win32') {
      // Codex executes hooks.json command hooks through PowerShell on Windows.
      // Use single-quoted path + `&` call operator so paths with spaces or `$` work reliably.
      return seaMode
        ? `& ${quotePowerShellSingle(this.hookScriptPath)} hook codex-hook ${eventName}`
        : `node ${quotePowerShellSingle(this.hookScriptPath)} codex-hook ${eventName}`;
    }
    return this._buildCommand('codex-hook', eventName);
  }

  getStatus() {
    const claudeJson = readJsonSafe(this.claudeSettingsPath);
    const claudeHooks = claudeJson.hooks && typeof claudeJson.hooks === 'object' ? claudeJson.hooks : {};
    const hasClaudePerm = Array.isArray(claudeHooks.PermissionRequest) && claudeHooks.PermissionRequest.some(isWinmuxHookEntry);
    const hasClaudeNotif = Array.isArray(claudeHooks.Notification) && claudeHooks.Notification.some(isWinmuxHookEntry);
    const hasClaudeStop = Array.isArray(claudeHooks.Stop) && claudeHooks.Stop.some(isWinmuxHookEntry);
    const hasClaudeSessionStart = Array.isArray(claudeHooks.SessionStart) && claudeHooks.SessionStart.some(isWinmuxHookEntry);
    const hasClaudeUserPrompt = Array.isArray(claudeHooks.UserPromptSubmit) && claudeHooks.UserPromptSubmit.some(isWinmuxHookEntry);
    const hasClaudeSessionEnd = Array.isArray(claudeHooks.SessionEnd) && claudeHooks.SessionEnd.some(isWinmuxHookEntry);
    const claudeInstalled = hasClaudePerm && hasClaudeNotif && hasClaudeStop;
    const claudeSessionInstalled = hasClaudeSessionStart && hasClaudeUserPrompt && hasClaudeNotif && hasClaudeStop && hasClaudeSessionEnd;

    let codexInstalled = false;
    let codexConfigToml = '';
    try {
      if (fs.existsSync(this.codexConfigPath)) {
        codexConfigToml = fs.readFileSync(this.codexConfigPath, 'utf8');
        const lines = codexConfigToml.replace(/\r\n/g, '\n').split('\n');
        const span = findTopLevelCodexNotify(lines);
        if (span.start >= 0) {
          const joined = lines.slice(span.start, span.end + 1).join('\n');
          codexInstalled = hasWinmuxHookMarker(joined);
        }
      }
    } catch {
      codexInstalled = false;
    }

    const codexHooksJson = readJsonSafe(this.codexHooksPath);
    const codexHooks = codexHooksJson.hooks && typeof codexHooksJson.hooks === 'object' ? codexHooksJson.hooks : {};
    const codexHookEntriesPresent = CODEX_SESSION_HOOK_SPECS.every(
      ({ eventName }) => Array.isArray(codexHooks[eventName]) && codexHooks[eventName].some((entry) => {
        if (!isWinmuxHookEntry(entry)) return false;
        const hooks = Array.isArray(entry.hooks) ? entry.hooks : [entry];
        return hooks.some((h) => h && hasWinmuxHookMarker(h.command) && isValidWindowsCodexHookCommand(h.command, this.platform));
      })
    );
    const expectedCodexTrust = codexHookEntriesPresent
      ? collectWinmuxCodexTrustEntries(codexHooksJson, this.codexHooksPath)
      : [];
    const configuredTrustHashes = codexConfigToml ? parseTrustedHashesFromToml(codexConfigToml) : new Map();
    const codexHookTrustConfigured = codexHookEntriesPresent &&
      expectedCodexTrust.length >= CODEX_SESSION_HOOK_SPECS.length &&
      isCodexHooksFeatureEnabledInToml(codexConfigToml) &&
      expectedCodexTrust.every(({ key, hash }) => configuredTrustHashes.get(key) === hash);
    const codexSessionInstalled = codexHookEntriesPresent && codexHookTrustConfigured;

    const agyHooksJson = readJsonSafe(this.agyHooksPath);
    const agyGroup = agyHooksJson[AGY_HOOK_NAME] && typeof agyHooksJson[AGY_HOOK_NAME] === 'object' ? agyHooksJson[AGY_HOOK_NAME] : null;
    const agySessionInstalled = Boolean(
      agyGroup &&
      ['SessionStart', 'PreInvocation', 'Stop'].every(
        (ev) => Array.isArray(agyGroup[ev]) && agyGroup[ev].some(isWinmuxHookEntry)
      )
    );

    return {
      claudeInstalled,
      codexInstalled,
      claudeSessionInstalled,
      codexSessionInstalled,
      agySessionInstalled,
      allInstalled: claudeInstalled && codexInstalled,
      sessionHooksInstalled: claudeSessionInstalled && codexSessionInstalled && agySessionInstalled,
      hookScriptPath: this.hookScriptPath,
      claudeSettingsPath: this.claudeSettingsPath,
      codexConfigPath: this.codexConfigPath,
      codexHooksPath: this.codexHooksPath,
      agyHooksPath: this.agyHooksPath,
    };
  }

  _installClaudeEvents(eventNames) {
    const settings = readJsonSafe(this.claudeSettingsPath);
    if (!settings.hooks || typeof settings.hooks !== 'object' || Array.isArray(settings.hooks)) {
      settings.hooks = {};
    }
    for (const eventName of eventNames) {
      const existing = Array.isArray(settings.hooks[eventName]) ? settings.hooks[eventName] : [];
      const cleaned = existing.filter((entry) => !isWinmuxHookEntry(entry));
      cleaned.push({
        matcher: '*',
        hooks: [
          {
            type: 'command',
            command: this._buildCommand('claude-hook', eventName),
            timeout: eventName === 'PermissionRequest' ? 305 : 15,
          },
        ],
      });
      settings.hooks[eventName] = cleaned;
    }
    writeAtomic(this.claudeSettingsPath, `${JSON.stringify(settings, null, 2)}\n`);
  }

  _installCodexSessionHooks() {
    const doc = readJsonSafe(this.codexHooksPath);
    if (!doc.hooks || typeof doc.hooks !== 'object' || Array.isArray(doc.hooks)) {
      doc.hooks = {};
    }
    for (const spec of CODEX_SESSION_HOOK_SPECS) {
      const existing = Array.isArray(doc.hooks[spec.eventName]) ? doc.hooks[spec.eventName] : [];
      const cleaned = existing.filter((entry) => !isWinmuxHookEntry(entry));
      const entry = {
        hooks: [
          {
            type: 'command',
            command: this._buildCodexHookCommand(spec.eventName),
            timeout: spec.timeout,
          },
        ],
      };
      if (spec.matcher !== undefined) {
        entry.matcher = spec.matcher;
      }
      cleaned.push(entry);
      doc.hooks[spec.eventName] = cleaned;
    }
    const nextHooksText = `${JSON.stringify(doc, null, 2)}\n`;
    const prevHooksText = fs.existsSync(this.codexHooksPath) ? fs.readFileSync(this.codexHooksPath, 'utf8') : '';
    if (prevHooksText !== nextHooksText) {
      writeAtomic(this.codexHooksPath, nextHooksText);
    }

    const existingToml = fs.existsSync(this.codexConfigPath)
      ? fs.readFileSync(this.codexConfigPath, 'utf8')
      : '';
    const nextToml = syncCodexHookTrustInConfigToml(existingToml, doc, this.codexHooksPath);
    if (existingToml.replace(/\r\n/g, '\n') !== nextToml) {
      writeAtomic(this.codexConfigPath, nextToml);
    }
  }

  _installAgySessionHooks() {
    const doc = readJsonSafe(this.agyHooksPath);
    doc[AGY_HOOK_NAME] = {
      SessionStart: [
        {
          type: 'command',
          command: this._buildCommand('agy-hook', 'SessionStart'),
          timeout: 10,
        },
      ],
      PreInvocation: [
        {
          type: 'command',
          command: this._buildCommand('agy-hook', 'PreInvocation'),
          timeout: 10,
        },
      ],
      Stop: [
        {
          type: 'command',
          command: this._buildCommand('agy-hook', 'Stop'),
          timeout: 10,
        },
      ],
    };
    writeAtomic(this.agyHooksPath, `${JSON.stringify(doc, null, 2)}\n`);
  }

  /**
   * Installs non-blocking, purely additive session-tracking hooks for Claude Code,
   * Codex, and Antigravity (agy). Never overwrites existing user hooks or Codex
   * config.toml `notify`, and never installs blocking PermissionRequest hooks.
   */
  installSessionHooks({ claude = true, codex = true, agy = true, onlyExistingDirs = false } = {}) {
    const shouldInstallClaude = claude && (
      !onlyExistingDirs ||
      fs.existsSync(path.dirname(this.claudeSettingsPath)) ||
      isCommandOnPath(['claude.exe', 'claude.cmd'])
    );
    const shouldInstallCodex = codex && (
      !onlyExistingDirs ||
      fs.existsSync(path.dirname(this.codexHooksPath)) ||
      isCommandOnPath(['codex.cmd', 'codex.exe'])
    );
    const shouldInstallAgy = agy && (
      !onlyExistingDirs ||
      fs.existsSync(path.join(this.homeDir, '.gemini')) ||
      fs.existsSync(path.dirname(this.agyHooksPath)) ||
      isCommandOnPath(['agy.exe', 'agy.cmd'])
    );

    if (shouldInstallClaude) {
      this._installClaudeEvents(['SessionStart', 'UserPromptSubmit', 'Notification', 'Stop', 'SessionEnd']);
    }
    if (shouldInstallCodex) {
      this._installCodexSessionHooks();
    }
    if (shouldInstallAgy) {
      this._installAgySessionHooks();
    }

    return this.getStatus();
  }

  install({ claude = true, codex = true, agy = true } = {}) {
    const seaMode = this._isStandaloneExe();

    if (claude) {
      this._installClaudeEvents(['PermissionRequest', 'UserPromptSubmit', 'Notification', 'Stop', 'SessionStart', 'SessionEnd']);
    }

    if (codex) {
      const existingToml = fs.existsSync(this.codexConfigPath)
        ? fs.readFileSync(this.codexConfigPath, 'utf8')
        : '';
      const escapedPath = this.hookScriptPath.replaceAll('\\', '\\\\').replaceAll('"', '\\"');
      const notifyLine = seaMode
        ? `notify = ["${escapedPath}", "hook", "codex-notify"]`
        : `notify = ["node", "${escapedPath}", "codex-notify"]`;
      const lines = existingToml ? existingToml.replace(/\r\n/g, '\n').split('\n') : [];
      const span = findTopLevelCodexNotify(lines);
      const hasBackup = lines.some((l) => l.startsWith(CODEX_BACKUP_PREFIX));

      if (span.start >= 0) {
        const existingText = lines.slice(span.start, span.end + 1).join('\n');
        const replacement = [];
        if (!hasWinmuxHookMarker(existingText) && !hasBackup) {
          replacement.push(`${CODEX_BACKUP_PREFIX}${Buffer.from(existingText, 'utf8').toString('base64')}`);
        }
        replacement.push(notifyLine);
        lines.splice(span.start, span.end - span.start + 1, ...replacement);
      } else if (span.firstTableIdx >= 0) {
        lines.splice(span.firstTableIdx, 0, notifyLine, '');
      } else {
        if (lines.length > 0 && lines[lines.length - 1] !== '') {
          lines.push(notifyLine);
        } else if (lines.length > 0) {
          lines.splice(lines.length - 1, 0, notifyLine);
        } else {
          lines.push(notifyLine);
        }
      }

      const finalToml = `${lines.join('\n').replace(/\n*$/, '')}\n`;
      writeAtomic(this.codexConfigPath, finalToml);
      this._installCodexSessionHooks();
    }

    if (agy) {
      this._installAgySessionHooks();
    }

    return this.getStatus();
  }

  uninstall() {
    if (fs.existsSync(this.claudeSettingsPath)) {
      const settings = readJsonSafe(this.claudeSettingsPath);
      if (settings.hooks && typeof settings.hooks === 'object') {
        for (const eventName of ['PermissionRequest', 'UserPromptSubmit', 'Notification', 'Stop', 'SessionStart', 'SessionEnd']) {
          if (Array.isArray(settings.hooks[eventName])) {
            const filtered = settings.hooks[eventName].filter((entry) => !isWinmuxHookEntry(entry));
            if (filtered.length > 0) {
              settings.hooks[eventName] = filtered;
            } else {
              delete settings.hooks[eventName];
            }
          }
        }
        if (Object.keys(settings.hooks).length === 0) {
          delete settings.hooks;
        }
        writeAtomic(this.claudeSettingsPath, `${JSON.stringify(settings, null, 2)}\n`);
      }
    }

    if (fs.existsSync(this.codexConfigPath)) {
      const existingToml = fs.readFileSync(this.codexConfigPath, 'utf8');
      const withoutTrust = removeManagedBlock(existingToml, CODEX_TRUST_BLOCK_BEGIN, CODEX_TRUST_BLOCK_END);
      const lines = withoutTrust.replace(/\r\n/g, '\n').split('\n');
      const span = findTopLevelCodexNotify(lines);
      if (span.start >= 0 && hasWinmuxHookMarker(lines.slice(span.start, span.end + 1).join('\n'))) {
        lines.splice(span.start, span.end - span.start + 1);
      }
      const backupIdx = lines.findIndex((l) => l.startsWith(CODEX_BACKUP_PREFIX));
      if (backupIdx >= 0) {
        const encoded = lines[backupIdx].slice(CODEX_BACKUP_PREFIX.length).trim();
        let restored = '';
        try {
          restored = Buffer.from(encoded, 'base64').toString('utf8');
        } catch {
          restored = '';
        }
        if (restored) {
          lines.splice(backupIdx, 1, ...restored.split('\n'));
        } else {
          lines.splice(backupIdx, 1);
        }
      }
      const cleanedToml = lines.join('\n').replace(/\s+$/g, '');
      writeAtomic(this.codexConfigPath, cleanedToml ? `${cleanedToml}\n` : '');
    }

    if (fs.existsSync(this.codexHooksPath)) {
      const doc = readJsonSafe(this.codexHooksPath);
      if (doc.hooks && typeof doc.hooks === 'object') {
        for (const { eventName } of CODEX_SESSION_HOOK_SPECS) {
          if (Array.isArray(doc.hooks[eventName])) {
            const filtered = doc.hooks[eventName].filter((entry) => !isWinmuxHookEntry(entry));
            if (filtered.length > 0) {
              doc.hooks[eventName] = filtered;
            } else {
              delete doc.hooks[eventName];
            }
          }
        }
        writeAtomic(this.codexHooksPath, `${JSON.stringify(doc, null, 2)}\n`);
      }
    }

    if (fs.existsSync(this.agyHooksPath)) {
      const doc = readJsonSafe(this.agyHooksPath);
      if (Object.prototype.hasOwnProperty.call(doc, AGY_HOOK_NAME)) {
        delete doc[AGY_HOOK_NAME];
        writeAtomic(this.agyHooksPath, `${JSON.stringify(doc, null, 2)}\n`);
      }
    }

    return this.getStatus();
  }
}
