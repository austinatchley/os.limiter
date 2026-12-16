// Built only with -DOSL_RTSAN=ON. Proves the RealtimeSanitizer build is live: this program allocates
// inside an OSL_NONBLOCKING function, so it must abort. CTest expects it to fail (WILL_FAIL).
#include <cstdio>
#include <vector>

#include "osl/Limiter.h"

static double allocateInRealtimeContext(int n) noexcept OSL_NONBLOCKING {
    std::vector<double> v(static_cast<size_t>(n), 1.0);
    asm volatile("" : : "r"(v.data()) : "memory");   // keep the allocation from being optimised away
    return v[0];
}

int main() {
    std::printf("%g\n", allocateInRealtimeContext(64));
    std::puts("RealtimeSanitizer did not stop an allocation in a nonblocking function");
    return 0;
}
