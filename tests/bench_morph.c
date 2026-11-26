/* Silent CPU-only check of the transition path; it never opens ALSA. */
#define _POSIX_C_SOURCE 200809L
#include "tracker.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#define BLOCKS 6000
static int send(void *ctx, int port, uint8_t status, uint8_t a, uint8_t b, int offset) {
    (void)ctx;(void)port;(void)status;(void)a;(void)b;(void)offset; return 1;
}
static uint64_t ns(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t); return (uint64_t)t.tv_sec*1000000000u+t.tv_nsec; }
static int compare(const void *a,const void *b) { uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b; return (x>y)-(x<y); }
int main(void) {
 TbEngine *e=calloc(1,sizeof *e); uint64_t *times=calloc(BLOCKS,sizeof *times); if(!e||!times)return 1;
 tb_init(e,send,NULL);
 for(int t=0;t<TB_TRACKS;t++) for(int i=0;i<16;i++){ e->pattern.track[t].step[i].note=48+t; e->pattern.track[t].step[i].velocity=100; }
 tb_select_pattern(e,1);
 for(int t=0;t<TB_TRACKS;t++) for(int i=0;i<16;i++){ e->pattern.track[t].step[i].note=60+t; e->pattern.track[t].step[i].velocity=100; }
 tb_select_pattern(e,0); e->launch_mode=2; e->launch_bars=3; e->launch_seed=42;
 TbClock c={.bpm=120,.sample_rate=44100,.frames=128,.playing=1,.valid=1,.time_sig_numerator=4,.time_sig_denominator=4};
 tb_process(e,&c); tb_launch_pattern(e,1);
 for(int i=0;i<BLOCKS;i++){ c.ppq=i*128.0*120.0/(60.0*44100.0); uint64_t start=ns();tb_process(e,&c);times[i]=ns()-start; }
 qsort(times,BLOCKS,sizeof *times,compare);
 printf("silent engine CPU per 128-frame block: median %.1f us, p99 %.1f us, max %.1f us\n", times[BLOCKS/2]/1000.0,times[BLOCKS*99/100]/1000.0,times[BLOCKS-1]/1000.0);
 free(times);free(e);return 0;
}
