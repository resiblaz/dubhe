import http from 'node:http';
import https from 'node:https';
import { URL } from 'node:url';
import { AgentInspector } from './agent-inspector.mjs';
import { AuthStore } from './auth-store.mjs';
import { DecisionStore } from './decision-store.mjs';
import { HookInstaller } from './hook-installer.mjs';
import {
  extractBearerToken,
  getClientKey,
  isLoopbackRequest,
  readJsonBody,
  sendJson,
} from './http-helpers.mjs';
import { handleLocalAndHookRoutes } from './local-routes.mjs';
import { handleRemoteApiRoutes } from './remote-routes.mjs';
import { SystemMonitor } from './system-monitor.mjs';
import { ensureTlsCredentials } from './tls-cert.mjs';
import { TunnelManager } from './tunnel-manager.mjs';
import { PWA_ICON_SVG, PWA_INDEX_HTML, PWA_MANIFEST_JSON, PWA_SERVICE_WORKER_JS } from './web-ui.mjs';
import { WebSocketHub } from './websocket.mjs';
import { WinmuxClient } from './winmux-client.mjs';

export class WinmuxBridgeServer {
  constructor(options = {}) {
    // Bind to "::" (dual-stack IPv6 + IPv4 on Windows) so both LAN IPv4 and public IPv6 work directly.
    this.host = options.host || process.env.WINMUX_BRIDGE_HOST || '::';
    this.port = options.port ?? Number(process.env.WINMUX_BRIDGE_PORT || 47710);
    this.tlsEnabled = options.tls ?? (process.env.WINMUX_BRIDGE_TLS !== '0');
    this.tlsCredentials = null;
    this.pollIntervalMs = options.pollIntervalMs ?? 2000;
    this.authStore = options.authStore || new AuthStore(options.stateDir);
    this.winmux = options.winmuxClient || new WinmuxClient(options.winmuxOptions);
    this.decisions = options.decisionStore || new DecisionStore({ stateDir: this.authStore.stateDir });
    this.agentInspector = options.agentInspector || new AgentInspector(options.agentInspectorOptions);
    this.hookInstaller = options.hookInstaller || new HookInstaller(options.hookInstallerOptions);
    this.tunnel = options.tunnelManager || new TunnelManager(options.tunnelOptions);
    this.autoStartTunnelEnabled = options.autoStartTunnel ?? Boolean(this.authStore.getPrefs().autoStartTunnel);
    this.systemMonitor = options.systemMonitor || new SystemMonitor();
    this.wsHub = new WebSocketHub();
    this.notifications = [];
    this._lastSnapshotHash = '';
    this._lastSnapshot = {
      connected: false,
      windowId: '',
      permissions: { sendInput: false, readContent: false },
      workspaces: [],
      updatedAt: Date.now(),
    };
    this._pollTimer = null;
    this._pollPromise = null;
    this._terminalStreamTimer = null;
    this._terminalStreamIntervalMs = options.terminalStreamIntervalMs ?? 750;
    this._terminalStreamIdleTicks = 0;
    this._terminalSubscriptions = new Map(); // WebSocketClient -> { workspaceId, surfaceId, paneId, maxLines, supportsDelta, lastText }
    this._terminalPollInFlight = false;
    this._terminalPollPending = false;
    this._terminalPollPendingKey = '';
    this._pairRateWindowMs = options.pairRateWindowMs ?? 60_000;
    this._pairMaxFailuresPerIp = options.pairMaxFailuresPerIp ?? 5;
    this._pairMaxGlobalFailures = options.pairMaxGlobalFailures ?? 10;
    this._pairCooldownMs = options.pairCooldownMs ?? 60_000;
    this._pairFailuresByIp = new Map();
    this._globalPairFailures = 0;
    this._globalPairCooldownUntil = 0;
    this._httpServer = null;

    this.wsHub.on('connection', () => {
      this._syncPollTimer();
    });
    this.wsHub.on('disconnection', (client) => {
      this._terminalSubscriptions.delete(client);
      this._syncTerminalStreamTimer();
      this._syncPollTimer();
    });

    this.decisions.on('created', (item) => {
      this.wsHub.broadcast({ type: 'decision.created', decision: item });
    });
    this.decisions.on('resolved', (item) => {
      this.wsHub.broadcast({ type: 'decision.resolved', decision: item });
    });
  }

  get actualPort() {
    const addr = this._httpServer?.address();
    return typeof addr === 'object' && addr ? addr.port : this.port;
  }

