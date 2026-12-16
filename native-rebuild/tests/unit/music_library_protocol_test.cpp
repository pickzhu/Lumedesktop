#include "core/ui/music_library_protocol.h"
#include <iostream>

int main() {
    using lume::ui::ParseMusicLibraryCommand;
    if (!ParseMusicLibraryCommand(LR"({"version":1,"scope":"music-library","action":"snapshot"})") ||
        !ParseMusicLibraryCommand(LR"({"version":1,"scope":"music-library","action":"revalidate"})") ||
        !ParseMusicLibraryCommand(LR"({"version":1,"scope":"music-library","action":"play","id":"local-123"})") ||
        !ParseMusicLibraryCommand(LR"({"version":1,"scope":"music-library","action":"page","offset":100,"limit":100})"))
        return 1;
    if (ParseMusicLibraryCommand(LR"({"version":1,"scope":"music-library","action":"revalidate","path":"Z:\\music"})"))
        return 1;
    const auto scoped = ParseMusicLibraryCommand(
        LR"({"version":1,"scope":"music-library","action":"page","offset":0,"limit":100,"account":"nas"})");
    if (!scoped || scoped->account != "nas" || scoped->offset != 0 || scoped->limit != 100) return 1;
    const auto local = ParseMusicLibraryCommand(
        LR"({"version":1,"scope":"music-library","action":"page","offset":0,"limit":100,"account":"local"})");
    if (!local || local->account != "local") return 1;
    for (const auto* value : {
        LR"({"version":1,"scope":"music-library","action":"page","offset":0,"limit":100,"account":"kugou"})",
        LR"({"version":1,"scope":"music-library","action":"page","offset":0,"limit":100,"account":3})",
        LR"({"version":1,"scope":"music-library","action":"page","offset":0,"limit":100,"account":"nas","path":"x"})",
        LR"({"version":1,"scope":"music-library","action":"play","id":"C:/private.mp3"})",
        LR"({"version":1,"scope":"music-library","action":"play","id":"local-1","path":"secret"})",
        LR"({"version":1,"scope":"music-library","action":"play","id":"local-1","id":"local-2"})",
        LR"({"version":1,"scope":"music-library","action":"play","id":"netease-1"})",
        LR"({"version":1,"scope":"music-library","action":"page","offset":-1,"limit":100})",
        LR"({"version":1,"scope":"music-library","action":"page","offset":0,"limit":101})",
        LR"({"version":1,"scope":"music-library","action":"visibility","visible":1})"})
        if (ParseMusicLibraryCommand(value)) return 1;
    std::cout << "music library protocol passed\n";
}
