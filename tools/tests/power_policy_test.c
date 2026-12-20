#include "power_policy.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    // bits 0..3: active decoder, pet, background music, dimmed clock
    const int expected[16] = {
        160,320,240,320, 160,320,240,320,
         80,320,240,320, 160,320,240,320
    };
    for (unsigned state=0;state<16;++state) {
        int ceiling=power_ceiling_mhz(state&1,state&2,state&4,state&8);
        assert(ceiling==expected[state]);
    }
    puts("16 CPU policy states passed");
    return 0;
}