  async start() {
    const requestListener = (req, res) => {
      this._handleHttp(req, res).catch((err) => {
        const status = err.status || (err.code === 'permission_denied' ? 403 : err.code === 'winmux_not_running' ? 503 : 500);
        sendJson(res, status, {
          error: err.code || 'internal_error',
          message: err.message || 'Internal server error',
        });
      });
    };

    if (this.tlsEnabled) {
      this.tlsCredentials = ensureTlsCredentials(this.authStore.stateDir);
      this._httpServer = https.createServer(
        { key: this.tlsCredentials.keyPem, cert: this.tlsCredentials.certPem },
        requestListener
      );
    } else {
      this._httpServer = http.createServer(requestListener);
    }

    this._httpServer.on('upgrade', (req, socket, head) => {
      const parsedUrl = new URL(req.url || '/', `http://${req.headers.host || '127.0.0.1'}`);
      if (parsedUrl.pathname !== '/ws') {
        socket.write('HTTP/1.1 404 Not Found\r\n\r\n');
        socket.destroy();
        return;
      }

      const token = extractBearerToken(req, parsedUrl);
      const device = this.authStore.verifyToken(token);
      if (!device) {
        socket.write('HTTP/1.1 401 Unauthorized\r\n\r\n');
        socket.destroy();
        return;
      }

      const client = this.wsHub.handleUpgrade(req, socket, head, { deviceId: device.id, deviceName: device.name });
      if (!client) return;

      client.sendJson({
        type: 'hello',
        serverVersion: '1.0.0',
        deviceId: device.id,
        endpoints: this.getClientConnectionInfo(),
        snapshot: this._lastSnapshot,
        decisions: this.decisions.list(),
        notifications: this.notifications.slice(0, 30),
      });

      if (Date.now() - (this._lastSnapshot?.updatedAt || 0) >= Math.max(this.pollIntervalMs, 1000)) {
        this.pollOnce().catch(() => {});
      }

      client.on('message', (raw) => {
        this._handleWsMessage(client, raw).catch(() => {});
      });
    });

    await new Promise((resolve, reject) => {
      this._httpServer.once('error', reject);
      this._httpServer.listen(this.port, this.host, () => {
        this._httpServer.off('error', reject);
        resolve();
      });
    });

    await this.pollOnce();
    this._syncPollTimer();

    if (this.autoStartTunnelEnabled && this.tunnel.getStatus().available) {
      this.tunnel
        .start(this.actualPort, { tls: this.tlsEnabled })
        .then((status) => {
          if (status.running) {
            this.wsHub.broadcast({ type: 'endpoints.updated', endpoints: this.getClientConnectionInfo() });
          }
        })
        .catch(() => {});
    }

    return this.getPairingInfo();
  }

  _syncPollTimer() {
    const shouldPoll = this.pollIntervalMs > 0 && this._httpServer && this.wsHub.clients.size > 0;
    if (shouldPoll && !this._pollTimer) {
      this._pollTimer = setInterval(() => {
        this.pollOnce().catch(() => {});
      }, this.pollIntervalMs);
      this._pollTimer.unref?.();
    } else if (!shouldPoll && this._pollTimer) {
      clearInterval(this._pollTimer);
      this._pollTimer = null;
    }
  }

  async stop() {
    if (this._pollTimer) {
      clearInterval(this._pollTimer);
      this._pollTimer = null;
    }
    if (this._terminalStreamTimer) {
      clearTimeout(this._terminalStreamTimer);
      this._terminalStreamTimer = null;
    }
    this._terminalSubscriptions.clear();
    this.wsHub.closeAll();
    this.tunnel.stop();
    this.winmux.close?.();
    if (this._httpServer) {
      const server = this._httpServer;
      this._httpServer = null;
      const closePromise = new Promise((resolve) => server.close(() => resolve()));
      server.closeAllConnections?.();
      await closePromise;
    }
  }

  getPairingInfo() {
    const tunnelStatus = this.tunnel.getStatus();
    return {
      ...this.authStore.buildPairingPayload(this.actualPort, {
        tls: this.tlsEnabled,
        certFingerprint: this.tlsCredentials?.fingerprintSha256 || '',
        tunnelUrl: tunnelStatus.publicUrl || '',
      }),
      hooks: this.hookInstaller.getStatus(),
      tunnel: tunnelStatus,
      devices: this.authStore.listDevices(),
    };
  }

  getClientConnectionInfo() {
    const full = this.getPairingInfo();
    return {
      hostname: full.hostname,
      lanUrl: full.lanUrl,
      remoteUrl: full.remoteUrl,
      tls: full.tls,
      certFingerprint: full.certFingerprint,
    };
  }

