import { readJsonBody, sendJson } from './http-helpers.mjs';

export async function handleLocalAndHookRoutes(server, req, res, pathname, method) {
  if (method === 'GET' && pathname === '/api/local/pairing') {
    sendJson(res, 200, server.getPairingInfo());
    return true;
  }
  if (method === 'POST' && pathname === '/api/local/pairing/refresh') {
    server.authStore.rotatePairingCode();
    sendJson(res, 200, server.getPairingInfo());
    return true;
  }
  if (method === 'GET' && pathname === '/api/local/hooks') {
    sendJson(res, 200, server.hookInstaller.getStatus());
    return true;
  }
  if (method === 'POST' && pathname === '/api/local/hooks/install') {
    const body = await readJsonBody(req);
    const status = server.hookInstaller.install({
      claude: body.claude !== false,
      codex: body.codex !== false,
    });
    sendJson(res, 200, { ok: true, hooks: status, pairing: server.getPairingInfo() });
    return true;
  }
  if (method === 'POST' && pathname === '/api/local/hooks/uninstall') {
    const status = server.hookInstaller.uninstall();
    sendJson(res, 200, { ok: true, hooks: status, pairing: server.getPairingInfo() });
    return true;
  }
  if (method === 'GET' && pathname === '/api/local/devices') {
    sendJson(res, 200, { devices: server.authStore.listDevices() });
    return true;
  }
  const localDeviceDeleteMatch = pathname.match(/^\/api\/local\/devices\/([^/]+)$/);
  if (method === 'DELETE' && localDeviceDeleteMatch) {
    const targetId = decodeURIComponent(localDeviceDeleteMatch[1]);
    const removed = server.authStore.revokeDevice(targetId);
    if (removed) {
      server.wsHub.disconnectByDeviceId(targetId, 4001, 'Device revoked');
    }
    sendJson(res, removed ? 200 : 404, { ok: removed, pairing: server.getPairingInfo() });
    return true;
  }
  if (method === 'GET' && pathname === '/api/local/tunnel') {
    sendJson(res, 200, server.tunnel.getStatus());
    return true;
  }
  if (method === 'POST' && pathname === '/api/local/tunnel/start') {
    const status = await server.tunnel.start(server.actualPort, { tls: server.tlsEnabled });
    if (status.running) {
      server.autoStartTunnelEnabled = true;
      try { server.authStore.setPref('autoStartTunnel', true); } catch {}
      server.wsHub.broadcast({ type: 'endpoints.updated', endpoints: server.getClientConnectionInfo() });
    }
    sendJson(res, status.running ? 200 : 503, { ok: status.running, tunnel: status, pairing: server.getPairingInfo() });
    return true;
  }
  if (method === 'POST' && pathname === '/api/local/tunnel/stop') {
    const status = server.tunnel.stop();
    server.autoStartTunnelEnabled = false;
    try { server.authStore.setPref('autoStartTunnel', false); } catch {}
    server.wsHub.broadcast({ type: 'endpoints.updated', endpoints: server.getClientConnectionInfo() });
    sendJson(res, 200, { ok: true, tunnel: status, pairing: server.getPairingInfo() });
    return true;
  }
  if (method === 'POST' && pathname === '/api/hooks/decision') {
    const body = await readJsonBody(req);
    const item = server.decisions.createDecision(body);
    if (body.wait === true) {
      const timeoutMs = Math.min(Math.max(Number(body.timeoutMs) || 300_000, 1000), 12 * 3600 * 1000);
      const resolution = await server.decisions.waitForResolution(item.id, timeoutMs);
      sendJson(res, 200, { id: item.id, ...resolution });
      return true;
    }
    sendJson(res, 201, { decision: item });
    return true;
  }
  if (method === 'POST' && pathname === '/api/hooks/notify') {
    const body = await readJsonBody(req);
    const note = {
      id: `${Date.now()}-${Math.random().toString(16).slice(2, 8)}`,
      agent: body.agent || 'claude',
      workspaceId: body.workspaceId || '',
      surfaceId: body.surfaceId || '',
      paneId: body.paneId ?? null,
      workspaceTitle: body.workspaceTitle || '',
      title: body.title || 'Agent 任务更新',
      body: body.body || '',
      createdAt: Date.now(),
    };
    server.notifications.unshift(note);
    if (server.notifications.length > 50) server.notifications.length = 50;
    server.wsHub.broadcast({ type: 'notification', notification: note });
    sendJson(res, 201, { ok: true, notification: note });
    return true;
  }
  return false;
}
