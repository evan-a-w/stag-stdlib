import { availableParallelism, cpus } from 'node:os'
import { readSync, writeSync, realpathSync } from 'node:fs'
import { MessageChannel, Worker, receiveMessageOnPort } from 'node:worker_threads'

const bytes = s => Buffer.from(s, 'latin1')
const encode = s => Buffer.from(s).toString('latin1')
const decode = s => bytes(s).toString()

function attempt(action) {
  try {
    return { $tag: 'Ok', _0: action() }
  } catch (error) {
    return { $tag: 'Error', _0: Buffer.from(error.code ?? error.message, 'utf8').toString('latin1') }
  }
}

function fromList(xs) {
  const out = []
  let cur = xs
  while (cur.$tag === 'Cons') {
    const [head, tail] = cur._0.$box
    out.push(head)
    cur = tail
  }
  return out
}

function toStagOutcome(outcome) {
  if (outcome.kind === 'exited') return { $tag: 'Exited', _0: BigInt(outcome.code) }
  if (outcome.kind === 'signaled') return { $tag: 'Signaled', _0: BigInt(outcome.signal) }
  return { $tag: 'Timed_out' }
}

const MAX_IPC_FRAME = 256 * 1024 * 1024

export const parallel_cpu_count = () =>
  BigInt(Math.max(1, typeof availableParallelism === 'function' ? availableParallelism() : cpus().length))

export const parallel_pid = () => BigInt(process.pid)
const MAX_PID = 0x7fffffff
export function parallel_pid_alive(pid) {
  const p = Number(pid)
  if (!Number.isSafeInteger(p) || p <= 0 || p > MAX_PID) return false
  try {
    process.kill(p, 0)
    return true
  } catch (err) {
    return Boolean(err && err.code === 'EPERM')
  }
}
export const parallel_monotonic_ns = () => process.hrtime.bigint()
export const parallel_worker_id = id => id

export function parallel_env(name) {
  if (!name || name.includes('\0') || name.includes('=')) return { $tag: 'None' }
  const key = decode(name)
  if (!Object.hasOwn(process.env, key)) return { $tag: 'None' }
  const v = process.env[key]
  if (v === undefined) return { $tag: 'None' }
  return { $tag: 'Some', _0: encode(v) }
}

export const parallel_write_stderr = data => attempt(() => { process.stderr.write(bytes(data)) })

function collectStackFlags() {
  const flags = []
  for (let i = 0; i < process.execArgv.length; i++) {
    const arg = process.execArgv[i]
    if (arg.startsWith('--stack-size=')) {
      flags.push(arg)
    } else if (arg === '--stack-size' && i + 1 < process.execArgv.length) {
      flags.push(arg, process.execArgv[++i])
    }
  }
  return flags
}

export function parallel_worker_argv() {
  return attempt(() => {
    const script = realpathSync.native(process.argv[1])
    const argv = [process.execPath, ...collectStackFlags(), script].map(encode)
    return { $buf: argv, $len: argv.length }
  })
}

function bufReserve(b, extra) {
  const needed = b.len + extra
  if (needed <= b.data.length) return
  let cap = b.data.length || 64
  while (cap < needed) cap *= 2
  const grown = Buffer.allocUnsafe(cap)
  if (b.len > 0) b.data.copy(grown, 0, 0, b.len)
  b.data = grown
}

export function parallel_buf_create(initialCap) {
  const cap = Math.max(64, Number(initialCap))
  return { data: Buffer.allocUnsafe(cap), len: 0 }
}

export function parallel_buf_free(b) { b.len = 0 }
export function parallel_buf_clear(b) { b.len = 0 }
export function parallel_buf_len(b) { return BigInt(b.len) }

export function parallel_buf_write_u8(b, v) {
  bufReserve(b, 1)
  b.data[b.len++] = Number(v & 0xffn)
}

export function parallel_buf_write_u16le(b, v) {
  bufReserve(b, 2)
  b.data.writeUInt16LE(Number(v & 0xffffn), b.len)
  b.len += 2
}

export function parallel_buf_write_u32le(b, v) {
  bufReserve(b, 4)
  b.data.writeUInt32LE(Number(v & 0xffffffffn), b.len)
  b.len += 4
}

export function parallel_buf_write_i64le(b, v) {
  bufReserve(b, 8)
  b.data.writeBigInt64LE(BigInt.asIntN(64, v), b.len)
  b.len += 8
}

export function parallel_buf_write_uvarint(b, v) {
  bufReserve(b, 10)
  let u = BigInt.asUintN(64, v)
  while (u >= 128n) {
    b.data[b.len++] = Number((u & 0x7fn) | 0x80n)
    u >>= 7n
  }
  b.data[b.len++] = Number(u)
}

