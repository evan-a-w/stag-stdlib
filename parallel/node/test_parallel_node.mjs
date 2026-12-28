import assert from 'node:assert/strict'
import { spawnSync } from 'node:child_process'
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync, writeSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { fileURLToPath } from 'node:url'
import * as P from './parallel_node.mjs'

const arr = xs => ({ $buf: xs, $len: xs.length })
const list = xs => xs.reduceRight((tail, head) => ({ $tag: 'Cons', _0: { $box: [head, tail] } }), { $tag: 'Nil' })
const ok = r => {
  if (r.$tag !== 'Ok') assert.fail(`expected Ok, got ${r.$tag}: ${r._0}`)
  return r._0
}
const closed = r => {
  if (r.$tag !== 'Closed') assert.fail(`expected Closed, got ${r.$tag}: ${r._0}`)
  return r._0
}

if (process.env.STAG_TEST_WORKER === '1') {
  if (process.env.STAG_TEST_PID_FILE) {
    writeFileSync(process.env.STAG_TEST_PID_FILE, String(process.pid))
  }
  if (process.env.STAG_TEST_IMMEDIATE_EXIT === '1') {
    process.exit(0)
  }
  const buf = P.parallel_buf_create(4096n)
  for (;;) {
    const hasMsg = ok(P.parallel_worker_ipc_read_buf(buf))
    if (!hasMsg) break
    const s = P.parallel_buf_to_string(buf)
    if (s === 'CRASH7') process.exit(7)
    if (s === 'KILLME') process.kill(process.pid, 'SIGKILL')
    if (s === 'BIG_HDR') {
      const hdr = Buffer.allocUnsafe(4)
      hdr.writeUInt32LE(0x20000000, 0)
      writeSync(4, hdr, 0, 4)
      process.exit(0)
    }
    if (s === 'ENV') {
      P.parallel_buf_set_string(buf, process.env.STAG_EXTRA_TEST_VAR ?? '')
    }
    ok(P.parallel_worker_ipc_write_buf(buf))
  }
  process.exit(0)
}

const selfPath = fileURLToPath(import.meta.url)

// 1. Basic OS queries
assert.ok(P.parallel_cpu_count() >= 1n)
assert.equal(P.parallel_pid(), BigInt(process.pid))
const t0 = P.parallel_monotonic_ns()
const t1 = P.parallel_monotonic_ns()
assert.ok(t1 >= t0)
assert.equal(P.parallel_env('PATH').$tag, 'Some')
assert.equal(P.parallel_env('STAG_DEFINITELY_UNSET_XYZ_999').$tag, 'None')
const wav = ok(P.parallel_worker_argv())
assert.ok(wav.$len >= 2)

// 2. Buffer primitives
{
  const b = P.parallel_buf_create(8n)
  assert.equal(P.parallel_buf_len(b), 0n)
  P.parallel_buf_write_u8(b, 0xabn)
  P.parallel_buf_write_u16le(b, 0x1234n)
  P.parallel_buf_write_u32le(b, 0xdeadbeefn)
  P.parallel_buf_write_i64le(b, -987654321012345n)
  P.parallel_buf_write_uvarint(b, 300n)
  P.parallel_buf_write_svarint(b, -12345n)
  P.parallel_buf_write_bytes(b, 'hello!')
  assert.equal(P.parallel_buf_read_u8(b, 0n), 0xabn)
  assert.equal(P.parallel_buf_read_u16le(b, 1n), 0x1234n)
  assert.equal(P.parallel_buf_read_u32le(b, 3n), 0xdeadbeefn)
  assert.equal(P.parallel_buf_read_i64le(b, 7n), -987654321012345n)
  assert.equal(P.parallel_buf_read_u8(b, 15n), 0xacn)
  assert.equal(P.parallel_buf_read_u8(b, 16n), 0x02n)
  assert.equal(P.parallel_buf_read_bytes(b, 20n, 6n), 'hello!')
  P.parallel_buf_set_string(b, 'xyz')
  assert.equal(P.parallel_buf_to_string(b), 'xyz')
  P.parallel_buf_clear(b)
  assert.equal(P.parallel_buf_len(b), 0n)
  P.parallel_buf_free(b)
}

// 3. Missing binary fails cleanly
{
  const r = P.parallel_spawn_worker(arr(['/no/such/binary/parallel-node-xyz']), list([]))
  assert.equal(r.$tag, 'Error')
}

