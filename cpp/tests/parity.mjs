// リポジトリのルートで node cpp/tests/parity.mjs <実行ファイルの絶対パス>
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { isDeepStrictEqual } from 'node:util';
import * as ts from '../../dist/index.js';

const executable = process.argv[2];
assert.ok(executable, '比較するC++実行ファイルのパスを指定してください。');
const cases = [];
const now = '2026-07-12T00:00:00.000Z';
const later = '2026-07-12T00:00:01.001Z';
const deadline = '2026-07-13T00:00:00.000Z';
const late = '2026-07-13T00:00:00.001Z';

// 配列と単純値だけをCLIに渡し、TS実行時に限りコールバックとバイト列を復元する。
function tsArguments(method, args) {
  const copy = structuredClone(args);
  const options = copy.at(-1);
  if (method === 'createContractId' && options.random) {
    options.random = Uint8Array.from(options.random);
  } else if (['assessPolicy', 'createPublishGate', 'applyApproval', 'expireGate', 'createContractEvent'].includes(method)) {
    const { now: at, id, ...other } = options;
    copy[copy.length - 1] = { ...other, clock: () => at };
    if (method === 'createPublishGate') copy.at(-1).idGenerator = () => id;
  }
  return copy;
}

function reference(method, args) {
  const params = tsArguments(method, args);
  try {
    return { ok: true, result: ts[method](...params) };
  } catch (error) {
    // TS版のparse*は通常のErrorを投げるため、対応するsafeParse*から詳細を得る。
    let errors = error.errors;
    if (method === 'parseContract') errors = ts.safeParseContract(...params).errors;
    if (method === 'parseEvent') errors = ts.safeParseEvent(...params).errors;
    return { ok: false, message: error.message, errors: errors ?? [] };
  }
}

function add(method, args, expected = 'success') {
  const output = reference(method, args);
  const name = '#' + (cases.length + 1) + ' ' + method;
  assert.equal(output.ok, expected !== 'throw', name + ' TS側のテスト入力を確認してください ' + JSON.stringify(output));
  if (output.ok && typeof output.result?.success === 'boolean') {
    assert.equal(output.result.success, expected !== 'invalid', name + ' ' + JSON.stringify(output.result));
  }
  cases.push({ method, args, output, name });
  return output.result;
}

const check = (method, ...args) => add(method, args);
const rejects = (method, ...args) => add(method, args, 'throw');
const invalid = (method, ...args) => add(method, args, 'invalid');
function omit(input, key) {
  const result = { ...input };
  delete result[key];
  return result;
}

const kinds = ['IntentContract', 'TaskSeed', 'Acceptance', 'PublishGate', 'Evidence'];
const ids = {};
for (const [i, kind] of kinds.entries()) {
  const random = Array.from({ length: 10 }, (_, index) => (i * 73 + index * 31) % 256);
  ids[kind] = check('createContractId', kind, { now, random });
  check('createDeterministicContractId', kind, '固定キー/' + kind, later);
  check('isContractIdForKind', ids[kind], kind);
  check('isContractIdForKind', ids[kind], kinds[(i + 1) % kinds.length]);
  check('isContractIdForKind', kind + '_IIIIIIIIIIIIIIIIIIIIIIIIII', kind);
}
check('createContractId', 'TaskSeed', { now: 0, random: Array(10).fill(255) });
rejects('createContractId', 'TaskSeed', { now, random: [1, 2] });
rejects('createContractId', 'Unknown', { now, random: Array(10).fill(0) });
for (const time of [0, 1777777777001, now, '2024-02-29T23:59:59.999Z', '2026-07-12T09:00:00+09:00']) {
  check('formatUtc', time);
}
rejects('formatUtc', 'not-a-date');

const names = ['read_repo', 'write_repo', 'install_deps', 'network_access', 'read_secrets', 'publish_release'];
for (let mask = 0; mask < (1 << names.length); mask++) {
  const caps = names.filter((_, i) => mask & (1 << i));
  check('deriveGenerationPolicy', caps);
  check('deriveRiskLevel', caps);
  check('assessPolicy', caps, {}, { now });
}
for (const factor of ['productionDataAccess', 'externalSecretTransmission', 'legalConcern', 'rollbackImpossible']) {
  check('deriveRiskLevel', ['read_repo'], { [factor]: true });
  check('assessPolicy', ['write_repo'], { [factor]: true }, { now });
}
for (const caps of [['unknown'], ['read_repo', 'read_repo']]) {
  rejects('deriveGenerationPolicy', caps);
  rejects('deriveRiskLevel', caps);
  rejects('assessPolicy', caps, {}, { now });
}

