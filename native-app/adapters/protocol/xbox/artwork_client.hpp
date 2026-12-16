// Store display-catalog artwork adapter: ArtworkPort over an injected HTTP port.
#pragma once

#include "core/ports/artwork_port.hpp"
#include "core/ports/http_port.hpp"

namespace xs {

class XboxArtworkClient : public ports::ArtworkPort {
public:
    explicit XboxArtworkClient(ports::HttpPort &http) : http_(http) {}

    Result<std::vector<ports::ArtworkMeta>> fetch_meta(const std::vector<ProductId> &ids) override;
    Result<ports::ImageBytes> fetch_image(const std::string &key, const std::string &url) override;

private:
    ports::HttpPort &http_;
};

}  // namespace xs