export function parallel_buf_write_svarint(b, v) {
  const s = BigInt.asIntN(64, v)
  const u = BigInt.asUintN(64, (s << 1n) ^ (s >> 63n))
  parallel_buf_write_uvarint(b, u)
}

export function parallel_buf_write_bytes(b, s) {
  const n = s.length
  if (n === 0) return
  bufReserve(b, n)
  b.data.write(s, b.len, n, 'latin1')
  b.len += n
}

export function parallel_buf_read_u8(b, pos) { return BigInt(b.data[Number(pos)]) }
export function parallel_buf_read_u16le(b, pos) { return BigInt(b.data.readUInt16LE(Number(pos))) }
export function parallel_buf_read_u32le(b, pos) { return BigInt(b.data.readUInt32LE(Number(pos))) }
export function parallel_buf_read_i64le(b, pos) { return b.data.readBigInt64LE(Number(pos)) }

export function parallel_buf_read_bytes(b, pos, len) {
  const p = Number(pos)
  const n = Number(len)
  if (n <= 0) return ''
  return b.data.toString('latin1', p, p + n)
}

export function parallel_buf_to_string(b) {
  if (b.len === 0) return ''
  return b.data.toString('latin1', 0, b.len)
}

export function parallel_buf_set_string(b, s) {
  b.len = 0
  const n = s.length
  if (n === 0) return
  bufReserve(b, n)
  b.data.write(s, 0, n, 'latin1')
  b.len = n
}

