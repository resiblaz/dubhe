import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import fs from 'node:fs';
import http from 'node:http';
import https from 'node:https';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';
import vm from 'node:vm';

import { WinmuxBridgeServer } from '../src/server.mjs';
import { WinmuxClient } from '../src/winmux-client.mjs';
import { PWA_INDEX_HTML } from '../src/web-ui.mjs';

function startMockWinmuxPipe() {
  const pipeName = `\\\\.\\pipe\\winmux-bridge-test-${process.pid}-${crypto.randomBytes(4).toString('hex')}`;
  const state = {
    connections: 0,
    sentInputs: [],
    focused: [],
    createdWorkspaces: 0,
    snapshotCalls: 0,
    paneListCalls: 0,
    workspaces: [
      {
        id: '11111111-2222-4333-8444-555555555555',
        index: 0,
        title: 'Winmux Core',
        selected: true,
        pinned: true,
        surfaceCount: 1,
        unreadCount: 1,
        workingDirectory: 'F:\\RicherLife\\codes\\win_terminal',
        gitBranch: 'develop',
        listeningPorts: [3000],
      },
    ],
    panesByWorkspace: {
      '11111111-2222-4333-8444-555555555555': [
        {
          id: 0,
          surfaceId: 'aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee',
          active: true,
          connectionClosed: false,
          hasAttention: false,
          title: 'PowerShell',
          readOnly: false,
          profile: 'PowerShell',
          workingDirectory: 'F:\\RicherLife\\codes\\win_terminal',
          rootProcessId: 4242,
          hasActiveChild: true,
          activeProcessName: 'claude',
          agentKind: 'claude',
        },
      ],
    },
    content: 'PS F:\\RicherLife\\codes\\win_terminal> claude\nReady for your prompt.',
  };

  const server = net.createServer((socket) => {
    state.connections++;
    let buf = '';
    socket.on('data', (chunk) => {
      buf += chunk.toString('utf8');
      for (;;) {
        const idx = buf.indexOf('\n');
        if (idx < 0) return;
        const rawLine = buf.slice(0, idx);
        buf = buf.slice(idx + 1);
        const req = JSON.parse(rawLine);
      let result = {};
      if (req.method === 'workspace.snapshot') {
        state.snapshotCalls++;
        result = {
          windowId: '1',
          pipe: pipeName,
          permissions: { sendInput: true, readContent: true },
          workspaces: state.workspaces.map((ws) => ({
            ...ws,
            activeSurfaceId: (state.panesByWorkspace[ws.id] || [])[0]?.surfaceId || '',
            activePaneId: (state.panesByWorkspace[ws.id] || [])[0]?.id ?? null,
            panes: state.panesByWorkspace[ws.id] || [],
          })),
        };
      } else if (req.method === 'workspace.list') {
        result = {
          windowId: '1',
          pipe: pipeName,
          permissions: { sendInput: true, readContent: true },
          workspaces: state.workspaces,
        };
      } else if (req.method === 'pane.list') {
        state.paneListCalls++;
        result = {
          workspaceId: req.params.workspaceId,
          panes: state.panesByWorkspace[req.params.workspaceId] || [],
          activeSurfaceId: 'aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee',
          activePaneId: 0,
        };
      } else if (req.method === 'terminal.readContent') {
        result = {
          workspaceId: req.params.workspaceId,
          surfaceId: req.params.surfaceId,
          paneId: req.params.paneId,
          text: state.content,
          truncated: false,
        };
      } else if (req.method === 'terminal.sendInput') {
        state.sentInputs.push(req.params);
        result = { accepted: true, characters: req.params.text.length };
      } else if (req.method === 'pane.focus') {
        state.focused.push(req.params);
        result = { workspaceId: req.params.workspaceId };
      } else if (req.method === 'pane.split') {
        state.splits = state.splits || [];
        state.splits.push(req.params);
        const list = state.panesByWorkspace[req.params.workspaceId] || [];
        const newPane = { id: list.length, surfaceId: req.params.surfaceId, active: true, title: 'Split Pane', hasActiveChild: false, activeProcessName: '', agentKind: 'terminal' };
        list.push(newPane);
        result = { workspaceId: req.params.workspaceId, pane: newPane };
      } else if (req.method === 'workspace.select') {
        state.selectedWorkspaces = state.selectedWorkspaces || [];
        state.selectedWorkspaces.push(req.params.id);
        result = { workspace: state.workspaces.find((w) => w.id === req.params.id) || null };
      } else if (req.method === 'workspace.close') {
        state.closedWorkspaces = state.closedWorkspaces || [];
        state.closedWorkspaces.push(req.params.id);
        state.workspaces = state.workspaces.filter((w) => w.id !== req.params.id);
        result = { closed: true, workspaceId: req.params.id };
      } else if (req.method === 'workspace.create') {
        state.createdWorkspaces++;
        const id = '99999999-2222-4333-8444-555555555555';
        const ws = { id, index: 1, title: 'New Task', selected: true, pinned: false, surfaceCount: 1, unreadCount: 0, workingDirectory: 'C:\\', gitBranch: '', listeningPorts: [] };
        state.workspaces.push(ws);
        state.panesByWorkspace[id] = [
          { id: 0, surfaceId: 'bbbbbbbb-bbbb-4ccc-8ddd-eeeeeeeeeeee', active: true, title: 'PowerShell', hasActiveChild: false, activeProcessName: '', agentKind: 'terminal' },
        ];
        result = { workspace: ws };
      }
      socket.write(JSON.stringify({ version: 1, id: req.id, result }) + '\n');
      }
    });
  });

  return new Promise((resolve) => {
    server.listen(pipeName, () => resolve({ pipeName, server, state }));
  });
}

test('pairing, Winmux Named Pipe snapshot/control, WebSocket push, and blocking hook decision round-trip', async () => {
  const tempDir = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-bridge-test-'));
  const mockPipe = await startMockWinmuxPipe();
  const bridge = new WinmuxBridgeServer({
    host: '127.0.0.1',
    port: 0,
    tls: false,
    pollIntervalMs: 0,
    stateDir: tempDir,
    winmuxOptions: { pipe: mockPipe.pipeName },
  });

  try {
    const pairing = await bridge.start();
    const baseUrl = `http://127.0.0.1:${bridge.actualPort}`;

    // 1. Unauthenticated snapshot request must be rejected.
    const unauth = await fetch(`${baseUrl}/api/snapshot`);
    assert.equal(unauth.status, 401);

    // 2. Pair a mobile device using the active 6-digit code.
    const pairRes = await fetch(`${baseUrl}/api/pair`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ code: pairing.code, deviceName: 'Pixel 9 Pro' }),
    });
    assert.equal(pairRes.status, 200);
    const pairBody = await pairRes.json();
    assert.ok(pairBody.token.length >= 32);
    const authHeaders = { Authorization: `Bearer ${pairBody.token}`, 'Content-Type': 'application/json' };

    // 3. Reusing the old pairing code must fail because it rotated immediately.
    const replayRes = await fetch(`${baseUrl}/api/pair`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ code: pairing.code, deviceName: 'Attacker' }),
    });
    assert.equal(replayRes.status, 401);

    // 4. Snapshot uses single-IPC workspace.snapshot (0 pane.list calls during snapshot!).
    const snapRes = await fetch(`${baseUrl}/api/snapshot`, { headers: authHeaders });
    assert.equal(snapRes.status, 200);
    const snapBody = await snapRes.json();
    assert.equal(snapBody.snapshot.connected, true);
    assert.equal(snapBody.snapshot.workspaces.length, 1);
    assert.equal(snapBody.snapshot.workspaces[0].panes[0].agentKind, 'claude');
    assert.equal(snapBody.snapshot.workspaces[0].panes[0].hasActiveChild, true);
    assert.ok(mockPipe.state.snapshotCalls >= 1);
    assert.equal(mockPipe.state.paneListCalls, 0);

    // 5. Read terminal content & send input over Winmux Named Pipe.
    const readRes = await fetch(
      `${baseUrl}/api/terminal/content?workspaceId=11111111-2222-4333-8444-555555555555&surfaceId=aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee&paneId=0&maxLines=40`,
      { headers: authHeaders }
    );
    assert.equal(readRes.status, 200);
    const readBody = await readRes.json();
    assert.match(readBody.text, /Ready for your prompt/);

    const sendRes = await fetch(`${baseUrl}/api/terminal/input`, {
      method: 'POST',
      headers: authHeaders,
      body: JSON.stringify({
        workspaceId: '11111111-2222-4333-8444-555555555555',
        surfaceId: 'aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee',
        paneId: 0,
        text: 'y\r',
      }),
    });
    assert.equal(sendRes.status, 200);
    assert.equal(mockPipe.state.sentInputs.length, 1);
    assert.equal(mockPipe.state.sentInputs[0].text, 'y\r');

    // 6. Connect WebSocket client and verify blocking Hook -> Android approval round-trip!
    const wsEvents = [];
    const ws = new WebSocket(`ws://127.0.0.1:${bridge.actualPort}/ws?token=${encodeURIComponent(pairBody.token)}`);
    await new Promise((resolve, reject) => {
      ws.addEventListener('open', resolve, { once: true });
      ws.addEventListener('error', reject, { once: true });
    });
    ws.addEventListener('message', (ev) => {
      wsEvents.push(JSON.parse(String(ev.data)));
    });

    // Simulate a blocking Claude PermissionRequest hook waiting for phone approval.
    const hookPromise = fetch(`${baseUrl}/api/hooks/decision`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({
        kind: 'permissionRequest',
        agent: 'claude',
        toolName: 'Bash',
        toolInput: '{"command":"pwsh -File build.ps1"}',
        wait: true,
        timeoutMs: 10000,
      }),
    }).then((r) => r.json());

    // Wait briefly for WebSocket decision.created event.
    for (let i = 0; i < 40 && !wsEvents.some((e) => e.type === 'decision.created'); i++) {
      await new Promise((r) => setTimeout(r, 25));
    }
    const createdEvent = wsEvents.find((e) => e.type === 'decision.created');
    assert.ok(createdEvent, 'WebSocket client should receive decision.created');
    assert.equal(createdEvent.decision.toolName, 'Bash');

    // Android taps "允许一次" on the lock screen notification or card!
    const resolveRes = await fetch(`${baseUrl}/api/decisions/${createdEvent.decision.id}/resolve`, {
      method: 'POST',
      headers: authHeaders,
      body: JSON.stringify({ decision: 'once' }),
    });
    assert.equal(resolveRes.status, 200);

    const hookDecision = await hookPromise;
    assert.equal(hookDecision.status, 'resolved');
    assert.equal(hookDecision.decision, 'once');
    assert.equal(hookDecision.label, '已允许一次');

    // 7. Launch a new Agent task in a fresh workspace.
    const launchRes = await fetch(`${baseUrl}/api/tasks/launch`, {
      method: 'POST',
      headers: authHeaders,
      body: JSON.stringify({
        workspaceId: 'new',
        directory: 'F:\\RicherLife\\codes\\win_terminal',
        agent: 'codex',
        model: 'gpt-5.4',
        prompt: 'fix build script',
      }),
    });
    assert.equal(launchRes.status, 200);
    const launchBody = await launchRes.json();
    assert.equal(mockPipe.state.createdWorkspaces, 1);
    assert.match(launchBody.command, /Set-Location -LiteralPath 'F:\\RicherLife\\codes\\win_terminal'; codex -m 'gpt-5\.4' 'fix build script'/);

    // 8. Live agent action (/model & /usage) + enriched systemStatus
    assert.equal(snapBody.snapshot.workspaces[0].panes[0].runtimeState, 'working');
    assert.ok(snapBody.snapshot.workspaces[0].panes[0].runningSinceMs > 0);
    assert.equal(snapBody.snapshot.systemStatus.workingPanes, 1);
    assert.ok(snapBody.snapshot.systemStatus.memoryTotalMb > 0);

    const actionRes = await fetch(`${baseUrl}/api/agent/action`, {
      method: 'POST',
      headers: authHeaders,
      body: JSON.stringify({
        workspaceId: '11111111-2222-4333-8444-555555555555',
        surfaceId: 'aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee',
        paneId: 0,
        action: 'switch_model',
        model: 'opus',
      }),
    });
    assert.equal(actionRes.status, 200);
    assert.equal(mockPipe.state.sentInputs.at(-1).text, '/model opus\r');

    // 9. WebSocket terminal.subscribe pushes live terminal output without HTTP polling!
    ws.send(JSON.stringify({
      type: 'terminal.subscribe',
      workspaceId: '11111111-2222-4333-8444-555555555555',
      surfaceId: 'aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee',
      paneId: 0,
      maxLines: 80,
    }));
    for (let i = 0; i < 40 && !wsEvents.some((e) => e.type === 'terminal.output'); i++) {
      await new Promise((r) => setTimeout(r, 25));
    }
    const termOut = wsEvents.find((e) => e.type === 'terminal.output');
    assert.ok(termOut, 'WebSocket client should receive terminal.output on subscribe');
    assert.match(termOut.text, /Ready for your prompt/);

    // 10. Decision history persists to disk across Bridge restarts.
    const persistedPath = path.join(tempDir, 'decisions.json');
    assert.ok(fs.existsSync(persistedPath), 'decisions.json should be persisted on disk');
    const persisted = JSON.parse(fs.readFileSync(persistedPath, 'utf8'));
    assert.equal(persisted.decisions.length, 1);
    assert.equal(persisted.decisions[0].status, 'resolved');

    // 11. Pane split + workspace select/close + paired device list
    const splitRes = await fetch(`${baseUrl}/api/terminal/split`, {
      method: 'POST',
      headers: authHeaders,
      body: JSON.stringify({
        workspaceId: '11111111-2222-4333-8444-555555555555',
        surfaceId: 'aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee',
        paneId: 0,
        direction: 'right',
      }),
    });
    assert.equal(splitRes.status, 200);
    assert.equal(mockPipe.state.splits.length, 1);
    assert.equal(mockPipe.state.splits[0].direction, 'right');

    const selectRes = await fetch(`${baseUrl}/api/workspaces/select`, {
      method: 'POST',
      headers: authHeaders,
      body: JSON.stringify({ workspaceId: '11111111-2222-4333-8444-555555555555' }),
    });
    assert.equal(selectRes.status, 200);
    assert.equal(mockPipe.state.selectedWorkspaces.at(-1), '11111111-2222-4333-8444-555555555555');

    const closeRes = await fetch(`${baseUrl}/api/workspaces/close`, {
      method: 'POST',
      headers: authHeaders,
      body: JSON.stringify({ workspaceId: '99999999-2222-4333-8444-555555555555' }),
    });
    assert.equal(closeRes.status, 200);
    assert.equal(mockPipe.state.closedWorkspaces.at(-1), '99999999-2222-4333-8444-555555555555');

    const devicesRes = await fetch(`${baseUrl}/api/devices`, { headers: authHeaders });
    assert.equal(devicesRes.status, 200);
    const devicesBody = await devicesRes.json();
    assert.equal(devicesBody.devices.length, 1);
    assert.equal(devicesBody.devices[0].name, 'Pixel 9 Pro');

    ws.close();
  } finally {
    await bridge.stop();
    await new Promise((resolve) => mockPipe.server.close(resolve));
    fs.rmSync(tempDir, { recursive: true, force: true });
  }
});

