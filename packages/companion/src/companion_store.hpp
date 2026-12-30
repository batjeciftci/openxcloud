// Persistent companion pairing store (conf/companion.json) via ports::StoragePort.
// Enforces <= 32 KiB cap, O_NOFOLLOW regular-file checks, strict schema and OPENSSL_cleanse.
#pragma once

#include <cstddef>
#include <string>

#include "domain/companion.hpp"
#include "ports/storage_port.hpp"

namespace xs::companion {

inline constexpr const char *kCompanionStoreKey = "companion.json";

CompanionStoreData parse_companion_store_text(const std::string &text, bool *valid = nullptr);
std::string serialize_companion_store_text(const CompanionStoreData &data);
void cleanse_store_data(CompanionStoreData &data);

// Safe bounded file reader enforcing lstat + O_NOFOLLOW + fstat(S_ISREG) + max_bytes cap.
bool read_companion_file_bounded(const std::string &path, size_t max_bytes, std::string &out,
                                 bool *missing = nullptr);

class CompanionStore {
public:
    explicit CompanionStore(ports::StoragePort &storage) : storage_(storage) {}

    CompanionStoreData load(bool *valid = nullptr);
    bool save(const CompanionStoreData &data);
    bool wipe();

    static CompanionStoreData load_from_file(const std::string &path, bool *valid = nullptr);

private:
    ports::StoragePort &storage_;
};

}  // namespace xs::companion
