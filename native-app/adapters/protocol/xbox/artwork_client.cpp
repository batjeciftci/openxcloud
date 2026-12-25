#include "adapters/protocol/xbox/artwork_client.hpp"

#include <initializer_list>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "adapters/protocol/xbox/xbox_protocol.hpp"
#include "adapters/protocol/xbox/xbox_wire_internal.hpp"
#include "core/ports/log_port.hpp"

namespace xs {
namespace {

using nlohmann::json;
using xbox_detail::string_field;

std::string pick_image(const json &images, std::initializer_list<const char *> purposes, int width, int height) {
    if (!images.is_array()) return "";
    for (const char *want : purposes) {
        for (const auto &image : images) {
            if (!image.is_object()) continue;
            if (string_field(image, "ImagePurpose") != want) continue;
            std::string uri = string_field(image, "Uri");
            if (uri.empty()) continue;
            if (uri.rfind("//", 0) == 0) uri = "https:" + uri;
            uri += "?w=" + std::to_string(width) + "&h=" + std::to_string(height) + "&format=jpg&q=85";
            return uri;
        }
    }
    return "";
}

}  // namespace

Result<std::vector<ports::ArtworkMeta>> XboxArtworkClient::fetch_meta(const std::vector<ProductId> &ids) {
    if (ids.empty()) return std::vector<ports::ArtworkMeta>{};
    std::string url = "https://displaycatalog.mp.microsoft.com/v7.0/products?bigIds=";
    for (size_t i = 0; i < ids.size(); i++) {
        if (i) url += ",";
        url += ids[i];
    }
    url += "&market=US&languages=en-US";
    ports::HttpRequest request;
    request.method = "GET";
    request.url = url;
    request.headers["Accept"] = "application/json";
    request.cancelled = cancel_check_;
    auto r = http_.send(request);
    if (!r || !r->ok()) {
        LOGD("art", "Store metadata batch failed (%ld)", r ? r->status : 0);
        return Result<std::vector<ports::ArtworkMeta>>::failure({"artwork.meta", "artwork.meta_failed"});
    }
    json body = json::parse(r->body, nullptr, false);
    std::vector<ports::ArtworkMeta> out;
    if (!body.is_object() || !body.contains("Products") || !body["Products"].is_array()) return out;
    for (const auto &product : body["Products"]) {
        if (!product.is_object()) continue;
        ports::ArtworkMeta meta;
        meta.id = string_field(product, "ProductId");
        if (meta.id.empty()) continue;
        if (product.contains("LocalizedProperties") && product["LocalizedProperties"].is_array() &&
            !product["LocalizedProperties"].empty() && product["LocalizedProperties"][0].is_object()) {
            const json &localized = product["LocalizedProperties"][0];
            meta.name = string_field(localized, "ProductTitle");
            if (meta.name.empty()) meta.name = string_field(localized, "ShortTitle");
            if (localized.contains("Images")) {
                meta.tile_url = pick_image(localized["Images"],
                                           {"BoxArt", "Poster", "FeaturePromotionalSquareArt"}, 360, 540);
                // 16:9 key/hero art only; never reuse a portrait Poster as a full-bleed backdrop.
                meta.hero_url = pick_image(localized["Images"],
                                           {"SuperHeroArt", "BrandedKeyArt", "TitledHeroArt"}, 1280, 720);
            }
        }
        Game rich;
        apply_display_catalog_metadata(product, rich);
        meta.publisher = std::move(rich.publisher);
        meta.description = std::move(rich.description);
        meta.genre = std::move(rich.genre);
        meta.age_rating = std::move(rich.age_rating);
        meta.supported_language_count = rich.supported_language_count;
        meta.capabilities = rich.capabilities;
        if (!meta.name.empty() || !meta.tile_url.empty()) out.push_back(std::move(meta));
    }
    LOGD("art", "Metadata batch: %zu products, %zu updated", ids.size(), out.size());
    return out;
}

Result<ports::ImageBytes> XboxArtworkClient::fetch_image(const std::string &, const std::string &url) {
    ports::HttpRequest request;
    request.method = "GET";
    request.url = url;
    request.headers["Accept"] = "image/*";
    request.cancelled = cancel_check_;
    auto r = http_.send(request);
    if (!r) return Result<ports::ImageBytes>::failure(r.error());
    ports::ImageBytes image;
    if (r->ok()) image.bytes = r->body;
    image.ok = r->ok() && !r->body.empty();
    return image;
}

}  // namespace xs
