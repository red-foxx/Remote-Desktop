import { createServer as createHttpServer } from 'node:http';
import { randomInt, randomUUID } from 'node:crypto';
import { pathToFileURL } from 'node:url';
import { WebSocket, WebSocketServer } from 'ws';

const MAX_MESSAGE_BYTES = 4096;
const SESSION_TTL_MS = 10 * 60 * 1000;
const CONNECT_LIMIT = 5;
const CONNECT_WINDOW_MS = 60 * 1000;
const HOST_REGISTER_LIMIT = 3;
const HOST_REGISTER_WINDOW_MS = 10 * 60 * 1000;
const MAX_ACTIVE_HOSTS = 500;

function send(socket, message) {
  if (socket.readyState === WebSocket.OPEN) {
    socket.send(JSON.stringify(message));
  }
}

function socketAddress(socket) {
  const address = socket._socket?.remoteAddress ?? '';
  return address.startsWith('::ffff:') ? address.slice(7) : address;
}

function validPort(port) {
  return Number.isInteger(port) && port >= 1 && port <= 65535;
}

function validIp(ip) {
  return typeof ip === 'string' &&
    /^(\d{1,3}\.){3}\d{1,3}$/.test(ip) &&
    ip.split('.').every((part) => Number(part) <= 255);
}

