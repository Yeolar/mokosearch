# mokosearch — storage, indexing and lexical search core

`mokosearch/` is the C++17 engine module. It provides a forward document
store and an inverted index in one LMDB environment per shard, with atomic
single-document and batched writes, plus a lexical search semantics layer
(`moko/search`): field analysis, query parsing/execution and BM25 ranking.
The library target is `moko` and the public namespace is `moko`.

The engine currently owns schema, record encoding, posting storage,
document/term lookup, durability, indexing-time analysis and lexical
retrieval. Typed filters, sorting, facets, highlighting, JSON/HTTP APIs and
distributed features are later layers; see
[`../docs/search.md`](../docs/search.md) for semantics and the roadmap.

## Source layout

| Path | Contents |
| --- | --- |
| `moko/base/` | Header-only varint helpers; tests under `moko/base/tests/`. |
| `moko/record/` | `Value`, field/record metadata, layout/codec headers and implementations; tests under `moko/record/tests/`. |
| `moko/search/` | `SearchEngine`, analyzers, query parser/executor and BM25; tests under `moko/search/tests/`. |
| `moko/storage/` | `Shard` API/implementation, key/codec helpers and LMDB wrapper; tests under `moko/storage/tests/`. |
| `benchmarks/` | Benchmark program, LMDB page-statistics inspector and raw result files. |
| `../docs/` | Performance evaluation, comparison with other engines and search semantics. |

Headers and `.cpp` implementations live side by side in each `moko/*` directory.
Each implementation file has a corresponding unit test in the adjacent `tests/`
directory (for example `moko/storage/Shard.cpp` and
`moko/storage/tests/ShardTest.cpp`; the header-only `moko/base/Varint.h` has
`moko/base/tests/VarintTest.cpp`).

## Forward store

### Schema

`RecordMeta` is an ordered list of `FieldMeta` objects. Each field has a unique
tag (`1..65535`), a `DataType`, a bit width and a count:

- `count == 1`: scalar;
- `count > 1`: fixed-length array;
- `count == 0`: variable-length array.

For integral fields, `bits` selects bit-packed storage when
`0 < bits < type width`. A bit width equal to the full type width is accepted
as raw storage and normalized to 0. Bool fields always have width 1. Bit
widths on float, double and string fields are ignored and normalized to 0.

`RecordLayout` resolves fields into a byte-addressed area followed by a
bit-packed area, a presence bitset and final padding:

1. raw scalars, fixed raw arrays and arena-offset slots (strings and variable
   arrays) are placed first, in schema order, without padding;
2. bit-packed fields (bool and compact integral fields) follow, padded to an
   8-byte multiple;
3. one presence bit per field tag follows (bit 0 is unused);
4. the whole buffer is padded to an 8-byte multiple.

The bit area is a stream of 64-bit little-endian words; the first field starts
at the most significant bit of the first word and a field's most significant
bit comes first. A field may cross a word boundary. `RecordLayout::readBits`
and `writeBits` implement this order.

Strings and variable arrays store a 1-based arena block id in an `int64` slot.
A string block is `u32 length | bytes`; a variable-array block is
`u32 count | items`. Fixed arrays are stored inline. Fixed arrays are padded
with zero/empty items when fewer values are supplied and truncated when more
are supplied.

### Record value

`RecordCodec::encode` produces the `MKR1` envelope:

```text
"MKR1" | u32 record_size | u32 block_count | record buffer |
        (u32 block_size | block bytes)*
```

`u32` values and fixed-width numeric fields use host byte order; the bit
packing assumes a little-endian host. `RecordCodec::decode` validates the
magic, record size, arena block boundaries and trailing bytes. Missing fields
decode as null. A present string or variable-array field with block id 0
decodes as the default empty value.

Decoding parses the record in place from a borrowed `std::string_view` and
does not copy the record buffer or arena blocks. `Shard::getDocument` passes a
view into LMDB's mapped value directly; only the returned `Value`'s field data
(including its own copies of strings) is materialized. Keeping the read
transaction open while decoding is what makes the borrowed view safe.