function base(kind) {
  return { schemaVersion: '2.0.0', id: ids[kind], kind, lifecycle: 'active', revision: 1, createdAt: now, updatedAt: now };
}
const read = ['read_repo'];
const generationPolicy = { auto_activate: true, requiredActivationApprovals: [] };
const intent = {
  ...base('IntentContract'), intent: '互換性の確認', creator: 'tester', priority: 'low', requestedCapabilities: read,
};
const task = {
  ...base('TaskSeed'), intentId: intent.id, description: 'run tests', ownerRole: 'developer',
  executionPlan: ['test'], requestedCapabilitiesSnapshot: read, generationPolicy,
};
const acceptance = {
  ...base('Acceptance'), taskSeedId: task.id, status: 'passed', details: 'passed', criteria: ['tests'], generationPolicy,
};
const fixed = { now, id: ids.PublishGate };
const gate = check('createPublishGate', acceptance, read, fixed);
check('createPublishGate', acceptance, ['write_repo'], fixed);
const pending = check('createPublishGate', acceptance, ['install_deps'], fixed);
const critical = check('createPublishGate', acceptance, read, { ...fixed, riskFactors: { legalConcern: true } });
for (const status of ['failed', 'blocked', 'pending']) {
  rejects('createPublishGate', { ...acceptance, status }, read, fixed);
}
rejects('createPublishGate', task, read, fixed);
rejects('createPublishGate', acceptance, read, { ...fixed, id: task.id });
const lead = { role: 'project_lead', actorId: 'lead', decision: 'approved' };
const reviewer = { role: 'security_reviewer', actorId: 'reviewer', decision: 'approved' };
const release = { role: 'release_manager', actorId: 'release', decision: 'approved' };
const first = check('applyApproval', pending, { ...lead, decidedAt: now }, { now: later });
const final = check('applyApproval', first, reviewer, { now: deadline });
const rejected = check('applyApproval', pending, { ...lead, decision: 'rejected', reason: '要修正' }, { now: later });
const one = check('applyApproval', critical, release, { now });
const two = check('applyApproval', one, reviewer, { now });
check('applyApproval', two, lead, { now: late });
rejects('applyApproval', gate, lead, { now });
rejects('applyApproval', first, lead, { now: later });
rejects('applyApproval', pending, release, { now });
rejects('applyApproval', pending, lead, { now: late });
rejects('applyApproval', pending, { ...lead, decidedAt: later }, { now });
rejects('applyApproval', pending, { ...lead, actorId: '' }, { now });
rejects('expireGate', pending, { now: deadline });
rejects('expireGate', rejected, { now: late });
const expired = check('expireGate', pending, { now: late });

const hash = value => ({ algorithm: 'sha256', value });
const evidence = {
  ...base('Evidence'), lifecycle: 'final', stage: 'publish',
  taskSeedId: task.id, acceptanceId: acceptance.id, publishGateId: gate.id,
  baseCommit: { algorithm: 'git', value: 'base' }, headCommit: { algorithm: 'git', value: 'head' },
  inputHash: hash('input'), outputHash: hash('output'),
  model: { name: 'model', version: '1', parametersHash: hash('params') },
  tools: [{ name: 'vitest', version: '3' }],
  environment: { os: 'windows', runtime: 'node24', containerImageDigest: hash('image'), lockfileHash: hash('lock') },
  staleStatus: { classification: 'fresh', evaluatedAt: now }, mergeResult: { status: 'not_applicable' },
  startTime: now, endTime: now, actor: 'tester', approvalsSnapshot: gate.approvals,
  policyVerdict: 'approved', diffHash: hash('diff'),
};
const graph = [intent, task, acceptance, gate, evidence];
for (const contract of graph) {
  check('safeParseContract', contract);
  check('parseContract', contract);
  check('validateContractSemantics', contract);
  invalid('safeParseContract', omit(contract, 'createdAt'));
  invalid('safeParseContract', { ...contract, id: ids[contract === task ? 'Acceptance' : 'TaskSeed'] });
  invalid('safeParseContract', { ...contract, unexpected: true });
  const event = check('createContractEvent', contract, { now, eventId: 'event_' + contract.kind });
  check('safeParseEvent', event);
  check('parseEvent', event);
}
for (const bad of [null, [], {}, { kind: 'Unknown' }, { ...intent, revision: 0 },
  { ...intent, requestedCapabilities: ['unknown'] }, { ...intent, requestedCapabilities: [...read, ...read] },
  { ...intent, priority: 'impossible' }, { ...intent, createdAt: 'not-a-date' },
  { ...task, executionPlan: [] }, { ...evidence, model: omit(evidence.model, 'name') }]) {
  invalid('safeParseContract', bad);
}
rejects('parseContract', null);
for (const bad of [
  { ...pending, requiredApprovals: ['security_reviewer', 'project_lead'] },
  omit(pending, 'approvalDeadline'), { ...gate, approvals: [] }, { ...gate, lifecycle: 'active' },
  { ...first, approvals: [...first.approvals, ...first.approvals] },
  { ...final, approvals: first.approvals }, { ...rejected, approvals: [] },
  { ...pending, approvals: rejected.approvals }, { ...expired, lifecycle: 'active' },
  { ...evidence, updatedAt: later }, { ...evidence, startTime: later },
  omit(evidence, 'acceptanceId'), omit({ ...evidence, policyVerdict: 'manual_review_required' }, 'approvalsSnapshot'),
]) {
  const errors = check('validateContractSemantics', bad);
  assert.ok(errors.length, '意味違反のテスト入力が正常と判定されました。');
  invalid('safeParseContract', bad);
}
const eventOptions = {
  now: later, eventId: 'event_fixed', source: 'urn:example:producer', type: 'example.approved',
  correlationid: 'corr', causationid: 'cause', idempotencykey: 'key',
};
const event = check('createContractEvent', final, eventOptions);
rejects('createContractEvent', final, { ...eventOptions, subject: task.id });
rejects('createContractEvent', { ...final, approvals: [] }, eventOptions);
for (const bad of [null, omit(event, 'correlationid'), { ...event, subject: task.id },
  { ...event, contractrevision: 1 }, { ...event, data: omit(final, 'operation') },
  { ...event, data: { ...final, approvals: [] } }]) {
  invalid('safeParseEvent', bad);
}
rejects('parseEvent', omit(event, 'id'));

