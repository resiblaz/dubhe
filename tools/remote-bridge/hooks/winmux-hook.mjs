#!/usr/bin/env node
/**
 * Hook helper for Claude Code / Codex / Antigravity (agy) / custom agents.
 *
 * Manual CLI usage:
 *   node winmux-hook.mjs notify --agent claude --title "Claude 完成" --body "已修复侧边栏"
 *   node winmux-hook.mjs permission --agent claude --tool Bash --input '{"command":"npm test"}' --wait
 *   node winmux-hook.mjs plan --agent claude --plan "1. 修改 A\n2. 跑测试" --wait
 *   node winmux-hook.mjs question --agent claude --prompt "采用哪种方案？" --option "方案A" --option "方案B" --wait
 *
 * Native Agent Hook adapters (auto-configured by Winmux Hook Installer):
 *   node winmux-hook.mjs claude-hook SessionStart        (records active session + idle state)
 *   node winmux-hook.mjs claude-hook UserPromptSubmit    (pushes thinking state to desktop sidebar)
 *   node winmux-hook.mjs claude-hook SessionEnd          (marks session ended + clears sidebar state)
 *   node winmux-hook.mjs claude-hook PermissionRequest   (pushes waiting_approval + optional mobile decision)
 *   node winmux-hook.mjs claude-hook Notification        (pushes waiting_approval / completed + optional bridge notify)
 *   node winmux-hook.mjs claude-hook Stop                (pushes completed state + optional bridge notify)
 *   node winmux-hook.mjs codex-hook SessionStart         (records active Codex session + idle state)
 *   node winmux-hook.mjs codex-hook UserPromptSubmit     (pushes thinking state)
 *   node winmux-hook.mjs codex-hook PermissionRequest    (pushes waiting_approval state)
 *   node winmux-hook.mjs codex-hook Stop                 (pushes completed state)
 *   node winmux-hook.mjs codex-hook SessionEnd           (marks Codex session ended + clears sidebar state)
 *   node winmux-hook.mjs codex-notify '<json>'           (reads Codex notify JSON from argv)
 *   node winmux-hook.mjs agy-hook SessionStart           (records Antigravity session + idle state, writes {})
 *   node winmux-hook.mjs agy-hook PreInvocation          (pushes thinking state, writes {})
 *   node winmux-hook.mjs agy-hook Stop                   (pushes completed state, writes {"decision":"allow"})
 */

import fs from 'node:fs';
import http from 'node:http';
import https from 'node:https';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';

const port = Number(process.env.WINMUX_BRIDGE_PORT || 47710);
const localAppData = process.env.LOCALAPPDATA || path.join(os.homedir(), 'AppData', 'Local');
const stateDir = process.env.WINMUX_BRIDGE_STATE_DIR || path.join(localAppData, 'Winmux', 'remote-bridge');
const agentSessionsPath = process.env.WINMUX_AGENT_SESSIONS_PATH || path.join(localAppData, 'Winmux', 'agent-sessions.json');
const certPath = path.join(stateDir, 'tls-cert.pem');
const useTls = process.env.WINMUX_BRIDGE_TLS !== '0' && fs.existsSync(certPath);

