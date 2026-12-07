import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import {
  MAX_UPLOAD_BYTES,
  readJsonBody,
  readRawBody,
  sanitizeUploadFilename,
  sendJson,
} from './http-helpers.mjs';

export async function handleRemoteApiRoutes(server, req, res, parsedUrl, pathname, method, device) {
  if (method === 'GET' && pathname === '/api/snapshot') {
    const snapshot = await server.pollOnce();
    sendJson(res, 200, {
      snapshot,
      endpoints: server.getClientConnectionInfo(),
      decisions: server.decisions.list(),
      notifications: server.notifications.slice(0, 30),
      device: { id: device.id, name: device.name },
    });
    return true;
  }

  if (method === 'POST' && pathname === '/api/files/upload') {
    const contentLen = Number(req.headers['content-length'] || 0);
    const maxUploadBytes = server.maxUploadBytes ?? MAX_UPLOAD_BYTES;
    if (Number.isFinite(contentLen) && contentLen > maxUploadBytes) {
      sendJson(res, 413, {
        error: 'payload_too_large',
        message: `Upload exceeds maximum allowed size (${Math.round(maxUploadBytes / (1024 * 1024))} MB).`,
      });
      return true;
    }
    const rawBuf = await readRawBody(req, maxUploadBytes);
    const mimeType = String(req.headers['x-mime-type'] || req.headers['content-type'] || 'application/octet-stream')
      .split(';')[0]
      .trim()
      .slice(0, 120);
    const safeName = sanitizeUploadFilename(req.headers['x-filename'], mimeType);
    const now = new Date();
    const dateDir = `${now.getFullYear()}-${String(now.getMonth() + 1).padStart(2, '0')}-${String(now.getDate()).padStart(2, '0')}`;
    const uploadDir = path.resolve(server.authStore.stateDir, 'uploads', dateDir);
    fs.mkdirSync(uploadDir, { recursive: true });
    const storedName = `${Date.now()}_${crypto.randomBytes(3).toString('hex')}_${safeName}`;
    const targetPath = path.resolve(uploadDir, storedName);
    if (!targetPath.startsWith(uploadDir + path.sep)) {
      sendJson(res, 400, { error: 'invalid_filename', message: 'Invalid upload filename.' });
      return true;
    }
    fs.writeFileSync(targetPath, rawBuf);
    sendJson(res, 201, {
      ok: true,
      path: targetPath,
      filename: safeName,
      size: rawBuf.length,
      mimeType,
    });
    return true;
  }

  if (method === 'GET' && pathname === '/api/terminal/content') {
    const workspaceId = parsedUrl.searchParams.get('workspaceId') || '';
    const surfaceId = parsedUrl.searchParams.get('surfaceId') || '';
    const paneId = Number(parsedUrl.searchParams.get('paneId'));
    const maxLines = Number(parsedUrl.searchParams.get('maxLines') || 80);
    const maxCharacters = Number(parsedUrl.searchParams.get('maxCharacters') || 8192);
    if (!workspaceId || !surfaceId || !Number.isInteger(paneId)) {
      sendJson(res, 400, { error: 'invalid_params', message: 'workspaceId, surfaceId, and paneId are required.' });
      return true;
    }
    const result = await server.winmux.readTerminalContent(workspaceId, surfaceId, paneId, maxLines, maxCharacters);
    sendJson(res, 200, result);
    return true;
  }

  if (method === 'POST' && pathname === '/api/terminal/input') {
    const body = await readJsonBody(req);
    if (!body.workspaceId || !body.surfaceId || !Number.isInteger(Number(body.paneId)) || typeof body.text !== 'string' || body.text.length === 0) {
      sendJson(res, 400, { error: 'invalid_params', message: 'workspaceId, surfaceId, paneId, and non-empty text are required.' });
      return true;
    }
    const result = await server.winmux.sendTerminalInput(body.workspaceId, body.surfaceId, Number(body.paneId), body.text);
    const targetKey = `${body.workspaceId}:${body.surfaceId}:${Number(body.paneId)}`;
    server._terminalStreamIdleTicks = 0;
    setTimeout(() => {
      server._pollSubscribedTerminals(targetKey).catch(() => {});
    }, 220).unref?.();
    sendJson(res, 200, result);
    return true;
  }

  if (method === 'POST' && pathname === '/api/terminal/focus') {
    const body = await readJsonBody(req);
    if (!body.workspaceId || !body.surfaceId || !Number.isInteger(Number(body.paneId))) {
      sendJson(res, 400, { error: 'invalid_params', message: 'workspaceId, surfaceId, and paneId are required.' });
      return true;
    }
    const result = await server.winmux.focusPane(body.workspaceId, body.surfaceId, Number(body.paneId));
    await server.pollOnce();
    sendJson(res, 200, result);
    return true;
  }

  if (method === 'POST' && pathname === '/api/terminal/split') {
    const body = await readJsonBody(req);
    if (!body.workspaceId || !body.surfaceId || !Number.isInteger(Number(body.paneId))) {
      sendJson(res, 400, { error: 'invalid_params', message: 'workspaceId, surfaceId, and paneId are required.' });
      return true;
    }
    const result = await server.winmux.splitPane(
      body.workspaceId,
      body.surfaceId,
      Number(body.paneId),
      body.direction || 'automatic',
      body.size ?? 0.5
    );
    await server.pollOnce();
    sendJson(res, 200, result);
    return true;
  }

  if (method === 'POST' && pathname === '/api/workspaces/create') {
    const result = await server.winmux.createWorkspace();
    await server.pollOnce();
    sendJson(res, 200, result);
    return true;
  }

  if (method === 'POST' && pathname === '/api/workspaces/select') {
    const body = await readJsonBody(req);
    if (!body.workspaceId) {
      sendJson(res, 400, { error: 'invalid_params', message: 'workspaceId is required.' });
      return true;
    }
    const result = await server.winmux.selectWorkspace(body.workspaceId);
    await server.pollOnce();
    sendJson(res, 200, result);
    return true;
  }

  if (method === 'POST' && pathname === '/api/workspaces/close') {
    const body = await readJsonBody(req);
    if (!body.workspaceId) {
      sendJson(res, 400, { error: 'invalid_params', message: 'workspaceId is required.' });
      return true;
    }
    const result = await server.winmux.closeWorkspace(body.workspaceId);
    await server.pollOnce();
    sendJson(res, 200, result);
    return true;
  }

  if (method === 'POST' && pathname === '/api/tasks/launch') {
    const body = await readJsonBody(req);
    const result = await server.winmux.launchAgentTask({
      workspaceId: body.workspaceId,
      directory: body.directory,
      agent: body.agent,
      prompt: body.prompt,
      model: body.model,
    });
    await server.pollOnce();
    sendJson(res, 200, result);
    return true;
  }

  if (method === 'GET' && pathname === '/api/system/status') {
    const snapshot = await server.pollOnce();
    sendJson(res, 200, { status: snapshot.systemStatus });
    return true;
  }

  if (method === 'GET' && pathname === '/api/usage') {
    const force = parsedUrl.searchParams.get('force') === '1';
    const usage = await server.agentInspector.getUsageSummaryAsync({ force });
    sendJson(res, 200, usage);
    return true;
  }

  if (method === 'GET' && pathname === '/api/agents/models') {
    const models = server.agentInspector.getModelsConfig();
    sendJson(res, 200, models);
    return true;
  }

  if (method === 'POST' && pathname === '/api/agents/models') {
    const body = await readJsonBody(req);
    const updated = server.agentInspector.updateModelConfig({
      agent: body.agent,
      model: body.model,
      reasoningEffort: body.reasoningEffort,
    });
    sendJson(res, 200, { ok: true, config: updated, models: server.agentInspector.getModelsConfig() });
    return true;
  }

  if (method === 'POST' && pathname === '/api/agent/action') {
    const body = await readJsonBody(req);
    const { workspaceId, surfaceId, paneId, action, model } = body;
    if (!workspaceId || !surfaceId || !Number.isInteger(Number(paneId)) || !action) {
      sendJson(res, 400, { error: 'invalid_params', message: 'workspaceId, surfaceId, paneId, and action are required.' });
      return true;
    }

    let sequence = '';
    switch (String(action)) {
      case 'switch_model': {
        const cleanModel = String(model || '').trim();
        if (!cleanModel || /[\r\n]/.test(cleanModel)) {
          sendJson(res, 400, { error: 'invalid_params', message: 'Valid single-line model name is required.' });
          return true;
        }
        sequence = `/model ${cleanModel}\r`;
        break;
      }
      case 'usage':
        sequence = '/usage\r';
        break;
      case 'cost':
        sequence = '/cost\r';
        break;
      case 'compact':
        sequence = '/compact\r';
        break;
      case 'status':
        sequence = '/status\r';
        break;
      case 'clear':
        sequence = '/clear\r';
        break;
      case 'stop':
        sequence = '\x1b';
        break;
      case 'ctrlc':
        sequence = '\x03';
        break;
      default:
        sendJson(res, 400, { error: 'unsupported_action', message: `Unsupported agent action: ${action}` });
        return true;
    }

    const result = await server.winmux.sendTerminalInput(workspaceId, surfaceId, Number(paneId), sequence);
    sendJson(res, 200, { ok: true, action, sent: sequence, result });
    return true;
  }

  if (method === 'GET' && pathname === '/api/decisions') {
    sendJson(res, 200, { decisions: server.decisions.list() });
    return true;
  }

  const resolveMatch = pathname.match(/^\/api\/decisions\/([^/]+)\/resolve$/);
  if (method === 'POST' && resolveMatch) {
    const decisionId = decodeURIComponent(resolveMatch[1]);
    const body = await readJsonBody(req);
    const result = server.decisions.resolveDecision(decisionId, {
      decision: body.decision,
      answers: body.answers,
      resolvedBy: device.name,
    });
    if (!result.ok) {
      sendJson(res, result.error === 'decision_not_found' ? 404 : 409, { error: result.error });
      return true;
    }

    // Optional terminal fallback when a launchCheck or non-hook card requests direct keystroke injection.
    if (body.sendText && result.item.workspaceId && result.item.surfaceId && result.item.paneId !== null) {
      await server.winmux.sendTerminalInput(
        result.item.workspaceId,
        result.item.surfaceId,
        result.item.paneId,
        String(body.sendText)
      ).catch(() => {});
    }

    sendJson(res, 200, { ok: true, decision: result.item });
    return true;
  }

  if (method === 'GET' && pathname === '/api/devices') {
    sendJson(res, 200, { devices: server.authStore.listDevices() });
    return true;
  }

  const deviceDeleteMatch = pathname.match(/^\/api\/devices\/([^/]+)$/);
  if (method === 'DELETE' && deviceDeleteMatch) {
    const targetId = decodeURIComponent(deviceDeleteMatch[1]);
    const removed = server.authStore.revokeDevice(targetId);
    if (removed) {
      server.wsHub.disconnectByDeviceId(targetId, 4001, 'Device revoked');
    }
    sendJson(res, removed ? 200 : 404, { ok: removed });
    return true;
  }

  return false;
}
