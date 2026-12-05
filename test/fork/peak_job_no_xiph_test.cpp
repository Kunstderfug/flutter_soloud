#include "../../src/fork/fork_bindings.h"
#include <cassert>
#include <iostream>

int main() {
    uint64_t token = 0; SoloudPeakInfo info{};
    assert(soloud_peakCreate("no-io-needed.flac", 100, &token) == noError);
    assert(soloud_peakStep(token, &info) == notImplemented);
    assert(soloud_peakCancel(token) == noError);
    assert(soloud_peakStep(token, &info) == noError && info.state == 2);
    assert(soloud_peakClose(token) == noError);
    std::cout << "peak_job_no_xiph_test: PASS\n";
}
