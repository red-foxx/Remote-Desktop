// Verifies whether the deployed signaling server uses app-reported publicIp.
// Simulates host + client over WebSocket and prints observedSignalAddress.
import WebSocket from 'ws';

const URL = process.argv[2] || 'wss://remote-desktop-26rn.onrender.com/signal';
const HOST_IP = '1.2.3.4';
const CLIENT_IP = '5.6.7.8';

function connect() {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(URL);
    ws.on('open', () => resolve(ws));
    ws.on('error', reject);
  });
}
const send = (ws, obj) => ws.send(JSON.stringify(obj));
const once = (ws, type) => new Promise((res, rej) => {
  const h = (data) => {
    const m = JSON.parse(data.toString());
    if (m.type === type) { ws.off('message', h); res(m); }
    else if (m.type === 'error') { ws.off('message', h); rej(new Error(m.code)); }
  };
  ws.on('message', h);
});

const host = await connect();
const hostReg = once(host, 'host_registered');
send(host, { type: 'register_host', udpPort: 1111, publicIp: HOST_IP });
const { pin } = await hostReg;
console.log('PIN:', pin);

const client = await connect();
const clientWait = once(client, 'waiting_for_host');
const hostReqP = once(host, 'client_request');
send(client, { type: 'connect_client', pin, udpPort: 2222, publicIp: CLIENT_IP });
await clientWait;
const req = await hostReqP;
console.log('client_request observedSignalAddress:', req.observedSignalAddress,
            '(expected', CLIENT_IP + ' if new code deployed)');

const clientDetailsP = once(client, 'host_details');
send(host, { type: 'approve_client', requestId: req.requestId });
const details = await clientDetailsP;
console.log('host_details observedSignalAddress:', details.observedSignalAddress,
            '(expected', HOST_IP + ' if new code deployed)');

host.close(); client.close();
process.exit(0);