Encoding rules:

- integer fields accept `Value` int/uint numbers that fit, and a double only
  when it is finite and exactly integral; compact integer fields reject values
  outside their bit width instead of truncating them;
- float/double fields accept any numeric `Value`; bool and string fields are
  strict;
- null and missing fields are left unset; unknown field names are rejected;
- explicit empty arrays (fixed or variable) are present fields and decode as
  arrays; a fixed string array padded with empty strings is not always
  byte-idempotent when re-encoded because empty strings get their own blocks;
- compact signed fields use two's-complement interpretation.

Golden tests (`RecordCodecTest.GoldenEncodingForMixedFieldKinds` and
`RecordCodecTest.GoldenEncodingForAllScalarTypes`) lock representative `MKR1`
encodings, including every scalar type, bit-packed arrays crossing a 64-bit
word boundary and an unaligned bit area. Update them deliberately when the
record format changes.

## Inverted store

The forward and inverted data share one LMDB environment. Named DBIs:

| DBI | Key | Value |
| --- | --- | --- |
| `meta` | `format`, `schema`, `docs`, `next`, `nextTermId` | format string, serialized schema, u64 BE counters |
| `docs` | internal ordinal u64 BE | MKR1 record |
| `docids` | external document id bytes | internal ordinal u64 BE |
| `terms` | field tag u32 BE \| escaped term \| `00 00` | term id \| docFreq \| totalFreq (varints) |
| `postings` | term id u32 BE \| first doc id u64 BE | delta-encoded posting block |
| `docterms` | internal ordinal u64 BE | unique `(field tag, term)` pairs |

Term dictionary keys are ordered by field tag and then by raw term bytes. A
`0x00` byte in a term is escaped as `0x00 0x01`; the term ends with
`0x00 0x00`. This preserves lexicographic order, so
`listTerms(field, prefix)` is a contiguous range scan. Term strings are
arbitrary bytes and may be empty.

Each dictionary entry owns a uint32 term id allocated monotonically from
`nextTermId`. Posting blocks are stored under `term id | first doc id`, so a
term's block list starts with a four-byte prefix scan. When a term's document
frequency reaches zero its dictionary entry and all its blocks are removed;
deleted term ids are not reused.

A posting block is up to 128 postings, sorted by internal doc id. Its value is:

```text
varint count | varint firstDocId |
  (for the first posting: varint frequency | varint positionCount | deltas...)
  (for each following posting: varint docDelta | varint frequency |
                               varint positionCount | deltas...)
```

The first posting's doc id is implicit in the block key and repeated as a
consistency check. Position values are delta-encoded from the previous
position; frequencies may be present without positions. A block's key always
equals its first posting's doc id. Insertions that overflow a block split it
into balanced blocks; empty blocks are removed. Underfilled blocks are not
merged yet.

Read APIs check that a term's posting count matches its dictionary document
frequency and that doc ids are strictly increasing.

## Write path

`Shard::upsertDocument(id, document, postings)` encodes and validates the
document and postings before taking the write transaction, then:

1. looks up the external id; a new document gets `next` as ordinal, an
   existing document keeps its ordinal;
2. removes the old postings recorded in `docterms`;
3. stores the new forward record, term changes, reverse term list and
   document counts atomically;
4. updates `docs`, `next` and `nextTermId` when needed.

`Shard::WriteBatch` buffers many upserts and removals and commits them in one
LMDB write transaction:

```cpp
moko::Shard::WriteBatch batch(shard);
batch.upsertDocument("doc-1", document, postings);
batch.removeDocument("doc-2");
batch.commit();
```

The external id may appear at most once in a batch. Upsert validation and
encoding happen while buffering; removals of missing ids are ignored at
commit. `commit()` consumes the buffered operations: on success the batch is
empty and reusable, on failure the LMDB transaction is rolled back and the
buffered operations are dropped. Uncommitted operations are discarded when
the batch is destroyed. A batch borrows its `Shard`, so the shard must not be
moved or destroyed while the batch is alive.