test('usage inspection and safe default model switching across Claude, Codex, and AGY without leaking secrets', async () => {
  const tempRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-agent-inspect-'));
  const stateDir = path.join(tempRoot, 'state');
  const claudeDir = path.join(tempRoot, '.claude');
  const codexDir = path.join(tempRoot, '.codex');
  const agyDir = path.join(tempRoot, '.gemini', 'antigravity-cli');
  fs.mkdirSync(path.join(claudeDir, 'projects', 'demo'), { recursive: true });
  fs.mkdirSync(path.join(codexDir, 'sessions', '2026'), { recursive: true });
  fs.mkdirSync(agyDir, { recursive: true });

  // Seed Claude settings (with a fake secret that must NEVER be returned) + today's JSONL usage
  fs.writeFileSync(
    path.join(claudeDir, 'settings.json'),
    JSON.stringify({
      env: {
        ANTHROPIC_AUTH_TOKEN: 'sk-super-secret-do-not-leak',
        ANTHROPIC_MODEL: 'deepseek-flash[1m]',
        ANTHROPIC_DEFAULT_OPUS_MODEL: 'deepseek-v4-pro[1m]',
      },
      theme: 'dark',
    }, null, 2)
  );
  const nowIso = new Date().toISOString();
  fs.writeFileSync(
    path.join(claudeDir, 'projects', 'demo', 'session.jsonl'),
    JSON.stringify({
      timestamp: nowIso,
      message: {
        model: 'deepseek-v4-pro',
        usage: { input_tokens: 1200, output_tokens: 300, cache_read_input_tokens: 500, cache_creation_input_tokens: 0 },
      },
    }) + '\n'
  );

  // Seed Codex config.toml (with comments and sections that must be preserved) + token_count JSONL
  fs.writeFileSync(
    path.join(codexDir, 'config.toml'),
    '# Codex config\nmodel = "gpt-5.3-codex"\nmodel_reasoning_effort = "high"\n\n[mcp_servers.demo]\ncommand = "node"\n'
  );
  fs.writeFileSync(
    path.join(codexDir, 'sessions', '2026', 'rollout.jsonl'),
    JSON.stringify({
      timestamp: nowIso,
      type: 'event_msg',
      payload: {
        type: 'token_count',
        info: {
          total_token_usage: { input_tokens: 4000, cached_input_tokens: 1000, output_tokens: 600, total_tokens: 4600 },
          model_context_window: 200000,
        },
        rate_limits: {
          primary: { used_percent: 24, window_minutes: 300 },
          secondary: { used_percent: 12, window_minutes: 10080 },
        },
      },
    }) + '\n'
  );

  // Seed AGY settings.json + history.jsonl
  fs.writeFileSync(path.join(agyDir, 'settings.json'), JSON.stringify({ model: 'Gemini 4 Neon (High)', trustedWorkspaces: ['F:\\repo'] }));
  fs.writeFileSync(path.join(agyDir, 'history.jsonl'), JSON.stringify({ timestamp: nowIso }) + '\n');

  const bridge = new WinmuxBridgeServer({
    host: '127.0.0.1',
    port: 0,
    tls: false,
    pollIntervalMs: 0,
    stateDir,
    agentInspectorOptions: { claudeDir, codexDir, agyDir },
  });

  try {
    const pairing = await bridge.start();
    const baseUrl = `http://127.0.0.1:${bridge.actualPort}`;
    const pairBody = await (await fetch(`${baseUrl}/api/pair`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ code: pairing.code, deviceName: 'TestPhone' }),
    })).json();
    const authHeaders = { Authorization: `Bearer ${pairBody.token}`, 'Content-Type': 'application/json' };

    // Verify usage aggregation across all 3 agents
    const usage = await (await fetch(`${baseUrl}/api/usage`, { headers: authHeaders })).json();
    assert.equal(usage.claude.today.totalTokens, 2000);
    assert.equal(usage.claude.latestSession.model, 'deepseek-v4-pro');
    assert.equal(usage.codex.today.totalTokens, 4600);
    assert.equal(usage.codex.rateLimits.primary.usedPercent, 24);
    assert.equal(usage.agy.today.turns, 1);

    // Verify models config never leaks secrets
    const modelsText = await (await fetch(`${baseUrl}/api/agents/models`, { headers: authHeaders })).text();
    assert.equal(modelsText.includes('sk-super-secret'), false);
    const models = JSON.parse(modelsText);
    assert.equal(models.claude.currentModel, 'deepseek-flash[1m]');
    assert.equal(models.codex.currentModel, 'gpt-5.3-codex');
    assert.equal(models.agy.currentModel, 'Gemini 4 Neon (High)');

    // Update Claude default model (preserves env secret & theme)
    const updClaude = await (await fetch(`${baseUrl}/api/agents/models`, {
      method: 'POST',
      headers: authHeaders,
      body: JSON.stringify({ agent: 'claude', model: 'deepseek-v4-pro[1m]' }),
    })).json();
    assert.equal(updClaude.config.currentModel, 'deepseek-v4-pro[1m]');
    const claudeDisk = JSON.parse(fs.readFileSync(path.join(claudeDir, 'settings.json'), 'utf8'));
    assert.equal(claudeDisk.env.ANTHROPIC_AUTH_TOKEN, 'sk-super-secret-do-not-leak');
    assert.equal(claudeDisk.env.ANTHROPIC_MODEL, 'deepseek-v4-pro[1m]');

    // Update Codex model & reasoning effort (preserves TOML comment and section)
    const updCodex = await (await fetch(`${baseUrl}/api/agents/models`, {
      method: 'POST',
      headers: authHeaders,
      body: JSON.stringify({ agent: 'codex', model: 'gpt-5.4', reasoningEffort: 'max' }),
    })).json();
    assert.equal(updCodex.config.currentModel, 'gpt-5.4');
    assert.equal(updCodex.config.reasoningEffort, 'max');
    const codexToml = fs.readFileSync(path.join(codexDir, 'config.toml'), 'utf8');
    assert.match(codexToml, /# Codex config/);
    assert.match(codexToml, /\[mcp_servers\.demo\]/);
    assert.match(codexToml, /model = "gpt-5\.4"/);
    assert.match(codexToml, /model_reasoning_effort = "max"/);

    // Update AGY model (preserves trustedWorkspaces)
    const updAgy = await (await fetch(`${baseUrl}/api/agents/models`, {
      method: 'POST',
      headers: authHeaders,
      body: JSON.stringify({ agent: 'agy', model: 'Gemini 2.5 Pro' }),
    })).json();
    assert.equal(updAgy.config.currentModel, 'Gemini 2.5 Pro');
    const agyDisk = JSON.parse(fs.readFileSync(path.join(agyDir, 'settings.json'), 'utf8'));
    assert.deepEqual(agyDisk.trustedWorkspaces, ['F:\\repo']);
  } finally {
    await bridge.stop();
    fs.rmSync(tempRoot, { recursive: true, force: true });
  }
});

test('self-signed ECDSA TLS server generates valid X.509 cert with deterministic SHA-256 fingerprint pinning', async () => {
  const tempDir = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-tls-test-'));
  const bridge = new WinmuxBridgeServer({
    host: '127.0.0.1',
    port: 0,
    tls: true,
    pollIntervalMs: 0,
    stateDir: tempDir,
  });

  try {
    const pairing = await bridge.start();
    assert.equal(pairing.tls, true);
    assert.match(pairing.certFingerprint, /^[0-9a-f]{64}$/);
    assert.ok(pairing.pairUri.includes(`fp=${pairing.certFingerprint}`));
    assert.ok(pairing.lanUrl.startsWith('https://'));

    const certPem = fs.readFileSync(path.join(tempDir, 'tls-cert.pem'), 'utf8');
    const health = await new Promise((resolve, reject) => {
      const req = https.request(
        {
          hostname: '127.0.0.1',
          port: bridge.actualPort,
          path: '/api/health',
          method: 'GET',
          ca: certPem,
          agent: false,
          checkServerIdentity: () => undefined,
        },
        (res) => {
          const peerCert = res.socket.getPeerCertificate(true);
          const peerFp = peerCert.fingerprint256.replaceAll(':', '').toLowerCase();
          const chunks = [];
          res.on('data', (c) => chunks.push(c));
          res.on('end', () => {
            resolve({ status: res.statusCode, peerFp, body: JSON.parse(Buffer.concat(chunks).toString('utf8')) });
          });
        }
      );
      req.on('error', reject);
      req.end();
    });

    assert.equal(health.status, 200);
    assert.equal(health.body.ok, true);
    assert.equal(health.peerFp, pairing.certFingerprint);
  } finally {
    await bridge.stop();
    fs.rmSync(tempDir, { recursive: true, force: true });
  }
});

test('QR encoder, one-click Claude/Codex hook installer, and localhost device revocation work safely', async () => {
  const tempRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-hooks-qr-'));
  const claudeDir = path.join(tempRoot, '.claude');
  const codexDir = path.join(tempRoot, '.codex');
  const stateDir = path.join(tempRoot, 'state');
  fs.mkdirSync(claudeDir, { recursive: true });
  fs.mkdirSync(codexDir, { recursive: true });

  fs.writeFileSync(
    path.join(claudeDir, 'settings.json'),
    JSON.stringify({ model: 'opus', env: { CUSTOM_FLAG: '1' }, hooks: { Stop: [{ matcher: 'custom', hooks: [{ type: 'command', command: 'echo keep' }] }] } }, null, 2),
    'utf8'
  );
  fs.writeFileSync(
    path.join(codexDir, 'config.toml'),
    '# Existing codex config\nmodel = "gpt-5.4"\n\n[mcp_servers.demo]\ncommand = "echo"\n',
    'utf8'
  );

  const bridge = new WinmuxBridgeServer({
    host: '127.0.0.1',
    port: 0,
    tls: false,
    pollIntervalMs: 0,
    stateDir,
    hookInstallerOptions: { homeDir: tempRoot },
  });

  try {
    const pairing = await bridge.start();
    const baseUrl = `http://127.0.0.1:${bridge.actualPort}`;

    // 1. Validate QR code matrix geometry (finder patterns & exact size^2 length)
    assert.ok(pairing.qrSize >= 29 && (pairing.qrSize - 17) % 4 === 0);
    assert.equal(pairing.qrModules.length, pairing.qrSize * pairing.qrSize);
    const modAt = (r, c) => pairing.qrModules[r * pairing.qrSize + c];
    assert.equal(modAt(0, 0), '1');
    assert.equal(modAt(0, 6), '1');
    assert.equal(modAt(3, 3), '1');
    assert.equal(modAt(0, pairing.qrSize - 1), '1');
    assert.equal(modAt(pairing.qrSize - 1, 0), '1');
    assert.equal(modAt(pairing.qrSize - 8, 8), '1'); // mandatory dark module

    // 2. Install hooks via localhost API and verify existing user settings are preserved
    assert.equal(pairing.hooks.allInstalled, false);
    const installRes = await fetch(`${baseUrl}/api/local/hooks/install`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ claude: true, codex: true }),
    });
    assert.equal(installRes.status, 200);
    const installed = await installRes.json();
    assert.equal(installed.hooks.claudeInstalled, true);
    assert.equal(installed.hooks.codexInstalled, true);
    assert.equal(installed.hooks.allInstalled, true);

    const claudeDisk = JSON.parse(fs.readFileSync(path.join(claudeDir, 'settings.json'), 'utf8'));
    assert.equal(claudeDisk.model, 'opus');
    assert.equal(claudeDisk.env.CUSTOM_FLAG, '1');
    assert.equal(claudeDisk.hooks.Stop.length, 2); // kept user hook + added winmux hook
    assert.equal(claudeDisk.hooks.PermissionRequest.length, 1);

    const codexToml = fs.readFileSync(path.join(codexDir, 'config.toml'), 'utf8');
    assert.match(codexToml, /# Existing codex config/);
    assert.match(codexToml, /notify = \["node", ".*winmux-hook\.mjs", "codex-notify"\]/);
    assert.match(codexToml, /\[mcp_servers\.demo\]/);

    // 3. Uninstall hooks cleanly while preserving user hooks and TOML sections
    const uninstallRes = await fetch(`${baseUrl}/api/local/hooks/uninstall`, { method: 'POST' });
    assert.equal(uninstallRes.status, 200);
    const uninstalled = await uninstallRes.json();
    assert.equal(uninstalled.hooks.claudeInstalled, false);
    assert.equal(uninstalled.hooks.codexInstalled, false);
    const claudeAfter = JSON.parse(fs.readFileSync(path.join(claudeDir, 'settings.json'), 'utf8'));
    assert.equal(claudeAfter.hooks.Stop.length, 1);
    assert.equal(claudeAfter.hooks.Stop[0].matcher, 'custom');

    // 4. Localhost device list & revocation
    const pairRes = await fetch(`${baseUrl}/api/pair`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ code: pairing.code, deviceName: 'OnePlus-13' }),
    });
    const pairBody = await pairRes.json();
    const listRes = await (await fetch(`${baseUrl}/api/local/devices`)).json();
    assert.equal(listRes.devices.length, 1);
    assert.equal(listRes.devices[0].name, 'OnePlus-13');

    const delRes = await fetch(`${baseUrl}/api/local/devices/${pairBody.deviceId}`, { method: 'DELETE' });
    assert.equal(delRes.status, 200);
    const listAfter = await (await fetch(`${baseUrl}/api/local/devices`)).json();
    assert.equal(listAfter.devices.length, 0);

    // 5. Built-in Web PWA shell & manifest endpoints
    const htmlRes = await fetch(`${baseUrl}/`);
    assert.equal(htmlRes.status, 200);
    assert.match(htmlRes.headers.get('content-type') || '', /text\/html/);
    const htmlText = await htmlRes.text();
    assert.match(htmlText, /Winmux Remote/);
    assert.match(htmlText, /\/manifest\.webmanifest/);

    const manifestRes = await fetch(`${baseUrl}/manifest.webmanifest`);
    assert.equal(manifestRes.status, 200);
    const manifestJson = await manifestRes.json();
    assert.equal(manifestJson.display, 'standalone');

    const swRes = await fetch(`${baseUrl}/sw.js`);
    assert.equal(swRes.status, 200);
    const iconRes = await fetch(`${baseUrl}/icon.svg`);
    assert.equal(iconRes.status, 200);
  } finally {
    await bridge.stop();
    fs.rmSync(tempRoot, { recursive: true, force: true });
  }
});