const spawnSelf = extraVal => {
  const envs = [['STAG_TEST_WORKER', '1']]
  if (extraVal !== undefined) envs.push(['STAG_EXTRA_TEST_VAR', extraVal])
  return ok(P.parallel_spawn_worker(arr([process.execPath, selfPath]), list(envs)))
}

// 4. Spawn 2 workers, test extra env, empty frame, concurrent 1.5 MiB payloads, and 200 warm round-trips
const w1 = spawnSelf('env_one')
const w2 = spawnSelf('env_two')
const tx = P.parallel_buf_create(4096n)
const rx = P.parallel_buf_create(4096n)
const ids = P.parallel_buf_create(64n)

P.parallel_buf_set_string(tx, 'ENV')
ok(P.parallel_worker_send_buf(w1, tx))
P.parallel_buf_clear(ids)
P.parallel_buf_write_i64le(ids, P.parallel_worker_id(w1))
const envRes = ok(P.parallel_worker_recv_any_buf(ids, 5000n, rx))
assert.equal(envRes.$tag, 'Some')
assert.equal(envRes._0[0], w1)
assert.equal(envRes._0[1].$tag, 'Recv_message')
assert.equal(P.parallel_buf_to_string(rx), 'env_one')

// Empty frame
P.parallel_buf_clear(tx)
ok(P.parallel_worker_send_buf(w2, tx))
P.parallel_buf_clear(ids)
P.parallel_buf_write_i64le(ids, P.parallel_worker_id(w2))
const emptyRes = ok(P.parallel_worker_recv_any_buf(ids, 5000n, rx))
assert.equal(emptyRes.$tag, 'Some')
assert.equal(emptyRes._0[0], w2)
assert.equal(emptyRes._0[1].$tag, 'Recv_message')
assert.equal(P.parallel_buf_len(rx), 0n)

// Concurrent 1.5 MiB payloads across both workers
const big1 = 'A'.repeat(500_000) + 'B'.repeat(500_000) + 'C'.repeat(500_000)
const big2 = 'X'.repeat(500_000) + 'Y'.repeat(500_000) + 'Z'.repeat(500_000)
P.parallel_buf_set_string(tx, big1)
ok(P.parallel_worker_send_buf(w1, tx))
P.parallel_buf_set_string(tx, big2)
ok(P.parallel_worker_send_buf(w2, tx))

let got1 = false, got2 = false
for (let k = 0; k < 2; k++) {
  P.parallel_buf_clear(ids)
  if (!got1) P.parallel_buf_write_i64le(ids, P.parallel_worker_id(w1))
  if (!got2) P.parallel_buf_write_i64le(ids, P.parallel_worker_id(w2))
  const r = ok(P.parallel_worker_recv_any_buf(ids, 10000n, rx))
  assert.equal(r.$tag, 'Some')
  assert.equal(r._0[1].$tag, 'Recv_message')
  if (r._0[0] === w1) {
    assert.equal(P.parallel_buf_to_string(rx), big1)
    got1 = true
  } else {
    assert.equal(r._0[0], w2)
    assert.equal(P.parallel_buf_to_string(rx), big2)
    got2 = true
  }
}

// 200 warm round-trips
P.parallel_buf_clear(ids)
P.parallel_buf_write_i64le(ids, P.parallel_worker_id(w1))
for (let i = 0n; i < 200n; i++) {
  P.parallel_buf_clear(tx)
  P.parallel_buf_write_i64le(tx, i * 7n + 3n)
  ok(P.parallel_worker_send_buf(w1, tx))
  const r = ok(P.parallel_worker_recv_any_buf(ids, 5000n, rx))
  assert.equal(r.$tag, 'Some')
  assert.equal(r._0[1].$tag, 'Recv_message')
  assert.equal(P.parallel_buf_read_i64le(rx, 0n), i * 7n + 3n)
}

// Non-blocking poll returns None when idle
assert.equal(ok(P.parallel_worker_recv_any_buf(ids, 0n, rx)).$tag, 'None')

// Clean close
assert.deepEqual(closed(P.parallel_worker_close(w1)), { $tag: 'Exited', _0: 0n })
assert.deepEqual(closed(P.parallel_worker_close(w2)), { $tag: 'Exited', _0: 0n })

