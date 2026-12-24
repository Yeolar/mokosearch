#include <lmdb.h>

#include <iostream>
#include <string>

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: moko-lmdb-stats ENV_DIR\n";
    return 2;
  }
  MDB_env* env = nullptr;
  int rc = mdb_env_create(&env);
  if (rc != 0) {
    std::cerr << "mdb_env_create: " << mdb_strerror(rc) << "\n";
    return 1;
  }
  mdb_env_set_maxdbs(env, 16);
  rc = mdb_env_open(env, argv[1], MDB_RDONLY, 0);
  if (rc != 0) {
    std::cerr << "mdb_env_open: " << mdb_strerror(rc) << "\n";
    mdb_env_close(env);
    return 1;
  }
  MDB_envinfo info{};
  MDB_stat envStat{};
  mdb_env_info(env, &info);
  mdb_env_stat(env, &envStat);
  std::cout << "mapsize=" << static_cast<size_t>(info.me_mapsize)
            << " last_pgno=" << static_cast<size_t>(info.me_last_pgno)
            << " last_txnid=" << static_cast<size_t>(info.me_last_txnid)
            << " pagesize=" << envStat.ms_psize << "\n";

  MDB_txn* txn = nullptr;
  rc = mdb_txn_begin(env, nullptr, MDB_RDONLY, &txn);
  if (rc != 0) {
    std::cerr << "mdb_txn_begin: " << mdb_strerror(rc) << "\n";
    mdb_env_close(env);
    return 1;
  }
  const char* names[] = {"meta", "docs",   "docids",
                         "postings", "terms", "docterms"};
  for (const char* name : names) {
    MDB_dbi dbi{};
    rc = mdb_dbi_open(txn, name, 0, &dbi);
    if (rc != 0) {
      std::cout << name << ": error=" << mdb_strerror(rc) << "\n";
      continue;
    }
    MDB_stat stat{};
    rc = mdb_stat(txn, dbi, &stat);
    if (rc != 0) {
      std::cout << name << ": error=" << mdb_strerror(rc) << "\n";
      continue;
    }
    std::cout << name << ": entries=" << stat.ms_entries
              << " depth=" << stat.ms_depth
              << " branch_pages=" << stat.ms_branch_pages
              << " leaf_pages=" << stat.ms_leaf_pages
              << " overflow_pages=" << stat.ms_overflow_pages << "\n";
  }
  mdb_txn_abort(txn);
  mdb_env_close(env);
  return 0;
}