test('security hardening: tunnel proxy bypass blocked, pair rate limit, no pair secret leak, WS revoke disconnect, WS fragmentation, multi-line codex hook, and multi-day codex delta', async () => {
  const tempRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-security-test-'));
  const stateDir = path.join(tempRoot, 'state');
  const codexDir = path.join(tempRoot, '.codex');
  fs.mkdirSync(path.join(codexDir, 'sessions', '2026'), { recursive: true });

  // Multi-line custom notify + [[array_table]] TOML
  fs.writeFileSync(
    path.join(codexDir, 'config.toml'),
    'model = "gpt-5.4"\nnotify = [\n  "python",\n  "custom-notify.py"\n]\n\n[[mcp_servers]]\nname = "demo"\n',
    'utf8'
  );

  // Multi-day Codex session: 10000 tokens yesterday, 12500 cumulative today => today delta MUST be 2500!
  const yesterdayIso = new Date(Date.now() - 36 * 3600 * 1000).toISOString();
  const todayIso = new Date().toISOString();
  fs.writeFileSync(
    path.join(codexDir, 'sessions', '2026', 'multiday.jsonl'),
    [
      JSON.stringify({
        timestamp: yesterdayIso,
        type: 'event_msg',
        payload: {
          type: 'token_count',
          info: { total_token_usage: { input_tokens: 8000, cached_input_tokens: 2000, output_tokens: 2000, total_tokens: 10000 } },
        },
      }),
      JSON.stringify({
        timestamp: todayIso,
        type: 'event_msg',
        payload: {
          type: 'token_count',
          info: { total_token_usage: { input_tokens: 10000, cached_input_tokens: 2500, output_tokens: 2500, total_tokens: 12500 } },
        },
      }),
    ].join('\n') + '\n',
    'utf8'
  );

  const bridge = new WinmuxBridgeServer({
    host: '127.0.0.1',
    port: 0,
    tls: false,
    pollIntervalMs: 0,
    stateDir,
    hookInstallerOptions: { homeDir: tempRoot },
    agentInspectorOptions: { codexDir, claudeDir: path.join(tempRoot, '.claude'), agyDir: path.join(tempRoot, '.agy') },
    pairMaxFailuresPerIp: 3,
    pairMaxGlobalFailures: 5,
    pairCooldownMs: 200,
  });

  try {
    const pairing = await bridge.start();
    const baseUrl = `http://127.0.0.1:${bridge.actualPort}`;

    // 1. Proxied Cloudflare Tunnel requests arriving via 127.0.0.1 MUST be rejected with 403!
    const requestStatus = (headers) => new Promise((resolve, reject) => {
      const req = http.request(
        { hostname: '127.0.0.1', port: bridge.actualPort, path: '/api/local/pairing', method: 'GET', headers },
        (res) => { res.resume(); res.on('end', () => resolve(res.statusCode)); }
      );
      req.on('error', reject);
      req.end();
    });
    for (const headers of [
      { 'CF-Connecting-IP': '203.0.113.5' },
      { 'CF-Ray': '89abc-SJC' },
      { 'X-Forwarded-For': '203.0.113.9' },
      { Host: 'evil-tunnel.trycloudflare.com' },
    ]) {
      const status = await requestStatus(headers);
      assert.equal(status, 403, `Expected 403 for headers ${JSON.stringify(headers)}`);
    }

    // 2. Brute-force rate limiting on /api/pair returns 429 after 3 failed attempts from same IP.
    for (let i = 0; i < 3; i++) {
      const bad = await fetch(`${baseUrl}/api/pair`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json', 'X-Forwarded-For': '198.51.100.42' },
        body: JSON.stringify({ code: '000000', deviceName: 'Brute' }),
      });
      assert.equal(bad.status, 401);
    }
    const throttled = await fetch(`${baseUrl}/api/pair`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', 'X-Forwarded-For': '198.51.100.42' },
      body: JSON.stringify({ code: '000000', deviceName: 'Brute' }),
    });
    assert.equal(throttled.status, 429);

    // 3. Legitimate pairing succeeds and does NOT leak next pairing code, hooks paths, or devices list.
    const pairRes = await fetch(`${baseUrl}/api/pair`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ code: pairing.code, deviceName: 'LegitPhone' }),
    });
    assert.equal(pairRes.status, 200);
    const pairBody = await pairRes.json();
    assert.equal(pairBody.pairing.code, undefined);
    assert.equal(pairBody.pairing.pairUri, undefined);
    assert.equal(pairBody.pairing.hooks, undefined);
    assert.equal(pairBody.pairing.devices, undefined);
    assert.ok(pairBody.pairing.hostname);

    // 4. Multi-day Codex usage reports only today's delta (2500), not cumulative 12500!
    const usage = await (await fetch(`${baseUrl}/api/usage`, {
      headers: { Authorization: `Bearer ${pairBody.token}` },
    })).json();
    assert.equal(usage.codex.week.totalTokens, 12500);
    assert.equal(usage.codex.today.totalTokens, 2500);

    // 5. WebSocket fragmentation reassembly (send fragmented masked text frame: FIN=0 opcode=1 + FIN=1 opcode=0)
    // and verify device revocation forcefully closes the active WebSocket!
    const key = crypto.randomBytes(16).toString('base64');
    const rawSocket = await new Promise((resolve, reject) => {
      const s = net.connect(bridge.actualPort, '127.0.0.1', () => {
        s.write(
          `GET /ws?token=${encodeURIComponent(pairBody.token)} HTTP/1.1\r\n` +
          `Host: 127.0.0.1:${bridge.actualPort}\r\n` +
          `Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: ${key}\r\nSec-WebSocket-Version: 13\r\n\r\n`
        );
      });
      s.once('error', reject);
      s.once('data', (chunk) => {
        if (chunk.toString('utf8').includes('101 Switching Protocols')) resolve(s);
        else reject(new Error('Upgrade failed'));
      });
    });

    const receivedTexts = [];
    let closedByServer = false;
    rawSocket.on('data', (buf) => {
      const str = buf.toString('utf8');
      if (str.includes('"type":"pong"')) receivedTexts.push('pong');
    });
    rawSocket.on('close', () => { closedByServer = true; });

    const makeMaskedFrame = (fin, opcode, text) => {
      const payload = Buffer.from(text, 'utf8');
      const mask = Buffer.from([1, 2, 3, 4]);
      const header = Buffer.from([(fin ? 0x80 : 0x00) | opcode, 0x80 | payload.length]);
      const masked = Buffer.alloc(payload.length);
      for (let i = 0; i < payload.length; i++) masked[i] = payload[i] ^ mask[i & 3];
      return Buffer.concat([header, mask, masked]);
    };
    rawSocket.write(makeMaskedFrame(false, 0x1, '{"type":'));
    rawSocket.write(makeMaskedFrame(true, 0x0, '"ping"}'));
    for (let i = 0; i < 30 && !receivedTexts.includes('pong'); i++) {
      await new Promise((r) => setTimeout(r, 20));
    }
    assert.ok(receivedTexts.includes('pong'), 'Fragmented WebSocket ping message should be reassembled and answered');

    // Revoking device must immediately close its active WebSocket!
    const revokeRes = await fetch(`${baseUrl}/api/local/devices/${pairBody.deviceId}`, { method: 'DELETE' });
    assert.equal(revokeRes.status, 200);
    for (let i = 0; i < 30 && !closedByServer; i++) {
      await new Promise((r) => setTimeout(r, 20));
    }
    assert.equal(closedByServer, true, 'Revoking device must disconnect active WebSocket');
    rawSocket.destroy();

    // 6. Codex multi-line notify backup + [[mcp_servers]] preservation + restore on uninstall
    const hookInstall = await fetch(`${baseUrl}/api/local/hooks/install`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ claude: false, codex: true }),
    });
    assert.equal(hookInstall.status, 200);
    const tomlInstalled = fs.readFileSync(path.join(codexDir, 'config.toml'), 'utf8');
    assert.equal(tomlInstalled.includes('"custom-notify.py"'), false, 'Old multi-line notify lines must be cleanly replaced');
    assert.ok(tomlInstalled.indexOf('notify = [') < tomlInstalled.indexOf('[[mcp_servers]]'), 'notify must stay above [[mcp_servers]]');

    const hookUninstall = await fetch(`${baseUrl}/api/local/hooks/uninstall`, { method: 'POST' });
    assert.equal(hookUninstall.status, 200);
    const tomlRestored = fs.readFileSync(path.join(codexDir, 'config.toml'), 'utf8');
    assert.match(tomlRestored, /"custom-notify\.py"/, 'Original custom multi-line notify should be restored on uninstall');
  } finally {
    await bridge.stop();
    fs.rmSync(tempRoot, { recursive: true, force: true });
  }
});