// 5. Crash (exit 7) + send after death fails cleanly
{
  const wc = spawnSelf()
  P.parallel_buf_set_string(tx, 'CRASH7')
  ok(P.parallel_worker_send_buf(wc, tx))
  P.parallel_buf_clear(ids)
  P.parallel_buf_write_i64le(ids, P.parallel_worker_id(wc))
  const r = ok(P.parallel_worker_recv_any_buf(ids, 5000n, rx))
  assert.equal(r.$tag, 'Some')
  assert.equal(r._0[0], wc)
  assert.equal(r._0[1].$tag, 'Recv_exited')
  assert.deepEqual(r._0[1]._0, { $tag: 'Exited', _0: 7n })
  P.parallel_buf_set_string(tx, 'ping')
  assert.equal(P.parallel_worker_send_buf(wc, tx).$tag, 'Error')
  assert.deepEqual(closed(P.parallel_worker_close(wc)), { $tag: 'Exited', _0: 7n })
}

// 6. SIGKILL detection
{
  const wk = spawnSelf()
  P.parallel_buf_set_string(tx, 'KILLME')
  ok(P.parallel_worker_send_buf(wk, tx))
  P.parallel_buf_clear(ids)
  P.parallel_buf_write_i64le(ids, P.parallel_worker_id(wk))
  const r = ok(P.parallel_worker_recv_any_buf(ids, 5000n, rx))
  assert.equal(r.$tag, 'Some')
  assert.equal(r._0[0], wk)
  assert.equal(r._0[1].$tag, 'Recv_exited')
  assert.equal(r._0[1]._0.$tag, 'Signaled')
  const closeOut = closed(P.parallel_worker_close(wk))
  assert.equal(closeOut.$tag, 'Signaled')
}

// 7. Regression [HIGH #1]: Monotonic parent-side IDs across coordinator restart.
// Coordinator is currently stopped (0 active workers). Spawn A, close A, spawn B -> A != B,
// stale handle A fails cleanly while B stays healthy.
{
  const wa = spawnSelf()
  assert.deepEqual(closed(P.parallel_worker_close(wa)), { $tag: 'Exited', _0: 0n })
  const wb = spawnSelf()
  assert.notEqual(P.parallel_worker_id(wa), P.parallel_worker_id(wb))
  P.parallel_buf_set_string(tx, 'stale')
  assert.equal(P.parallel_worker_send_buf(wa, tx).$tag, 'Error')
  assert.equal(P.parallel_worker_close(wa).$tag, 'Ownership_lost')
  P.parallel_buf_clear(ids)
  P.parallel_buf_write_i64le(ids, P.parallel_worker_id(wa))
  const staleRecv = ok(P.parallel_worker_recv_any_buf(ids, 0n, rx))
  assert.equal(staleRecv.$tag, 'Some')
  assert.equal(staleRecv._0[0], wa)
  assert.equal(staleRecv._0[1].$tag, 'Recv_lost')
  // B must still work normally (and also test [MEDIUM #4] huge timeout > 2^31-1 ms!)
  P.parallel_buf_set_string(tx, 'alive-b')
  ok(P.parallel_worker_send_buf(wb, tx))
  P.parallel_buf_clear(ids)
  P.parallel_buf_write_i64le(ids, P.parallel_worker_id(wb))
  const rb = ok(P.parallel_worker_recv_any_buf(ids, 1n << 40n, rx))
  assert.equal(rb.$tag, 'Some')
  assert.equal(rb._0[0], wb)
  assert.equal(rb._0[1].$tag, 'Recv_message')
  assert.equal(P.parallel_buf_to_string(rx), 'alive-b')
  assert.deepEqual(closed(P.parallel_worker_close(wb)), { $tag: 'Exited', _0: 0n })
}

// 8. Regression [HIGH #2]: Invalid spawn args (empty, NUL byte) fail immediately without hanging.
{
  assert.equal(P.parallel_spawn_worker(arr([]), list([])).$tag, 'Error')
  assert.equal(P.parallel_spawn_worker(arr([process.execPath, 'bad\0arg']), list([])).$tag, 'Error')
}

