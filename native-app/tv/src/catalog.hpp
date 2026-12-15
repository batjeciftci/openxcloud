// xCloud catalog REST: cloud titles from /v2/titles (merged across offering tokens) and optional waittime.
#pragma once

#include <string>
#include <vector>

#include "auth.hpp"
#include "cloud_model.hpp"

namespace xs {

// GET {base}/v2/titles for each logged-in offering (xgpuweb + xgpuwebf2p), merged by titleId and
// sorted by display name. Throws if no catalog request succeeded.
std::vector<CloudTitle> list_cloud_titles(Auth &auth);

// Best-effort GET {base}/v1/waittime/{titleId}; returns "" on any failure.
std::string fetch_wait_time(Auth &auth, const std::string &title_id);
// Recently played cloud titles (MRU): GET {base}/v2/titles/mru?mr=N -> ordered titleIds. Empty on failure.
std::vector<std::string> list_recent_title_ids(Auth &auth, int max = 25);

}  // namespace xs
