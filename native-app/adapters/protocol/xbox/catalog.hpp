// Xbox catalog adapter: CatalogPort over the xCloud/xHome REST endpoints. All wire parsing and
// vocabulary stays in this adapter; callers receive core domain values.
#pragma once

#include "core/ports/catalog_port.hpp"
#include "core/ports/http_port.hpp"
#include "core/ports/session_auth_port.hpp"

namespace xs {

class XboxCatalogClient : public ports::CatalogPort {
public:
    XboxCatalogClient(ports::HttpPort &http, ports::SessionAuthPort &auth) : http_(http), auth_(auth) {}

    Result<std::vector<Game>> list_games(CatalogOffering offering) override;
    Result<RecentlyPlayed> recently_played(int max) override;
    Result<std::vector<Console>> list_consoles() override;
    Result<std::string> wait_text(const GameId &game_id) override;
    ports::HomeCatalogData home_catalog(int recent_limit) override;

private:
    ports::HttpPort &http_;
    ports::SessionAuthPort &auth_;
};

}  // namespace xs