// 9. Regression [MEDIUM #2]: Oversized frame length header (> 256 MiB) rejected before allocation.
{
  const wbig = spawnSelf()
  P.parallel_buf_set_string(tx, 'BIG_HDR')
  ok(P.parallel_worker_send_buf(wbig, tx))
  P.parallel_buf_clear(ids)
  P.parallel_buf_write_i64le(ids, P.parallel_worker_id(wbig))
  const res = P.parallel_worker_recv_any_buf(ids, 5000n, rx)
  assert.equal(res.$tag, 'Error')
  assert.equal(res._0, 'EMSGSIZE')
  closed(P.parallel_worker_close(wbig))
}

// 10. Regression [HIGH #2]: Repeated short 0ms & 1ms timeouts on a silent live worker must never hang.
{
  const ws = spawnSelf()
  P.parallel_buf_clear(ids)
  P.parallel_buf_write_i64le(ids, P.parallel_worker_id(ws))
  for (let i = 0; i < 20; i++) {
    assert.equal(ok(P.parallel_worker_recv_any_buf(ids, 0n, rx)).$tag, 'None')
    assert.equal(ok(P.parallel_worker_recv_any_buf(ids, 1n, rx)).$tag, 'None')
  }
  assert.deepEqual(closed(P.parallel_worker_close(ws)), { $tag: 'Exited', _0: 0n })
}

// 11. Regression [HIGH #1]: Pre-handler coordinator boot failure must fail cleanly (not hang forever).
{
  const tmp = mkdtempSync(join(tmpdir(), 'stag-par-boot-'))
  try {
    const failPreload = join(tmp, 'fail_in_worker.cjs')
    writeFileSync(failPreload,
      'const { isMainThread } = require("node:worker_threads");\n' +
      'if (!isMainThread) throw new Error("simulated pre-handler worker boot crash");\n'
    )
    const res = spawnSync(process.execPath, [
      '-r', failPreload, '--input-type=module', '-e',
      `import * as P from ${JSON.stringify(new URL('./parallel_node.mjs', import.meta.url).href)};
       const r = P.parallel_spawn_worker({ $buf: [${JSON.stringify(process.execPath)}, ${JSON.stringify(selfPath)}], $len: 2 }, { $tag: 'Nil' });
       if (r.$tag !== 'Error') { console.error('expected Error, got', r); process.exit(2); }`
    ], { timeout: 10000, encoding: 'utf8' })
    assert.equal(res.status, 0,
      `Expected clean coordinator startup error without hanging: status=${res.status} signal=${res.signal} stderr=${res.stderr}`)
  } finally {
    rmSync(tmp, { recursive: true, force: true })
  }
}

// 12. Regression [HIGH #1]: Coordinator reset after worker exit (before worker_close)
// must NEVER invoke parent process.kill(reapedPid, ...).
{
  const tmp = mkdtempSync(join(tmpdir(), 'stag-par-reap-'))
  try {
    const pidFile = join(tmp, 'exited_worker.pid')
    ok(P.parallel_spawn_worker(
      arr([process.execPath, selfPath]),
      list([['STAG_TEST_WORKER', '1'], ['STAG_TEST_PID_FILE', pidFile], ['STAG_TEST_IMMEDIATE_EXIT', '1']])
    ))
    const waitCell = new Int32Array(new SharedArrayBuffer(4))
    let wpid = 0
    for (let i = 0; i < 200; i++) {
      if (existsSync(pidFile)) {
        const txt = readFileSync(pidFile, 'utf8').trim()
        if (txt) { wpid = Number(txt); break }
      }
      Atomics.wait(waitCell, 0, 0, 10)
    }
    assert.ok(wpid > 0, 'expected exiting worker to write its PID')
    let reaped = false
    for (let i = 0; i < 200; i++) {
      try { process.kill(wpid, 0) } catch (e) { if (e.code === 'ESRCH') { reaped = true; break } }
      Atomics.wait(waitCell, 0, 0, 10)
    }
    assert.ok(reaped, 'expected short worker to be reaped before abort')
    const killCalls = []
    const origKill = process.kill
    process.kill = (...args) => { killCalls.push(args); return origKill.apply(process, args) }
    try {
      P._testAbortCoordinator()
    } finally {
      process.kill = origKill
    }
    assert.equal(killCalls.length, 0, `Expected 0 parent process.kill calls, got ${JSON.stringify(killCalls)}`)
  } finally {
    rmSync(tmp, { recursive: true, force: true })
  }
}

