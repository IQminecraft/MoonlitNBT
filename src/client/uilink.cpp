//
// Moonlit Client - command layer -> UI layer callback (see uilink.hpp)
//
#include "uilink.hpp"

#include "../core/log.hpp"

#include <atomic>

namespace mc::uilink {
    namespace {
        std::atomic<OpenItemListFn> g_opener{nullptr};
    } // namespace

    void setItemListOpener(OpenItemListFn fn) { g_opener.store(fn); }

    bool openItemList(const std::string& filter) {
        const auto fn = g_opener.load();
        if (!fn) {
            log::warn("uilink: アイテム一覧のオープナが未登録です");
            return false;
        }
        fn(filter);
        return true;
    }

} // namespace mc::uilink
