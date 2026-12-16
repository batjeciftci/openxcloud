#include "adapters/storage/file/file_storage.hpp"

#include <fstream>
#include <iterator>

#include "adapters/storage/file/atomic_file.hpp"

namespace xs::storage {

std::string FileStorage::path_for(const std::string &key) const {
    return root_ + "/" + key;
}

Result<std::optional<std::string>> FileStorage::load(const std::string &key) {
    std::ifstream f(path_for(key), std::ios::binary);
    if (!f) return std::optional<std::string>{};
    std::string value((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return std::optional<std::string>{std::move(value)};
}

Result<void> FileStorage::save(const std::string &key, const std::string &value) {
    try {
        atomic_write_file(path_for(key), value, 0600);
    } catch (...) {
        return Result<void>::failure({"storage.write_failed", "storage.write_failed"});
    }
    return Result<void>{};
}

Result<void> FileStorage::remove(const std::string &key) {
    if (!remove_file(path_for(key))) return Result<void>::failure({"storage.remove_failed", "storage.remove_failed"});
    return Result<void>{};
}

std::string FileStorage::cache_path(const std::string &key) {
    return root_ + "/cache/" + key;
}

}  // namespace xs::storage
