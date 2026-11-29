#include "keyboard_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef struct { unsigned char messages[256][3]; int count; int fail; } Log;
static int send(void *ctx, const uint8_t *m, int n) { Log *l=ctx; assert(n==3); if(l->fail) { --l->fail; return 0; } memcpy(l->messages[l->count++],m,3); return 1; }
int main(void) {
 TBKeys k; Log l={0}; tbkeys_init(&k); assert(k.base==60);
 tbkeys_key(&k,0,1,0,0,send,&l); assert(!l.count);
 tbkeys_key(&k,0,1,0,1,send,&l); assert(l.count==1 && l.messages[0][0]==0x90 && l.messages[0][1]==60);
 tbkeys_key(&k,0,1,1,1,send,&l); assert(l.count==1);
 tbkeys_key(&k,7,1,0,1,send,&l); assert(k.base==72);
 tbkeys_key(&k,0,0,0,0,send,&l); assert(l.count==2 && l.messages[1][0]==0x80 && l.messages[1][1]==60);
 tbkeys_key(&k,13,1,0,1,send,&l); assert(l.count==3 && l.messages[2][1]==73);
 l.fail=1; tbkeys_release(&k,send,&l); assert(k.held[13] && l.count==3);
 tbkeys_release(&k,send,&l); assert(!k.held[13] && l.messages[3][0]==0x80 && l.messages[3][1]==73);
 tbkeys_key(&k,124,1,0,1,send,&l); assert(l.count==6 && l.messages[4][0]==0xb0 && l.messages[4][1]==119 && l.messages[4][2]==92 && l.messages[5][2]==2);
 tbkeys_key(&k,125,1,1,1,send,&l); assert(l.count==8 && l.messages[7][2]==4);
 tbkeys_key(&k,51,1,0,1,send,&l); assert(l.count==10 && l.messages[9][2]==5);
 tbkeys_key(&k,51,1,1,1,send,&l); assert(l.count==10);
 tbkeys_command(6,send,&l); tbkeys_command(7,send,&l);
 assert(l.count==14 && l.messages[11][2]==6 && l.messages[13][2]==7);
 for(int i=0;i<30;i++)tbkeys_key(&k,6,1,0,1,send,&l); assert(k.base==0);
 for(int i=0;i<30;i++)tbkeys_key(&k,7,1,0,1,send,&l); assert(k.base==120);
 tbkeys_key(&k,37,1,0,1,send,&l); assert(l.count==14);
 const int piano[] = {0, 13, 1, 14, 2, 3, 17, 5, 16, 4, 32, 38, 40, 31, 37};
 tbkeys_init(&k); memset(&l,0,sizeof l);
 for (int i=0;i<15;i++) {
   tbkeys_key(&k,piano[i],1,0,1,send,&l);
   assert(l.messages[2*i][0]==0x90 && l.messages[2*i][1]==60+i);
   tbkeys_key(&k,piano[i],0,0,1,send,&l);
   assert(l.messages[2*i+1][0]==0x80 && l.messages[2*i+1][1]==60+i);
 }
 tbkeys_init(&k); memset(&l,0,sizeof l);
 tbkeys_shift(&k,1,send,&l);
 assert(k.shift_sent && l.count==2 && l.messages[0][2]==92 && l.messages[1][2]==8);
 tbkeys_shift(&k,1,send,&l); /* refresh while the key remains down */
 assert(k.shift_sent && l.count==4 && l.messages[3][2]==8);
 l.fail=1; tbkeys_shift(&k,0,send,&l);
 assert(k.shift_sent && l.count==4); /* failed release remains retryable */
 tbkeys_release(&k,send,&l);
 assert(!k.shift_sent && l.count==6 && l.messages[5][2]==9);
 tbkeys_shift(&k,0,send,&l); assert(l.count==6);
 tbkeys_key(&k,36,1,0,1,send,&l); /* Return opens the current step once. */
 tbkeys_key(&k,36,1,1,1,send,&l);
 tbkeys_key(&k,53,1,0,0,send,&l); /* Viewer is not frontmost. */
 assert(l.count==8 && l.messages[6][2]==TB_REMOTE_PREFIX && l.messages[7][2]==TB_REMOTE_OPEN_STEP);
 tbkeys_key(&k,76,1,0,1,send,&l);
 tbkeys_key(&k,53,1,0,1,send,&l);
 tbkeys_command(TB_REMOTE_UNDO,send,&l);
 tbkeys_command(TB_REMOTE_REDO,send,&l);
 assert(l.count==16 && l.messages[9][2]==TB_REMOTE_OPEN_STEP && l.messages[11][2]==TB_REMOTE_CLOSE_POPUP);
 assert(l.messages[13][2]==TB_REMOTE_UNDO && l.messages[15][2]==TB_REMOTE_REDO);
 tbkeys_toggle(&k,1,send,&l);
 assert(k.toggle_sent && l.messages[17][2]==TB_REMOTE_TOGGLE_DOWN);
 tbkeys_release(&k,send,&l);
 assert(!k.toggle_sent && l.messages[19][2]==TB_REMOTE_TOGGLE_UP);
 tbkeys_command(TB_REMOTE_SELECT_ALL,send,&l);
 tbkeys_command(TB_REMOTE_CUT,send,&l);
 tbkeys_command(TB_REMOTE_TRANSPOSE_UP,send,&l);
 tbkeys_command(TB_REMOTE_TRANSPOSE_DOWN,send,&l);
 assert(l.messages[21][2]==TB_REMOTE_SELECT_ALL && l.messages[23][2]==TB_REMOTE_CUT);
 assert(l.messages[25][2]==TB_REMOTE_TRANSPOSE_UP && l.messages[27][2]==TB_REMOTE_TRANSPOSE_DOWN);
 puts("Mac keyboard mapping and release tests passed");
}