const UUID_RE = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;
const CLAUDE_SESSION_ID_RE = /^[A-Za-z0-9][A-Za-z0-9_-]{7,127}$/;
const SAFE_PROXY_URL_RE = /^(?:https?|socks5h?|socks4):\/\/[^\s"'`%$;&|<>(){}\r\n!@]{1,240}$/i;
const SAFE_HTTP_URL_RE = /^https?:\/\/[^\s"'`%$;&|<>(){}\r\n!@]{1,240}$/i;
const SAFE_NO_PROXY_RE = /^[A-Za-z0-9._:,/*-]{1,512}$/;
const SAFE_LOCAL_DIR_RE = /^[A-Za-z]:[\\/][^"'`%$;&|<>(){}\r\n!\x00-\x1f\x7f]{1,500}$/;
const SAFE_MODEL_RE = /^[A-Za-z0-9._:/-]{1,128}$/;
const SAFE_BOOL_RE = /^(?:0|1|true|false)$/i;
const MAX_TRACKED_SESSIONS = 512;
const MAX_TRACKED_AGE_MS = 30 * 24 * 60 * 60 * 1000;

function readEnvInsensitive(env, key) {
  if (!env || typeof env !== 'object') return '';
  const direct = env[key];
  if (typeof direct === 'string' && direct.trim()) return direct.trim();
  const lower = env[key.toLowerCase()];
  if (typeof lower === 'string' && lower.trim()) return lower.trim();
  return '';
}

function sanitizeSafeEnvValue(key, raw) {
  const val = String(raw || '').trim();
  if (!val) return '';
  switch (key) {
    case 'HTTP_PROXY':
    case 'HTTPS_PROXY':
    case 'ALL_PROXY':
      return SAFE_PROXY_URL_RE.test(val) ? val : '';
    case 'NO_PROXY':
      return SAFE_NO_PROXY_RE.test(val) ? val : '';
    case 'ANTHROPIC_BASE_URL':
      return SAFE_HTTP_URL_RE.test(val) ? val : '';
    case 'CLAUDE_CONFIG_DIR':
    case 'CODEX_HOME':
    case 'GEMINI_CLI_HOME':
      return SAFE_LOCAL_DIR_RE.test(val) ? val : '';
    case 'ANTHROPIC_MODEL':
    case 'ANTHROPIC_SMALL_FAST_MODEL':
      return SAFE_MODEL_RE.test(val) ? val : '';
    case 'CLAUDE_CODE_USE_BEDROCK':
    case 'CLAUDE_CODE_USE_VERTEX':
      return SAFE_BOOL_RE.test(val) ? val.toLowerCase() : '';
    default:
      return '';
  }
}

// Capture only strictly allowlisted, non-secret environment variables needed to
// faithfully restore agent sessions (proxy routing and agent config roots).
// Secrets such as API keys and auth tokens are intentionally never captured.
function captureSafeAgentEnvironment(provider, env = process.env) {
  const keys = ['HTTP_PROXY', 'HTTPS_PROXY', 'ALL_PROXY', 'NO_PROXY'];
  if (provider === 'claude') {
    keys.push(
      'CLAUDE_CONFIG_DIR',
      'ANTHROPIC_BASE_URL',
      'ANTHROPIC_MODEL',
      'ANTHROPIC_SMALL_FAST_MODEL',
      'CLAUDE_CODE_USE_BEDROCK',
      'CLAUDE_CODE_USE_VERTEX'
    );
  } else if (provider === 'codex') {
    keys.push('CODEX_HOME');
  } else if (provider === 'agy') {
    keys.push('GEMINI_CLI_HOME');
  }

  const captured = {};
  for (const key of keys) {
    const clean = sanitizeSafeEnvValue(key, readEnvInsensitive(env, key));
    if (clean) {
      captured[key] = clean;
    }
  }
  return captured;
}

function normalizeGuid(raw) {
  const trimmed = String(raw || '').trim().replace(/^\{|\}$/g, '');
  return UUID_RE.test(trimmed) ? trimmed.toLowerCase() : '';
}

function sanitizeSingleLine(raw, maxLen) {
  const cleaned = String(raw || '')
    .replace(/[\r\n\t]+/g, ' ')
    .replace(/[\x00-\x1f\x7f-\x9f]/g, '')
    .replace(/\s+/g, ' ')
    .trim();
  return cleaned.slice(0, maxLen);
}

function normalizeAgentSessionId(provider, raw) {
  const trimmed = String(raw || '').trim();
  if (!trimmed) return '';
  if (provider === 'claude') {
    if (UUID_RE.test(trimmed)) return trimmed.toLowerCase();
    return CLAUDE_SESSION_ID_RE.test(trimmed) ? trimmed : '';
  }
  if (provider === 'codex' || provider === 'agy') {
    return UUID_RE.test(trimmed) ? trimmed.toLowerCase() : '';
  }
  return '';
}

function readAgentSessionsStore(filePath) {
  try {
    if (!fs.existsSync(filePath)) {
      return { version: 1, sessionsByPane: {} };
    }
    const parsed = JSON.parse(fs.readFileSync(filePath, 'utf8'));
    if (parsed && typeof parsed === 'object' && parsed.sessionsByPane && typeof parsed.sessionsByPane === 'object' && !Array.isArray(parsed.sessionsByPane)) {
      return { version: 1, sessionsByPane: { ...parsed.sessionsByPane } };
    }
  } catch {
    // Ignore corrupt or transiently locked file
  }
  return { version: 1, sessionsByPane: {} };
}

function writeJsonAtomicWinSafe(filePath, obj) {
  fs.mkdirSync(path.dirname(filePath), { recursive: true });
  const payload = `${JSON.stringify(obj, null, 2)}\n`;
  const tmp = `${filePath}.${process.pid}.${Date.now()}.${Math.random().toString(16).slice(2, 8)}.tmp`;
  fs.writeFileSync(tmp, payload, 'utf8');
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

function recordTrackedAgentSession({ wtSessionId, workspaceId, surfaceId, provider, sessionId, cwd, transcriptPath, active }) {
  const normalizedPaneId = normalizeGuid(wtSessionId);
  if (!normalizedPaneId) return false;
  if (!['claude', 'codex', 'agy'].includes(provider)) return false;

  const store = readAgentSessionsStore(agentSessionsPath);
  const now = Date.now();
  const normalizedSessionId = normalizeAgentSessionId(provider, sessionId);

  if (active === false) {
    const existing = store.sessionsByPane[normalizedPaneId];
    if (!existing) return false;
    if (existing.provider !== provider) return false;
    // Do not let a late SessionEnd from an older session clobber a newer session in the same pane.
    if (normalizedSessionId && existing.sessionId && existing.sessionId !== normalizedSessionId) {
      return false;
    }
    store.sessionsByPane[normalizedPaneId] = {
      ...existing,
      active: false,
      updatedAt: now,
    };
  } else {
    if (!normalizedSessionId) return false;
    const prev = store.sessionsByPane[normalizedPaneId];
    const sameSession = prev && prev.provider === provider && prev.sessionId === normalizedSessionId;
    const capturedEnv = captureSafeAgentEnvironment(provider, process.env);
    const record = {
      version: 1,
      wtSessionId: normalizedPaneId,
      workspaceId: normalizeGuid(workspaceId) || (sameSession ? prev.workspaceId : '') || String(workspaceId || ''),
      surfaceId: normalizeGuid(surfaceId) || (sameSession ? prev.surfaceId : '') || '',
      provider,
      sessionId: normalizedSessionId,
      cwd: String(cwd || (sameSession ? prev.cwd : '') || '').trim(),
      transcriptPath: String(transcriptPath || (sameSession ? prev.transcriptPath : '') || '').trim(),
      active: true,
      updatedAt: now,
    };
    if (Object.keys(capturedEnv).length > 0) {
      record.env = capturedEnv;
    }
    store.sessionsByPane[normalizedPaneId] = record;
  }

  // Prune stale entries and cap size to prevent unbounded growth.
  const entries = Object.entries(store.sessionsByPane)
    .filter(([, rec]) => rec && typeof rec === 'object' && (now - Number(rec.updatedAt || 0)) <= MAX_TRACKED_AGE_MS)
    .sort((a, b) => Number(b[1].updatedAt || 0) - Number(a[1].updatedAt || 0))
    .slice(0, MAX_TRACKED_SESSIONS);
  store.sessionsByPane = Object.fromEntries(entries);

  writeJsonAtomicWinSafe(agentSessionsPath, store);
  return true;
}

function sendPipeAgentState({ workspaceId, wtSessionId, provider, phase, title = '', detail = '' }) {
  const pipeName = String(process.env.WT_WORKSPACE_PIPE || '').trim();
  const wsId = normalizeGuid(workspaceId);
  const paneSessionId = normalizeGuid(wtSessionId);
  if (!pipeName || !wsId || !paneSessionId || !['claude', 'codex', 'agy'].includes(provider)) {
    return Promise.resolve(false);
  }

  const params = {
    workspaceId: wsId,
    paneSessionId,
    provider,
    phase,
  };
  const cleanTitle = sanitizeSingleLine(title, 120);
  const cleanDetail = sanitizeSingleLine(detail, 240);
  if (cleanTitle) params.title = cleanTitle;
  if (cleanDetail) params.detail = cleanDetail;

  const line = `${JSON.stringify({
    version: 1,
    id: `hook-${process.pid}-${Date.now()}`,
    method: 'agent.state',
    params,
  })}\n`;

  return new Promise((resolve) => {
    let settled = false;
    const finish = (ok) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      try {
        socket.destroy();
      } catch {
        // ignore
      }
      resolve(ok);
    };

    const socket = net.createConnection(pipeName);
    const timer = setTimeout(() => finish(false), 400);
    let buffer = '';

    socket.on('connect', () => {
      socket.write(line, 'utf8');
    });
    socket.on('data', (chunk) => {
      buffer += chunk.toString('utf8');
      if (buffer.includes('\n')) {
        finish(true);
      }
    });
    socket.on('error', () => finish(false));
    socket.on('end', () => finish(buffer.length > 0));
  });
}

function parseArgs(argv) {
  const cmd = argv[0] || 'notify';
  const flags = { options: [], positional: [] };
  for (let i = 1; i < argv.length; i++) {
    const token = argv[i];
    if (token === '--wait') {
      flags.wait = true;
    } else if (token === '--option' && i + 1 < argv.length) {
      flags.options.push(argv[++i]);
    } else if (token.startsWith('--') && i + 1 < argv.length) {
      flags[token.slice(2)] = argv[++i];
    } else {
      flags.positional.push(token);
    }
  }
  return { cmd, flags };
}

function readStdinText() {
  return new Promise((resolve) => {
    if (process.stdin.isTTY) {
      resolve('');
      return;
    }
    const chunks = [];
    process.stdin.on('data', (c) => chunks.push(c));
    process.stdin.on('end', () => resolve(Buffer.concat(chunks).toString('utf8')));
    process.stdin.on('error', () => resolve(''));
  });
}

function postJson(route, payload, timeoutMs = 15000) {
  const body = JSON.stringify(payload);
  const transport = useTls ? https : http;
  const options = {
    hostname: '127.0.0.1',
    port,
    path: route,
    method: 'POST',
    timeout: timeoutMs,
    headers: {
      'Content-Type': 'application/json',
      'Content-Length': Buffer.byteLength(body),
    },
    ...(useTls
      ? {
          ca: fs.readFileSync(certPath, 'utf8'),
          checkServerIdentity: () => undefined,
        }
      : {}),
  };

  return new Promise((resolve, reject) => {
    const req = transport.request(options, (res) => {
      const chunks = [];
      res.on('data', (c) => chunks.push(c));
      res.on('end', () => {
        const text = Buffer.concat(chunks).toString('utf8');
        if ((res.statusCode || 500) >= 400) {
          reject(new Error(`Bridge returned HTTP ${res.statusCode}: ${text}`));
        } else {
          resolve(JSON.parse(text));
        }
      });
    });
    req.on('timeout', () => {
      req.destroy(new Error('Bridge request timed out'));
    });
    req.on('error', reject);
    req.write(body);
    req.end();
  });
}

function formatToolDetail(payload) {
  const toolName = String(payload.tool_name || payload.toolName || '').trim();
  const rawInput = payload.tool_input ?? payload.toolInput ?? '';
  let inputPreview = '';
  if (typeof rawInput === 'string') {
    inputPreview = rawInput;
  } else if (rawInput && typeof rawInput.command === 'string') {
    inputPreview = rawInput.command;
  } else if (rawInput && typeof rawInput.file_path === 'string') {
    inputPreview = rawInput.file_path;
  } else if (rawInput && typeof rawInput.path === 'string') {
    inputPreview = rawInput.path;
  }
  if (toolName && inputPreview) return `${toolName}: ${inputPreview}`;
  return toolName || inputPreview || String(payload.message || '');
}

const { cmd, flags } = parseArgs(process.argv.slice(2));
const common = {
  agent: flags.agent || process.env.WINMUX_AGENT || 'claude',
  workspaceId: flags.workspaceId || process.env.WT_WORKSPACE_ID || process.env.CMUX_WORKSPACE_ID || '',
  surfaceId: flags.surfaceId || process.env.WT_SURFACE_ID || process.env.CMUX_SURFACE_ID || '',
  wtSessionId: flags.wtSessionId || process.env.WT_SESSION || '',
  paneId: flags.paneId !== undefined ? Number(flags.paneId) : null,
  workspaceTitle: flags.workspaceTitle || '',
};

const inWinmux = Boolean(common.workspaceId) || process.env.WINMUX_HOOK_ALLOW_GLOBAL === '1';

if (cmd === 'claude-hook') {
  // Never intercept or block non-Winmux Claude Code sessions (e.g. VS Code / standalone terminal)
  // unless the user explicitly opted into global interception.
  if (!inWinmux) {
    process.exit(0);
  }
  const eventName = flags.positional[0] || 'Notification';
  const rawStdin = await readStdinText();
  let payload = {};
  try {
    payload = rawStdin.trim() ? JSON.parse(rawStdin) : {};
  } catch {
    payload = {};
  }

  const sessionId = String(payload.session_id || payload.sessionId || '').trim();
  const transcriptPath = String(payload.transcript_path || payload.transcriptPath || '').trim();
  const cwd = String(payload.cwd || '').trim();

  try {
    if (eventName === 'SessionStart') {
      recordTrackedAgentSession({
        wtSessionId: common.wtSessionId,
        workspaceId: common.workspaceId,
        surfaceId: common.surfaceId,
        provider: 'claude',
        sessionId,
        cwd,
        transcriptPath,
        active: true,
      });
      await sendPipeAgentState({
        workspaceId: common.workspaceId,
        wtSessionId: common.wtSessionId,
        provider: 'claude',
        phase: 'idle',
      });
      process.exit(0);
    }
    if (eventName === 'SessionEnd') {
      recordTrackedAgentSession({
        wtSessionId: common.wtSessionId,
        workspaceId: common.workspaceId,
        surfaceId: common.surfaceId,
        provider: 'claude',
        sessionId,
        cwd,
        transcriptPath,
        active: false,
      });
      await sendPipeAgentState({
        workspaceId: common.workspaceId,
        wtSessionId: common.wtSessionId,
        provider: 'claude',
        phase: 'ended',
      });
      process.exit(0);
    }

    // Backstop capture on UserPromptSubmit / PreToolUse / Stop / Notification / PermissionRequest.
    if (sessionId) {
      try {
        recordTrackedAgentSession({
          wtSessionId: common.wtSessionId,
          workspaceId: common.workspaceId,
          surfaceId: common.surfaceId,
          provider: 'claude',
          sessionId,
          cwd,
          transcriptPath,
          active: true,
        });
      } catch {
        // Never disrupt hook delivery
      }
    }

    if (eventName === 'UserPromptSubmit' || eventName === 'PreToolUse' || eventName === 'PostToolUse') {
      const detail = eventName === 'UserPromptSubmit'
        ? String(payload.prompt || payload.user_prompt || '')
        : formatToolDetail(payload);
      await sendPipeAgentState({
        workspaceId: common.workspaceId,
        wtSessionId: common.wtSessionId,
        provider: 'claude',
        phase: 'thinking',
        detail,
      });
      process.exit(0);
    }

    if (eventName === 'PermissionRequest') {
      const toolName = String(payload.tool_name || payload.toolName || 'Bash');
      const rawInput = payload.tool_input ?? payload.toolInput ?? '';
      const toolInput = typeof rawInput === 'string'
        ? rawInput
        : (rawInput && typeof rawInput.command === 'string' ? rawInput.command : JSON.stringify(rawInput, null, 2));
      const detail = formatToolDetail(payload);
      await sendPipeAgentState({
        workspaceId: common.workspaceId,
        wtSessionId: common.wtSessionId,
        provider: 'claude',
        phase: 'waiting_approval',
        title: 'Claude 等待审批',
        detail: detail || `请求执行 ${toolName}`,
      });

      const res = await postJson('/api/hooks/decision', {
        ...common,
        agent: 'claude',
        kind: 'permissionRequest',
        toolName,
        toolInput,
        summary: String(payload.message || `Claude 请求执行 ${toolName}`),
        wait: true,
        timeoutMs: 300_000,
      }, 305_000);

      if (res && res.status === 'resolved') {
        await sendPipeAgentState({
          workspaceId: common.workspaceId,
          wtSessionId: common.wtSessionId,
          provider: 'claude',
          phase: 'thinking',
          detail,
        });
        const allow = res.decision === 'once' || res.decision === 'always' || res.decision === 'allow';
        const out = {
          hookSpecificOutput: {
            hookEventName: 'PermissionRequest',
            decision: allow
              ? { behavior: 'allow' }
              : { behavior: 'deny', message: (res.answers && res.answers[0]) || 'Denied from Winmux Mobile' },
          },
        };
        process.stdout.write(`${JSON.stringify(out)}\n`);
      }
    } else if (eventName === 'Stop') {
      const body = String(payload.last_assistant_message || payload.message || '等待你的下一步指示').slice(0, 300);
      await sendPipeAgentState({
        workspaceId: common.workspaceId,
        wtSessionId: common.wtSessionId,
        provider: 'claude',
        phase: 'completed',
        title: 'Claude 已完成',
        detail: body,
      });
      await postJson('/api/hooks/notify', {
        ...common,
        agent: 'claude',
        title: 'Claude 已完成当前轮次',
        body,
      }, 4000);
    } else {
      const notifType = String(payload.notification_type || payload.type || '').toLowerCase();
      const title = String(payload.title || (notifType.includes('permission') || notifType.includes('elicitation') ? 'Claude 等待审批' : 'Claude 提醒'));
      const body = String(payload.message || payload.notification_type || '需要查看终端').slice(0, 300);
      if (notifType.includes('permission') || notifType.includes('elicitation')) {
        await sendPipeAgentState({
          workspaceId: common.workspaceId,
          wtSessionId: common.wtSessionId,
          provider: 'claude',
          phase: 'waiting_approval',
          title,
          detail: body,
        });
      } else if (notifType.includes('idle')) {
        await sendPipeAgentState({
          workspaceId: common.workspaceId,
          wtSessionId: common.wtSessionId,
          provider: 'claude',
          phase: 'completed',
          title,
          detail: body,
        });
      }
      await postJson('/api/hooks/notify', {
        ...common,
        agent: 'claude',
        title,
        body,
      }, 4000);
    }
  } catch {
    // Fail open silently when Winmux Remote Bridge is not running so Claude CLI is never disrupted.
  }
  process.exit(0);
} else if (cmd === 'codex-hook') {
  if (!inWinmux) {
    process.exit(0);
  }
  const eventName = flags.positional[0] || 'SessionStart';
  const rawStdin = await readStdinText();
  let payload = {};
  try {
    payload = rawStdin.trim() ? JSON.parse(rawStdin) : {};
  } catch {
    payload = {};
  }
  const sessionId = String(
    payload.session_id ||
    payload.sessionId ||
    payload.thread_id ||
    payload.threadId ||
    payload['thread-id'] ||
    payload.conversation_id ||
    payload.conversationId ||
    ''
  ).trim();
  const transcriptPath = String(payload.transcript_path || payload.transcriptPath || '').trim();
  const cwd = String(payload.cwd || '').trim();

  try {
    if (eventName === 'SessionEnd') {
      recordTrackedAgentSession({
        wtSessionId: common.wtSessionId,
        workspaceId: common.workspaceId,
        surfaceId: common.surfaceId,
        provider: 'codex',
        sessionId,
        cwd,
        transcriptPath,
        active: false,
      });
      await sendPipeAgentState({
        workspaceId: common.workspaceId,
        wtSessionId: common.wtSessionId,
        provider: 'codex',
        phase: 'ended',
      });
      process.exit(0);
    }

    if (sessionId) {
      recordTrackedAgentSession({
        wtSessionId: common.wtSessionId,
        workspaceId: common.workspaceId,
        surfaceId: common.surfaceId,
        provider: 'codex',
        sessionId,
        cwd,
        transcriptPath,
        active: true,
      });
    }

    if (eventName === 'SessionStart') {
      await sendPipeAgentState({
        workspaceId: common.workspaceId,
        wtSessionId: common.wtSessionId,
        provider: 'codex',
        phase: 'idle',
      });
    } else if (eventName === 'UserPromptSubmit') {
      await sendPipeAgentState({
        workspaceId: common.workspaceId,
        wtSessionId: common.wtSessionId,
        provider: 'codex',
        phase: 'thinking',
        detail: String(payload.prompt || payload.message || ''),
      });
    } else if (eventName === 'PermissionRequest') {
      await sendPipeAgentState({
        workspaceId: common.workspaceId,
        wtSessionId: common.wtSessionId,
        provider: 'codex',
        phase: 'waiting_approval',
        title: 'Codex 等待审批',
        detail: formatToolDetail(payload) || '等待确认执行',
      });
    } else if (eventName === 'Stop') {
      await sendPipeAgentState({
        workspaceId: common.workspaceId,
        wtSessionId: common.wtSessionId,
        provider: 'codex',
        phase: 'completed',
        title: 'Codex 已完成',
        detail: String(payload.last_assistant_message || payload['last-assistant-message'] || payload.message || '等待你的下一步指示'),
      });
    }
  } catch {
    // Fail open silently so Codex CLI is never disrupted.
  }
  process.exit(0);
} else if (cmd === 'agy-hook') {
  const eventName = flags.positional[0] || 'SessionStart';
  const rawStdin = await readStdinText();
  let payload = {};
  try {
    payload = rawStdin.trim() ? JSON.parse(rawStdin) : {};
  } catch {
    payload = {};
  }
  try {
    if (inWinmux) {
      const sessionId = String(
        payload.conversationId ||
        payload.conversation_id ||
        payload.sessionId ||
        payload.session_id ||
        ''
      ).trim();
      const transcriptPath = String(payload.transcriptPath || payload.transcript_path || '').trim();
      const cwd = String(
        payload.cwd ||
        (Array.isArray(payload.workspacePaths) && payload.workspacePaths[0] ? payload.workspacePaths[0] : '') ||
        ''
      ).trim();
      if (sessionId) {
        recordTrackedAgentSession({
          wtSessionId: common.wtSessionId,
          workspaceId: common.workspaceId,
          surfaceId: common.surfaceId,
          provider: 'agy',
          sessionId,
          cwd,
          transcriptPath,
          active: true,
        });
      }

      if (eventName === 'SessionStart') {
        await sendPipeAgentState({
          workspaceId: common.workspaceId,
          wtSessionId: common.wtSessionId,
          provider: 'agy',
          phase: 'idle',
        });
      } else if (eventName === 'PreInvocation') {
        await sendPipeAgentState({
          workspaceId: common.workspaceId,
          wtSessionId: common.wtSessionId,
          provider: 'agy',
          phase: 'thinking',
          detail: String(payload.lastUserInput || ''),
        });
      } else if (eventName === 'Stop') {
        await sendPipeAgentState({
          workspaceId: common.workspaceId,
          wtSessionId: common.wtSessionId,
          provider: 'agy',
          phase: 'completed',
          title: 'Antigravity 已完成',
          detail: String(payload.error || payload.lastUserInput || '等待你的下一步指示'),
        });
      }
    }
  } catch {
    // Fail open silently so Antigravity CLI is never disrupted.
  }
  // Antigravity hooks expect valid JSON on stdout.
  if (eventName === 'Stop') {
    process.stdout.write('{"decision":"allow"}\n');
  } else {
    process.stdout.write('{}\n');
  }
  process.exit(0);
} else if (cmd === 'codex-notify') {
  const rawArg = flags.positional[0] || '';
  let payload = {};
  try {
    payload = rawArg ? JSON.parse(rawArg) : {};
  } catch {
    payload = {};
  }
  try {
    if (inWinmux) {
      const sessionId = String(payload['thread-id'] || payload.thread_id || payload.session_id || '').trim();
      const cwd = String(payload.cwd || '').trim();
      if (sessionId) {
        recordTrackedAgentSession({
          wtSessionId: common.wtSessionId,
          workspaceId: common.workspaceId,
          surfaceId: common.surfaceId,
          provider: 'codex',
          sessionId,
          cwd,
          transcriptPath: '',
          active: true,
        });
      }
      await sendPipeAgentState({
        workspaceId: common.workspaceId,
        wtSessionId: common.wtSessionId,
        provider: 'codex',
        phase: 'completed',
        title: 'Codex 已完成',
        detail: String(payload['last-assistant-message'] || payload.message || '任务已更新'),
      });
    }
  } catch {
    // Ignore local tracking error
  }
  try {
    await postJson('/api/hooks/notify', {
      ...common,
      agent: 'codex',
      title: 'Codex 已完成当前轮次',
      body: String(payload['last-assistant-message'] || payload.message || '任务已更新').slice(0, 300),
    }, 4000);
  } catch {
    // Fail open silently when Bridge is not running.
  }
  process.exit(0);
} else if (cmd === 'notify') {
  const result = await postJson('/api/hooks/notify', {
    ...common,
    title: flags.title || 'Agent 已完成一轮任务',
    body: flags.body || '',
  });
  console.log(JSON.stringify(result));
} else if (cmd === 'permission') {
  const result = await postJson('/api/hooks/decision', {
    ...common,
    kind: 'permissionRequest',
    toolName: flags.tool || 'Bash',
    toolInput: flags.input || '',
    summary: flags.summary || '',
    wait: Boolean(flags.wait),
  });
  console.log(JSON.stringify(result));
} else if (cmd === 'plan') {
  const result = await postJson('/api/hooks/decision', {
    ...common,
    kind: 'exitPlan',
    planText: flags.plan || '',
    wait: Boolean(flags.wait),
  });
  console.log(JSON.stringify(result));
} else if (cmd === 'question') {
  const result = await postJson('/api/hooks/decision', {
    ...common,
    kind: 'question',
    questions: [
      {
        header: flags.header || '选择',
        prompt: flags.prompt || '请选择下一步操作',
        multiSelect: flags.multi === '1',
        options: flags.options.map((label) => ({ label, description: '' })),
      },
    ],
    wait: Boolean(flags.wait),
  });
  console.log(JSON.stringify(result));
} else {
  console.error(`Unknown hook command: ${cmd}`);
  process.exit(2);
}
