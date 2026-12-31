#include "online/run_file.h"

#include "online/run_pack.h"

#include <miniz.h>

namespace gh2::run_file
{
    std::optional<std::string> packed(const std::string &log)
    {
        const auto pack = run_pack::pack(log);
        if (!pack)
            return std::nullopt;
        size_t size = 0u;
        void *const deflated = tdefl_compress_mem_to_heap(
            pack->data(), pack->size(), &size,
            static_cast<int>(tdefl_create_comp_flags_from_zip_params(MZ_BEST_COMPRESSION, -MZ_DEFAULT_WINDOW_BITS, MZ_DEFAULT_STRATEGY)));
        if (!deflated)
            return std::nullopt;
        std::string out(static_cast<const char *>(deflated), size);
        mz_free(deflated);
        return out;
    }

    std::optional<std::string> text(const std::string &bytes)
    {
        if (bytes.starts_with("# ghcrun "))
            return bytes;
        size_t size = 0u;
        void *const inflated = tinfl_decompress_mem_to_heap(bytes.data(), bytes.size(), &size, 0);
        if (!inflated)
            return std::nullopt;
        const std::string pack(static_cast<const char *>(inflated), size);
        mz_free(inflated);
        return run_pack::unpack(pack);
    }
}
