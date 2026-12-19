#pragma once
//
// Moonlit Client - NoPhotoTransfer module (World)
// ------------------------------------------------
// Suppresses the PhotoTransfer request that the photo-item draw path sends
// to the (integrated) server when the local photo file / photomanifest
// check fails. On the retail build the server-side handler for that
// request is broken and the internal server dies ("ホストから切断").
//
// The draw itself only needs the local file (<base>/photo_items/<name>
// plus a photomanifest SHA-256 entry), so while this module is ON the
// existence check is answered locally: hasPhoto() is called directly and
// the manager's unordered_map<string,int> state node is updated exactly
// as the original would (hasPhoto -> state 2 / return 1, missing ->
// state 1 / return 0, state 2 -> return 2), without ever
// building/sending the transfer packet. Nodes are never inserted; a
// missing node is answered from a local cache and re-checked
// periodically. Default OFF; when OFF the detour is a plain passthrough.
//
#include "module.hpp"

namespace mc::modules {

    class NoPhotoTransfer : public IModule {
    public:
        NoPhotoTransfer();
        ~NoPhotoTransfer() override;

        void onEnable() override;
        void onDisable() override;
    };

} // namespace mc::modules
