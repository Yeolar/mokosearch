#include "moko/storage/Lmdb.h"

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <lmdb.h>
#include <unistd.h>

namespace moko {
namespace storage {
namespace {

class LmdbTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    path_ = std::filesystem::temp_directory_path() /
            ("moko-lmdb-test-" + std::to_string(::getpid()) + "-" +
             info->name());
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }

  std::filesystem::path path_;
};

MDB_dbi createTestDbi(LmdbEnv& env, const char* name = "test") {
  LmdbTxn txn(env.get(), true);
  MDB_dbi dbi{};
  lmdbOpenDbi(txn.get(), name, MDB_CREATE, &dbi);
  txn.commit();
  return dbi;
}

TEST_F(LmdbTest, EnvValidationAndReopen) {
  const std::filesystem::path filePath(path_.string() + "-file");
  {
    std::ofstream file(filePath);
    file << "not a directory";
  }
  EXPECT_THROW(LmdbEnv(filePath.string(), size_t{1} << 20, 16, true),
               std::invalid_argument);
  std::filesystem::remove(filePath);

  EXPECT_THROW(LmdbEnv(path_.string(), size_t{1} << 20, 0, true),
               std::invalid_argument);
  EXPECT_THROW(LmdbEnv(path_.string(), 0, 16, true), std::invalid_argument);

  {
    LmdbEnv env(path_.string(), size_t{1} << 20, 16, true);
    EXPECT_NE(env.get(), nullptr);
    EXPECT_EQ(env.path(), path_.string());
    EXPECT_GT(env.maxKeySize(), 0u);
    const MDB_dbi dbi = createTestDbi(env);
    LmdbTxn txn(env.get(), true);
    lmdbPut(txn.get(), dbi, "key", "value");
    txn.commit();
  }
  {
    LmdbEnv env(path_.string(), size_t{2} << 20, 16, false);
    LmdbTxn txn(env.get(), false);
    MDB_dbi dbi{};
    lmdbOpenDbi(txn.get(), "test", 0, &dbi);
    std::string value;
    ASSERT_TRUE(lmdbGet(txn.get(), dbi, "key", &value));
    EXPECT_EQ(value, "value");
  }
}

TEST_F(LmdbTest, ReadWriteViewsAndErase) {
  LmdbEnv env(path_.string(), size_t{1} << 20, 16, true);
  const MDB_dbi dbi = createTestDbi(env);
  {
    LmdbTxn txn(env.get(), true);
    lmdbPut(txn.get(), dbi, "alpha", "one");
    lmdbPut(txn.get(), dbi, "beta", "two");
    lmdbPut(txn.get(), dbi, "empty", "");
    txn.commit();
  }
  {
    LmdbTxn txn(env.get(), false);
    std::string value = "unchanged";
    EXPECT_FALSE(lmdbGet(txn.get(), dbi, "missing", &value));
    EXPECT_EQ(value, "unchanged");
    EXPECT_TRUE(lmdbGet(txn.get(), dbi, "alpha", &value));
    EXPECT_EQ(value, "one");

    value = "unchanged";
    EXPECT_TRUE(lmdbGet(txn.get(), dbi, "empty", &value));
    EXPECT_TRUE(value.empty());
    EXPECT_TRUE(lmdbGet(txn.get(), dbi, "alpha", nullptr));
    EXPECT_FALSE(lmdbGet(txn.get(), dbi, "missing", nullptr));

    std::string_view view;
    EXPECT_TRUE(lmdbGetView(txn.get(), dbi, "beta", &view));
    EXPECT_EQ(view, "two");
    EXPECT_TRUE(lmdbGetView(txn.get(), dbi, "empty", &view));
    EXPECT_TRUE(view.empty());
    EXPECT_FALSE(lmdbGetView(txn.get(), dbi, "missing", &view));
    EXPECT_TRUE(lmdbGetView(txn.get(), dbi, "alpha", nullptr));

    EXPECT_TRUE(lmdbHas(txn.get(), dbi, "alpha"));
    EXPECT_FALSE(lmdbHas(txn.get(), dbi, "missing"));
    EXPECT_THROW(lmdbGetView(txn.get(), dbi, "", &view),
                 std::invalid_argument);
    EXPECT_THROW(lmdbGet(txn.get(), dbi, "", &value),
                 std::invalid_argument);
    EXPECT_THROW(lmdbHas(txn.get(), dbi, ""), std::invalid_argument);
  }
  {
    LmdbTxn txn(env.get(), true);
    lmdbPut(txn.get(), dbi, "alpha", "ONE");
    EXPECT_TRUE(lmdbErase(txn.get(), dbi, "beta"));
    EXPECT_FALSE(lmdbErase(txn.get(), dbi, "beta"));
    EXPECT_THROW(lmdbPut(txn.get(), dbi, "", "x"), std::invalid_argument);
    EXPECT_THROW(lmdbErase(txn.get(), dbi, ""), std::invalid_argument);
    txn.commit();
  }
  {
    LmdbTxn txn(env.get(), false);
    std::string value;
    ASSERT_TRUE(lmdbGet(txn.get(), dbi, "alpha", &value));
    EXPECT_EQ(value, "ONE");
    EXPECT_FALSE(lmdbHas(txn.get(), dbi, "beta"));
    EXPECT_TRUE(lmdbHas(txn.get(), dbi, "empty"));
  }
}

TEST_F(LmdbTest, RejectsEmptyKeysAndOversizedKeys) {
  LmdbEnv env(path_.string(), size_t{1} << 20, 16, true);
  const MDB_dbi dbi = createTestDbi(env);
  {
    LmdbTxn txn(env.get(), true);
    const std::string tooLong(env.maxKeySize() + 1, 'k');
    EXPECT_THROW(lmdbPut(txn.get(), dbi, tooLong, "x"),
                 std::runtime_error);
  }
}

TEST_F(LmdbTest, OpenNamedDbiAndMissingDbi) {
  LmdbEnv env(path_.string(), size_t{1} << 20, 16, true);
  {
    LmdbTxn txn(env.get(), true);
    MDB_dbi dbi{};
    lmdbOpenDbi(txn.get(), "named", MDB_CREATE, &dbi);
    lmdbPut(txn.get(), dbi, "k", "v");
    txn.commit();
  }
  {
    LmdbTxn txn(env.get(), false);
    MDB_dbi dbi{};
    lmdbOpenDbi(txn.get(), "named", 0, &dbi);
    std::string value;
    ASSERT_TRUE(lmdbGet(txn.get(), dbi, "k", &value));
    EXPECT_EQ(value, "v");
  }
  {
    LmdbTxn txn(env.get(), false);
    MDB_dbi missing{};
    EXPECT_THROW(lmdbOpenDbi(txn.get(), "missing", 0, &missing),
                 std::runtime_error);
  }
}

TEST_F(LmdbTest, TransactionAbortAndDoubleCommit) {
  LmdbEnv env(path_.string(), size_t{1} << 20, 16, true);
  const MDB_dbi dbi = createTestDbi(env);
  {
    LmdbTxn txn(env.get(), true);
    lmdbPut(txn.get(), dbi, "rolled-back", "x");
  }
  {
    LmdbTxn txn(env.get(), false);
    EXPECT_FALSE(lmdbHas(txn.get(), dbi, "rolled-back"));
  }
  {
    LmdbTxn txn(env.get(), true);
    txn.commit();
    EXPECT_THROW(txn.commit(), std::logic_error);
  }
}

TEST_F(LmdbTest, CursorIteratesInKeyOrder) {
  LmdbEnv env(path_.string(), size_t{1} << 20, 16, true);
  const MDB_dbi dbi = createTestDbi(env);
  {
    LmdbTxn txn(env.get(), true);
    lmdbPut(txn.get(), dbi, "c", "3");
    lmdbPut(txn.get(), dbi, "a", "1");
    lmdbPut(txn.get(), dbi, "ab", "12");
    lmdbPut(txn.get(), dbi, "b", "2");
    txn.commit();
  }
  LmdbTxn txn(env.get(), false);
  LmdbCursor cursor(txn.get(), dbi);
  MDB_val key{};
  MDB_val value{};
  std::vector<std::string> keys;
  std::vector<std::string> values;
  int rc = mdb_cursor_get(cursor.get(), &key, &value, MDB_FIRST);
  while (rc == 0) {
    keys.emplace_back(static_cast<const char*>(key.mv_data), key.mv_size);
    values.emplace_back(static_cast<const char*>(value.mv_data),
                        value.mv_size);
    rc = mdb_cursor_get(cursor.get(), &key, &value, MDB_NEXT);
  }
  EXPECT_EQ(rc, MDB_NOTFOUND);
  EXPECT_EQ(keys, (std::vector<std::string>{"a", "ab", "b", "c"}));
  EXPECT_EQ(values, (std::vector<std::string>{"1", "12", "2", "3"}));
}

TEST_F(LmdbTest, SnapshotReadIsolation) {
  LmdbEnv env(path_.string(), size_t{1} << 20, 16, true);
  const MDB_dbi dbi = createTestDbi(env);
  {
    LmdbTxn txn(env.get(), true);
    lmdbPut(txn.get(), dbi, "k", "old");
    txn.commit();
  }
  {
    LmdbTxn read(env.get(), false);
    std::string value;
    ASSERT_TRUE(lmdbGet(read.get(), dbi, "k", &value));
    EXPECT_EQ(value, "old");

    std::string writerError;
    std::thread writer([&] {
      try {
        LmdbTxn txn(env.get(), true);
        lmdbPut(txn.get(), dbi, "k", "new");
        txn.commit();
      } catch (const std::exception& error) {
        writerError = error.what();
      }
    });
    writer.join();
    ASSERT_TRUE(writerError.empty()) << writerError;

    ASSERT_TRUE(lmdbGet(read.get(), dbi, "k", &value));
    EXPECT_EQ(value, "old");
  }
  {
    LmdbTxn read(env.get(), false);
    std::string value;
    ASSERT_TRUE(lmdbGet(read.get(), dbi, "k", &value));
    EXPECT_EQ(value, "new");
  }
}

TEST(LmdbErrorTest, FormatsActionAndMapFullHint) {
  const std::string full = lmdbError("put", MDB_MAP_FULL);
  EXPECT_EQ(full.rfind("moko lmdb: put:", 0), 0u);
  EXPECT_NE(full.find("reopen the shard with a larger "
                      "ShardOptions::mapSizeBytes"),
            std::string::npos);

  const std::string missing = lmdbError("get", MDB_NOTFOUND);
  EXPECT_EQ(missing.rfind("moko lmdb: get:", 0), 0u);
  EXPECT_EQ(missing.find("reopen the shard"), std::string::npos);
}

}  // namespace
}  // namespace storage
}  // namespace moko
