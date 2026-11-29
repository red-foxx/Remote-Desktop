// Temporary smoke test: spawn host + client instances of RemoteDesktopCLI.exe
// against a locally running signaling server and verify IP exchange + P2P KCP.
import { spawn } from 'node:child_process';

const EXE = 'C:/Users/israf/Desktop/RemoteDesktopCLI/build/bin/RemoteDesktopCLI.exe';
const env = { ...process.env, REMOTE_DESKTOP_API_URL: 'http://localhost:3000' };

const state = { pin: null, hostDone: false, clientDone: false };
let client = null;

function runInstance(label, handlers) {
  const proc = spawn(EXE, [], { env, stdio: ['pipe', 'pipe', 'inherit'] });
  let buffer = '';
  const fired = new Set();
  proc.stdout.on('data', (chunk) => {
    buffer += chunk.toString();
    process.stdout.write(`[${label}] ${chunk}`);
    for (const [marker, fn, once] of handlers) {
      if (buffer.includes(marker) && (!once || !fired.has(marker))) {
        if (once) fired.add(marker);
        fn(proc, buffer);
      }
    }
  });
  proc.on('exit', (code) => console.log(`[${label}] exited with code ${code}`));
  return proc;
}

function checkDone() {
  if (state.hostDone && state.clientDone) {
    console.log('\n>>> SMOKE TEST PASSED: signaling + P2P KCP tunnel verified <<<');
    setTimeout(() => process.exit(0), 500);
  }
}

const host = runInstance('HOST', [
  ['Enter your choice:', (p) => p.stdin.write('1\n'), true],
  ['Approve this connection?', (p) => p.stdin.write('y\n'), true],
  ['session code:', (p, buf) => {
    const m = buf.match(/session code:\s+(\d{6})/);
    if (m && !state.pin) {
      state.pin = m[1];
      console.log(`\n>>> Captured PIN: ${state.pin}, starting client...\n`);
      startClient(state.pin);
    }
  }, true],
  ['P2P tunnel test PASSED', () => { state.hostDone = true; checkDone(); }, true],
]);

function startClient(pin) {
  client = runInstance('CLIENT', [
    ['Enter your choice:', (p) => p.stdin.write('2\n'), true],
    ['six-digit session code:', (p) => p.stdin.write(pin + '\n'), true],
    ['Received from Host:', () => { state.clientDone = true; checkDone(); }, true],
  ]);
}

setTimeout(() => {
  console.log('\n>>> SMOKE TEST TIMED OUT <<<');
  process.exit(1);
}, 90000);