  async pollOnce() {
    // Single-flight deduplication so concurrent HTTP/timer requests never pile up on the Named Pipe.
    if (this._pollPromise) {
      return this._pollPromise;
    }
    this._pollPromise = this._pollOnceImpl().finally(() => {
      this._pollPromise = null;
    });
    return this._pollPromise;
  }

  async _pollOnceImpl() {
    let snapshot;
    try {
      snapshot = await this.winmux.getSnapshot();
    } catch (err) {
      snapshot = {
        connected: false,
        error: err.code || 'winmux_not_running',
        message: err.message,
        windowId: '',
        permissions: { sendInput: false, readContent: false },
        workspaces: [],
        updatedAt: Date.now(),
      };
    }

    const enriched = this.systemMonitor.enrichSnapshot(
      snapshot,
      this.decisions.list(),
      this.wsHub.clients.size
    );

    const comparable = JSON.stringify({
      connected: enriched.connected,
      permissions: enriched.permissions,
      workspaces: enriched.workspaces,
      cpuBucket: Math.round((enriched.systemStatus?.cpuPercent || 0) / 5),
      memPercent: Math.round(enriched.systemStatus?.memoryPercent || 0),
    });

    this._lastSnapshot = enriched;
    if (comparable !== this._lastSnapshotHash) {
      this._lastSnapshotHash = comparable;
      this.wsHub.broadcast({ type: 'snapshot', snapshot: enriched });
    }
    return enriched;
  }

  _syncTerminalStreamTimer() {
    if (this._terminalSubscriptions.size === 0) {
      if (this._terminalStreamTimer) {
        clearTimeout(this._terminalStreamTimer);
        this._terminalStreamTimer = null;
      }
      this._terminalStreamIdleTicks = 0;
      return;
    }
    if (!this._terminalStreamTimer && this._terminalStreamIntervalMs > 0) {
      this._scheduleNextTerminalPoll();
    }
  }

  _scheduleNextTerminalPoll() {
    if (this._terminalStreamTimer) {
      clearTimeout(this._terminalStreamTimer);
      this._terminalStreamTimer = null;
    }
    if (this._terminalSubscriptions.size === 0 || this._terminalStreamIntervalMs <= 0) {
      return;
    }
    // Adaptive terminal streaming: fast 350ms cadence while actively outputting, backing off to 1500ms when idle.
    const activeDelay = Math.min(this._terminalStreamIntervalMs, 350);
    const delayMs = this._terminalStreamIdleTicks === 0
      ? activeDelay
      : this._terminalStreamIdleTicks < 3
        ? this._terminalStreamIntervalMs
        : Math.max(this._terminalStreamIntervalMs, 1500);
    this._terminalStreamTimer = setTimeout(() => {
      this._terminalStreamTimer = null;
      this._pollSubscribedTerminals()
        .catch(() => {})
        .finally(() => {
          if (this._terminalSubscriptions.size > 0) {
            this._scheduleNextTerminalPoll();
          }
        });
    }, delayMs);
    this._terminalStreamTimer.unref?.();
  }

  async _pollSubscribedTerminals(forceTargetKey = '') {
    if (this._terminalSubscriptions.size === 0) return;
    if (this._terminalPollInFlight) {
      this._terminalPollPending = true;
      if (forceTargetKey) {
        this._terminalPollPendingKey = this._terminalPollPendingKey && this._terminalPollPendingKey !== forceTargetKey
          ? ''
          : forceTargetKey;
      }
      return;
    }

    this._terminalPollInFlight = true;
    try {
      await this._pollSubscribedTerminalsImpl(forceTargetKey);
    } finally {
      this._terminalPollInFlight = false;
      if (this._terminalPollPending) {
        const nextKey = this._terminalPollPendingKey;
        this._terminalPollPending = false;
        this._terminalPollPendingKey = '';
        this._pollSubscribedTerminals(nextKey).catch(() => {});
      }
    }
  }

