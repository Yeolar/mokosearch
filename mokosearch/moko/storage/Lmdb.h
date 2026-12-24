#pragma once

#include <lmdb.h>

#include <cstddef>
#include <string>
#include <string_view>

namespace moko {
namespace storage {

std::string lmdbError(std::string_view action, int rc);

class LmdbEnv {
 public:
  LmdbEnv(std::string path,
          size_t mapSizeBytes,
          size_t maxReaders,
          bool syncWrites);
  ~LmdbEnv();

  LmdbEnv(const LmdbEnv&) = delete;
  LmdbEnv& operator=(const LmdbEnv&) = delete;

  MDB_env* get() const { return env_; }
  const std::string& path() const { return path_; }
  unsigned maxKeySize() const { return maxKeySize_; }

 private:
  MDB_env* env_{nullptr};
  std::string path_;
  unsigned maxKeySize_{0};
};

class LmdbTxn {
 public:
  LmdbTxn(MDB_env* env, bool writable);
  ~LmdbTxn();

  LmdbTxn(const LmdbTxn&) = delete;
  LmdbTxn& operator=(const LmdbTxn&) = delete;

  MDB_txn* get() const { return txn_; }
  void commit();

 private:
  MDB_txn* txn_{nullptr};
};

class LmdbCursor {
 public:
  LmdbCursor(MDB_txn* txn, MDB_dbi dbi);
  ~LmdbCursor();

  LmdbCursor(const LmdbCursor&) = delete;
  LmdbCursor& operator=(const LmdbCursor&) = delete;

  MDB_cursor* get() const { return cursor_; }

 private:
  MDB_cursor* cursor_{nullptr};
};

bool lmdbGet(MDB_txn* txn,
             MDB_dbi dbi,
             std::string_view key,
             std::string* value);
/// Reads a value as a borrowed view without copying its bytes. The view is
/// valid until the transaction ends; use this only in read transactions (or
/// before further writes in the same transaction).
bool lmdbGetView(MDB_txn* txn,
                 MDB_dbi dbi,
                 std::string_view key,
                 std::string_view* value);
/// Returns whether a key exists without copying its value.
bool lmdbHas(MDB_txn* txn, MDB_dbi dbi, std::string_view key);
void lmdbPut(MDB_txn* txn,
             MDB_dbi dbi,
             std::string_view key,
             std::string_view value);
bool lmdbErase(MDB_txn* txn, MDB_dbi dbi, std::string_view key);
void lmdbOpenDbi(MDB_txn* txn,
                 const char* name,
                 unsigned flags,
                 MDB_dbi* dbi);

}  // namespace storage
}  // namespace moko