test('Web PWA uses delegated data-action handlers without inline onclick/XSS, preserves search focus, and supports question decisions', async () => {
  // 1. No inline HTML event handlers anywhere in PWA_INDEX_HTML (prevents broken quotes & XSS)
  assert.equal(/\son(click|input|change|submit)\s*=/i.test(PWA_INDEX_HTML), false, 'PWA HTML must not contain inline event handler attributes');

  // 2. Extract and parse inline <script> cleanly with Node vm.Script
  const scriptMatch = PWA_INDEX_HTML.match(/<script>([\s\S]*?)<\/script>/);
  assert.ok(scriptMatch, 'PWA HTML must contain a script block');
  const script = new vm.Script(scriptMatch[1]);

  // 3. Execute script in a minimal DOM sandbox and verify XSS escaping, search patching, and delegated clicks!
  const elements = new Map();
  const makeEl = (id) => {
    const listeners = {};
    const classes = new Set();
    const el = {
      id,
      innerHTML: '',
      textContent: '',
      value: '',
      dataset: {},
      className: '',
      classList: {
        add: (c) => classes.add(c),
        remove: (c) => classes.delete(c),
        toggle: (c, force) => (force === undefined ? (classes.has(c) ? classes.delete(c) : classes.add(c)) : (force ? classes.add(c) : classes.delete(c))),
        contains: (c) => classes.has(c),
      },
      addEventListener: (type, fn) => { (listeners[type] ||= []).push(fn); },
      dispatch: async (type, ev) => {
        for (const fn of listeners[type] || []) {
          await fn(ev);
        }
      },
    };
    elements.set(id, el);
    return el;
  };
  for (const id of ['connDot', 'connSub', 'tabBar', 'btnNewTask', 'btnRefresh', 'decBadge', 'mainView', 'newTaskModal', 'ntWorkspace', 'ntDir', 'ntErr', 'ntAgent', 'ntModel', 'ntPrompt', 'ntClose', 'ntSubmit', 'wsSysBar', 'wsList']) {
    makeEl(id);
  }
  const fetchCalls = [];
  const storage = new Map([['winmux_web_token', 'tok-123']]);
  const sandbox = {
    window: {},
    location: { host: '127.0.0.1:47710', origin: 'https://127.0.0.1:47710', protocol: 'https:' },
    navigator: { platform: 'TestOS' },
    localStorage: {
      getItem: (k) => storage.get(k) ?? null,
      setItem: (k, v) => storage.set(k, String(v)),
      removeItem: (k) => storage.delete(k),
    },
    document: {
      activeElement: null,
      getElementById: (id) => elements.get(id) || null,
      querySelectorAll: () => [],
    },
    fetch: async (url, opts = {}) => {
      fetchCalls.push({ url, method: opts.method || 'GET', body: opts.body ? JSON.parse(opts.body) : undefined });
      if (url === '/api/snapshot') {
        return {
          ok: true,
          status: 200,
          json: async () => ({
            snapshot: {
              connected: true,
              workspaces: [
                {
                  id: 'ws-1',
                  title: 'Evil" <script>alert(1)</script>',
                  workingDirectory: 'C:\\repo',
                  gitBranch: 'main',
                  panes: [{ id: 0, surfaceId: 'sf-1', title: 'Claude "Pane"', agentKind: 'claude', active: true }],
                },
              ],
              systemStatus: { cpuPercent: 10, memoryUsedMb: 4096, memoryTotalMb: 16384, workingPanes: 1, pendingDecisions: 1 },
            },
            decisions: [
              {
                id: 'dec-q1',
                kind: 'question',
                status: 'pending',
                title: 'AI 在提问',
                agent: 'claude',
                questions: [{ header: '方案', prompt: '选哪个？', multiSelect: false, options: [{ label: '方案A' }, { label: '方案B' }] }],
                options: [],
              },
            ],
          }),
        };
      }
      return { ok: true, status: 200, json: async () => ({ ok: true, text: 'hello' }) };
    },
    URL,
    URLSearchParams,
    setTimeout,
    clearTimeout,
    confirm: () => true,
  };
  sandbox.window = sandbox;
  script.runInNewContext(sandbox);
  await new Promise((r) => setTimeout(r, 20));

  const mainHtml = elements.get('mainView').innerHTML;
  assert.equal(mainHtml.includes('<script>alert(1)</script>'), false, 'Workspace title must be HTML-escaped');
  assert.match(mainHtml, /&lt;script&gt;alert\(1\)&lt;\/script&gt;/);
  assert.match(mainHtml, /data-action="open-term"/);

  // Typing in search updates #wsList without replacing #mainView
  const prevMainHtml = elements.get('mainView').innerHTML;
  await elements.get('mainView').dispatch('input', { target: { dataset: { action: 'ws-search' }, value: 'no-such-ws' } });
  assert.equal(elements.get('mainView').innerHTML, prevMainHtml, 'Search input must NOT rewrite #mainView (preserves focus)');
  assert.match(elements.get('wsList').innerHTML, /当前筛选下暂无工作区/);

  // Switch to decisions tab, select question option, and submit
  sandbox.window.winmux.state.tab = 'decisions';
  sandbox.window.winmux.render();
  assert.match(elements.get('mainView').innerHTML, /data-action="toggle-q-opt"/);
  await elements.get('mainView').dispatch('click', {
    target: { closest: () => ({ dataset: { action: 'toggle-q-opt', id: 'dec-q1', qi: '0', multi: '0', label: '方案B' } }) },
  });
  await elements.get('mainView').dispatch('click', {
    target: { closest: () => ({ dataset: { action: 'submit-question', id: 'dec-q1' } }) },
  });
  const resolveCall = fetchCalls.find((c) => c.url === '/api/decisions/dec-q1/resolve');
  assert.ok(resolveCall, 'Submitting question decision must call /api/decisions/:id/resolve');
  assert.deepEqual(resolveCall.body, { decision: '方案B', answers: ['方案B'] });
});

test('performance: persistent Named Pipe reuse, adaptive idle polling, and terminal delta append streaming', async () => {
  const tempDir = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-perf-test-'));
  const mockPipe = await startMockWinmuxPipe();
  const bridge = new WinmuxBridgeServer({
    host: '127.0.0.1',
    port: 0,
    tls: false,
    pollIntervalMs: 1000,
    terminalStreamIntervalMs: 80,
    stateDir: tempDir,
    winmuxOptions: { pipe: mockPipe.pipeName },
  });

  try {
    const pairing = await bridge.start();
    const baseUrl = `http://127.0.0.1:${bridge.actualPort}`;

    // 1. Adaptive idle polling: with 0 WS clients connected, background poll timer must stay stopped!
    assert.equal(bridge._pollTimer, null, 'Poll timer must stay stopped when no WS clients are connected');

    const pairBody = await (await fetch(`${baseUrl}/api/pair`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ code: pairing.code, deviceName: 'PerfPhone' }),
    })).json();

    // 2. Connect WS -> poll timer activates automatically
    const wsEvents = [];
    const ws = new WebSocket(`ws://127.0.0.1:${bridge.actualPort}/ws?token=${encodeURIComponent(pairBody.token)}`);
    await new Promise((resolve, reject) => {
      ws.addEventListener('open', resolve, { once: true });
      ws.addEventListener('error', reject, { once: true });
    });
    ws.addEventListener('message', (ev) => wsEvents.push(JSON.parse(String(ev.data))));
    assert.ok(bridge._pollTimer !== null, 'Poll timer must start once a WS client connects');

    // 3. Subscribe with supportsDelta: true -> initial full frame, then append-only delta frame!
    ws.send(JSON.stringify({
      type: 'terminal.subscribe',
      workspaceId: '11111111-2222-4333-8444-555555555555',
      surfaceId: 'aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee',
      paneId: 0,
      maxLines: 80,
      supportsDelta: true,
    }));
    for (let i = 0; i < 40 && !wsEvents.some((e) => e.type === 'terminal.output' && e.mode === 'full'); i++) {
      await new Promise((r) => setTimeout(r, 25));
    }
    const fullFrame = wsEvents.find((e) => e.type === 'terminal.output' && e.mode === 'full');
    assert.ok(fullFrame, 'Initial terminal.output should be mode=full');

    // Append a new line to mock terminal output -> next WS event must be mode=append with ONLY the suffix!
    mockPipe.state.content += '\nBuilding step 2...';
    for (let i = 0; i < 40 && !wsEvents.some((e) => e.type === 'terminal.output' && e.mode === 'append'); i++) {
      await new Promise((r) => setTimeout(r, 25));
    }
    const deltaFrame = wsEvents.find((e) => e.type === 'terminal.output' && e.mode === 'append');
    assert.ok(deltaFrame, 'Incremental terminal output should use mode=append');
    assert.equal(deltaFrame.delta, '\nBuilding step 2...');
    assert.equal(deltaFrame.text, undefined);

    // 4. Persistent Named Pipe reuse: multiple IPC calls (snapshot + multiple terminal reads) reused 1 pipe connection!
    assert.equal(mockPipe.state.connections, 1, `Expected 1 persistent pipe connection, got ${mockPipe.state.connections}`);

    // 5. Disconnect WS -> poll timer stops cleanly again
    ws.close();
    for (let i = 0; i < 40 && bridge._pollTimer !== null; i++) {
      await new Promise((r) => setTimeout(r, 25));
    }
    assert.equal(bridge._pollTimer, null, 'Poll timer must stop when last WS client disconnects');
  } finally {
    await bridge.stop();
    await new Promise((resolve) => mockPipe.server.close(resolve));
    fs.rmSync(tempDir, { recursive: true, force: true });
  }
});

test('tunnel auto-start persists across restarts and syncs endpoints to mobile clients', async () => {
  const tempDir = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-tunnel-pref-test-'));
  const mockPipe = await startMockWinmuxPipe();

  const createMockTunnel = (publicUrl) => {
    let running = false;
    let starts = 0;
    return {
      get starts() { return starts; },
      getStatus() {
        return {
          available: true,
          running,
          starting: false,
          publicUrl: running ? publicUrl : '',
          binaryPath: 'mock-cloudflared',
          error: '',
        };
      },
      async start() {
        starts += 1;
        running = true;
        return this.getStatus();
      },
      stop() {
        running = false;
        return this.getStatus();
      },
    };
  };

  const tunnel1 = createMockTunnel('https://first-run-mock.trycloudflare.com');
  const bridge1 = new WinmuxBridgeServer({
    host: '127.0.0.1',
    port: 0,
    tls: false,
    pollIntervalMs: 0,
    stateDir: tempDir,
    winmuxOptions: { pipe: mockPipe.pipeName },
    tunnelManager: tunnel1,
  });

  let bridge2 = null;
  try {
    const pairing1 = await bridge1.start();
    const base1 = `http://127.0.0.1:${bridge1.actualPort}`;
    assert.equal(tunnel1.starts, 0, 'Fresh stateDir should not auto-start tunnel before user enables it');

    const pairBody = await (await fetch(`${base1}/api/pair`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ code: pairing1.code, deviceName: 'SyncPhone' }),
    })).json();

    const wsEvents = [];
    const ws = new WebSocket(`ws://127.0.0.1:${bridge1.actualPort}/ws?token=${encodeURIComponent(pairBody.token)}`);
    await new Promise((resolve, reject) => {
      ws.addEventListener('open', resolve, { once: true });
      ws.addEventListener('error', reject, { once: true });
    });
    ws.addEventListener('message', (ev) => wsEvents.push(JSON.parse(String(ev.data))));
    for (let i = 0; i < 20 && !wsEvents.some((e) => e.type === 'hello'); i++) {
      await new Promise((r) => setTimeout(r, 20));
    }
    const hello = wsEvents.find((e) => e.type === 'hello');
    assert.ok(hello?.endpoints?.lanUrl, 'WS hello should include client endpoints');

    // Start tunnel -> persists autoStartTunnel=true and broadcasts endpoints.updated
    const startRes = await (await fetch(`${base1}/api/local/tunnel/start`, { method: 'POST' })).json();
    assert.equal(startRes.ok, true);
    for (let i = 0; i < 20 && !wsEvents.some((e) => e.type === 'endpoints.updated'); i++) {
      await new Promise((r) => setTimeout(r, 20));
    }
    const updatedEvt = wsEvents.find((e) => e.type === 'endpoints.updated');
    assert.equal(updatedEvt?.endpoints?.remoteUrl, 'https://first-run-mock.trycloudflare.com');

    const snap = await (await fetch(`${base1}/api/snapshot`, {
      headers: { Authorization: `Bearer ${pairBody.token}` },
    })).json();
    assert.equal(snap.endpoints?.remoteUrl, 'https://first-run-mock.trycloudflare.com');

    ws.close();
    await bridge1.stop();

    // Restart Bridge with same stateDir -> tunnel must auto-start automatically!
    const tunnel2 = createMockTunnel('https://second-run-mock.trycloudflare.com');
    bridge2 = new WinmuxBridgeServer({
      host: '127.0.0.1',
      port: 0,
      tls: false,
      pollIntervalMs: 0,
      stateDir: tempDir,
      winmuxOptions: { pipe: mockPipe.pipeName },
      tunnelManager: tunnel2,
    });
    await bridge2.start();
    for (let i = 0; i < 20 && !tunnel2.getStatus().running; i++) {
      await new Promise((r) => setTimeout(r, 20));
    }
    assert.equal(tunnel2.starts, 1, 'Persisted autoStartTunnel must auto-start tunnel on Bridge startup');
    assert.equal(bridge2.getClientConnectionInfo().remoteUrl, 'https://second-run-mock.trycloudflare.com');

    // Explicit stop clears persisted preference
    const base2 = `http://127.0.0.1:${bridge2.actualPort}`;
    await fetch(`${base2}/api/local/tunnel/stop`, { method: 'POST' });
    assert.equal(bridge2.authStore.getPrefs().autoStartTunnel, false);
  } finally {
    await bridge1.stop().catch(() => {});
    if (bridge2) await bridge2.stop().catch(() => {});
    await new Promise((resolve) => mockPipe.server.close(resolve));
    fs.rmSync(tempDir, { recursive: true, force: true });
  }
});

test('file upload API enforces Bearer auth, sanitizes path traversal, saves bytes, and caps size', async () => {
  const tempDir = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-upload-test-'));
  const mockPipe = await startMockWinmuxPipe();
  const bridge = new WinmuxBridgeServer({
    host: '127.0.0.1',
    port: 0,
    tls: false,
    pollIntervalMs: 0,
    stateDir: tempDir,
    winmuxOptions: { pipe: mockPipe.pipeName },
  });
  bridge.maxUploadBytes = 1024;

  try {
    const pairing = await bridge.start();
    const baseUrl = `http://127.0.0.1:${bridge.actualPort}`;

    // 1. Unauthenticated upload rejected with 401
    const unauth = await fetch(`${baseUrl}/api/files/upload`, {
      method: 'POST',
      headers: { 'X-Filename': 'test.png' },
      body: Buffer.from('hello'),
    });
    assert.equal(unauth.status, 401);

    const pairBody = await (await fetch(`${baseUrl}/api/pair`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ code: pairing.code, deviceName: 'UploadPhone' }),
    })).json();
    const authHeaders = { Authorization: `Bearer ${pairBody.token}` };

    // 2. Valid image upload with traversal attempt gets sanitized inside uploads dir
    const sampleBytes = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 1, 2, 3, 4]);
    const okRes = await fetch(`${baseUrl}/api/files/upload`, {
      method: 'POST',
      headers: {
        ...authHeaders,
        'Content-Type': 'application/octet-stream',
        'X-Filename': encodeURIComponent('../../Windows/System32/截图_测试.png'),
        'X-Mime-Type': 'image/png',
      },
      body: sampleBytes,
    });
    assert.equal(okRes.status, 201);
    const uploaded = await okRes.json();
    assert.equal(uploaded.ok, true);
    assert.equal(uploaded.filename, '截图_测试.png');
    assert.equal(uploaded.size, sampleBytes.length);
    assert.equal(uploaded.mimeType, 'image/png');
    assert.ok(uploaded.path.startsWith(path.resolve(tempDir, 'uploads') + path.sep), 'Uploaded file must stay inside uploads dir');
    assert.deepEqual(fs.readFileSync(uploaded.path), sampleBytes);

    // 3. Oversized upload rejected with 413
    const bigRes = await fetch(`${baseUrl}/api/files/upload`, {
      method: 'POST',
      headers: {
        ...authHeaders,
        'Content-Type': 'application/octet-stream',
        'X-Filename': 'huge.bin',
      },
      body: Buffer.alloc(2048, 0x41),
    });
    assert.equal(bigRes.status, 413);
  } finally {
    await bridge.stop();
    await new Promise((resolve) => mockPipe.server.close(resolve));
    fs.rmSync(tempDir, { recursive: true, force: true });
  }
});