// 13. Regression [HIGH #2]: Failure after spawn before reply ack must kill the spawned
// fixture child (which ignores fd 3 EOF and stays alive) via its ChildProcess handle.
// Coordinator writes child.pid synchronously right after spawn before throwing, so the
// PID file and bounded ESRCH assertions run unconditionally.
{
  const tmp = mkdtempSync(join(tmpdir(), 'stag-par-postspawn-'))
  try {
    const pidFile = join(tmp, 'orphan_worker.pid')
    const killCalls = []
    const origKill = process.kill
    process.kill = (...args) => { killCalls.push(args); return origKill.apply(process, args) }
    let res
    try {
      res = P._testSpawnWorkerFailAfterSpawn(
        arr([process.execPath, '-e', 'setInterval(() => {}, 1000)']),
        list([]),
        pidFile
      )
    } finally {
      process.kill = origKill
    }
    assert.equal(res.$tag, 'Error')
    assert.equal(killCalls.length, 0, `Expected 0 parent process.kill calls, got ${JSON.stringify(killCalls)}`)
    assert.ok(existsSync(pidFile), 'expected coordinator to write spawned worker PID before throwing')
    const wpid = Number(readFileSync(pidFile, 'utf8').trim())
    assert.ok(Number.isInteger(wpid) && wpid > 0, `expected valid positive PID, got ${wpid}`)
    const waitCell = new Int32Array(new SharedArrayBuffer(4))
    let dead = false
    for (let i = 0; i < 200; i++) {
      try { process.kill(wpid, 0) } catch (e) { if (e.code === 'ESRCH') { dead = true; break } }
      Atomics.wait(waitCell, 0, 0, 10)
    }
    assert.ok(dead, `Worker ${wpid} was orphaned after post-spawn coordinator crash`)
  } finally {
    rmSync(tmp, { recursive: true, force: true })
  }
}

// 14. Regression [HIGH #3] & [MEDIUM]: Post-spawn signal error (EPERM from child.kill during
// worker_close) must return a single error without hanging, retain ownership AND accurate
// activeWorker count while EPERM persists across sibling retirement, and drop cleanly to 0
// once the close retry succeeds.
{
  assert.equal(P._testActiveWorkerCount(), 0)
  const wHold = ok(P.parallel_spawn_worker(
    arr([process.execPath, '-e', 'setInterval(() => {}, 1000)']),
    list([])
  ))
  const wSibling = ok(P.parallel_spawn_worker(
    arr([process.execPath, selfPath]),
    list([['STAG_TEST_WORKER', '1']])
  ))
  assert.equal(P._testActiveWorkerCount(), 2)
  ok(P._testFailNextKillEperm(wHold))
  const closeErr = P._testWorkerCloseWithGrace(wHold, 20, 20)
  assert.equal(closeErr.$tag, 'Close_failed')
  assert.equal(closeErr._0, 'EPERM')
  // Live worker must still be counted and owned by coordinator (recv_any returns Ok None, not EINVAL)
  assert.equal(P._testActiveWorkerCount(), 2)
  P.parallel_buf_clear(ids)
  P.parallel_buf_write_i64le(ids, P.parallel_worker_id(wHold))
  assert.equal(ok(P.parallel_worker_recv_any_buf(ids, 0n, rx)).$tag, 'None')
  // Retiring the healthy sibling drops count 2 -> 1 while the EPERM worker remains tracked
  const sibOk = closed(P.parallel_worker_close(wSibling))
  assert.equal(sibOk.$tag, 'Exited')
  assert.equal(P._testActiveWorkerCount(), 1)
  // Subsequent real close retry must kill and reap cleanly, dropping count 1 -> 0
  const closeOk = closed(P._testWorkerCloseWithGrace(wHold, 20, 20))
  assert.equal(closeOk.$tag, 'Signaled')
  assert.equal(P._testActiveWorkerCount(), 0)
}

// 15. Regression [LOW]: parallel_pid_alive rejects pid <= 0 and pid > INT32_MAX
// (preventing 4294967296 from narrowing to pid_t 0 and probing the process group).
{
  assert.equal(P.parallel_pid_alive(0n), false)
  assert.equal(P.parallel_pid_alive(-1n), false)
  assert.equal(P.parallel_pid_alive(1n << 32n), false)
  assert.equal(P.parallel_pid_alive(0x80000000n), false)
  assert.equal(P.parallel_pid_alive(BigInt(process.pid)), true)
}