const COORDINATOR_CODE = `
'use strict';
const loadBuiltin = m => (typeof require === 'function' ? require(m) : process.getBuiltinModule(m));
const { workerData } = loadBuiltin('node:worker_threads');
const { spawn } = loadBuiltin('node:child_process');
const { writeFileSync } = loadBuiltin('node:fs');
const { constants } = loadBuiltin('node:os');

const { port, sab } = workerData;
const ctrl = new Int32Array(sab);
const MAX_FRAME = ${MAX_IPC_FRAME};
const MAX_TIMEOUT_MS = 0x7fffffff;

const workers = new Map();
const workerWaiters = [];
let pendingOps = 0;
let hbTimer = null;

function stopHeartbeat() {
  if (hbTimer) { clearInterval(hbTimer); hbTimer = null; }
}

function beginOp() {
  pendingOps++;
  if (!hbTimer) {
    hbTimer = setInterval(() => { Atomics.add(ctrl, 3, 1); }, 500);
    hbTimer.unref();
  }
}

function reply(msg) {
  if (pendingOps > 0) pendingOps--;
  if (pendingOps === 0) stopHeartbeat();
  Atomics.add(ctrl, 3, 1);
  port.postMessage(msg);
  Atomics.add(ctrl, 0, 1);
  Atomics.notify(ctrl, 0, 1);
}

function safeKillWorker(entry) {
  if (!entry || !entry.child) return;
  try { entry.child.stdio[3]?.destroy(); } catch {}
  try { entry.child.stdio[4]?.destroy(); } catch {}
  if (entry.outcome === null && entry.child.exitCode === null && entry.child.signalCode === null) {
    try { entry.child.kill('SIGKILL'); } catch {}
  }
}

let shuttingDown = false;

function killAllLiveWorkersSync() {
  stopHeartbeat();
  for (const w of workerWaiters.splice(0)) {
    w.done = true;
    if (w.timer) w.timer.cancel();
  }
  for (const entry of workers.values()) {
    safeKillWorker(entry);
  }
  workers.clear();
}

function fatalShutdown(err) {
  if (shuttingDown) return;
  shuttingDown = true;
  stopHeartbeat();
  for (const w of workerWaiters.splice(0)) {
    w.done = true;
    if (w.timer) w.timer.cancel();
  }
  const live = [];
  for (const entry of workers.values()) {
    if (entry && entry.outcome === null && entry.child &&
        entry.child.exitCode === null && entry.child.signalCode === null) {
      live.push(entry);
      safeKillWorker(entry);
    } else {
      safeKillWorker(entry);
    }
  }
  let finished = false;
  const done = () => {
    if (finished) return;
    finished = true;
    workers.clear();
    if (err !== null) {
      try {
        port.postMessage({ ok: false, error: (err && (err.code || err.message)) || String(err) });
      } catch {}
    }
    Atomics.store(ctrl, 1, 1);
    Atomics.add(ctrl, 0, 1);
    Atomics.notify(ctrl, 0, 1);
    Atomics.notify(ctrl, 1, 1);
    Atomics.notify(ctrl, 2, 1);
    try { port.close(); } catch {}
    process.exit(1);
  };
  if (live.length === 0) {
    done();
    return;
  }
  let remaining = live.length;
  const reapTimer = setTimeout(done, 250);
  const onReaped = () => {
    if (--remaining <= 0) {
      clearTimeout(reapTimer);
      done();
    }
  };
  for (const entry of live) {
    if (entry.outcome !== null || entry.child.exitCode !== null || entry.child.signalCode !== null) {
      onReaped();
    } else {
      entry.child.once('exit', onReaped);
    }
  }
}

process.on('uncaughtException', err => {
  fatalShutdown(err);
});

process.on('unhandledRejection', err => {
  fatalShutdown(err);
});

process.on('exit', () => {
  killAllLiveWorkersSync();
  Atomics.store(ctrl, 1, 1);
  Atomics.add(ctrl, 0, 1);
  Atomics.notify(ctrl, 0, 1);
  Atomics.notify(ctrl, 1, 1);
  Atomics.notify(ctrl, 2, 1);
});

function armDeadlineTimer(totalMs, onExpire) {
  let timer = null;
  let cancelled = false;
  const deadlineNs = process.hrtime.bigint() + BigInt(Math.trunc(totalMs)) * 1_000_000n;
  function schedule(initial) {
    if (cancelled) return;
    const remNs = deadlineNs - process.hrtime.bigint();
    if (remNs <= 0n) {
      if (initial) {
        timer = setTimeout(() => {
          timer = null;
          if (!cancelled) onExpire();
        }, 0);
      } else {
        timer = null;
        onExpire();
      }
      return;
    }
    const remMs = Number((remNs + 999_999n) / 1_000_000n);
    const step = remMs > MAX_TIMEOUT_MS ? MAX_TIMEOUT_MS : remMs;
    timer = setTimeout(() => schedule(false), step);
  }
  schedule(true);
  return {
    cancel() {
      cancelled = true;
      if (timer) { clearTimeout(timer); timer = null; }
    }
  };
}

function makeOutcome(code, signal) {
  if (code !== null) return { kind: 'exited', code };
  const sig = constants.signals[signal];
  return { kind: 'signaled', signal: sig !== undefined ? sig : 9 };
}

function tryDeliverWorker(ids) {
  for (const id of ids) {
    const w = workers.get(id);
    if (!w) return { ok: false, error: 'EINVAL' };
    if (w.rxError) return { ok: false, error: w.rxError };
  }
  for (const id of ids) {
    const w = workers.get(id);
    if (w.rxFrames.length > 0) {
      const payload = w.rxFrames.shift();
      return { ok: true, found: true, id, kind: 'msg', payload };
    }
  }
  for (const id of ids) {
    const w = workers.get(id);
    if (w.eof && w.outcome !== null) {
      return { ok: true, found: true, id, kind: 'exit', outcome: w.outcome };
    }
  }
  return null;
}

function notifyWorkerWaiters() {
  for (let i = workerWaiters.length - 1; i >= 0; i--) {
    const w = workerWaiters[i];
    if (w.done) continue;
    const res = tryDeliverWorker(w.ids);
    if (res !== null) {
      w.finish(res);
      return;
    }
  }
}

// O(N) incremental frame parser: validates 4-byte length header BEFORE allocating bodyBuf.
function feedChunk(w, chunk) {
  let off = 0;
  while (off < chunk.length && !w.rxError) {
    if (w.bodyBuf === null) {
      const need = 4 - w.hdrLen;
      const take = Math.min(need, chunk.length - off);
      chunk.copy(w.hdrBuf, w.hdrLen, off, off + take);
      w.hdrLen += take;
      off += take;
      if (w.hdrLen === 4) {
        const frameLen = w.hdrBuf.readUInt32LE(0);
        w.hdrLen = 0;
        if (frameLen > MAX_FRAME) {
          w.rxError = 'EMSGSIZE';
          try { w.child.stdio[4].destroy(); } catch {}
          return;
        }
        if (frameLen === 0) {
          w.rxFrames.push(new Uint8Array(0));
        } else {
          w.bodyBuf = Buffer.allocUnsafe(frameLen);
          w.bodyExpected = frameLen;
          w.bodyLen = 0;
        }
      }
    } else {
      const need = w.bodyExpected - w.bodyLen;
      const take = Math.min(need, chunk.length - off);
      chunk.copy(w.bodyBuf, w.bodyLen, off, off + take);
      w.bodyLen += take;
      off += take;
      if (w.bodyLen === w.bodyExpected) {
        w.rxFrames.push(new Uint8Array(w.bodyBuf.buffer, w.bodyBuf.byteOffset, w.bodyExpected));
        w.bodyBuf = null;
        w.bodyExpected = 0;
        w.bodyLen = 0;
      }
    }
  }
}

function handleSpawnWorker(cmd) {
  const env = Object.assign({}, process.env);
  for (const [k, v] of cmd.extraEnv) {
    env[k] = v;
  }
  let child;
  try {
    child = spawn(cmd.argv[0], cmd.argv.slice(1), {
      stdio: ['inherit', 'inherit', 'inherit', 'pipe', 'pipe'],
      env,
    });
  } catch (err) {
    reply({ ok: false, error: (err && (err.code || err.message)) || String(err) });
    return;
  }
  const id = cmd.id;
  const entry = {
    id,
    child,
    spawned: false,
    lastSignalError: null,
    hdrBuf: Buffer.allocUnsafe(4),
    hdrLen: 0,
    bodyBuf: null,
    bodyExpected: 0,
    bodyLen: 0,
    rxFrames: [],
    rxError: null,
    eof: false,
    outcome: null,
    writeBroken: false,
    exitCallbacks: [],
  };
  workers.set(id, entry);
  if (child.stdio[3]) {
    child.stdio[3].on('error', () => { entry.writeBroken = true; });
    child.stdio[3].on('close', () => { entry.writeBroken = true; });
  }
  if (child.stdio[4]) {
    child.stdio[4].on('data', chunk => {
      if (!entry.rxError) feedChunk(entry, chunk);
      notifyWorkerWaiters();
    });
    child.stdio[4].on('error', () => { entry.eof = true; notifyWorkerWaiters(); });
    child.stdio[4].on('end', () => { entry.eof = true; notifyWorkerWaiters(); });
    child.stdio[4].on('close', () => { entry.eof = true; notifyWorkerWaiters(); });
  }
  child.once('exit', (code, signal) => {
    entry.outcome = makeOutcome(code, signal);
    entry.writeBroken = true;
    const cbs = entry.exitCallbacks.splice(0);
    for (const cb of cbs) cb(entry.outcome);
    notifyWorkerWaiters();
  });
  let settled = false;
  child.on('error', err => {
    if (!entry.spawned) {
      workers.delete(id);
      if (!settled) {
        settled = true;
        reply({ ok: false, error: (err && (err.code || err.message)) || String(err) });
      }
    } else {
      // Post-spawn signal errors (e.g. EPERM from child.kill) must NOT drop
      // ownership of the still-running ChildProcess handle.
      entry.lastSignalError = err;
    }
  });
  child.once('spawn', () => {
    if (settled) {
      safeKillWorker(entry);
      workers.delete(id);
      return;
    }
    entry.spawned = true;
    if (cmd.failAfterSpawn) {
      if (cmd.failPidFile && typeof child.pid === 'number') {
        writeFileSync(cmd.failPidFile, String(child.pid));
      }
      throw new Error('simulated post-spawn failure');
    }
    settled = true;
    reply({ ok: true, id });
  });
}

function handleWorkerSend(cmd) {
  const w = workers.get(cmd.id);
  if (!w) { reply({ ok: false, error: 'EINVAL' }); return; }
  const stream = w.child.stdio[3];
  if (w.writeBroken || w.outcome !== null || !stream || stream.destroyed || stream.writableEnded) {
    reply({ ok: false, error: 'EPIPE' });
    return;
  }
  const payload = Buffer.from(cmd.payload.buffer, cmd.payload.byteOffset, cmd.payload.byteLength);
  if (payload.length > MAX_FRAME) {
    reply({ ok: false, error: 'EMSGSIZE' });
    return;
  }
  const frame = Buffer.allocUnsafe(4 + payload.length);
  frame.writeUInt32LE(payload.length, 0);
  if (payload.length > 0) payload.copy(frame, 4);
  let done = false;
  const finish = res => {
    if (done) return;
    done = true;
    stream.off('drain', onDrain);
    stream.off('error', onFail);
    stream.off('close', onFail);
    reply(res);
  };
  const onDrain = () => finish({ ok: true });
  const onFail = () => finish({ ok: false, error: 'EPIPE' });
  stream.once('error', onFail);
  stream.once('close', onFail);
  let ok = false;
  let wroteCb = false;
  try {
    ok = stream.write(frame, err => {
      wroteCb = true;
      if (err) finish({ ok: false, error: err.code || 'EPIPE' });
      else if (ok) finish({ ok: true });
    });
    if (ok && wroteCb) finish({ ok: true });
    else if (!ok) stream.once('drain', onDrain);
  } catch (err) {
    finish({ ok: false, error: (err && err.code) || 'EPIPE' });
  }
}

function handleWorkerRecvAny(cmd) {
  const { ids, timeoutMs } = cmd;
  if (ids.length === 0) {
    reply({ ok: true, found: false });
    return;
  }
  const immediate = tryDeliverWorker(ids);
  if (immediate !== null) {
    reply(immediate);
    return;
  }
  if (timeoutMs === 0) {
    reply({ ok: true, found: false });
    return;
  }
  const waiter = { ids, timer: null, done: false, finish: null };
  waiter.finish = res => {
    if (waiter.done) return;
    waiter.done = true;
    if (waiter.timer) { waiter.timer.cancel(); waiter.timer = null; }
    const idx = workerWaiters.indexOf(waiter);
    if (idx !== -1) workerWaiters.splice(idx, 1);
    reply(res);
  };
  workerWaiters.push(waiter);
  if (timeoutMs > 0) {
    waiter.timer = armDeadlineTimer(timeoutMs, () => waiter.finish({ ok: true, found: false }));
  }
}

function handleWorkerClose(cmd) {
  const w = workers.get(cmd.id);
  if (!w) { reply({ ok: false, error: 'EINVAL' }); return; }
  const graceMs = typeof cmd.graceMs === 'number' ? cmd.graceMs : 2000;
  const killDelayMs = typeof cmd.killDelayMs === 'number' ? cmd.killDelayMs : 500;
  let replied = false;
  let termTimer = null;
  let killTimer = null;
  const cleanupTimers = () => {
    if (termTimer) { clearTimeout(termTimer); termTimer = null; }
    if (killTimer) { clearTimeout(killTimer); killTimer = null; }
  };
  const finishOk = outcome => {
    if (replied) return;
    replied = true;
    cleanupTimers();
    workers.delete(cmd.id);
    reply({ ok: true, outcome });
  };
  if (w.outcome !== null) {
    finishOk(w.outcome);
    return;
  }
  try { w.child.stdio[3]?.end(); } catch {}
  const onExit = outcome => finishOk(outcome);
  w.exitCallbacks.push(onExit);
  const finishErr = err => {
    if (replied) return;
    replied = true;
    cleanupTimers();
    const idx = w.exitCallbacks.indexOf(onExit);
    if (idx !== -1) w.exitCallbacks.splice(idx, 1);
    // Retain worker ownership in [workers] until the ChildProcess actually exits.
    reply({ ok: false, error: (err && (err.code || err.message)) || 'kill failed' });
  };
  termTimer = setTimeout(() => {
    if (replied || w.outcome !== null) return;
    if (w.child.exitCode === null && w.child.signalCode === null) {
      try { w.child.kill('SIGTERM'); } catch {}
    }
    killTimer = setTimeout(() => {
      if (replied || w.outcome !== null) return;
      try { w.child.stdio[3]?.destroy(); } catch {}
      try { w.child.stdio[4]?.destroy(); } catch {}
      if (w.child.exitCode === null && w.child.signalCode === null) {
        w.lastSignalError = null;
        let ok = false;
        try {
          ok = w.child.kill('SIGKILL');
        } catch (err) {
          w.lastSignalError = err;
          ok = false;
        }
        if (!ok && w.outcome === null && w.child.exitCode === null && w.child.signalCode === null) {
          const err = w.lastSignalError;
          if (!err || err.code !== 'ESRCH') {
            finishErr(err);
          }
        }
      }
    }, killDelayMs);
  }, graceMs);
}

function handleTestFailNextKillEperm(cmd) {
  const w = workers.get(cmd.id);
  if (!w) { reply({ ok: false, error: 'EINVAL' }); return; }
  const origKill = w.child.kill.bind(w.child);
  w.child.kill = sig => {
    if (sig === 'SIGKILL') {
      w.child.kill = origKill;
      const err = Object.assign(new Error('EPERM'), { code: 'EPERM' });
      w.child.emit('error', err);
      return false;
    }
    return false;
  };
  reply({ ok: true });
}

port.on('message', cmd => {
  if (cmd.op === 'abort') {
    fatalShutdown(null);
    return;
  }
  beginOp();
  try {
    switch (cmd.op) {
      case 'spawn_worker': handleSpawnWorker(cmd); break;
      case 'worker_send': handleWorkerSend(cmd); break;
      case 'worker_recv_any': handleWorkerRecvAny(cmd); break;
      case 'worker_close': handleWorkerClose(cmd); break;
      case '_test_fail_next_kill_eperm': handleTestFailNextKillEperm(cmd); break;
      case 'shutdown':
        for (const w of workerWaiters.splice(0)) {
          w.done = true;
          if (w.timer) w.timer.cancel();
        }
        stopHeartbeat();
        reply({ ok: true });
        port.close();
        break;
      default:
        reply({ ok: false, error: 'Unknown coordinator op' });
    }
  } catch (err) {
    reply({ ok: false, error: (err && (err.code || err.message)) || String(err) });
  }
});

Atomics.store(ctrl, 2, 1);
Atomics.notify(ctrl, 2, 1);
`

