#include "application/hub.hpp"
#include "infrastructure/runtime.hpp"
#include "infrastructure/sqlite_store.hpp"
#include "infrastructure/udp_server.hpp"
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
        UdpServer udp(settings.host, settings.udpPorts);
        Hub hub(db, files, settings.name, invitation(settings.database), settings.closed, &udp);
        struct StopUdp {
            UdpServer& server;
            ~StopUdp() { server.stop(); }
        } stopUdp{udp};
        udp.start(hub);
        return serve(settings, hub, files) ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "Krug: " << e.what() << '\n';
        return 1;
    }
}
