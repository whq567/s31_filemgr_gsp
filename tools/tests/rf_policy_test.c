#include "rf_policy.h"
#include <assert.h>
int main(void)
{
    bool strong = false;
    assert(!rf_reduce(-34,false,&strong));
    assert(!rf_reduce(-61,false,&strong));
    assert(!rf_reduce(-60,false,&strong));
    assert(rf_reduce(-60,false,&strong));
    assert(rf_reduce(-66,true,&strong));
    assert(!rf_reduce(-67,true,&strong));
    assert(!rf_reduce(-34,false,&strong));
    assert(!rf_reduce(0,true,&strong));
    assert(!rf_reduce(-34,false,&strong));
    assert(!rf_reduce(-90,false,&strong));
}
