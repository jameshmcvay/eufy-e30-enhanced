#include "h264_dimensions.h"
#include <stdint.h>
struct bits {const unsigned char *p;unsigned size,pos,bad;};
static uint32_t read_bits(struct bits *b,unsigned n){
 if(n>32||n>b->size*8-b->pos){b->bad=1;return 0;}
 uint32_t v=0;while(n--){v=(v<<1)|((b->p[b->pos/8]>>(7-b->pos%8))&1);b->pos++;}return v;
}
static uint32_t ue(struct bits *b){
 unsigned zeros=0;
 while(!b->bad&&!read_bits(b,1)){if(++zeros>30){b->bad=1;return 0;}}
 return b->bad?0:((1u<<zeros)-1)+read_bits(b,zeros);
}
static int32_t se(struct bits *b){uint32_t v=ue(b);return (v&1)?(int32_t)((v+1)/2):-(int32_t)(v/2);}
int h264_dimensions(const void *data,size_t size,unsigned *width,unsigned *height){
 if(!width||!height)return -1;
 *width=*height=0;
 if(!data||size<4||size>128)return -1;
 const unsigned char *nal=data;if((nal[0]&0x9f)!=7)return -1;
 unsigned char rbsp[128];unsigned used=0,zeros=0;
 for(size_t i=1;i<size;i++){
  unsigned c=nal[i];
  if(zeros==2&&c==3){if(i+1==size||nal[i+1]>3)return -1;zeros=0;continue;}
  rbsp[used++]=(unsigned char)c;zeros=c==0?(zeros<2?zeros+1:2):0;
 }
 struct bits b={rbsp,used,0,0};unsigned profile=read_bits(&b,8);
 (void)read_bits(&b,8);(void)read_bits(&b,8);if(ue(&b)>31)return -1;
 if(profile==100){
  if(ue(&b)!=1||ue(&b)!=0||ue(&b)!=0)return -1;
  (void)read_bits(&b,1);
  if(read_bits(&b,1))for(unsigned i=0;i<8;i++)if(read_bits(&b,1)){
   int last=8,next=8;
   for(unsigned j=0;j<(i<6?16u:64u);j++){
    if(next){int64_t sum=(int64_t)last+se(&b);next=(int)((sum%256+256)%256);}
    if(next)last=next;
   }
  }
 }else if(profile!=66&&profile!=77&&profile!=88)return -1;
 if(ue(&b)>12)return -1;
 unsigned order=ue(&b);
 if(order==0){if(ue(&b)>12)return -1;}
 else if(order==1){(void)read_bits(&b,1);(void)se(&b);(void)se(&b);unsigned n=ue(&b);if(n>255)return -1;while(n--)(void)se(&b);}
 else if(order!=2)return -1;
 if(ue(&b)>16)return -1;
 (void)read_bits(&b,1);
 uint64_t w=((uint64_t)ue(&b)+1)*16,h=((uint64_t)ue(&b)+1)*16;
 if(!read_bits(&b,1))return -1; /* camera profiles are progressive */
 (void)read_bits(&b,1);uint64_t crop[4]={0};
 if(read_bits(&b,1))for(unsigned i=0;i<4;i++)crop[i]=ue(&b);
 (void)read_bits(&b,1); /* VUI-present flag; VUI is outside this parser's scope. */
 uint64_t x=(crop[0]+crop[1])*2,y=(crop[2]+crop[3])*2;
 if(b.bad||x>=w||y>=h||w-x>16384||h-y>16384)return -1;
 *width=(unsigned)(w-x);*height=(unsigned)(h-y);return 0;
}