let nextWorkerId = 1
let coordinatorGen = 0
let coordinatorState = null
let activeWorkers = 0
const liveWorkerGens = new Map()

// Cooperative/best-effort coordinator teardown: async I/O keeps the coordinator
// responsive in normal operation so `{ op: 'abort' }` can kill and reap live
// ChildProcess handles before exit. Forced `worker.terminate()` after 400ms
// cannot run JS cleanup handlers inside a wedged worker thread.
function resetDeadCoordinator(st) {
  if (!st) return
  if (coordinatorState === st) {
    coordinatorState = null
    activeWorkers = 0
    liveWorkerGens.clear()
  }
  if (Atomics.load(st.ctrl, 1) === 0) {
    try {
      st.port.postMessage({ op: 'abort' })
      Atomics.wait(st.ctrl, 1, 0, 400)
    } catch {}
  }
  try { st.port.close() } catch {}
  try { st.worker.terminate() } catch {}
}

function ensureCoordinator() {
  if (coordinatorState) return coordinatorState
  const sab = new SharedArrayBuffer(16)
  const ctrl = new Int32Array(sab)
  const { port1, port2 } = new MessageChannel()
  const worker = new Worker(COORDINATOR_CODE, {
    eval: true,
    workerData: { port: port2, sab },
    transferList: [port2],
  })
  worker.unref()
  port1.unref()
  const st = { worker, port: port1, ctrl, stopping: false, gen: ++coordinatorGen }
  worker.on('error', () => {
    Atomics.store(ctrl, 1, 1)
    Atomics.add(ctrl, 0, 1)
    Atomics.notify(ctrl, 0, 1)
    Atomics.notify(ctrl, 1, 1)
    Atomics.notify(ctrl, 2, 1)
  })
  worker.on('exit', () => {
    if (!st.stopping) {
      Atomics.store(ctrl, 1, 1)
      Atomics.add(ctrl, 0, 1)
      Atomics.notify(ctrl, 0, 1)
      Atomics.notify(ctrl, 1, 1)
      Atomics.notify(ctrl, 2, 1)
    }
  })
  const startDeadline = process.hrtime.bigint() + 3_000_000_000n
  while (Atomics.load(ctrl, 2) === 0) {
    if (Atomics.load(ctrl, 1) !== 0) break
    const remNs = startDeadline - process.hrtime.bigint()
    if (remNs <= 0n) break
    const waitMs = Number((remNs + 999_999n) / 1_000_000n)
    Atomics.wait(ctrl, 2, 0, Math.min(waitMs, 50))
  }
  if (Atomics.load(ctrl, 2) !== 1 || Atomics.load(ctrl, 1) !== 0) {
    resetDeadCoordinator(st)
    throw Error('Parallel coordinator worker failed to start')
  }
  coordinatorState = st
  return coordinatorState
}

