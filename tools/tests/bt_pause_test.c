#include "bt_pause.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    bt_pause_t p = {.up=true};
    assert(bt_pause_step(&p, false,true,true,true,0)==BT_KEEP);
    assert(bt_pause_step(&p, true,false,true,true,1)==BT_KEEP);
    assert(bt_pause_step(&p, false,true,true,false,UINT32_MAX-9)==BT_PAUSE);
    assert(bt_pause_step(&p, true,false,true,true,8)==BT_RESUME);
    assert(bt_pause_step(&p, true,false,true,true,9)==BT_KEEP);
    assert(bt_pause_step(&p, false,true,true,false,10)==BT_PAUSE);
    assert(bt_pause_step(&p, true,false,true,true,60010)==BT_KEEP);
    assert(bt_pause_step(&p, false,false,true,false,61000)==BT_PAUSE);
    assert(bt_pause_step(&p, true,false,true,true,62000)==BT_KEEP);
    assert(bt_pause_step(&p, false,true,true,false,63000)==BT_PAUSE);
    assert(bt_pause_step(&p, false,true,false,false,63100)==BT_KEEP);
    assert(bt_pause_step(&p, true,false,true,true,64000)==BT_KEEP);
    puts("bt pause OK");
}