// 16. Regression [MEDIUM #1]: Stale handles from an aborted/reset coordinator return
// Ownership_lost without touching a newly started coordinator's activeWorker count.
{
  const wOld = spawnSelf()
  assert.equal(P._testActiveWorkerCount(), 1)
  P._testAbortCoordinator()
  assert.equal(P._testActiveWorkerCount(), 0)
  // Closing stale handle when coordinator is down returns Ownership_lost
  assert.equal(P.parallel_worker_close(wOld).$tag, 'Ownership_lost')
  // Spawn a fresh worker on a brand-new coordinator generation
  const wNew = spawnSelf()
  assert.equal(P._testActiveWorkerCount(), 1)
  // Closing stale handle from prior generation must still return Ownership_lost
  // and must NOT decrement activeWorkers of the new generation
  assert.equal(P.parallel_worker_close(wOld).$tag, 'Ownership_lost')
  assert.equal(P._testActiveWorkerCount(), 1)
  P.parallel_buf_set_string(tx, 'after-reset')
  ok(P.parallel_worker_send_buf(wNew, tx))
  P.parallel_buf_clear(ids)
  P.parallel_buf_write_i64le(ids, P.parallel_worker_id(wNew))
  const rn = ok(P.parallel_worker_recv_any_buf(ids, 5000n, rx))
  assert.equal(rn.$tag, 'Some')
  assert.equal(rn._0[0], wNew)
  assert.equal(rn._0[1].$tag, 'Recv_message')
  assert.equal(P.parallel_buf_to_string(rx), 'after-reset')
  assert.deepEqual(closed(P.parallel_worker_close(wNew)), { $tag: 'Exited', _0: 0n })
  assert.equal(P._testActiveWorkerCount(), 0)
}

// 17. Regression [MEDIUM]: worker_recv_any_buf reports per-worker Recv_lost for stale
// handles from an aborted coordinator without rejecting healthy siblings from a new generation.
{
  const wBusy = spawnSelf()
  P.parallel_buf_set_string(tx, 'in-flight-before-abort')
  ok(P.parallel_worker_send_buf(wBusy, tx))
  P._testAbortCoordinator()
  // Polling the lost busy worker reports Recv_lost for wBusy (not EINVAL)
  P.parallel_buf_clear(ids)
  P.parallel_buf_write_i64le(ids, P.parallel_worker_id(wBusy))
  const rLost = ok(P.parallel_worker_recv_any_buf(ids, 5000n, rx))
  assert.equal(rLost.$tag, 'Some')
  assert.equal(rLost._0[0], wBusy)
  assert.equal(rLost._0[1].$tag, 'Recv_lost')
  // Spawn a healthy worker on a fresh coordinator and poll [wBusy, wFresh] together:
  // wBusy reports Recv_lost without rejecting wFresh, then wFresh delivers its reply cleanly.
  const wFresh = spawnSelf()
  P.parallel_buf_set_string(tx, 'fresh-reply')
  ok(P.parallel_worker_send_buf(wFresh, tx))
  P.parallel_buf_clear(ids)
  P.parallel_buf_write_i64le(ids, P.parallel_worker_id(wBusy))
  P.parallel_buf_write_i64le(ids, P.parallel_worker_id(wFresh))
  const rMixed = ok(P.parallel_worker_recv_any_buf(ids, 5000n, rx))
  assert.equal(rMixed.$tag, 'Some')
  assert.equal(rMixed._0[0], wBusy)
  assert.equal(rMixed._0[1].$tag, 'Recv_lost')
  P.parallel_buf_clear(ids)
  P.parallel_buf_write_i64le(ids, P.parallel_worker_id(wFresh))
  const rFresh = ok(P.parallel_worker_recv_any_buf(ids, 5000n, rx))
  assert.equal(rFresh.$tag, 'Some')
  assert.equal(rFresh._0[0], wFresh)
  assert.equal(rFresh._0[1].$tag, 'Recv_message')
  assert.equal(P.parallel_buf_to_string(rx), 'fresh-reply')
  assert.deepEqual(closed(P.parallel_worker_close(wFresh)), { $tag: 'Exited', _0: 0n })
  assert.equal(P._testActiveWorkerCount(), 0)
}
