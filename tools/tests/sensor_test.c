#include "sensor_math.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    unsigned mv, soc;
    uint8_t raw[] = {0x32,0x00,86};
    assert(battery_decode(raw,&mv,&soc) && mv==3904 && soc==86);
    raw[2]=101;
    assert(!battery_decode(raw,&mv,&soc));
    raw[2]=0;
    assert(battery_decode(raw,&mv,&soc) && soc==0);
    raw[0]=0;
    assert(!battery_decode(raw,&mv,&soc));
    assert(light_lux(0,120)==100 && light_lux(0xff,0xff)==54613);
    for (unsigned i=1;i<=55000;i++)
        assert(light_target(i)>=light_target(i-1) && light_target(i)<=100);
    light_filter_t f={0};
    int v=80;
    for (int i=0;i<40;i++) {
        int n=light_step(&f,0,v);
        assert(n<=v && v-n<=4 && n>=12);
        v=n;
    }
    assert(v<=14);
    for (int i=0;i<50;i++) {
        int n=light_step(&f,5000,v);
        assert(n>=v && n-v<=6 && n<=100);
        v=n;
    }
    assert(v>=98);
    f.ready=false;
    assert(light_step(&f,200,54)==54);
    puts("sensor conversion and brightness OK");
}
