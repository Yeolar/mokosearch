# Benchmarks

`moko-bench` is a self-contained, in-process benchmark for the storage/index
core. It generates a deterministic synthetic corpus and measures indexing,
updates, deletes, point reads, term/postings lookups, prefix scans, storage
size and optional compaction.

## Build

Run from the repository root:

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j8
```

## Common options

```text
--docs N             number of documents (default 5000)
--vocab N            vocabulary size (default 50000)
--tokens N           body tokens per document (default 24)
--title-tokens N     title tokens per document (default 4)
--doc-queries N      getDocument operations (default 2000)
--term-lookups N     getTermStats operations (default 5000)
--postings-iters N   timed getPostings iterations (default 10)
--list-iters N       timed listTerms iterations (default 5)
--updates N          documents updated after the read phase (default 200)
--deletes N          documents removed after the read phase (default 100)
--mode seq|batch     indexing/delete style: one transaction per document, or WriteBatch (default seq)
--update-mode seq|batch  update style (default: same as --mode)
--batch-size N       documents per WriteBatch commit (default 500)
--sync 0|1           LMDB fsync behaviour (default 1)
--compact            write and measure a compacted copy at the end
--keep               leave the generated environment in place
--seed N             corpus/query seed (default 12345)
--workdir PATH       environment directory (default bench-data)
--force              allow deleting a pre-existing non-empty workdir
--update-same        update with each document's original content and postings
```

The benchmark runs indexing, point/term/posting reads, updates, deletes and
optional compaction in that order. `--workdir` is deleted at the start of every
run; if it already exists and is non-empty, pass `--force` to acknowledge the
deletion. Without `--keep` the workdir (and `--compact` output) is removed at
the end of a successful run.

`--mode` controls indexing and deletes; `--update-mode` independently selects
single-document updates (`seq`) or `WriteBatch` updates (`batch`), defaulting
to `--mode`. `--update-same` re-applies the original document and postings,
which exercises the identical-posting/no-op update path.

The generator supplies postings directly, so the measurement excludes text
analysis, query execution, scoring and HTTP overhead. Read results are LMDB
snapshot reads of storage primitives, not complete search requests.

## Inspecting storage

`moko-lmdb-stats` opens a shard environment read-only and prints LMDB page
statistics per DBI (including `data.mdb` high-water pages and live branch/leaf
pages). Use it after a `--keep` run, once the benchmark process has closed its
environment:

```bash
./build-release/mokosearch/moko-lmdb-stats build-release/bench-data
```

The difference between `last_pgno` and the live pages explains why a
write-heavy `data.mdb` can be larger than its logical content; `Shard::compactTo`
rewrites live pages into a compact copy.

Raw outputs used for [the performance report](../../docs/performance.md) are in
[`results/`](results/).