function coordCall(cmd) {
  const st = ensureCoordinator()
  if (Atomics.load(st.ctrl, 1) !== 0) {
    resetDeadCoordinator(st)
    throw Error('Parallel coordinator worker is no longer running')
  }
  const seq = Atomics.load(st.ctrl, 0)
  let lastHb = Atomics.load(st.ctrl, 3)
  let lastHbNs = process.hrtime.bigint()
  st.port.postMessage(cmd)
  while (Atomics.load(st.ctrl, 0) === seq) {
    if (Atomics.load(st.ctrl, 1) !== 0) break
    Atomics.wait(st.ctrl, 0, seq, 1000)
    if (Atomics.load(st.ctrl, 0) !== seq || Atomics.load(st.ctrl, 1) !== 0) break
    const hb = Atomics.load(st.ctrl, 3)
    const now = process.hrtime.bigint()
    if (hb !== lastHb) {
      lastHb = hb
      lastHbNs = now
    } else if (now - lastHbNs > 5_000_000_000n) {
      resetDeadCoordinator(st)
      throw Error('Parallel coordinator worker stopped responding')
    }
  }
  const msg = receiveMessageOnPort(st.port)
  if (Atomics.load(st.ctrl, 1) !== 0) {
    resetDeadCoordinator(st)
    if (msg && msg.message && msg.message.ok === false) throw Error(msg.message.error)
    throw Error('Parallel coordinator worker terminated unexpectedly')
  }
  if (!msg) throw Error('Parallel coordinator channel closed unexpectedly')
  return msg.message
}

