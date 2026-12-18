// Self-check for the PSI parser.
#include <cassert>
#include <cstdio>

#include "psi.hpp"

int main() {
    const char* ok =
        "some avg10=0.00 avg60=0.00 avg300=0.00 total=626774\n"
        "full avg10=0.00 avg60=0.00 avg300=0.00 total=589808\n";
    assert(parse_psi_some_total(ok) == 626774ULL);

    // "full" alone is not enough; we want "some".
    assert(!parse_psi_some_total("full avg10=0.00 total=5\n"));
    assert(!parse_psi_some_total(""));
    assert(!parse_psi_some_total("some avg10=0.00\n"));       // no total
    assert(!parse_psi_some_total("some total=abc\n"));        // not a number

    // Missing file -> unavailable, not a crash.
    MemPressureSampler missing("/nonexistent/pressure");
    assert(!missing.sample());

    std::puts("psi_test: ok");
}
