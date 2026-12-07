import path from 'node:path';

export const MAX_BODY_BYTES = 256 * 1024;
export const MAX_UPLOAD_BYTES = 25 * 1024 * 1024;

const MIME_TO_EXT = {
  'image/png': '.png',
  'image/jpeg': '.jpg',
  'image/webp': '.webp',
  'image/gif': '.gif',
  'application/pdf': '.pdf',
  'text/plain': '.txt',
  'application/json': '.json',
};

const PROXY_HEADERS = [
  'cf-connecting-ip',
  'cf-ray',
  'cf-visitor',
  'x-forwarded-for',
  'x-forwarded-host',
  'x-real-ip',
  'forwarded',
  'true-client-ip',
];

export function isLocalAddress(remoteAddress) {
  if (!remoteAddress) return false;
  return (
    remoteAddress === '127.0.0.1' ||
    remoteAddress === '::1' ||
    remoteAddress === '::ffff:127.0.0.1'
  );
}

export function isLoopbackHostHeader(hostHeader) {
  if (!hostHeader || typeof hostHeader !== 'string') return true;
  const trimmed = hostHeader.trim().toLowerCase();
  if (!trimmed) return true;
  if (trimmed.startsWith('[')) {
    const end = trimmed.indexOf(']');
    if (end < 0) return false;
    const host = trimmed.slice(1, end);
    return host === '::1' || host === '0:0:0:0:0:0:0:1';
  }
  const hostOnly = trimmed.split(':')[0];
  return hostOnly === '127.0.0.1' || hostOnly === 'localhost';
}

export function isLoopbackRequest(req) {
  if (!isLocalAddress(req.socket?.remoteAddress)) return false;
  const headers = req.headers || {};
  for (const h of PROXY_HEADERS) {
    if (headers[h] !== undefined && String(headers[h]).trim() !== '') {
      return false;
    }
  }
  return isLoopbackHostHeader(headers.host);
}

export function getClientKey(req) {
  const headers = req.headers || {};
  const cfIp = headers['cf-connecting-ip'];
  if (typeof cfIp === 'string' && cfIp.trim()) return cfIp.trim();
  const xff = headers['x-forwarded-for'];
  if (typeof xff === 'string' && xff.trim()) return xff.split(',')[0].trim();
  return req.socket?.remoteAddress || 'unknown';
}

export function sendJson(res, status, body, extraHeaders = {}) {
  const payload = JSON.stringify(body);
  res.writeHead(status, {
    'Content-Type': 'application/json; charset=utf-8',
    'Content-Length': Buffer.byteLength(payload),
    'Cache-Control': 'no-store',
    ...extraHeaders,
  });
  res.end(payload);
}

export function readJsonBody(req) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    let total = 0;
    req.on('data', (chunk) => {
      total += chunk.length;
      if (total > MAX_BODY_BYTES) {
        const err = new Error('Request body exceeds limit');
        err.status = 413;
        reject(err);
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on('end', () => {
      if (chunks.length === 0) {
        resolve({});
        return;
      }
      try {
        resolve(JSON.parse(Buffer.concat(chunks).toString('utf8')));
      } catch {
        const err = new Error('Invalid JSON payload');
        err.status = 400;
        reject(err);
      }
    });
    req.on('error', reject);
  });
}

export function readRawBody(req, maxBytes = MAX_UPLOAD_BYTES) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    let total = 0;
    req.on('data', (chunk) => {
      total += chunk.length;
      if (total > maxBytes) {
        const err = new Error(`Upload exceeds maximum allowed size (${Math.round(maxBytes / (1024 * 1024))} MB)`);
        err.status = 413;
        err.code = 'payload_too_large';
        reject(err);
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on('end', () => {
      if (total === 0) {
        const err = new Error('Upload body is empty');
        err.status = 400;
        err.code = 'empty_upload';
        reject(err);
        return;
      }
      resolve(Buffer.concat(chunks, total));
    });
    req.on('error', reject);
  });
}

export function sanitizeUploadFilename(rawHeader, mimeType = '') {
  let decoded = '';
  if (typeof rawHeader === 'string' && rawHeader.trim()) {
    try {
      decoded = decodeURIComponent(rawHeader.trim());
    } catch {
      decoded = rawHeader.trim();
    }
  }
  const base = path.posix.basename(decoded.replace(/\\/g, '/'));
  let cleaned = base
    .replace(/[\x00-\x1f<>:"/\\|?*]/g, '_')
    .replace(/^\.+/, '')
    .trim();
  if (!cleaned) {
    const ext = MIME_TO_EXT[String(mimeType || '').split(';')[0].trim().toLowerCase()] || '.bin';
    cleaned = `upload${ext}`;
  }
  if (cleaned.length > 80) {
    const ext = path.extname(cleaned).slice(0, 16);
    const stem = path.basename(cleaned, ext).slice(0, Math.max(1, 80 - ext.length));
    cleaned = `${stem}${ext}`;
  }
  return cleaned;
}

export function extractBearerToken(req, parsedUrl) {
  const authHeader = req.headers.authorization;
  if (typeof authHeader === 'string' && authHeader.startsWith('Bearer ')) {
    return authHeader.slice(7).trim();
  }
  const queryToken = parsedUrl.searchParams.get('token');
  return queryToken ? queryToken.trim() : '';
}