function maybeStopCoordinator() {
  if (activeWorkers <= 0 && coordinatorState) {
    activeWorkers = 0
    liveWorkerGens.clear()
    const st = coordinatorState
    st.stopping = true
    try {
      if (Atomics.load(st.ctrl, 1) === 0) {
        const seq = Atomics.load(st.ctrl, 0)
        st.port.postMessage({ op: 'shutdown' })
        Atomics.wait(st.ctrl, 0, seq, 1000)
        receiveMessageOnPort(st.port)
      }
    } catch {}
    try { st.port.close() } catch {}
    st.worker.terminate()
    coordinatorState = null
  }
}

function clampTimeoutMs(timeoutMs) {
  if (timeoutMs < 0n) return -1
  if (timeoutMs === 0n) return 0
  const maxSafe = BigInt(Number.MAX_SAFE_INTEGER)
  return Number(timeoutMs > maxSafe ? maxSafe : timeoutMs)
}

export function parallel_spawn_worker(args, extraEnv) {
  return attempt(() => {
    const rawArgs = args.$buf.slice(0, args.$len)
    if (!rawArgs.length || !rawArgs[0]) throw Error('Expected a non-empty command')
    for (const a of rawArgs) {
      if (a.includes('\0')) throw Error('EINVAL')
    }
    const argv = rawArgs.map(decode)
    const envPairs = fromList(extraEnv).map(([k, v]) => {
      if (!k || k.includes('\0') || k.includes('=') || v.includes('\0')) throw Error('EINVAL')
      return [decode(k), decode(v)]
    })
    const id = nextWorkerId++
    const res = coordCall({ op: 'spawn_worker', id, argv, extraEnv: envPairs })
    if (!res.ok) {
      maybeStopCoordinator()
      throw Error(res.error)
    }
    liveWorkerGens.set(res.id, coordinatorState.gen)
    activeWorkers++
    return BigInt(res.id)
  })
}