test('session hook installer and winmux-hook capture Claude, Codex, and Antigravity sessions safely per pane', async () => {
  const { spawnSync } = await import('node:child_process');
  const { HookInstaller } = await import('../src/hook-installer.mjs');

  const tempHome = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-agent-sessions-'));
  const sessionsPath = path.join(tempHome, 'agent-sessions.json');
  const hookScript = path.resolve(path.dirname(new URL(import.meta.url).pathname.replace(/^\/([A-Za-z]:)/, '$1')), '..', 'hooks', 'winmux-hook.mjs');

  try {
    // Seed existing user configs across all 3 agents to prove additive non-destructive install.
    fs.mkdirSync(path.join(tempHome, '.claude'), { recursive: true });
    fs.mkdirSync(path.join(tempHome, '.codex'), { recursive: true });
    fs.mkdirSync(path.join(tempHome, '.gemini', 'config'), { recursive: true });

    fs.writeFileSync(
      path.join(tempHome, '.claude', 'settings.json'),
      JSON.stringify({ model: 'opus', hooks: { SessionStart: [{ matcher: 'custom', hooks: [{ type: 'command', command: 'echo keep-claude' }] }] } }, null, 2),
      'utf8'
    );
    fs.writeFileSync(
      path.join(tempHome, '.codex', 'config.toml'),
      'model = "gpt-5.4"\nnotify = ["C:\\\\Tools\\\\existing-notify.exe", "turn-ended"]\n',
      'utf8'
    );
    fs.writeFileSync(
      path.join(tempHome, '.codex', 'hooks.json'),
      JSON.stringify({ hooks: { Stop: [{ hooks: [{ type: 'command', command: 'echo keep-codex' }] }] } }, null, 2),
      'utf8'
    );
    fs.writeFileSync(
      path.join(tempHome, '.gemini', 'config', 'hooks.json'),
      JSON.stringify({ 'user-lint': { Stop: [{ type: 'command', command: 'echo keep-agy' }] } }, null, 2),
      'utf8'
    );

    const installer = new HookInstaller({ homeDir: tempHome, hookScriptPath: hookScript });
    const status = installer.installSessionHooks({ onlyExistingDirs: true });
    assert.equal(status.claudeSessionInstalled, true);
    assert.equal(status.codexSessionInstalled, true);
    assert.equal(status.agySessionInstalled, true);
    assert.equal(status.sessionHooksInstalled, true);

    // Crucial: installSessionHooks must NEVER clobber existing Codex notify or install blocking Claude PermissionRequest.
    const codexTomlAfter = fs.readFileSync(path.join(tempHome, '.codex', 'config.toml'), 'utf8');
    assert.match(codexTomlAfter, /existing-notify\.exe/);
    const claudeJsonAfter = JSON.parse(fs.readFileSync(path.join(tempHome, '.claude', 'settings.json'), 'utf8'));
    assert.equal(claudeJsonAfter.hooks.PermissionRequest, undefined);
    assert.equal(claudeJsonAfter.hooks.SessionStart.length, 2);

    const codexHooksAfter = JSON.parse(fs.readFileSync(path.join(tempHome, '.codex', 'hooks.json'), 'utf8'));
    assert.equal(codexHooksAfter.hooks.SessionStart.length, 1);
    assert.equal(codexHooksAfter.hooks.Stop.length, 2);
    assert.equal(codexHooksAfter.hooks.SessionEnd.length, 1);
    assert.match(codexTomlAfter, /\[features\][\s\S]*hooks\s*=\s*true/);
    assert.match(codexTomlAfter, /# winmux-codex-hook-trust begin/);
    assert.match(codexTomlAfter, /trusted_hash = "sha256:[a-f0-9]{64}"/);

    const agyHooksAfter = JSON.parse(fs.readFileSync(path.join(tempHome, '.gemini', 'config', 'hooks.json'), 'utf8'));
    assert.ok(agyHooksAfter['user-lint']);
    assert.ok(agyHooksAfter['winmux-agent-session']);
    assert.equal(agyHooksAfter['winmux-agent-session'].SessionStart.length, 1);
    assert.equal(agyHooksAfter['winmux-agent-session'].Stop.length, 1);

    const runHook = (args, stdinObj, envOverrides = {}) => spawnSync(process.execPath, [hookScript, ...args], {
      input: stdinObj !== null ? JSON.stringify(stdinObj) : '',
      encoding: 'utf8',
      env: {
        ...process.env,
        WINMUX_AGENT_SESSIONS_PATH: sessionsPath,
        WINMUX_HOOK_ALLOW_GLOBAL: '',
        WT_WORKSPACE_ID: '',
        CMUX_WORKSPACE_ID: '',
        WT_SESSION: '',
        ...envOverrides,
      },
    });

    const wsId = '11111111-2222-3333-4444-555555555555';
    const paneClaude = 'aaaa1111-2222-3333-4444-555555555555';
    const paneCodex = 'bbbb1111-2222-3333-4444-555555555555';
    const paneAgy = 'cccc1111-2222-3333-4444-555555555555';

    // 1. Non-Winmux agy-hook must NOT write store, yet still return valid JSON {}.
    const outsideAgy = runHook(['agy-hook', 'SessionStart'], { conversationId: '09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87', cwd: 'F:\\repo' });
    assert.equal(outsideAgy.status, 0);
    assert.deepEqual(JSON.parse(outsideAgy.stdout.trim()), {});
    assert.equal(fs.existsSync(sessionsPath), false);

    // 2. Claude SessionStart + stale SessionEnd ignored + matching SessionEnd marks inactive.
    const claudeStart = runHook(
      ['claude-hook', 'SessionStart'],
      { session_id: '550e8400-e29b-41d4-a716-446655440000', transcript_path: 'C:\\tmp\\t.jsonl', cwd: 'F:\\repo-claude' },
      { WT_WORKSPACE_ID: wsId, WT_SESSION: paneClaude }
    );
    assert.equal(claudeStart.status, 0);
    let store = JSON.parse(fs.readFileSync(sessionsPath, 'utf8'));
    assert.equal(store.sessionsByPane[paneClaude].provider, 'claude');
    assert.equal(store.sessionsByPane[paneClaude].sessionId, '550e8400-e29b-41d4-a716-446655440000');
    assert.equal(store.sessionsByPane[paneClaude].active, true);

    const staleEnd = runHook(
      ['claude-hook', 'SessionEnd'],
      { session_id: '99999999-e29b-41d4-a716-446655440000' },
      { WT_WORKSPACE_ID: wsId, WT_SESSION: paneClaude }
    );
    assert.equal(staleEnd.status, 0);
    store = JSON.parse(fs.readFileSync(sessionsPath, 'utf8'));
    assert.equal(store.sessionsByPane[paneClaude].active, true);

    const realEnd = runHook(
      ['claude-hook', 'SessionEnd'],
      { session_id: '550e8400-e29b-41d4-a716-446655440000' },
      { WT_WORKSPACE_ID: wsId, WT_SESSION: paneClaude }
    );
    assert.equal(realEnd.status, 0);
    store = JSON.parse(fs.readFileSync(sessionsPath, 'utf8'));
    assert.equal(store.sessionsByPane[paneClaude].active, false);

    // 3. Codex SessionStart records per-pane codex session, stale SessionEnd ignored, matching SessionEnd marks inactive.
    const codexStart = runHook(
      ['codex-hook', 'SessionStart'],
      { session_id: '01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87', cwd: 'F:\\repo-codex' },
      { WT_WORKSPACE_ID: wsId, WT_SESSION: paneCodex }
    );
    assert.equal(codexStart.status, 0);
    store = JSON.parse(fs.readFileSync(sessionsPath, 'utf8'));
    assert.equal(store.sessionsByPane[paneCodex].provider, 'codex');
    assert.equal(store.sessionsByPane[paneCodex].active, true);

    const codexStaleEnd = runHook(
      ['codex-hook', 'SessionEnd'],
      { session_id: '99999999-9d2b-4ecc-bc65-2e3c0fd09f87' },
      { WT_WORKSPACE_ID: wsId, WT_SESSION: paneCodex }
    );
    assert.equal(codexStaleEnd.status, 0);
    store = JSON.parse(fs.readFileSync(sessionsPath, 'utf8'));
    assert.equal(store.sessionsByPane[paneCodex].active, true);

    const codexRealEnd = runHook(
      ['codex-hook', 'SessionEnd'],
      { session_id: '01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87' },
      { WT_WORKSPACE_ID: wsId, WT_SESSION: paneCodex }
    );
    assert.equal(codexRealEnd.status, 0);
    store = JSON.parse(fs.readFileSync(sessionsPath, 'utf8'));
    assert.equal(store.sessionsByPane[paneCodex].active, false);

    // 4. Antigravity SessionStart & Stop output required JSON, record conversationId,
    //    and capture strictly allowlisted non-secret env vars while stripping secrets/unsafe values.
    const agyStart = runHook(
      ['agy-hook', 'SessionStart'],
      { conversationId: '09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87', cwd: 'F:\\repo-agy', transcriptPath: 'C:\\tmp\\agy.jsonl' },
      {
        WT_WORKSPACE_ID: wsId,
        WT_SESSION: paneAgy,
        HTTP_PROXY: 'http://127.0.0.1:7897',
        HTTPS_PROXY: 'http://127.0.0.1:7897',
        ALL_PROXY: 'socks5://user:secret@127.0.0.1:7897',
        NO_PROXY: 'localhost,127.0.0.1,::1',
        GEMINI_CLI_HOME: 'C:\\Users\\dev\\.gemini',
        CLAUDE_CONFIG_DIR: 'C:\\Users\\dev\\.claude-other',
        GEMINI_API_KEY: 'super-secret-key',
      }
    );
    assert.equal(agyStart.status, 0);
    assert.deepEqual(JSON.parse(agyStart.stdout.trim()), {});

    const agyStop = runHook(
      ['agy-hook', 'Stop'],
      { conversationId: '09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87', cwd: 'F:\\repo-agy' },
      {
        WT_WORKSPACE_ID: wsId,
        WT_SESSION: paneAgy,
        HTTP_PROXY: 'http://127.0.0.1:7897',
        HTTPS_PROXY: 'http://127.0.0.1:7897',
        ALL_PROXY: 'socks5://user:secret@127.0.0.1:7897',
        NO_PROXY: 'localhost,127.0.0.1,::1',
        GEMINI_CLI_HOME: 'C:\\Users\\dev\\.gemini',
        CLAUDE_CONFIG_DIR: 'C:\\Users\\dev\\.claude-other',
        GEMINI_API_KEY: 'super-secret-key',
      }
    );
    assert.equal(agyStop.status, 0);
    assert.deepEqual(JSON.parse(agyStop.stdout.trim()), { decision: 'allow' });
    store = JSON.parse(fs.readFileSync(sessionsPath, 'utf8'));
    assert.equal(store.sessionsByPane[paneAgy].provider, 'agy');
    assert.equal(store.sessionsByPane[paneAgy].sessionId, '09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87');
    assert.equal(store.sessionsByPane[paneAgy].active, true);
    assert.deepEqual(store.sessionsByPane[paneAgy].env, {
      HTTP_PROXY: 'http://127.0.0.1:7897',
      HTTPS_PROXY: 'http://127.0.0.1:7897',
      NO_PROXY: 'localhost,127.0.0.1,::1',
      GEMINI_CLI_HOME: 'C:\\Users\\dev\\.gemini',
    });

    // 5. Uninstall removes all Winmux session hooks while preserving every user hook.
    const afterUninstall = installer.uninstall();
    assert.equal(afterUninstall.claudeSessionInstalled, false);
    assert.equal(afterUninstall.codexSessionInstalled, false);
    assert.equal(afterUninstall.agySessionInstalled, false);
    const codexTomlAfterUninstall = fs.readFileSync(path.join(tempHome, '.codex', 'config.toml'), 'utf8');
    assert.match(codexTomlAfterUninstall, /existing-notify\.exe/);
    assert.doesNotMatch(codexTomlAfterUninstall, /winmux-codex-hook-trust/);
    const agyFinal = JSON.parse(fs.readFileSync(path.join(tempHome, '.gemini', 'config', 'hooks.json'), 'utf8'));
    assert.ok(agyFinal['user-lint']);
    assert.equal(agyFinal['winmux-agent-session'], undefined);
  } finally {
    fs.rmSync(tempHome, { recursive: true, force: true });
  }
});

test('HookInstaller configures Windows PowerShell-safe Codex SEA commands, hooks=true, and deduplicated trusted_hash entries', async () => {
  const { HookInstaller, computeCodexCommandHookHash } = await import('../src/hook-installer.mjs');
  const tempHome = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-codex-trust-'));
  const codexDir = path.join(tempHome, '.codex');
  const codexHooksPath = path.join(codexDir, 'hooks.json');
  const codexConfigPath = path.join(codexDir, 'config.toml');
  const seaPath = 'E:\\Program Files (x86)\\dubhe_0.1.0_windows_x64\\dubhe-0.1.0\\bridge\\dubhe-bridge.exe';

  try {
    fs.mkdirSync(codexDir, { recursive: true });
    // Seed a broken legacy Dubhe hook (leading double quote, missing SessionEnd, no trusted_hash) plus an existing user hook.
    fs.writeFileSync(
      codexHooksPath,
      JSON.stringify({
        hooks: {
          Stop: [
            { hooks: [{ type: 'command', command: 'powershell.exe -NoProfile -File "C:\\user\\stop.ps1"', timeout: 10000 }] },
            { hooks: [{ type: 'command', command: `"${seaPath}" hook codex-hook Stop`, timeout: 10 }] },
          ],
          PermissionRequest: [
            { hooks: [{ type: 'command', command: 'powershell.exe -NoProfile -File "C:\\user\\perm.ps1"', timeout: 10000 }], matcher: '' },
          ],
          SessionStart: [
            { hooks: [{ type: 'command', command: `"${seaPath}" hook codex-hook SessionStart`, timeout: 10 }] },
          ],
        },
      }, null, 2),
      'utf8'
    );

    const existingSessionKey = `${path.resolve(codexHooksPath)}:session_start:0:0`;
    fs.writeFileSync(
      codexConfigPath,
      [
        'model = "gpt-5.4"',
        'notify = ["C:\\\\Tools\\\\existing-notify.exe", "turn-ended"]',
        '',
        '[features]',
        'js_repl = false',
        '',
        `[hooks.state.'${existingSessionKey}']`,
        'trusted_hash = "sha256:0000000000000000000000000000000000000000000000000000000000000000"',
        '',
      ].join('\n'),
      'utf8'
    );

    const installer = new HookInstaller({
      homeDir: tempHome,
      hookScriptPath: seaPath,
      platform: 'win32',
    });

    // Legacy broken hook + missing trust must be detected as NOT installed.
    assert.equal(installer.getStatus().codexSessionInstalled, false);

    const status = installer.installSessionHooks({ claude: false, codex: true, agy: false, onlyExistingDirs: true });
    assert.equal(status.codexSessionInstalled, true);

    const hooksDoc = JSON.parse(fs.readFileSync(codexHooksPath, 'utf8'));
    assert.equal(hooksDoc.hooks.Stop.length, 2);
    assert.equal(hooksDoc.hooks.PermissionRequest.length, 2);
    assert.equal(hooksDoc.hooks.SessionStart.length, 1);
    assert.equal(hooksDoc.hooks.UserPromptSubmit.length, 1);
    assert.equal(hooksDoc.hooks.SessionEnd.length, 1);

    const sessionCmd = hooksDoc.hooks.SessionStart[0].hooks[0].command;
    const stopCmd = hooksDoc.hooks.Stop[1].hooks[0].command;
    const permCmd = hooksDoc.hooks.PermissionRequest[1].hooks[0].command;
    assert.equal(sessionCmd, `& '${seaPath}' hook codex-hook SessionStart`);
    assert.equal(stopCmd, `& '${seaPath}' hook codex-hook Stop`);
    assert.equal(permCmd, `& '${seaPath}' hook codex-hook PermissionRequest`);

    const toml = fs.readFileSync(codexConfigPath, 'utf8');
    assert.match(toml, /existing-notify\.exe/);
    assert.match(toml, /\[features\]\r?\nhooks = true\r?\njs_repl = false/);

    // Existing [hooks.state.'...:session_start:0:0'] must be updated in-place without emitting a duplicate table header.
    const sessionHeaderCount = (toml.match(/session_start:0:0/g) || []).length;
    assert.equal(sessionHeaderCount, 1);
    const expectedSessionHash = computeCodexCommandHookHash({
      eventLabel: 'session_start',
      matcher: undefined,
      command: sessionCmd,
      timeout: 10,
    });
    const expectedStopHash = computeCodexCommandHookHash({
      eventLabel: 'stop',
      matcher: undefined,
      command: stopCmd,
      timeout: 10,
    });
    const expectedPermHash = computeCodexCommandHookHash({
      eventLabel: 'permission_request',
      matcher: '',
      command: permCmd,
      timeout: 10,
    });
    assert.ok(toml.includes(`trusted_hash = "${expectedSessionHash}"`));
    assert.ok(toml.includes(`trusted_hash = "${expectedStopHash}"`));
    assert.ok(toml.includes(`trusted_hash = "${expectedPermHash}"`));

    // Running installSessionHooks a second time must be completely idempotent.
    const status2 = installer.installSessionHooks({ claude: false, codex: true, agy: false, onlyExistingDirs: true });
    assert.equal(status2.codexSessionInstalled, true);
    assert.equal(fs.readFileSync(codexConfigPath, 'utf8'), toml);

    // Tampering with trusted_hash must flip codexSessionInstalled back to false.
    fs.writeFileSync(codexConfigPath, toml.replace(expectedStopHash, 'sha256:ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff'), 'utf8');
    assert.equal(installer.getStatus().codexSessionInstalled, false);
  } finally {
    fs.rmSync(tempHome, { recursive: true, force: true });
  }
});

test('winmux-hook pushes real-time agent.state transitions over WT_WORKSPACE_PIPE for Claude, Codex, and Antigravity', async () => {
  const { spawn } = await import('node:child_process');
  const net = await import('node:net');

  const tempHome = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-agent-state-pipe-'));
  const sessionsPath = path.join(tempHome, 'agent-sessions.json');
  const hookScript = path.resolve(path.dirname(new URL(import.meta.url).pathname.replace(/^\/([A-Za-z]:)/, '$1')), '..', 'hooks', 'winmux-hook.mjs');
  const pipeName = `\\\\.\\pipe\\winmux-agent-state-test-${process.pid}-${Date.now()}`;

  const received = [];
  const server = net.createServer((socket) => {
    let buffer = '';
    socket.on('data', (chunk) => {
      buffer += chunk.toString('utf8');
      let nl;
      while ((nl = buffer.indexOf('\n')) !== -1) {
        const line = buffer.slice(0, nl).trim();
        buffer = buffer.slice(nl + 1);
        if (!line) continue;
        const req = JSON.parse(line);
        received.push(req);
        socket.write(`${JSON.stringify({ version: 1, id: req.id, result: { accepted: true } })}\n`);
      }
    });
  });

  await new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(pipeName, resolve);
  });

  try {
    const wsId = '11111111-2222-3333-4444-555555555555';
    const paneClaude = 'aaaa1111-2222-3333-4444-555555555555';
    const paneCodex = 'bbbb1111-2222-3333-4444-555555555555';
    const paneAgy = 'cccc1111-2222-3333-4444-555555555555';

    const runHook = (args, stdinObj, paneId) => new Promise((resolve, reject) => {
      const child = spawn(process.execPath, [hookScript, ...args], {
        stdio: ['pipe', 'pipe', 'pipe'],
        env: {
          ...process.env,
          WINMUX_AGENT_SESSIONS_PATH: sessionsPath,
          WT_WORKSPACE_ID: wsId,
          WT_SESSION: paneId,
          WT_WORKSPACE_PIPE: pipeName,
        },
      });
      let stdout = '';
      let stderr = '';
      child.stdout.on('data', (d) => { stdout += d.toString('utf8'); });
      child.stderr.on('data', (d) => { stderr += d.toString('utf8'); });
      child.on('error', reject);
      child.on('close', (status) => resolve({ status, stdout, stderr }));
      child.stdin.end(JSON.stringify(stdinObj));
    });

    // Claude lifecycle: SessionStart(idle) -> UserPromptSubmit(thinking) -> Notification(waiting_approval) -> Stop(completed) -> SessionEnd(ended)
    assert.equal((await runHook(['claude-hook', 'SessionStart'], { session_id: '550e8400-e29b-41d4-a716-446655440000' }, paneClaude)).status, 0);
    assert.equal((await runHook(['claude-hook', 'UserPromptSubmit'], { session_id: '550e8400-e29b-41d4-a716-446655440000', prompt: 'Fix build' }, paneClaude)).status, 0);
    assert.equal((await runHook(['claude-hook', 'Notification'], { session_id: '550e8400-e29b-41d4-a716-446655440000', notification_type: 'permission_prompt', message: 'Allow Bash?' }, paneClaude)).status, 0);
    assert.equal((await runHook(['claude-hook', 'Stop'], { session_id: '550e8400-e29b-41d4-a716-446655440000', last_assistant_message: 'Build fixed.' }, paneClaude)).status, 0);
    assert.equal((await runHook(['claude-hook', 'SessionEnd'], { session_id: '550e8400-e29b-41d4-a716-446655440000' }, paneClaude)).status, 0);

    // Codex lifecycle: SessionStart(idle) -> UserPromptSubmit(thinking) -> PermissionRequest(waiting_approval) -> Stop(completed) -> SessionEnd(ended)
    assert.equal((await runHook(['codex-hook', 'SessionStart'], { session_id: '01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87' }, paneCodex)).status, 0);
    assert.equal((await runHook(['codex-hook', 'UserPromptSubmit'], { session_id: '01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87', prompt: 'Refactor' }, paneCodex)).status, 0);
    assert.equal((await runHook(['codex-hook', 'PermissionRequest'], { session_id: '01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87', tool_name: 'shell', tool_input: { command: 'git push' } }, paneCodex)).status, 0);
    assert.equal((await runHook(['codex-hook', 'Stop'], { session_id: '01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87', last_assistant_message: 'Refactored.' }, paneCodex)).status, 0);
    assert.equal((await runHook(['codex-hook', 'SessionEnd'], { session_id: '01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87' }, paneCodex)).status, 0);

    // Antigravity lifecycle: SessionStart(idle) -> PreInvocation(thinking) -> Stop(completed)
    const agyStart = await runHook(['agy-hook', 'SessionStart'], { conversationId: '09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87' }, paneAgy);
    assert.equal(agyStart.status, 0);
    assert.deepEqual(JSON.parse(agyStart.stdout.trim()), {});
    const agyPre = await runHook(['agy-hook', 'PreInvocation'], { conversationId: '09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87', lastUserInput: 'edit file' }, paneAgy);
    assert.equal(agyPre.status, 0);
    assert.deepEqual(JSON.parse(agyPre.stdout.trim()), {});
    const agyStop = await runHook(['agy-hook', 'Stop'], { conversationId: '09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87' }, paneAgy);
    assert.equal(agyStop.status, 0);
    assert.deepEqual(JSON.parse(agyStop.stdout.trim()), { decision: 'allow' });

    const phases = received.map((r) => [r.method, r.params.provider, r.params.phase, r.params.paneSessionId]);
    assert.deepEqual(phases, [
      ['agent.state', 'claude', 'idle', paneClaude],
      ['agent.state', 'claude', 'thinking', paneClaude],
      ['agent.state', 'claude', 'waiting_approval', paneClaude],
      ['agent.state', 'claude', 'completed', paneClaude],
      ['agent.state', 'claude', 'ended', paneClaude],
      ['agent.state', 'codex', 'idle', paneCodex],
      ['agent.state', 'codex', 'thinking', paneCodex],
      ['agent.state', 'codex', 'waiting_approval', paneCodex],
      ['agent.state', 'codex', 'completed', paneCodex],
      ['agent.state', 'codex', 'ended', paneCodex],
      ['agent.state', 'agy', 'idle', paneAgy],
      ['agent.state', 'agy', 'thinking', paneAgy],
      ['agent.state', 'agy', 'completed', paneAgy],
    ]);
  } finally {
    await new Promise((resolve) => server.close(resolve));
    fs.rmSync(tempHome, { recursive: true, force: true });
  }
});