export function createSignalingServer({
  host = '0.0.0.0',
  port = Number(process.env.PORT) || 3000,
  sessionTtlMs = SESSION_TTL_MS,
  cleanupIntervalMs = 30_000,
  generatePin = () => String(randomInt(0, 1_000_000)).padStart(6, '0'),
} = {}) {
  const sessions = new Map();
  const connectionAttempts = new Map();
  const httpServer = createHttpServer((request, response) => {
    if (request.method === 'GET' && request.url === '/health') {
      response.writeHead(200, { 'content-type': 'application/json' });
      response.end(JSON.stringify({ ok: true, activeHosts: sessions.size }));
      return;
    }
    response.writeHead(404, { 'content-type': 'application/json' });
    response.end(JSON.stringify({ error: 'not_found' }));
  });
  const webSocketServer = new WebSocketServer({
    noServer: true,
    maxPayload: MAX_MESSAGE_BYTES,
    perMessageDeflate: false,
  });

  function publishSessionList() {
    const sessionsForUi = Array.from(sessions.values(), (session) => ({
      status: session.client ? 'connected' : 'available',
      createdAt: session.createdAt,
      expiresAt: session.expiresAt,
    }));
    const message = { type: 'session_list', sessions: sessionsForUi };
    for (const client of webSocketServer.clients) send(client, message);
  }

  function removeSession(session, reason = 'host_disconnected') {
    if (sessions.get(session.pin) !== session) return;
    sessions.delete(session.pin);
    if (session.pendingClient) {
      send(session.pendingClient.socket, { type: 'error', code: reason });
      session.pendingClient.socket.close(1000, 'Session ended');
    }
    if (session.client) {
      send(session.client, { type: 'session_ended' });
      session.client.close(1000, 'Session ended');
    }
    publishSessionList();
  }

  function isRateLimited(key, limit, windowMs) {
    const now = Date.now();
    const previous = connectionAttempts.get(key);
    if (!previous || now - previous.startedAt >= windowMs) {
      connectionAttempts.set(key, { startedAt: now, count: 1, windowMs });
      return false;
    }
    previous.count += 1;
    return previous.count > limit;
  }

  function expireSessions() {
    const now = Date.now();
    for (const session of sessions.values()) {
      if (session.expiresAt <= now) removeSession(session, 'session_expired');
    }
    for (const [key, attempts] of connectionAttempts) {
      if (now - attempts.startedAt >= attempts.windowMs) connectionAttempts.delete(key);
    }
  }

  const cleanupTimer = setInterval(expireSessions, cleanupIntervalMs);
  cleanupTimer.unref();

  httpServer.on('upgrade', (request, socket, head) => {
    if (request.url !== '/signal') {
      socket.write('HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n');
      socket.destroy();
      return;
    }
    webSocketServer.handleUpgrade(request, socket, head, (webSocket) => {
      webSocketServer.emit('connection', webSocket, request);
    });
  });

  webSocketServer.on('connection', (socket, request) => {
    // Behind Render/Cloudflare the TCP peer is the proxy, so prefer the
    // forwarded client IP headers for the address used in hole punching.
    const forwarded = request?.headers?.['cf-connecting-ip'] ??
                      request?.headers?.['x-forwarded-for'];
    const address = (typeof forwarded === 'string' && forwarded.trim())
        ? forwarded.split(',')[0].trim()
        : socketAddress(socket);
    let ownedSession = null;
    let connectedSession = null;

    socket.on('message', (data, isBinary) => {
      if (isBinary) {
        send(socket, { type: 'error', code: 'text_messages_only' });
        return;
      }

      let message;
      try {
        message = JSON.parse(data.toString());
      } catch {
        send(socket, { type: 'error', code: 'invalid_json' });
        return;
      }
      if (!message || typeof message.type !== 'string') {
        send(socket, { type: 'error', code: 'invalid_message' });
        return;
      }

      if (message.type === 'list_sessions') {
        send(socket, {
          type: 'session_list',
          sessions: Array.from(sessions.values(), (session) => ({
            status: session.client ? 'connected' : 'available',
            createdAt: session.createdAt,
            expiresAt: session.expiresAt,
          })),
        });
        return;
      }

      if (message.type === 'register_host') {
        if (ownedSession || connectedSession || !validPort(message.udpPort)) {
          send(socket, { type: 'error', code: 'invalid_host_registration' });
          return;
        }
        if (sessions.size >= MAX_ACTIVE_HOSTS ||
            isRateLimited(`host:${address}`, HOST_REGISTER_LIMIT, HOST_REGISTER_WINDOW_MS)) {
          send(socket, { type: 'error', code: 'host_registration_limited' });
          return;
        }
        let pin;
        for (let attempt = 0; attempt < 20; attempt += 1) {
          const candidate = generatePin();
          if (/^\d{6}$/.test(candidate) && !sessions.has(candidate)) {
            pin = candidate;
            break;
          }
        }
        if (!pin) {
          send(socket, { type: 'error', code: 'code_generation_failed' });
          return;
        }
        const createdAt = Date.now();
        ownedSession = {
          pin,
          host: socket,
          // Prefer the public IP the app discovered itself; the socket
          // address is unreliable behind Render/Cloudflare proxies.
          hostAddress: validIp(message.publicIp) ? message.publicIp : address,
          hostLocalIp: validIp(message.localIp) ? message.localIp : null,
          hostUdpPort: message.udpPort,
          createdAt,
          expiresAt: createdAt + sessionTtlMs,
          pendingClient: null,
          client: null,
        };
        sessions.set(pin, ownedSession);
        send(socket, { type: 'host_registered', pin, expiresAt: ownedSession.expiresAt });
        publishSessionList();
        return;
      }

      if (message.type === 'connect_client') {
        if (connectedSession || ownedSession || !validPort(message.udpPort)) {
          send(socket, { type: 'error', code: 'invalid_client_request' });
          return;
        }
        if (isRateLimited(`client:${address}`, CONNECT_LIMIT, CONNECT_WINDOW_MS)) {
          send(socket, { type: 'error', code: 'rate_limited' });
          return;
        }
        const session = typeof message.pin === 'string' ? sessions.get(message.pin) : null;
        if (!session || session.expiresAt <= Date.now()) {
          send(socket, { type: 'error', code: 'session_unavailable' });
          return;
        }
        if (session.client || session.pendingClient) {
          send(socket, { type: 'error', code: 'session_busy' });
          return;
        }
        const requestId = randomUUID();
        session.pendingClient = {
          socket,
          address: validIp(message.publicIp) ? message.publicIp : address,
          localIp: validIp(message.localIp) ? message.localIp : null,
          udpPort: message.udpPort,
          requestId,
        };
        connectedSession = session;
        send(socket, { type: 'waiting_for_host' });
        send(session.host, {
          type: 'client_request',
          requestId,
          observedSignalAddress: session.pendingClient.address,
          localAddress: session.pendingClient.localIp,
          udpPort: message.udpPort,
        });
        return;
      }

      if (message.type === 'approve_client' || message.type === 'reject_client') {
        if (!ownedSession || !ownedSession.pendingClient ||
            message.requestId !== ownedSession.pendingClient.requestId) {
          send(socket, { type: 'error', code: 'request_not_found' });
          return;
        }
        const pending = ownedSession.pendingClient;
        ownedSession.pendingClient = null;
        if (message.type === 'reject_client') {
          send(pending.socket, { type: 'request_rejected' });
          pending.socket.close(1000, 'Host rejected request');
          connectedSession = null;
          return;
        }
        if (ownedSession.expiresAt <= Date.now()) {
          send(pending.socket, { type: 'error', code: 'session_expired' });
          pending.socket.close(1000, 'Session expired');
          connectedSession = null;
          removeSession(ownedSession, 'session_expired');
          return;
        }
        ownedSession.client = pending.socket;
        send(pending.socket, {
          type: 'host_details',
          observedSignalAddress: ownedSession.hostAddress,
          localAddress: ownedSession.hostLocalIp,
          udpPort: ownedSession.hostUdpPort,
        });
        send(socket, {
          type: 'client_connected',
          observedSignalAddress: pending.address,
          localAddress: pending.localIp,
          udpPort: pending.udpPort,
        });
        publishSessionList();
        return;
      }

      if (message.type === 'end_session' && ownedSession) {
        removeSession(ownedSession, 'host_ended_session');
        ownedSession = null;
        return;
      }

      send(socket, { type: 'error', code: 'unsupported_message' });
    });

    socket.on('close', () => {
      if (ownedSession) removeSession(ownedSession);
      if (!connectedSession) return;
      if (connectedSession.pendingClient?.socket === socket) {
        connectedSession.pendingClient = null;
        send(connectedSession.host, { type: 'client_request_cancelled' });
      }
      if (connectedSession.client === socket) {
        connectedSession.client = null;
        send(connectedSession.host, { type: 'client_disconnected' });
        publishSessionList();
      }
    });
  });

  return {
    httpServer,
    webSocketServer,
    async listen() {
      await new Promise((resolve, reject) => {
        httpServer.once('error', reject);
        httpServer.listen(port, host, resolve);
      });
      return httpServer.address();
    },
    async close() {
      clearInterval(cleanupTimer);
      for (const session of sessions.values()) removeSession(session, 'server_shutdown');
      for (const socket of webSocketServer.clients) socket.close(1001, 'Server shutting down');
      await new Promise((resolve) => webSocketServer.close(resolve));
      if (httpServer.listening) {
        await new Promise((resolve) => httpServer.close(resolve));
      }
    },
  };
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const server = createSignalingServer();
  server.listen().then((address) => {
    console.log(`Signaling server listening on ${address.address}:${address.port}`);
  }).catch((error) => {
    console.error('Could not start signaling server:', error);
    process.exitCode = 1;
  });

  for (const signal of ['SIGINT', 'SIGTERM']) {
    process.on(signal, () => server.close().finally(() => process.exit(0)));
  }
}