  async _pollSubscribedTerminalsImpl(forceTargetKey = '') {
    if (this._terminalSubscriptions.size === 0) return;

    // Group clients subscribed to the same pane so we only read the Named Pipe once per pane.
    const groups = new Map();
    for (const [client, sub] of this._terminalSubscriptions.entries()) {
      if (client.closed) {
        this._terminalSubscriptions.delete(client);
        continue;
      }
      const key = `${sub.workspaceId}:${sub.surfaceId}:${sub.paneId}`;
      if (forceTargetKey && key !== forceTargetKey) continue;
      if (!groups.has(key)) {
        groups.set(key, { sub, clients: [] });
      }
      groups.get(key).clients.push({ client, sub });
    }

    let anyChanged = false;
    for (const { sub, clients } of groups.values()) {
      try {
        const res = await this.winmux.readTerminalContent(sub.workspaceId, sub.surfaceId, sub.paneId, sub.maxLines, 8192);
        const text = String(res.text || '');
        const updatedAt = Date.now();
        for (const item of clients) {
          const prevText = item.sub.lastText;
          const changed = prevText !== text;
          if (changed) anyChanged = true;
          if (changed || Boolean(forceTargetKey)) {
            item.sub.lastText = text;
            const canAppend =
              item.sub.supportsDelta &&
              typeof prevText === 'string' &&
              prevText.length > 0 &&
              text.length > prevText.length &&
              text.startsWith(prevText);
            if (canAppend) {
              item.client.sendJson({
                type: 'terminal.output',
                mode: 'append',
                workspaceId: sub.workspaceId,
                surfaceId: sub.surfaceId,
                paneId: sub.paneId,
                delta: text.slice(prevText.length),
                truncated: Boolean(res.truncated),
                updatedAt,
              });
            } else {
              item.client.sendJson({
                type: 'terminal.output',
                mode: 'full',
                workspaceId: sub.workspaceId,
                surfaceId: sub.surfaceId,
                paneId: sub.paneId,
                text,
                truncated: Boolean(res.truncated),
                updatedAt,
              });
            }
          }
        }
      } catch (err) {
        for (const item of clients) {
          if (item.sub.lastError !== err.message) {
            item.sub.lastError = err.message;
            item.client.sendJson({
              type: 'terminal.error',
              workspaceId: sub.workspaceId,
              surfaceId: sub.surfaceId,
              paneId: sub.paneId,
              error: err.code || 'read_failed',
              message: err.message,
            });
          }
        }
      }
    }
    if (anyChanged) {
      this._terminalStreamIdleTicks = 0;
    } else if (!forceTargetKey) {
      this._terminalStreamIdleTicks = Math.min(this._terminalStreamIdleTicks + 1, 10);
    }
  }

  async _handleWsMessage(client, raw) {
    let msg;
    try {
      msg = JSON.parse(raw);
    } catch {
      return;
    }
    if (msg.type === 'ping') {
      client.sendJson({ type: 'pong', ts: Date.now() });
    } else if (msg.type === 'snapshot.request') {
      const snapshot = await this.pollOnce();
      client.sendJson({ type: 'snapshot', snapshot });
    } else if (msg.type === 'terminal.subscribe') {
      const workspaceId = String(msg.workspaceId || '');
      const surfaceId = String(msg.surfaceId || '');
      const paneId = Number(msg.paneId);
      const maxLines = Math.min(Math.max(Number(msg.maxLines) || 120, 1), 200);
      if (!workspaceId || !surfaceId || !Number.isInteger(paneId)) return;
      this._terminalSubscriptions.set(client, {
        workspaceId,
        surfaceId,
        paneId,
        maxLines,
        supportsDelta: Boolean(msg.supportsDelta),
        lastText: null,
        lastError: null,
      });
      this._terminalStreamIdleTicks = 0;
      this._syncTerminalStreamTimer();
      await this._pollSubscribedTerminals(`${workspaceId}:${surfaceId}:${paneId}`);
    } else if (msg.type === 'terminal.unsubscribe') {
      this._terminalSubscriptions.delete(client);
      this._syncTerminalStreamTimer();
    }
  }