test('agent-inspector aggregates 24h/7d buckets, By Model breakdown, AGY transcript tokens, and local cost estimates', async () => {
  const { AgentInspector } = await import('../src/agent-inspector.mjs');
  const { PWA_INDEX_HTML } = await import('../src/web-ui.mjs');

  const tempHome = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-usage-bento-'));
  try {
    const claudeProj = path.join(tempHome, '.claude', 'projects', 'demo');
    const codexSess = path.join(tempHome, '.codex', 'sessions', '2026');
    const agyLogs = path.join(tempHome, '.gemini', 'antigravity-cli', 'brain', 'conv-1', '.system_generated', 'logs');
    fs.mkdirSync(claudeProj, { recursive: true });
    fs.mkdirSync(codexSess, { recursive: true });
    fs.mkdirSync(agyLogs, { recursive: true });

    const nowIso = new Date(Date.now() - 60_000).toISOString();
    const resetIso = new Date(Date.now() + 2 * 86400_000).toISOString();

    fs.writeFileSync(
      path.join(claudeProj, 'session.jsonl'),
      JSON.stringify({
        timestamp: nowIso,
        message: {
          model: 'claude-opus-4-6',
          usage: { input_tokens: 100_000, output_tokens: 20_000, cache_read_input_tokens: 800_000, cache_creation_input_tokens: 100_000 },
        },
      }) + '\n'
    );
    fs.writeFileSync(
      path.join(codexSess, 's1.jsonl'),
      [
        JSON.stringify({ timestamp: nowIso, type: 'turn_context', payload: { model: 'gpt-5.4' } }),
        JSON.stringify({
          timestamp: nowIso,
          type: 'event_msg',
          payload: {
            type: 'token_count',
            info: { total_token_usage: { input_tokens: 60_000, cached_input_tokens: 30_000, output_tokens: 10_000, total_tokens: 70_000 } },
            rate_limits: {
              primary: { used_percent: 22, window_minutes: 300, resets_at: resetIso },
              secondary: { used_percent: 55, window_minutes: 10080, resets_at: resetIso },
            },
          },
        }),
      ].join('\n') + '\n'
    );
    fs.writeFileSync(
      path.join(agyLogs, 'transcript.jsonl'),
      JSON.stringify({
        step_index: 1,
        type: 'PLANNER_RESPONSE',
        created_at: nowIso,
        model: 'gemini-4-neon-xhigh',
        input_tokens: 50_000,
        cache_read_tokens: 150_000,
        output_tokens: 10_000,
      }) + '\n'
    );

    const inspector = new AgentInspector({ homeDir: tempHome, usageCacheTtlMs: 0 });
    const summary = await inspector.getUsageSummaryAsync({ force: true });

    assert.equal(summary.buckets24h.length, 24);
    assert.equal(summary.buckets7d.length, 7);
    assert.equal(summary.claude.last24h.totalTokens, 1_020_000);
    assert.equal(summary.claude.cacheHitPercent, 80);
    assert.ok(summary.claude.estimatedCostWeekUsd > 5);
    assert.equal(summary.codex.last24h.totalTokens, 70_000);
    assert.equal(summary.codex.rateLimits.secondary.usedPercent, 55);
    assert.equal(summary.agy.last24h.totalTokens, 210_000);
    assert.equal(summary.agy.cacheHitPercent, 75);
    assert.equal(summary.agy.sessions7d, 1);
    assert.equal(summary.totals.last24hTokens, 1_300_000);
    assert.deepEqual(
      summary.models24h.map((m) => m.model),
      ['claude-opus-4-6', 'gemini-4-neon-xhigh', 'gpt-5.4']
    );

    // Web PWA includes Bento range/provider actions without inline onclick handlers.
    assert.match(PWA_INDEX_HTML, /data-action="usage-range"/);
    assert.match(PWA_INDEX_HTML, /data-action="usage-provider"/);
    assert.doesNotMatch(PWA_INDEX_HTML, /\sonclick=/i);
  } finally {
    fs.rmSync(tempHome, { recursive: true, force: true });
  }
});