export function parallel_worker_send_buf(id, b) {
  return attempt(() => {
    if (!coordinatorState) throw Error('EINVAL')
    if (b.len > MAX_IPC_FRAME) throw Error('EMSGSIZE')
    const view = new Uint8Array(b.data.buffer, b.data.byteOffset, b.len)
    const res = coordCall({ op: 'worker_send', id: Number(id), payload: view })
    if (!res.ok) throw Error(res.error)
  })
}

export function parallel_worker_recv_any_buf(idsBuf, timeoutMs, dstBuf) {
  return attempt(() => {
    if (idsBuf.len % 8 !== 0) throw Error('EINVAL')
    const count = idsBuf.len / 8
    if (count === 0) return { $tag: 'None' }
    const ids = []
    for (let i = 0; i < count; i++) {
      ids.push(Number(idsBuf.data.readBigInt64LE(i * 8)))
    }
    // Check per-worker ownership before messaging the coordinator so a stale handle
    // from a reset/superseded coordinator reports Recv_lost for that specific ID
    // without rejecting healthy siblings from the current coordinator.
    const curGen = coordinatorState ? coordinatorState.gen : -1
    for (const id of ids) {
      if (liveWorkerGens.get(id) !== curGen) {
        liveWorkerGens.delete(id)
        return {
          $tag: 'Some',
          _0: [BigInt(id), { $tag: 'Recv_lost', _0: encode('Worker coordinator reset') }],
        }
      }
    }
    let res
    try {
      res = coordCall({ op: 'worker_recv_any', ids, timeoutMs: clampTimeoutMs(timeoutMs) })
    } catch (error) {
      const afterGen = coordinatorState ? coordinatorState.gen : -1
      if (afterGen !== curGen) {
        return {
          $tag: 'Some',
          _0: [BigInt(ids[0]), { $tag: 'Recv_lost', _0: encode(error.code ?? error.message) }],
        }
      }
      throw error
    }
    if (!res.ok) throw Error(res.error)
    if (!res.found) return { $tag: 'None' }
    const wid = BigInt(res.id)
    if (res.kind === 'msg') {
      dstBuf.len = 0
      const len = res.payload.byteLength
      if (len > 0) {
        bufReserve(dstBuf, len)
        dstBuf.data.set(res.payload, 0)
        dstBuf.len = len
      }
      return { $tag: 'Some', _0: [wid, { $tag: 'Recv_message' }] }
    }
    return { $tag: 'Some', _0: [wid, { $tag: 'Recv_exited', _0: toStagOutcome(res.outcome) }] }
  })
}

