#include "moko/storage/Lmdb.h"

#include <filesystem>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace moko {
namespace storage {

namespace {

MDB_val toValue(std::string_view data) {
  static char empty = 0;
  return MDB_val{data.size(),
                 const_cast<char*>(data.empty() ? &empty : data.data())};
}

}  // namespace

std::string lmdbError(std::string_view action, int rc) {
  std::string message = "moko lmdb: " + std::string(action) + ": " +
                        mdb_strerror(rc) + " (rc=" + std::to_string(rc) + ")";
  if (rc == MDB_MAP_FULL) {
    message +=
        "; reopen the shard with a larger ShardOptions::mapSizeBytes";
  }
  return message;
}

LmdbEnv::LmdbEnv(std::string path,
                 size_t mapSizeBytes,
                 size_t maxReaders,
                 bool syncWrites)
    : path_(std::move(path)) {
  namespace fs = std::filesystem;
  std::error_code error;
  if (fs::exists(path_, error)) {
    if (error || !fs::is_directory(path_, error)) {
      throw std::invalid_argument("moko: LMDB path is not a directory: " +
                                  path_);
    }
  } else {
    fs::create_directories(path_, error);
    if (error) {
      throw std::runtime_error("moko: cannot create LMDB directory '" + path_ +
                               "': " + error.message());
    }
  }
  if (maxReaders == 0) {
    throw std::invalid_argument("moko: maxReaders must be positive");
  }
  if (maxReaders > std::numeric_limits<unsigned>::max()) {
    throw std::invalid_argument("moko: maxReaders is too large");
  }
  if (mapSizeBytes == 0) {
    throw std::invalid_argument("moko: mapSizeBytes must be positive");
  }
  const bool existing =
      fs::exists(fs::path(path_) / "data.mdb", error);
  if (error) {
    throw std::runtime_error("moko: cannot inspect LMDB directory '" + path_ +
                             "': " + error.message());
  }

  int rc = mdb_env_create(&env_);
  if (rc != 0) {
    throw std::runtime_error(lmdbError("create environment", rc));
  }
  try {
    if ((rc = mdb_env_set_maxdbs(env_, 16)) != 0) {
      throw std::runtime_error(lmdbError("set maxdbs", rc));
    }
    if ((rc = mdb_env_set_maxreaders(
             env_, static_cast<unsigned>(maxReaders))) != 0) {
      throw std::runtime_error(lmdbError("set maxreaders", rc));
    }
    // A new environment gets the requested initial size. An existing
    // environment keeps its persisted map size; the option can only grow it.
    if (!existing && (rc = mdb_env_set_mapsize(env_, mapSizeBytes)) != 0) {
      throw std::runtime_error(lmdbError("set mapsize", rc));
    }
    const unsigned flags = syncWrites ? 0 : MDB_NOSYNC;
    if ((rc = mdb_env_open(env_, path_.c_str(), flags, 0664)) != 0) {
      throw std::runtime_error(lmdbError("open environment '" + path_ + "'",
                                         rc));
    }
    if (existing) {
      MDB_envinfo info{};
      if ((rc = mdb_env_info(env_, &info)) != 0) {
        throw std::runtime_error(lmdbError("get environment info", rc));
      }
      if (mapSizeBytes > static_cast<size_t>(info.me_mapsize) &&
          (rc = mdb_env_set_mapsize(env_, mapSizeBytes)) != 0) {
        throw std::runtime_error(lmdbError("grow mapsize", rc));
      }
    }
  } catch (...) {
    mdb_env_close(env_);
    env_ = nullptr;
    throw;
  }
  maxKeySize_ = static_cast<unsigned>(mdb_env_get_maxkeysize(env_));
}

LmdbEnv::~LmdbEnv() {
  if (env_ != nullptr) mdb_env_close(env_);
}

LmdbTxn::LmdbTxn(MDB_env* env, bool writable) {
  const int rc =
      mdb_txn_begin(env, nullptr, writable ? 0 : MDB_RDONLY, &txn_);
  if (rc != 0) {
    throw std::runtime_error(
        lmdbError(writable ? "begin write transaction" : "begin read transaction",
                  rc));
  }
}

LmdbTxn::~LmdbTxn() {
  if (txn_ != nullptr) mdb_txn_abort(txn_);
}

void LmdbTxn::commit() {
  if (txn_ == nullptr) {
    throw std::logic_error("moko: transaction already finished");
  }
  MDB_txn* txn = txn_;
  txn_ = nullptr;
  const int rc = mdb_txn_commit(txn);
  if (rc != 0) {
    throw std::runtime_error(lmdbError("commit transaction", rc));
  }
}

LmdbCursor::LmdbCursor(MDB_txn* txn, MDB_dbi dbi) {
  const int rc = mdb_cursor_open(txn, dbi, &cursor_);
  if (rc != 0) {
    throw std::runtime_error(lmdbError("open cursor", rc));
  }
}

LmdbCursor::~LmdbCursor() {
  if (cursor_ != nullptr) mdb_cursor_close(cursor_);
}

bool lmdbGetView(MDB_txn* txn,
                 MDB_dbi dbi,
                 std::string_view key,
                 std::string_view* value) {
  if (key.empty()) throw std::invalid_argument("moko: LMDB key is empty");
  MDB_val keyValue = toValue(key);
  MDB_val data{};
  const int rc = mdb_get(txn, dbi, &keyValue, &data);
  if (rc == MDB_NOTFOUND) return false;
  if (rc != 0) throw std::runtime_error(lmdbError("get", rc));
  if (value != nullptr) {
    *value = data.mv_size == 0
                 ? std::string_view{}
                 : std::string_view(static_cast<const char*>(data.mv_data),
                                    data.mv_size);
  }
  return true;
}

bool lmdbGet(MDB_txn* txn,
             MDB_dbi dbi,
             std::string_view key,
             std::string* value) {
  std::string_view view;
  if (!lmdbGetView(txn, dbi, key, &view)) return false;
  if (value != nullptr) {
    if (view.empty()) {
      value->clear();
    } else {
      value->assign(view.data(), view.size());
    }
  }
  return true;
}

bool lmdbHas(MDB_txn* txn, MDB_dbi dbi, std::string_view key) {
  return lmdbGetView(txn, dbi, key, nullptr);
}

void lmdbPut(MDB_txn* txn,
             MDB_dbi dbi,
             std::string_view key,
             std::string_view value) {
  if (key.empty()) throw std::invalid_argument("moko: LMDB key is empty");
  MDB_val keyValue = toValue(key);
  MDB_val data = toValue(value);
  const int rc = mdb_put(txn, dbi, &keyValue, &data, 0);
  if (rc != 0) throw std::runtime_error(lmdbError("put", rc));
}

bool lmdbErase(MDB_txn* txn, MDB_dbi dbi, std::string_view key) {
  if (key.empty()) throw std::invalid_argument("moko: LMDB key is empty");
  MDB_val keyValue = toValue(key);
  const int rc = mdb_del(txn, dbi, &keyValue, nullptr);
  if (rc == MDB_NOTFOUND) return false;
  if (rc != 0) throw std::runtime_error(lmdbError("delete", rc));
  return true;
}

void lmdbOpenDbi(MDB_txn* txn,
                 const char* name,
                 unsigned flags,
                 MDB_dbi* dbi) {
  const int rc = mdb_dbi_open(txn, name, flags, dbi);
  if (rc != 0) {
    throw std::runtime_error(lmdbError(std::string("open dbi '") + name + "'",
                                       rc));
  }
}

}  // namespace storage
}  // namespace moko