test('AuthStore deduplicates re-paired phones by clientKey and legacy duplicate device names', async () => {
  const tempDir = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-auth-dedup-'));
  try {
    // Seed legacy devices.json with 3 duplicate entries from the same phone without clientKey.
    fs.writeFileSync(
      path.join(tempDir, 'devices.json'),
      JSON.stringify({
        version: 1,
        devices: [
          { id: 'old-1', name: '2210132C', tokenHash: 'aa'.repeat(32), createdAt: 1000, lastSeenAt: 1500 },
          { id: 'old-2', name: '2210132C', tokenHash: 'bb'.repeat(32), createdAt: 2000, lastSeenAt: 2000 },
          { id: 'active-3', name: '2210132C', tokenHash: 'cc'.repeat(32), createdAt: 3000, lastSeenAt: 9000 },
        ],
      }),
      'utf8'
    );

    const bridge = new WinmuxBridgeServer({
      host: '127.0.0.1',
      port: 0,
      tls: false,
      pollIntervalMs: 0,
      stateDir: tempDir,
    });

    try {
      await bridge.start();
      const baseUrl = `http://127.0.0.1:${bridge.actualPort}`;

      // Startup migration collapsed the 3 legacy duplicates to the single most recently active entry.
      assert.equal(bridge.authStore.listDevices().length, 1);
      assert.equal(bridge.authStore.listDevices()[0].id, 'active-3');

      // Re-pairing the same phone (same model + clientKey) replaces the legacy entry in-place.
      const code1 = bridge.authStore.getActivePairing().code;
      const p1 = await (await fetch(`${baseUrl}/api/pair`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ code: code1, deviceName: '2210132C', clientKey: 'android-phone-a' }),
      })).json();
      assert.equal(bridge.authStore.listDevices().length, 1);
      assert.equal(p1.deviceId, 'active-3');

      // Re-pairing phone A again rotates token without duplicating the entry.
      const code2 = bridge.authStore.getActivePairing().code;
      const p2 = await (await fetch(`${baseUrl}/api/pair`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ code: code2, deviceName: '2210132C', clientKey: 'android-phone-a' }),
      })).json();
      assert.equal(bridge.authStore.listDevices().length, 1);
      assert.notEqual(p2.token, p1.token);
      assert.equal(bridge.authStore.verifyToken(p1.token), null);
      assert.ok(bridge.authStore.verifyToken(p2.token));

      // A second physical phone with the same model name but a different clientKey stays distinct.
      const code3 = bridge.authStore.getActivePairing().code;
      const p3 = await (await fetch(`${baseUrl}/api/pair`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ code: code3, deviceName: '2210132C', clientKey: 'android-phone-b' }),
      })).json();
      assert.equal(bridge.authStore.listDevices().length, 2);
      assert.notEqual(p3.deviceId, p2.deviceId);
    } finally {
      await bridge.stop();
    }
  } finally {
    fs.rmSync(tempDir, { recursive: true, force: true });
  }
});

test('shared workspace-automation-contract.json fixture stays aligned with WinmuxClient requests', async () => {
  const contractPath = path.resolve(
    path.dirname(new URL(import.meta.url).pathname.replace(/^\/([A-Za-z]:)/, '$1')),
    '../../../doc/specs/workspace-automation-contract.json'
  );
  const contract = JSON.parse(fs.readFileSync(contractPath, 'utf8'));
  assert.equal(contract.protocolVersion, 1);
  assert.ok(Array.isArray(contract.validRequests) && contract.validRequests.length >= 10);
  assert.ok(Array.isArray(contract.invalidRequests) && contract.invalidRequests.length >= 4);

  const validMethods = new Set(contract.validRequests.map((entry) => entry.expectedMethod));
  for (const requiredMethod of [
    'workspace.list',
    'workspace.snapshot',
    'workspace.select',
    'workspace.create',
    'workspace.close',
    'pane.list',
    'pane.focus',
    'pane.split',
    'terminal.sendInput',
    'terminal.readContent',
    'agent.state',
  ]) {
    assert.ok(validMethods.has(requiredMethod), `Contract fixture must cover ${requiredMethod}`);
  }

  // Verify WinmuxClient emits requests matching the exact contract envelope version and methods.
  const captured = [];
  const pipeName = `\\\\.\\pipe\\winmux-contract-test-${process.pid}-${Date.now()}`;
  const mockPipe = net.createServer((socket) => {
    let buf = '';
    socket.on('data', (chunk) => {
      buf += chunk.toString('utf8');
      let idx = buf.indexOf('\n');
      while (idx !== -1) {
        const line = buf.slice(0, idx).trim();
        buf = buf.slice(idx + 1);
        if (line) {
          const req = JSON.parse(line);
          captured.push(req);
          const result = req.method === 'workspace.snapshot'
            ? { workspaces: [] }
            : req.method === 'terminal.readContent'
              ? { text: '', truncated: false }
              : { ok: true };
          socket.write(JSON.stringify({ version: 1, id: req.id, ok: true, result }) + '\n');
        }
        idx = buf.indexOf('\n');
      }
    });
  });

  await new Promise((resolve) => mockPipe.listen(pipeName, resolve));
  const client = new WinmuxClient({ pipe: pipeName, requestTimeoutMs: 2000 });
  try {
    await client.getSnapshot();
    await client.selectWorkspace('01020304-0506-0708-090a-0b0c0d0e0f10');
    await client.createWorkspace();
    await client.closeWorkspace('01020304-0506-0708-090a-0b0c0d0e0f10');
    await client.focusPane('01020304-0506-0708-090a-0b0c0d0e0f10', '11111111-2222-4333-8444-555555555555', 0);
    await client.splitPane('01020304-0506-0708-090a-0b0c0d0e0f10', '11111111-2222-4333-8444-555555555555', 0, 'right');
    await client.sendTerminalInput('01020304-0506-0708-090a-0b0c0d0e0f10', '11111111-2222-4333-8444-555555555555', 0, 'echo hi\r');
    await client.readTerminalContent('01020304-0506-0708-090a-0b0c0d0e0f10', '11111111-2222-4333-8444-555555555555', 0, 50, 8192);

    assert.equal(captured.length, 8);
    for (const req of captured) {
      assert.equal(req.version, contract.protocolVersion);
      assert.equal(typeof req.id, 'string');
      assert.ok(validMethods.has(req.method), `Emitted method ${req.method} missing from contract fixture`);
      assert.equal(typeof req.params, 'object');
    }
  } finally {
    client.close();
    await new Promise((resolve) => mockPipe.close(resolve));
  }
});

