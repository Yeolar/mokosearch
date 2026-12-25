# mokosearch

Mokosearch is an LMDB-backed search engine and storage kernel written from
scratch in C++17. This repository contains the engine, its tests and
benchmarks, and the performance/generality evaluation that guides the next
implementation steps.

## Repository layout

| Path | Contents |
| --- | --- |
| [`mokosearch/`](mokosearch/) | C++17 engine module: forward records, inverted index, shard storage, lexical search semantics, tests and benchmarks. |
| [`docs/`](docs/) | Search semantics/roadmap, performance results and a feature/architecture comparison with Elasticsearch and Meilisearch. |
| [`third_party/lmdb/`](third_party/lmdb/) | Vendored LMDB 0.9.90. |

## Current capabilities

- Forward store: field/record schema, compact binary record layout (`MKR1`),
  string/array arena blocks, external-id to internal-ordinal mapping.
- Inverted store: term dictionary with term ids and document/total
  frequencies, delta-encoded posting blocks with term frequency and positions,
  and a reverse document-to-terms map for updates and deletes.
- Lexical search semantics (`moko/search`): `standard`/CJK-bigram/English
  analyzers, boolean/phrase/prefix/field query parsing, posting-driven
  execution, BM25 ranking with field weights and phrase boost, pagination and
  hit forward records.
- Atomic document upserts and removals in one LMDB transaction, plus a
  `WriteBatch` API for bulk upserts/removals.
- LMDB options for map size, readers and fsync behaviour, and `compactTo()`
  for reclaiming free pages into a fresh environment.
- Benchmarks for batch/sequential indexing, updates, deletes, posting scans,
  term lookups, prefix scans, point reads and storage footprint.

Planned next steps are typed filters, sorting, facets, highlighting,
typo/synonym support, JSON ingestion, persistent search configuration and
consistent query snapshots, then the HTTP/service layer. A web console and
distributed sharding/replication are later work.

## Build, test and benchmark

Requirements: CMake 3.16+, a C++17 compiler, and GoogleTest to build tests.
LMDB is vendored.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8
ctest --test-dir build --output-on-failure

./build/mokosearch/moko-bench --docs 5000 --mode batch --batch-size 500 \
  --sync 1 --compact
```

The build produces `build/mokosearch/libmoko.a`, `moko-tests`, `moko-bench`
and `moko-lmdb-stats` (a read-only LMDB page-statistics inspector).
Pass `-DMOKO_BUILD_TESTS=OFF` or `-DMOKO_BUILD_BENCHMARKS=OFF` to skip the
corresponding targets.

## Documentation

- [Engine documentation](mokosearch/README.md): data formats, write/read
  paths, concurrency, limits and API.
- [Search semantics](docs/search.md): analyzer/query/BM25 semantics, current
  search capabilities and the staged roadmap.
- [Performance evaluation](docs/performance.md): benchmark method and results.
- [Comparison](docs/comparison.md): how the current storage kernel compares
  with Elasticsearch and Meilisearch, and what to build next.