`Shard::removeDocument(id)` removes a document and its postings in one
transaction and returns false when a valid id is not present. Internal
ordinals of removed documents are never reused. Term statistics are updated
transactionally and dictionary entries are deleted with their last posting.

Update and removal paths avoid copying old payloads. Old document existence,
doc-id mappings, term entries and old `docterms` are read as borrowed LMDB
views (or an existence check) and consumed before any write; old posting blocks
are decoded in place; new postings are moved into modified/new blocks; and
block encoding reads ranges directly instead of copying chunk vectors. The
input `Value`/postings encoding and LMDB page writes remain necessary copies.

Both single-document updates (`upsertDocument`) and batch updates
(`WriteBatch`) are supported. During an update, a remove+add pair with
identical posting content leaves that block untouched; a term dictionary entry
is rewritten only when `docFreq`/`totalFreq` actually change; final modified
blocks are compared with the old block keys so retained keys are overwritten
directly and only vanished keys are erased, with block writes applied in key
order. `--update-mode seq|batch` and `--update-same` in the benchmark exercise
the single-document, batch and identical-update paths.

`ShardOptions::syncWrites` defaults to true. Setting it to false opens LMDB
with `MDB_NOSYNC`: commits are not fsynced and recent writes can be lost after
a crash. This is intended for imports that provide their own recovery or
checkpoint strategy.

## Concurrency and durability

`Shard` serializes writers with an in-process mutex. Reads open a fresh LMDB
read transaction and see a snapshot; they do not take the writer lock. One
`Shard` may open a given path per process. The environment is opened
read-write (metadata initialization probes DBIs), so read-only mounts are not
supported.

`meta.format` is `moko-shard-v2`. Reopening an existing shard requires the
exact same `RecordMeta`; schema changes are rejected. LMDB map size, readers
and sync behaviour are process-local options (see `ShardOptions`). The key
limit comes from LMDB (`Shard::maxKeySize()`); empty ids and keys over the
limit are rejected. A larger `mapSizeBytes` requested on an existing shard is
persisted on disk by the next successful write transaction; reopening without
a write falls back to the previous size. Older format environments are not
migrated on open.

### Compaction

LMDB copy-on-write leaves reusable free pages in `data.mdb`, so the file
high-water mark can exceed live data after bulk loading. `Shard::compactTo`
writes a compacted copy to an empty/nonexistent directory using
`mdb_env_copy2(..., MDB_CP_COMPACT)`. The source shard is unchanged; reopen
the copy to use it. Writers in this process are blocked during the copy;
readers may continue. The destination must be empty. `compactTo` does not
fsync the copied `data.mdb`; fsync it (and the directory) when the copy is a
crash-durable backup. If a copy fails, a partially written destination may
need to be cleared before retrying.

## API overview

```cpp
moko::RecordMeta schema;
schema.addField("id", moko::DataType::String);
schema.addField("title", moko::DataType::String);
schema.addField("body", moko::DataType::String);
schema.addField("views", moko::DataType::Int64);
schema.addField("tags", moko::DataType::String, 0, 0);

moko::Shard shard("/var/lib/moko/shard-0", schema);
moko::Shard::WriteBatch batch(shard);
batch.upsertDocument("doc-1", document, postings);
batch.commit();

auto stored = shard.getDocument("doc-1");
auto fields = shard.getDocumentByOrdinal(0);
auto ordinals = shard.listDocumentOrdinals();
auto postings = shard.getPostings("body", "hello");
auto stats = shard.getTermStats("body", "hello");
auto terms = shard.listTerms("body", "he");
shard.compactTo("/var/lib/moko/shard-0-compact");
```

Frequencies and positions are supplied by the caller at the `Shard` layer.
`SearchEngine` builds them from raw fields at indexing time and executes
queries on top of the same shard.

## Search semantics

`moko::search::SearchEngine` wraps a `Shard` and adds a lexical retrieval
layer:

- **Analysis**: `standard`, `cjk-bigram` and `english` analyzers, configured
  per searchable field and shared by indexing and query execution. String
  arrays are supported; positions prevent phrases from spanning array items.