check('validateContractGraph', graph);
check('validateContractGraph', [...graph].reverse());
check('validateContractGraph', [intent, task, acceptance, final, { ...evidence, approvalsSnapshot: final.approvals }]);
invalid('validateContractGraph', [evidence]);
invalid('validateContractGraph', [intent, { ...task, requestedCapabilitiesSnapshot: ['write_repo'] }]);
invalid('validateContractGraph', [intent, task, { ...acceptance, status: 'failed' }, gate]);
invalid('validateContractGraph', [intent, task, acceptance, final, evidence]);
invalid('validateContractGraph', [intent, task, acceptance, final, omit(evidence, 'approvalsSnapshot')]);
const updated = { ...intent, revision: 2, lifecycle: 'final', updatedAt: later };
for (const [from, to] of [[pending, first], [first, final], [pending, expired], [pending, rejected], [intent, updated]]) {
  check('validateTransition', from, to);
}
for (const [from, to] of [[intent, task], [evidence, evidence], [intent, intent], [intent, { ...updated, createdAt: later }],
  [intent, { ...updated, lifecycle: 'draft' }], [updated, { ...updated, revision: 3, updatedAt: now }],
  [task, { ...task, revision: 2, intentId: ts.createDeterministicContractId('IntentContract', 'other', now) }]]) {
  invalid('validateTransition', from, to);
}

const run = spawnSync(executable, ['invoke'], {
  input: JSON.stringify(cases.map(({ method, args }) => ({ method, args }))),
  encoding: 'utf8', windowsHide: true, maxBuffer: 16 * 1024 * 1024, timeout: 60_000,
});
if (run.error) throw run.error;
assert.equal(run.status, 0, run.stderr || 'invoke が正常に終了しませんでした。');
const replies = JSON.parse(run.stdout);
assert.ok(Array.isArray(replies), 'invoke の出力は配列である必要があります。');
assert.equal(replies.length, cases.length, '応答件数が一致しません。');

// エラーの文言と列挙順は実装依存。重複を残してコード・パス・発生源を照合する。
const diagnostics = errors => errors.map(({ code, path, source }) => ({ code, path, source }))
  .sort((a, b) => JSON.stringify(a).localeCompare(JSON.stringify(b)));
function comparable(method, reply) {
  if (reply.ok === false) return { ok: false, errors: diagnostics(reply.errors) };
  const { result } = reply;
  if (method === 'validateContractSemantics') return { ok: reply.ok, result: diagnostics(result) };
  if (Array.isArray(result?.errors)) return { ok: reply.ok, result: { ...result, errors: diagnostics(result.errors) } };
  return { ok: reply.ok, result };
}

const failures = [];
for (const [index, test] of cases.entries()) {
  const expected = comparable(test.method, test.output);
  const actual = comparable(test.method, replies[index]);
  if (!isDeepStrictEqual(actual, expected)) {
    failures.push(test.name);
    if (failures.length <= 10) {
      console.error(test.name, JSON.stringify(test.args).slice(0, 220));
      console.error('TS ', JSON.stringify(expected).slice(0, 650));
      console.error('C++', JSON.stringify(actual).slice(0, 650));
    }
  }
}
assert.equal(failures.length, 0, '不一致 ' + failures.length + '/' + cases.length + ' 件　' + failures.slice(0, 10).join(', '));
console.log('TypeScript / C++ の比較に成功　' + cases.length + ' 件、' + new Set(cases.map(test => test.method)).size + ' 関数');
