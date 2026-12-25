// Artwork port: cover/hero metadata and image bytes with cache limits.
#pragma once

#include <functional>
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
    std::string publisher;
    std::string description;
    std::string genre;
    std::string age_rating;
    int supported_language_count = 0;
    GameCapabilities capabilities;
};

struct ImageBytes {
    std::string bytes;
    bool ok = false;
};

class ArtworkPort {
public:
    using CancelCheck = std::function<bool()>;
    virtual ~ArtworkPort() = default;
    // Installed by the artwork service so an active HTTP fetch can abort on suspend.
    virtual void set_cancel_check(CancelCheck cancelled) { (void)cancelled; }
    virtual Result<std::vector<ArtworkMeta>> fetch_meta(const std::vector<ProductId> &ids) = 0;
    virtual Result<ImageBytes> fetch_image(const std::string &key, const std::string &url) = 0;
};

}  // namespace xs::ports