- **Indexing**: `putDocument(Value)` extracts the scalar string primary key
  and writes analyzed postings atomically through `Shard`. Updates and
  removals reuse the existing posting/diff machinery.
- **Query semantics**: terms, phrases, prefix terms, field-scoped terms,
  phrases and groups, `AND`/`OR`/`NOT`, unary `-`, parentheses, `*`,
  field-existence (`field:*`) and configurable default operator.
- **Ranking**: posting-driven boolean/phrase execution with BM25
  (`k1`, `b`), per-field weights and a phrase boost. Hits are ordered by
  score descending then internal doc id; `total`, `limit` and `offset` drive
  pagination, and each hit contains the full forward record.
- **Diagnostics**: malformed query syntax, unknown/non-searchable fields and
  truncated prefix expansions are reported as warnings.

```cpp
moko::search::SearchOptions options;
options.schema = schema;
options.primaryKey = "id";
options.fields = {
    {"title", moko::search::AnalyzerType::Standard, 2.0},
    {"body", moko::search::AnalyzerType::CjkBigram, 1.0},
};

moko::search::SearchEngine engine("/var/lib/moko/shard-0", options);
engine.putDocument(document);

moko::search::SearchRequest request;
request.query = "title:(retrieval OR search) -draft \"exact phrase\"";
auto response = engine.search(request);
```

Field scoping is written as `name:`. A term node is OR over the tokens
produced by its analyzer (for example CJK bigrams); quote the text to require
adjacent tokens. `a -b` means `a AND NOT b`. See
[`../docs/search.md`](../docs/search.md) for the full grammar, BM25 formula,
warnings, configuration rules and roadmap.

## Build, test and benchmark

Run from the repository root:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8
ctest --test-dir build --output-on-failure
./build/mokosearch/moko-bench --docs 5000 --mode batch --batch-size 500
```

`moko-lmdb-stats <workdir>` prints live page counts and the file high-water mark
for a shard environment (useful after a `--keep` benchmark run).

Tests cover value semantics, schema and record layout, bit packing across
word boundaries, record corruption, key ordering/escaping, posting block
codec validation, shard persistence/reopen, batch upsert/removal and rollback,
multi-block posting lists, empty/binary terms across block deletion, a
randomized model-consistency test, concurrency, compaction, decoder limits and
rejection of unrelated LMDB environments. Search-layer tests cover analyzer
modes, query grammar and precedence, boolean/phrase/prefix/field semantics,
BM25 ranking, pagination, updates/deletes/reopen and option/document
validation. See [benchmarks/](benchmarks/) for the benchmark program and raw
results; evaluation is in
[../docs/performance.md](../docs/performance.md) and
[../docs/comparison.md](../docs/comparison.md).

## Limits and next steps

- Search semantics currently cover lexical retrieval only: typed
  filtering, sorting, field projection, facets, highlighting/snippets, typo
  tolerance, synonyms, explain, geo and vector search are not implemented yet.
  See [`../docs/search.md`](../docs/search.md) for the planned phases.
- Search configuration is not persisted in the shard; reopen with the same
  schema, analyzers and field configuration used for indexing. No JSON
  document parser or HTTP API; callers construct `Value` directly. No dynamic
  fields or schema evolution.
- Query execution currently reads field lengths from forward records and uses
  separate read transactions per `Shard` call; persistent field-length stats
  and a single read snapshot per query are planned optimizations.
- No posting-list iterator/streaming API; `getPostings` returns all postings.
- Underfilled posting blocks are not merged; background/index compaction is
  not automatic.
- No sharding, replication, sequence numbers or distributed coordination; one
  `Shard` owns one LMDB environment.
- Corruption detection is best-effort: formats, block invariants, term stats
  and read ordering are checked, but the database is not checksummed and meta
  counters are not exhaustively re-validated against all DBIs on open.
- No security, observability or web console.
- LMDB file high-water can grow under large transactions; use
  `compactTo()` to reclaim free pages into a new environment.
