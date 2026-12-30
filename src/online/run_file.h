#pragma once

// A run's file, as it is kept (dev/run_log.h) and sent (online/board_client.h):
// its log packed (run_pack.h) and deflated raw.

#include <optional>
#include <string>

namespace gh2::run_file
{
    // None for a text that is not a log's.
    std::optional<std::string> packed(const std::string &log);
    // A file's log, packed or the text itself; none for bytes of neither.
    std::optional<std::string> text(const std::string &bytes);
}
