import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import {
  existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { isAbsolute, join } from 'node:path';
import { migrateV1 } from '../../dist/migration/index.js';

const exe = process.argv[2];
assert.ok(exe && isAbsolute(exe), 'node cpp/tests/migration.mjs <absolute-executable-path>');
const read = (path) => readFileSync(path, 'utf8');
const sample = (name) => JSON.parse(read(join('examples', name + '.sample.json')));
const intent = sample('intent');
const task = sample('taskseed');
const acceptance = sample('acceptance');
const gate = sample('publishgate-low');
const evidence = sample('evidence');
const publish = {
  ...evidence, stage: 'publish', acceptanceId: acceptance.id, publishGateId: gate.id,
  approvalsSnapshot: gate.approvals, version: 7, updatedAt: '2026-04-01T12:00:00.000Z',
  headCommit: { algorithm: 'git', value: 'abcdef0' }, tools: ['test', { name: 'lint', version: '1.0' }],
};
const graph = [intent, task, acceptance, gate, publish];
const root = mkdtempSync(join(tmpdir(), 'agent-protocols-migration-'));
let passed = 0;

function compare(name, data, { reject = false, ns = 'migration', mode = '' } = {}) {
  const folder = join(root, name);
  mkdirSync(folder);
  const input = mode === 'relative-input' ? 'relative.json' : join(folder, 'v1 input.json');
  if (mode !== 'relative-input' && mode !== 'missing') {
    writeFileSync(input, typeof data === 'string' ? data : JSON.stringify(data));
  }
  const out = (target) => mode === 'relative-output' ? 'relative' : join(folder, target, 'out');
  const ts = out('ts');
  const cpp = out('cpp');
  let previous;
  if (mode === 'stale') {
    const suffix = createHash('sha256').update(input + ns).digest('hex').slice(0, 12);
    previous = cpp + '.tmp-' + suffix;
    mkdirSync(previous, { recursive: true });
    writeFileSync(join(previous, 'keep.txt'), 'unchanged');
  }
  if (mode === 'existing') {
    for (const dir of [ts, cpp]) {
      mkdirSync(dir, { recursive: true });
      writeFileSync(join(dir, 'keep.txt'), 'unchanged');
    }
  }

  // 成否も先に確かめ、同じ誤りを両実装が受理した場合の見逃しを防ぐ。
  let expected;
  let failure;
  try {
    expected = migrateV1(input, ns, ts);
  } catch (error) {
    failure = error;
  }
  assert.equal(Boolean(failure), reject, name + ' (TS): ' + (failure?.message ?? 'accepted'));
  const run = spawnSync(exe, ['migrate-v1', input, '--namespace', ns, '--out', cpp], {
    cwd: folder, encoding: 'utf8', timeout: 15_000, windowsHide: true,
  });
  if (run.error) throw run.error;
  assert.equal(run.status, reject ? 1 : 0, name + ' (C++): ' + run.stderr);
  if (reject) {
    assert.equal(run.stdout, '', name);
    assert.equal(run.stderr.trim(), failure.message, name);
    if (mode === 'existing') {
      assert.deepEqual(readdirSync(cpp), ['keep.txt']);
      assert.equal(read(join(cpp, 'keep.txt')), 'unchanged');
    } else {
      assert.ok(!existsSync(mode === 'relative-output' ? join(folder, cpp) : cpp), name);
    }
  } else {
    assert.equal(run.stderr, '', name);
    assert.deepEqual(readdirSync(cpp).sort(), ['contracts.v2.jsonl', 'id-map.json', 'migration-report.json']);
    // 行とキーの順序、UTF-8、末尾改行も含めてファイルを照合する。
    for (const file of ['contracts.v2.jsonl', 'id-map.json']) {
      assert.equal(read(join(cpp, file)), read(join(ts, file)), name + ' / ' + file);
    }
    const report = JSON.parse(read(join(cpp, 'migration-report.json')));
    assert.deepEqual(JSON.parse(run.stdout), report);
    assert.equal(new Date(report.migratedAt).toISOString(), report.migratedAt);
    assert.deepEqual(report, { ...expected, migratedAt: report.migratedAt }, name);
    if (previous) assert.equal(read(join(previous, 'keep.txt')), 'unchanged');
  }
  passed++;
}

try {
  compare('single', { ...intent, intent: '書誌データを照合する', version: 3 });
  compare('array', graph);
  compare('forward-references', '\uFEFF  ' + [...graph].reverse().map((row) => JSON.stringify(row)).join('\r\n\r\n') + '\r\n');
  compare('pending-gate', [intent, task, acceptance, { ...sample('publishgate-high'), entityId: acceptance.id }]);
  compare('evidence-defaults', [intent, task, {
    ...evidence, model: null, environment: null, tools: null, approvalsSnapshot: null,
  }], { ns: 'a second namespace' });
  compare('states', ['Draft', 'Active', 'Frozen', 'Published', 'Superseded', 'Revoked', 'Archived']
    .map((state, index) => ({ ...intent, state, id: 'IC-00' + index })));
  compare('empty-array', []);
  compare('stale-temporary', intent, { mode: 'stale' });
  for (const [name, data] of [
    ['empty', '\ufeff \n\t'], ['syntax', JSON.stringify(intent) + '\n\n{'],
    ['scalar', 'null'], ['invalid-array', [intent, false]],
    ['unknown-kind', { ...intent, kind: 'Other' }],
    ['v2', { ...intent, schemaVersion: '2.0.0' }],
    ['wrong-id', { ...intent, id: 'TS-001' }], ['state', { ...intent, state: 'active' }],
    ['version', { ...intent, version: 1.5 }], ['timestamp', { ...intent, createdAt: 'not-a-date' }],
    ['empty-capabilities', { ...intent, requestedCapabilities: [] }],
    ['unknown-capability', { ...task, requestedCapabilitiesSnapshot: ['unknown'] }],
    ['invalid-acceptance', { ...acceptance, status: 'ok' }],
    ['invalid-approval', { ...gate, approvals: [null] }],
    ['invalid-role', { ...gate, approvals: [{ ...gate.approvals[0], role: 'owner' }] }],
    ['invalid-hash', [intent, task, { ...evidence, diffHash: '' }]],
    ['duplicate-id', [intent, intent]], ['missing-reference', [task]],
    ['validation', { ...intent, priority: 'unknown' }],
    ['inconsistent-graph', [intent, { ...task, requestedCapabilitiesSnapshot: ['read_repo'] }]],
    ['unpassed-acceptance', [intent, task, { ...acceptance, status: 'failed' }, gate]],
  ]) compare(name, data, { reject: true });
  for (const mode of ['relative-input', 'relative-output', 'missing', 'existing']) {
    compare(mode, intent, { reject: true, mode });
  }
  compare('invalid-namespace', intent, { reject: true, ns: 'line\nbreak' });
  console.log('migrate-v1: ' + passed + ' cases matched TypeScript');
} finally {
  rmSync(root, { recursive: true, force: true });
}
