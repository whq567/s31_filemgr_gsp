#include "transfer_path.h"
#include <assert.h>
int main(void)
{
    char name[NAME_LIMIT+1];
    assert(media_decode(0,"e79bb8e789872e4a5047",name));
    assert(!strcmp(name,"相片.JPG"));
    assert(media_name_ok(1,"歌曲.FLAC"));
    assert(media_name_ok(2,"分段.001.avi"));
    assert(media_name_ok(3,"海岛.epub"));
    assert(media_name_ok(4,"file.txt"));
    assert(!media_name_ok(0,"a.avi"));
    assert(!media_name_ok(4,"config/settings.txt"));
    assert(!media_name_ok(4,"..\\config\\settings.txt"));
    assert(!media_name_ok(4,".temp.jpg"));
    assert(!media_name_ok(4,"secret.json"));
    assert(!media_name_ok(3,"CONFI~1.TXT"));
    assert(!media_decode(0,"002e6a7067",name));
    assert(!media_decode(0,"c0af2e6a7067",name));
    assert(!media_decode(0,"2f612e6a7067",name));
    assert(!media_decode(0,"1",name));
    assert(!media_decode(DIR_COUNT,"612e6a7067",name));
    assert(!media_name_ok(4,"file.jpg "));
    assert(!media_name_ok(4,"file\n.jpg"));
    return 0;
}
