// Temporary probe: exercises MusicNasClient login + cache download outside the app.
#include "platform/windows/music_nas_client.h"

#include <windows.h>
#include <dpapi.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "vendor/nlohmann/json.hpp"

using nlohmann::json;

static std::string HexDecode(const std::string& hex) {
    std::string out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        out.push_back(static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return out;
}

static std::string Unprotect(const std::string& blob) {
    DATA_BLOB in{static_cast<DWORD>(blob.size()), reinterpret_cast<BYTE*>(const_cast<char*>(blob.data()))};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, 0, &out)) return {};
    std::string value(reinterpret_cast<char*>(out.pbData), out.cbData);
    LocalFree(out.pbData);
    return value;
}

int main() {
    std::ifstream file("D:\\soft\\lume116\\Data\\UserData\\music-nas\\account.json", std::ios::binary);
    if (!file) { std::puts("no account"); return 1; }
    std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const auto account = json::parse(text, nullptr, false);
    if (account.is_discarded()) { std::puts("bad account json"); return 1; }
    const auto server = account.value("server", std::string{});
    const auto user = account.value("user", std::string{});
    const auto password = Unprotect(HexDecode(account.value("secret", std::string{})));
    std::printf("server=%s user=%s passwordLen=%zu\n", server.c_str(), user.c_str(), password.size());

    lume::platform::MusicNasClient client;
    std::string failure;
    const auto cancelled = [] { return false; };
    if (!client.Login(server, user, password, cancelled, failure)) {
        std::printf("login failed: %s\n", failure.c_str());
        return 1;
    }
    std::puts("login ok");

    std::vector<lume::platform::NasSong> songs;
    if (!client.ListSongs(cancelled, songs, failure)) {
        std::printf("list failed: %s\n", failure.c_str());
        return 1;
    }
    std::printf("songs=%zu\n", songs.size());
    for (const auto& song : songs) {
        std::printf("id=%s title=%s artist=%s album=%s dur=%.3f cover=%s ext=%s\n",
            song.id.c_str(), song.title.c_str(), song.artist.c_str(), song.album.c_str(),
            song.duration, song.coverId.c_str(), song.extension.c_str());
    }
    if (!songs.empty()) {
        const auto cover = client.Cover(songs.front(), 400, cancelled);
        std::printf("cover bytes=%zu\n", cover.size());
        std::string error;
        const auto path = client.EnsureCached(songs.front(), cancelled, error);
        std::printf("cache path=%ls error=%s\n", path.c_str(), error.c_str());
        std::error_code ec;
        if (!path.empty()) std::printf("cache size=%llu\n", static_cast<unsigned long long>(std::filesystem::file_size(path, ec)));
    }
    return 0;
}

