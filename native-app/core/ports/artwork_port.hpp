// Artwork port: cover/hero metadata and image bytes with cache limits.
#pragma once

#include <string>
#include <vector>

#include "domain/errors.hpp"
#include "domain/game.hpp"

namespace xs::ports {

struct ArtworkMeta {
    ProductId id;
    std::string name;
    std::string tile_url;
    std::string hero_url;
};

struct ImageBytes {
    std::string bytes;
    bool ok = false;
};

class ArtworkPort {
public:
    virtual ~ArtworkPort() = default;
    virtual Result<std::vector<ArtworkMeta>> fetch_meta(const std::vector<ProductId> &ids) = 0;
    virtual Result<ImageBytes> fetch_image(const std::string &key, const std::string &url) = 0;
};

}  // namespace xs::ports