test('agent-inspector enforces VibeBar dedup, >1MB streaming, fork filtering, latest rate limits, and DeepSeek pricing', async () => {
  const { AgentInspector, estimateTokenCostUsd } = await import('../src/agent-inspector.mjs');

  const tempHome = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-usage-vibebar-'));
  try {
    const nowMs = Date.now();
    const t1Iso = new Date(nowMs - 120_000).toISOString();
    const t2Iso = new Date(nowMs - 60_000).toISOString();
    const resetIso = new Date(nowMs + 3600_000).toISOString();

    // 1) Claude: streaming duplicate message.id (within + cross-file subagent), <synthetic>, non-assistant, thinking split, DeepSeek pricing
    const claudeProj = path.join(tempHome, '.claude', 'projects', 'demo');
    const claudeSub = path.join(claudeProj, 'sess-alpha', 'subagents');
    fs.mkdirSync(claudeSub, { recursive: true });
    fs.writeFileSync(
      path.join(claudeProj, 'sess-alpha.jsonl'),
      [
        // Streaming partial (lower output) -> must be superseded by final chunk with same message.id
        JSON.stringify({
          type: 'assistant',
          timestamp: t1Iso,
          message: { id: 'msg_1', model: 'deepseek-chat', usage: { input_tokens: 1000, output_tokens: 50, cache_read_input_tokens: 4000 } },
        }),
        JSON.stringify({
          type: 'assistant',
          timestamp: t2Iso,
          message: {
            id: 'msg_1',
            model: 'deepseek-chat',
            usage: {
              input_tokens: 1000,
              output_tokens: 300,
              output_tokens_details: { thinking_tokens: 100 },
              cache_read_input_tokens: 4000,
              cache_creation_input_tokens: 500,
            },
          },
        }),
        // Synthetic entry -> must be skipped
        JSON.stringify({
          type: 'assistant',
          timestamp: t2Iso,
          message: { id: 'msg_syn', model: '<synthetic>', usage: { input_tokens: 99999, output_tokens: 99999 } },
        }),
        // User entry with usage -> must be skipped
        JSON.stringify({
          type: 'user',
          timestamp: t2Iso,
          message: { id: 'msg_usr', model: 'deepseek-chat', usage: { input_tokens: 88888, output_tokens: 88888 } },
        }),
      ].join('\n') + '\n'
    );
    fs.writeFileSync(
      path.join(claudeSub, 'agent-1.jsonl'),
      [
        // Cross-file duplicate of msg_1 with lower output -> ignored
        JSON.stringify({
          type: 'assistant',
          timestamp: t1Iso,
          message: { id: 'msg_1', model: 'deepseek-chat', usage: { input_tokens: 1000, output_tokens: 10, cache_read_input_tokens: 4000 } },
        }),
        // Distinct subagent turn -> collapsed into parent sess-alpha session count!
        JSON.stringify({
          type: 'assistant',
          timestamp: t2Iso,
          message: { id: 'msg_2', model: 'deepseek-chat', usage: { input_tokens: 200, output_tokens: 100 } },
        }),
      ].join('\n') + '\n'
    );

    // 2) Codex: >1.2MB file (no tail truncation!), last_token_usage, token_usage_record pairing, response_id dedup,
    //    foreign thread_id fork skip, duplicate snapshot suppression, latest rate_limits, and archived_sessions/
    const codexSess = path.join(tempHome, '.codex', 'sessions', '2026');
    const codexArch = path.join(tempHome, '.codex', 'archived_sessions');
    fs.mkdirSync(codexSess, { recursive: true });
    fs.mkdirSync(codexArch, { recursive: true });

    const fillerLines = [];
    const padStr = 'x'.repeat(2048);
    for (let i = 0; i < 620; i++) {
      fillerLines.push(JSON.stringify({ type: 'response_item', payload: { text: padStr } }));
    }
    fs.writeFileSync(
      path.join(codexSess, 'large.jsonl'),
      [
        JSON.stringify({ timestamp: t1Iso, type: 'session_meta', payload: { id: 'thread-main', model: 'gpt-5.4' } }),
        // Turn 1 BEFORE 1.2MB of filler (would be lost with old 1MB tail truncation!)
        JSON.stringify({ timestamp: t1Iso, type: 'token_usage_record', payload: { response_id: 'resp_1', thread_id: 'thread-main' } }),
        JSON.stringify({
          timestamp: t1Iso,
          type: 'event_msg',
          payload: {
            type: 'token_count',
            info: {
              total_token_usage: { input_tokens: 10_000, cached_input_tokens: 6_000, output_tokens: 1_000, reasoning_output_tokens: 400, total_tokens: 11_000 },
              last_token_usage: { input_tokens: 10_000, cached_input_tokens: 6_000, output_tokens: 1_000, reasoning_output_tokens: 400, total_tokens: 11_000 },
            },
            rate_limits: { primary: { used_percent: 12, window_minutes: 300, resets_at: resetIso } },
          },
        }),
        // Duplicate back-to-back snapshot -> suppressed
        JSON.stringify({
          timestamp: t1Iso,
          type: 'event_msg',
          payload: {
            type: 'token_count',
            info: {
              total_token_usage: { input_tokens: 10_000, cached_input_tokens: 6_000, output_tokens: 1_000, reasoning_output_tokens: 400, total_tokens: 11_000 },
              last_token_usage: { input_tokens: 10_000, cached_input_tokens: 6_000, output_tokens: 1_000, reasoning_output_tokens: 400, total_tokens: 11_000 },
            },
          },
        }),
        // Foreign fork thread_id -> skipped
        JSON.stringify({ timestamp: t1Iso, type: 'token_usage_record', payload: { response_id: 'resp_fork', thread_id: 'thread-other' } }),
        JSON.stringify({
          timestamp: t1Iso,
          type: 'event_msg',
          payload: {
            type: 'token_count',
            info: {
              total_token_usage: { input_tokens: 50_000, cached_input_tokens: 30_000, output_tokens: 5_000, total_tokens: 55_000 },
              last_token_usage: { input_tokens: 40_000, cached_input_tokens: 24_000, output_tokens: 4_000, total_tokens: 44_000 },
            },
          },
        }),
        ...fillerLines,
        // Later rate_limits update (must win over 12%!)
        JSON.stringify({
          timestamp: t2Iso,
          type: 'event_msg',
          payload: {
            type: 'token_count',
            rate_limits: { primary: { used_percent: 67, window_minutes: 300, resets_at: resetIso } },
          },
        }),
      ].join('\n') + '\n'
    );
    // Archived session with duplicate resp_1 (must be cross-file deduped!) + new resp_2
    fs.writeFileSync(
      path.join(codexArch, 'arch.jsonl'),
      [
        JSON.stringify({ timestamp: t1Iso, type: 'session_meta', payload: { id: 'thread-arch', model: 'gpt-5.4' } }),
        JSON.stringify({ timestamp: t1Iso, type: 'token_usage_record', payload: { response_id: 'resp_1', thread_id: 'thread-arch' } }),
        JSON.stringify({
          timestamp: t1Iso,
          type: 'event_msg',
          payload: {
            type: 'token_count',
            info: { last_token_usage: { input_tokens: 10_000, cached_input_tokens: 6_000, output_tokens: 1_000, reasoning_output_tokens: 400, total_tokens: 11_000 } },
          },
        }),
        JSON.stringify({ timestamp: t2Iso, type: 'token_usage_record', payload: { response_id: 'resp_2', thread_id: 'thread-arch' } }),
        JSON.stringify({
          timestamp: t2Iso,
          type: 'event_msg',
          payload: {
            type: 'token_count',
            info: { last_token_usage: { input_tokens: 5_000, cached_input_tokens: 2_000, output_tokens: 500, total_tokens: 5_500 } },
          },
        }),
      ].join('\n') + '\n'
    );

    // 3) AGY: prefer transcript_full.jsonl over transcript.jsonl, dedup step_index, skip non-DONE
    const agyLogs = path.join(tempHome, '.gemini', 'antigravity-cli', 'brain', 'conv-full', '.system_generated', 'logs');
    fs.mkdirSync(agyLogs, { recursive: true });
    fs.writeFileSync(
      path.join(agyLogs, 'transcript.jsonl'),
      JSON.stringify({ step_index: 1, type: 'PLANNER_RESPONSE', status: 'DONE', created_at: t1Iso, model: 'gemini-4-neon', input_tokens: 999999, output_tokens: 1 }) + '\n'
    );
    fs.writeFileSync(
      path.join(agyLogs, 'transcript_full.jsonl'),
      [
        JSON.stringify({ step_index: 1, type: 'PLANNER_RESPONSE', status: 'RUNNING', created_at: t1Iso, model: 'gemini-4-neon', input_tokens: 5000, output_tokens: 10 }),
        JSON.stringify({ step_index: 1, type: 'PLANNER_RESPONSE', status: 'DONE', created_at: t1Iso, model: 'gemini-4-neon', input_tokens: 1000, cache_read_tokens: 3000, output_tokens: 200 }),
        JSON.stringify({ step_index: 1, type: 'PLANNER_RESPONSE', status: 'DONE', created_at: t2Iso, model: 'gemini-4-neon', input_tokens: 1000, cache_read_tokens: 3000, output_tokens: 400, thinking_tokens: 150 }),
      ].join('\n') + '\n'
    );

    const inspector = new AgentInspector({ homeDir: tempHome, usageCacheTtlMs: 0 });
    const asyncSummary = await inspector.getUsageSummaryAsync({ force: true });
    const syncSummary = inspector.getUsageSummary({ force: true });

    // Claude assertions: msg_1 (1000 in + 500 cw + 4000 cr + 200 out + 100 reas = 5800) + msg_2 (200 in + 100 out = 300) = 6100; 1 collapsed session
    assert.equal(asyncSummary.claude.week.totalTokens, 6100);
    assert.equal(asyncSummary.claude.week.outputTokens, 300);
    assert.equal(asyncSummary.claude.week.reasoningTokens, 100);
    assert.equal(asyncSummary.claude.week.turns, 2);
    assert.equal(asyncSummary.claude.sessions7d, 1);

    // Codex assertions: resp_1 (4000 uncached + 6000 cr + 600 out + 400 reas = 11000) + resp_2 (3000 uncached + 2000 cr + 500 out = 5500) = 16500
    assert.equal(asyncSummary.codex.week.totalTokens, 16_500);
    assert.equal(asyncSummary.codex.week.inputTokens, 7_000);
    assert.equal(asyncSummary.codex.week.cacheReadTokens, 8_000);
    assert.equal(asyncSummary.codex.week.outputTokens, 1_100);
    assert.equal(asyncSummary.codex.week.reasoningTokens, 400);
    assert.equal(asyncSummary.codex.rateLimits.primary.usedPercent, 67);
    assert.equal(asyncSummary.codex.cacheHitPercent, Math.round((8_000 / 15_000) * 100));

    // AGY assertions: transcript_full preferred, step_index=1 deduped -> 1000 in + 3000 cr + 250 out + 150 reas = 4400
    assert.equal(asyncSummary.agy.week.totalTokens, 4400);
    assert.equal(asyncSummary.agy.week.outputTokens, 250);
    assert.equal(asyncSummary.agy.week.reasoningTokens, 150);
    assert.equal(asyncSummary.agy.week.turns, 1);

    // Sync & async parity
    assert.equal(syncSummary.claude.week.totalTokens, asyncSummary.claude.week.totalTokens);
    assert.equal(syncSummary.codex.week.totalTokens, asyncSummary.codex.week.totalTokens);
    assert.equal(syncSummary.agy.week.totalTokens, asyncSummary.agy.week.totalTokens);

    // DeepSeek pricing sanity check: 1M in ($0.28) + 1M cr ($0.028) + 1M out ($0.42) = $0.728
    const dsCost = estimateTokenCostUsd('claude', 'deepseek-chat', { input: 1_000_000, cacheRead: 1_000_000, output: 1_000_000 });
    assert.ok(Math.abs(dsCost - 0.728) < 1e-6, `Expected DeepSeek cost ~0.728, got ${dsCost}`);
  } finally {
    fs.rmSync(tempHome, { recursive: true, force: true });
  }
});

test('AgentInspector parses DeepSeek Harness multi-frame zstd logs and session_projcache fallback without double counting', async () => {
  const zlib = await import('node:zlib');
  const { AgentInspector, estimateTokenCostUsd } = await import('../src/agent-inspector.mjs');
  const tempHome = fs.mkdtempSync(path.join(os.tmpdir(), 'winmux-dsh-usage-'));
  try {
    const now = Date.now();
    const t1 = now - 2 * 3600 * 1000;
    const t2 = now - 30 * 60 * 1000;

    // Session 1: multi-frame concatenated session.v4.jsonl.zstd + matching session_projcache JSON (zstd must win, no double count!)
    const sid1 = '2b0eb3a5-ebc3-4326-8585-5176a3d9e790';
    const sess1Dir = path.join(tempHome, '.dsh', 'sessions', '--F-repo--', sid1);
    const projDir = path.join(tempHome, '.dsh', 'storages', 'session_projcache', 'sessions');
    fs.mkdirSync(sess1Dir, { recursive: true });
    fs.mkdirSync(projDir, { recursive: true });

    const frame1 = zlib.zstdCompressSync(Buffer.from(
      JSON.stringify({ type: 'session', version: 4, id: sid1, time: t1 }) + '\n',
      'utf8'
    ));
    const frame2 = zlib.zstdCompressSync(Buffer.from(
      JSON.stringify({
        type: 'assistant/message',
        time: t1,
        data: {
          turn: 1,
          step: 1,
          message: { source: { provider: 'deepseek-official', model: 'deepseek-flash' } },
          usage: { inputTokens: 8000, outputTokens: 500, cacheReadTokens: 2000, cacheWriteTokens: 0, totalTokens: 10500 },
        },
      }) + '\n',
      'utf8'
    ));
    const frame3 = zlib.zstdCompressSync(Buffer.from(
      JSON.stringify({
        type: 'assistant/message',
        time: t2,
        data: {
          turn: 2,
          step: 1,
          message: { source: { provider: 'deepseek-official', model: 'deepseek-v4-pro' } },
          usage: { inputTokens: 2000, outputTokens: 500, cacheReadTokens: 18000, cacheWriteTokens: 0, totalTokens: 20500 },
        },
      }) + '\n',
      'utf8'
    ));
    fs.writeFileSync(path.join(sess1Dir, 'session.v4.jsonl.zstd'), Buffer.concat([frame1, frame2, frame3]));
    // Matching projcache for sid1 with inflated sentinel totals -> must be ignored because zstd succeeded!
    fs.writeFileSync(
      path.join(projDir, `${sid1}.json`),
      JSON.stringify({
        version: 7,
        record: {
          identity: { createdAt: t1 },
          rows: {
            sessionListMetadata: { val: { lastPromptAt: t2 } },
            turnBoundary: { val: { lastTurn: 99 } },
            modelSelection: { val: { lastUsed: { model: 'deepseek-flash' } } },
            tokenUsage: { val: { totals: { uncachedInputTokens: 999999, outputTokens: 999, cacheReadTokens: 0, cacheWriteTokens: 0 } } },
          },
        },
      })
    );

    // Session 2: ONLY session_projcache JSON (no zstd file) -> fallback must count it!
    const sid2 = '6dc5fc86-4f4c-4e3a-97b5-c09e1310d653';
    fs.writeFileSync(
      path.join(projDir, `${sid2}.json`),
      JSON.stringify({
        version: 7,
        record: {
          identity: { createdAt: t2 },
          rows: {
            sessionListMetadata: { val: { lastPromptAt: t2 } },
            turnBoundary: { val: { lastTurn: 3 } },
            modelSelection: { val: { lastUsed: { model: 'deepseek-flash' } } },
            tokenUsage: { val: { totals: { uncachedInputTokens: 5000, outputTokens: 1000, cacheReadTokens: 15000, cacheWriteTokens: 0 } } },
          },
        },
      })
    );

    const inspector = new AgentInspector({ homeDir: tempHome, usageCacheTtlMs: 0 });
    const asyncSummary = await inspector.getUsageSummaryAsync({ force: true });
    const syncSummary = inspector.getUsageSummary({ force: true });

    // Expected totals:
    // sid1 (zstd): 10500 + 20500 = 31000 (10000 in, 20000 cr, 1000 out, 2 turns)
    // sid2 (projcache): 5000 + 15000 + 1000 = 21000 (5000 in, 15000 cr, 1000 out, 3 turns)
    // combined: 52000 tokens (15000 in, 35000 cr, 2000 out, 5 turns, 2 sessions, 70% cache hit)
    assert.equal(asyncSummary.dsh.week.totalTokens, 52_000);
    assert.equal(asyncSummary.dsh.week.inputTokens, 15_000);
    assert.equal(asyncSummary.dsh.week.cacheReadTokens, 35_000);
    assert.equal(asyncSummary.dsh.week.outputTokens, 2_000);
    assert.equal(asyncSummary.dsh.turns7d, 5);
    assert.equal(asyncSummary.dsh.sessions7d, 2);
    assert.equal(asyncSummary.dsh.cacheHitPercent, 70);
    assert.equal(asyncSummary.totals.weekTokens, 52_000);
    assert.equal(asyncSummary.totals.last24hTokens, 52_000);
    assert.equal(syncSummary.dsh.week.totalTokens, asyncSummary.dsh.week.totalTokens);
    assert.ok(asyncSummary.models7d.some((m) => m.provider === 'dsh' && m.model === 'deepseek-flash'));
    assert.ok(asyncSummary.models7d.some((m) => m.provider === 'dsh' && m.model === 'deepseek-v4-pro'));

    const dshCost = estimateTokenCostUsd('dsh', 'deepseek-flash', { input: 1_000_000, cacheRead: 1_000_000, output: 1_000_000 });
    assert.ok(Math.abs(dshCost - 0.728) < 1e-6, `Expected DSH cost ~0.728, got ${dshCost}`);
  } finally {
    fs.rmSync(tempHome, { recursive: true, force: true });
  }
});
