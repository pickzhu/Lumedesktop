#pragma once
#include "core/music/music_provider_account.h"
#include <filesystem>

namespace lume::music::auth {
// Each provider uses a separate, path-bound current-user DPAPI file.
Json LoadCredentials(const std::filesystem::path& root, Provider);
void SaveCredentials(const std::filesystem::path& root, Provider, const Json&);
void ClearCredentials(const std::filesystem::path& root, Provider);
// Public profile cache (user id, nickname, avatar URL, status) so a saved account
// can be shown before the network answers. Holds no secret and no music data.
Json LoadAccountIdentity(const std::filesystem::path& root);
void SaveAccountIdentity(const std::filesystem::path& root, const Json& identity);
}  // namespace lume::music::auth