function closeWorkerImpl(id, graceMs, killDelayMs) {
  const numId = Number(id)
  if (!coordinatorState || liveWorkerGens.get(numId) !== coordinatorState.gen) {
    return { $tag: 'Ownership_lost', _0: encode('Worker handle belongs to a closed or reset coordinator') }
  }
  try {
    const cmd = graceMs === undefined
      ? { op: 'worker_close', id: numId }
      : { op: 'worker_close', id: numId, graceMs, killDelayMs }
    const res = coordCall(cmd)
    if (!res.ok) {
      if (res.error === 'EINVAL') {
        liveWorkerGens.delete(numId)
        return { $tag: 'Ownership_lost', _0: encode('Unknown or already-closed worker handle') }
      }
      return { $tag: 'Close_failed', _0: encode(res.error) }
    }
    liveWorkerGens.delete(numId)
    activeWorkers--
    maybeStopCoordinator()
    return { $tag: 'Closed', _0: toStagOutcome(res.outcome) }
  } catch (error) {
    const msg = encode(error.code ?? error.message)
    if (!coordinatorState || liveWorkerGens.get(numId) !== coordinatorState.gen) {
      liveWorkerGens.delete(numId)
      return { $tag: 'Ownership_lost', _0: msg }
    }
    return { $tag: 'Close_failed', _0: msg }
  }
}

export function parallel_worker_close(id) {
  return closeWorkerImpl(id, undefined, undefined)
}

export function _testAbortCoordinator() {
  resetDeadCoordinator(coordinatorState)
}

export function _testSpawnWorkerFailAfterSpawn(args, extraEnv, failPidFile) {
  return attempt(() => {
    const argv = args.$buf.slice(0, args.$len).map(decode)
    const envPairs = fromList(extraEnv).map(([k, v]) => [decode(k), decode(v)])
    const id = nextWorkerId++
    const res = coordCall({
      op: 'spawn_worker',
      id,
      argv,
      extraEnv: envPairs,
      failAfterSpawn: true,
      failPidFile,
    })
    if (!res.ok) {
      maybeStopCoordinator()
      throw Error(res.error)
    }
    liveWorkerGens.set(res.id, coordinatorState.gen)
    activeWorkers++
    return BigInt(res.id)
  })
}

export function _testFailNextKillEperm(id) {
  return attempt(() => {
    if (!coordinatorState) throw Error('EINVAL')
    const res = coordCall({ op: '_test_fail_next_kill_eperm', id: Number(id) })
    if (!res.ok) throw Error(res.error)
  })
}

export function _testWorkerCloseWithGrace(id, graceMs, killDelayMs) {
  return closeWorkerImpl(id, graceMs, killDelayMs)
}

export function _testActiveWorkerCount() {
  return activeWorkers
}

const ipcSleepCell = new Int32Array(new SharedArrayBuffer(4))

function readFdExactSync(fd, buf, allowEofAtStart) {
  let off = 0
  while (off < buf.length) {
    try {
      const n = readSync(fd, buf, off, buf.length - off, null)
      if (n === 0) {
        if (off === 0 && allowEofAtStart) return false
        throw Error('ECONNRESET')
      }
      off += n
    } catch (err) {
      if (err.code === 'EINTR') continue
      if (err.code === 'EAGAIN' || err.code === 'EWOULDBLOCK') {
        Atomics.wait(ipcSleepCell, 0, 0, 1)
        continue
      }
      throw err
    }
  }
  return true
}

function writeFdExactSync(fd, buf) {
  let off = 0
  while (off < buf.length) {
    try {
      off += writeSync(fd, buf, off, buf.length - off)
    } catch (err) {
      if (err.code === 'EINTR') continue
      if (err.code === 'EAGAIN' || err.code === 'EWOULDBLOCK') {
        Atomics.wait(ipcSleepCell, 0, 0, 1)
        continue
      }
      throw err
    }
  }
}

export function parallel_worker_ipc_read_buf(dstBuf) {
  return attempt(() => {
    dstBuf.len = 0
    const hdr = Buffer.allocUnsafe(4)
    if (!readFdExactSync(3, hdr, true)) return false
    const len = hdr.readUInt32LE(0)
    if (len > MAX_IPC_FRAME) throw Error('EMSGSIZE')
    if (len === 0) return true
    bufReserve(dstBuf, len)
    readFdExactSync(3, dstBuf.data.subarray(0, len), false)
    dstBuf.len = len
    return true
  })
}

export function parallel_worker_ipc_write_buf(srcBuf) {
  return attempt(() => {
    if (srcBuf.len > MAX_IPC_FRAME) throw Error('EMSGSIZE')
    const hdr = Buffer.allocUnsafe(4)
    hdr.writeUInt32LE(srcBuf.len, 0)
    writeFdExactSync(4, hdr)
    if (srcBuf.len > 0) writeFdExactSync(4, srcBuf.data.subarray(0, srcBuf.len))
  })
}
