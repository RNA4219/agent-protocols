# @rna4219/agent-protocols

AI ワークフローの契約を定義します。v2 は C++20 のライブラリと CLI、Node.js 24 以上の
TypeScript / ESM パッケージから利用できます。どちらも同じ JSON Schema を参照します。

- package: `@rna4219/agent-protocols@2.0.0-beta.1`
- 正本Schema: [schemas/v2](./schemas/v2)
- v1入力Schema: [schemas](./schemas)（移行専用）
- 正本仕様: [docs/requirements.md](./docs/requirements.md)
- 参照runtime: [Agent_tools/shipyard-cp](../Agent_tools/shipyard-cp)

## C++20 で使う

CMake 3.22 以上と C++20 対応のコンパイラを使います。Windows は CNG、それ以外の OS は
OpenSSL の開発用ライブラリが必要です。nlohmann/json 3.12 が見つからない場合は、
構成時に 3.12.0 の単一ヘッダーを取得し、SHA-256 を照合します。
実行時には Node.js、外部スキーマファイル、ネットワーク接続は不要です。

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
./build/agent-protocols validate cpp/tests/intent.json
```

`validate` は契約、`validate-event` は CloudEvent を検証し、成功時は終了コード 0、
失敗時は 1 を返します。`migrate-v1` は下記の移行コマンドと同じ引数で使えます。
Windows で Visual Studio ジェネレーターを使う場合はビルドと実行時に構成を指定します。

別の CMake プロジェクトからは、このリポジトリを `add_subdirectory` で読み込み、
`agent_protocols::agent_protocols` にリンクします。[公開ヘッダー](cpp/include/agent_protocols.hpp) の使用例です。

```cpp
#include <agent_protocols.hpp>
#include <iostream>

int main() {
    using namespace agent_protocols;
    auto result = safeParseContract(Json::parse(std::cin));
    std::cout << result.dump() << '\n';
    return result.at("success").get<bool>() ? 0 : 1;
}
```

契約とオプションには `Json` を使います。テストで時刻や ID を固定するときは、
TypeScript の `clock` と `idGenerator` に対応する値を `options.now` と `options.id`
に指定します。日時にはタイムゾーン付きの ISO 8601 文字列か Unix ミリ秒を使います。
C++ の検証器が扱うのは同梱の v2 スキーマで使われている制約です。

## 契約フロー

`IntentContract -> TaskSeed -> Acceptance -> PublishGate -> Evidence`

共通メタデータは `schemaVersion: "2.0.0"`、種別付きULID（例:
`Acceptance_01J...`）、`revision`、RFC 3339 UTC時刻、`lifecycle`を使います。
イベントはCloudEvents 1.0です。Evidenceはfinal/revision 1/不変です。

## Public API

`src`から次を公開します。

- `safeParseContract` / `parseContract`
- `safeParseEvent` / `parseEvent`
- `validateTransition` / `validateContractGraph`
- `deriveGenerationPolicy` / `assessPolicy`
- `createPublishGate` / `applyApproval` / `expireGate`
- `createContractId` / `createContractEvent`

safe APIのエラーは `{ code, path, message, source }` です。未知のkind、capability、roleはfail-closedで拒否します。

## v1移行

移行CLIは新規の絶対出力先だけを受け付け、既存出力を上書きしません。

```powershell
agent-protocols migrate-v1 <絶対入力パス> --namespace <名前空間> --out <絶対出力ディレクトリ>
```

出力は `contracts.v2.jsonl`、`id-map.json`、`migration-report.json`です。

## 両実装の照合

Node.js 24 以上で参照実装をビルドし、C++ のテストに比較試験を加えます。
戻り値、エラーのコード・パス・発生源、移行後の JSONL と ID 対応表を比較します。
エラーの文章と列挙順は実装により異なります。

```sh
npm ci
npm run build
cmake -S . -B build -DAGENT_PROTOCOLS_PARITY=ON
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

## TypeScript 版の開発

```powershell
npm install
npm test
npm run typecheck
npm run lint
npm run build
npm run generate:check
npm run test:package
```

契約Schema・型・検証・policy・生成規則は本repoが所有します。ShipyardはDB、イベント配送、retry/lock、scheduler、
worker実行、runtime adapterだけを所有し、契約判定を重複実装しません。
