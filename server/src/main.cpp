#include "application/hub.hpp"
#include "infrastructure/runtime.hpp"
#include "infrastructure/sqlite_store.hpp"
#include <csignal>
#include <iostream>
#include <sys/stat.h>

int main() {
    try {
        ::umask(0077);
        std::signal(SIGPIPE, SIG_IGN);
        const auto settings = readSettings();
        SqliteStore db(settings.database);
        FileStorage files(settings.database + ".files");
        const auto rtc = readLiveKit();
        Hub hub(db, files, settings.name, invitation(settings.database), settings.closed, rtc.get());
        return serve(settings, hub, files) ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "Krug: " << e.what() << '\n';
        return 1;
    }
}