  async _handleHttp(req, res) {
    const parsedUrl = new URL(req.url || '/', `http://${req.headers.host || '127.0.0.1'}`);
    const pathname = parsedUrl.pathname;
    const method = (req.method || 'GET').toUpperCase();
    const isLocal = isLoopbackRequest(req);

    // Built-in zero-dependency Web PWA shell (all /api/* and /ws remain strictly Bearer-authenticated).
    if (method === 'GET' && (pathname === '/' || pathname === '/index.html')) {
      const buf = Buffer.from(PWA_INDEX_HTML, 'utf8');
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Content-Length': buf.length, 'Cache-Control': 'no-cache' });
      res.end(buf);
      return;
    }
    if (method === 'GET' && pathname === '/manifest.webmanifest') {
      const buf = Buffer.from(PWA_MANIFEST_JSON, 'utf8');
      res.writeHead(200, { 'Content-Type': 'application/manifest+json; charset=utf-8', 'Content-Length': buf.length });
      res.end(buf);
      return;
    }
    if (method === 'GET' && pathname === '/icon.svg') {
      const buf = Buffer.from(PWA_ICON_SVG, 'utf8');
      res.writeHead(200, { 'Content-Type': 'image/svg+xml; charset=utf-8', 'Content-Length': buf.length });
      res.end(buf);
      return;
    }
    if (method === 'GET' && pathname === '/sw.js') {
      const buf = Buffer.from(PWA_SERVICE_WORKER_JS, 'utf8');
      res.writeHead(200, { 'Content-Type': 'application/javascript; charset=utf-8', 'Content-Length': buf.length });
      res.end(buf);
      return;
    }

    // Public health probe
    if (method === 'GET' && pathname === '/api/health') {
      sendJson(res, 200, {
        ok: true,
        service: 'winmux-remote-bridge',
        version: '1.0.0',
        winmuxConnected: this._lastSnapshot.connected,
        connectedClients: this.wsHub.clients.size,
      });
      return;
    }

    // Device pairing exchange (protected by short-lived 6-digit pairing code + rate limiting)
    if (method === 'POST' && pathname === '/api/pair') {
      const now = Date.now();
      if (this._globalPairCooldownUntil > now) {
        const retrySec = Math.max(1, Math.ceil((this._globalPairCooldownUntil - now) / 1000));
        sendJson(
          res,
          429,
          { error: 'rate_limited', message: 'Too many failed pairing attempts. Please retry later.', retryAfterSeconds: retrySec },
          { 'Retry-After': String(retrySec) }
        );
        return;
      }

      const clientKey = getClientKey(req);
      const recentFails = (this._pairFailuresByIp.get(clientKey) || []).filter((ts) => now - ts < this._pairRateWindowMs);
      if (recentFails.length >= this._pairMaxFailuresPerIp) {
        this._pairFailuresByIp.set(clientKey, recentFails);
        const retrySec = Math.max(1, Math.ceil((this._pairRateWindowMs - (now - recentFails[0])) / 1000));
        sendJson(
          res,
          429,
          { error: 'rate_limited', message: 'Too many failed pairing attempts from this client.', retryAfterSeconds: retrySec },
          { 'Retry-After': String(retrySec) }
        );
        return;
      }

      const body = await readJsonBody(req);
      const result = this.authStore.pairDevice(body.code, body.deviceName, body.clientKey || body.clientId || '');
      if (!result.ok) {
        recentFails.push(now);
        this._pairFailuresByIp.set(clientKey, recentFails);
        if (this._pairFailuresByIp.size > 512) {
          const oldestKey = this._pairFailuresByIp.keys().next().value;
          if (oldestKey) this._pairFailuresByIp.delete(oldestKey);
        }
        this._globalPairFailures += 1;
        if (this._globalPairFailures >= this._pairMaxGlobalFailures) {
          this._globalPairFailures = 0;
          this._globalPairCooldownUntil = now + this._pairCooldownMs;
          this.authStore.rotatePairingCode();
        }
        sendJson(res, 401, { error: result.error, message: 'Pairing code is invalid or expired.' });
        return;
      }

      this._pairFailuresByIp.delete(clientKey);
      this._globalPairFailures = 0;
      sendJson(res, 200, {
        deviceId: result.deviceId,
        deviceName: result.deviceName,
        token: result.token,
        pairing: this.getClientConnectionInfo(),
      });
      return;
    }

    // Localhost-only desktop management & Agent Hook ingestion
    if (pathname.startsWith('/api/local/') || pathname.startsWith('/api/hooks/')) {
      if (!isLocal) {
        sendJson(res, 403, { error: 'localhost_only', message: 'This endpoint is restricted to localhost.' });
        return;
      }
      if (await handleLocalAndHookRoutes(this, req, res, pathname, method)) {
        return;
      }
    }

    // All mobile API routes below require Bearer token authentication
    const token = extractBearerToken(req, parsedUrl);
    const device = this.authStore.verifyToken(token);
    if (!device) {
      sendJson(res, 401, { error: 'unauthorized', message: 'Valid Bearer token is required.' });
      return;
    }

    if (await handleRemoteApiRoutes(this, req, res, parsedUrl, pathname, method, device)) {
      return;
    }

    sendJson(res, 404, { error: 'not_found', message: `Unknown route: ${method} ${pathname}` });
  }
}
