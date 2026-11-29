import assert from 'node:assert/strict';
import { afterEach, test } from 'node:test';
import { WebSocket } from 'ws';
import { createSignalingServer } from '../index.js';

const servers = [];

async function startServer(options = {}) {
  const server = createSignalingServer({ host: '127.0.0.1', port: 0, ...options });
  servers.push(server);
  const address = await server.listen();
  return { server, url: `ws://127.0.0.1:${address.port}/signal` };
}

function connect(url) {
  return new Promise((resolve, reject) => {
    const socket = new WebSocket(url);
    const messages = [];
    const waiters = [];
    socket.on('message', (data) => {
      const message = JSON.parse(data.toString());
      const waiterIndex = waiters.findIndex((waiter) => waiter.type === message.type);
      if (waiterIndex >= 0) waiters.splice(waiterIndex, 1)[0].resolve(message);
      else messages.push(message);
    });
    socket.once('open', () => resolve({
      socket,
      send: (message) => socket.send(JSON.stringify(message)),
      next: (type, timeoutMs = 1000) => {
        const index = messages.findIndex((message) => message.type === type);
        if (index >= 0) return Promise.resolve(messages.splice(index, 1)[0]);
        return new Promise((waitResolve, waitReject) => {
          const timer = setTimeout(() => {
            const waiterIndex = waiters.findIndex((waiter) => waiter.resolve === wrappedResolve);
            if (waiterIndex >= 0) waiters.splice(waiterIndex, 1);
            waitReject(new Error(`Timed out waiting for ${type}`));
          }, timeoutMs);
          const wrappedResolve = (message) => {
            clearTimeout(timer);
            waitResolve(message);
          };
          waiters.push({ type, resolve: wrappedResolve });
        });
      },
    }));
    socket.once('error', reject);
  });
}

afterEach(async () => {
  await Promise.all(servers.splice(0).map((server) => server.close()));
});

test('host approval gates exchanging peer connection details', async () => {
  const { url } = await startServer({ generatePin: () => '123456' });
  const host = await connect(url);
  host.send({ type: 'register_host', udpPort: 5000 });
  assert.equal((await host.next('host_registered')).pin, '123456');

  const client = await connect(url);
  client.send({ type: 'connect_client', pin: '123456', udpPort: 5001 });
  await client.next('waiting_for_host');
  const request = await host.next('client_request');
  assert.equal(request.udpPort, 5001);

  await assert.rejects(client.next('host_details', 50), /Timed out/);
  host.send({ type: 'approve_client', requestId: request.requestId });
  assert.equal((await client.next('host_details')).udpPort, 5000);
  assert.equal((await host.next('client_connected')).udpPort, 5001);

  host.socket.close();
  client.socket.close();
});

test('expired session codes cannot be joined', async () => {
  const { url } = await startServer({
    sessionTtlMs: 40,
    cleanupIntervalMs: 10,
    generatePin: () => '654321',
  });
  const host = await connect(url);
  host.send({ type: 'register_host', udpPort: 5000 });
  await host.next('host_registered');
  await new Promise((resolve) => setTimeout(resolve, 70));

  const client = await connect(url);
  client.send({ type: 'connect_client', pin: '654321', udpPort: 5001 });
  assert.equal((await client.next('error')).code, 'session_unavailable');
  host.socket.close();
  client.socket.close();
});

test('repeated session-code guesses are rate-limited per source', async () => {
  const { url } = await startServer();
  const client = await connect(url);
  for (let attempt = 0; attempt < 5; attempt += 1) {
    client.send({ type: 'connect_client', pin: '000000', udpPort: 5001 });
    assert.equal((await client.next('error')).code, 'session_unavailable');
  }
  client.send({ type: 'connect_client', pin: '000000', udpPort: 5001 });
  assert.equal((await client.next('error')).code, 'rate_limited');
  client.socket.close();
});

test('health endpoint responds without exposing session codes', async () => {
  const { server } = await startServer();
  const address = server.httpServer.address();
  const response = await fetch(`http://127.0.0.1:${address.port}/health`);
  assert.equal(response.status, 200);
  assert.deepEqual(await response.json(), { ok: true, activeHosts: 0 });
});