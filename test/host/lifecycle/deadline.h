// A deadline for the host test binaries (both are built and run by run.sh).
//
// Each binary ends itself after LC_DEADLINE_S seconds (default 600, about 15 times a normal run; 0 turns
// the deadline off): SIGALRM's default action terminates the process. A caller that kills only run.sh's
// shell on its own timeout (Python's subprocess.run does) would otherwise leave the binary running, and a
// mutant that loops forever would then spin until the machine restarts. run.sh reports it as status 124.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <unistd.h>

inline bool armDeadline() {
    unsigned long seconds = 600;
    if (const char *s = std::getenv("LC_DEADLINE_S")) {
        char *end = nullptr;
        seconds = std::strtoul(s, &end, 10);
        if (*s < '0' || *s > '9' || *end || seconds > 86400) {
            std::fprintf(stderr, "LC_DEADLINE_S must be a whole number of seconds from 0 to 86400\n");
            return false;
        }
    }
    alarm(static_cast<unsigned>(seconds));
    return true;
}
