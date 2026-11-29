#include "hevc_config.h"
#include "recording_memory.h"
#include <stdint.h>
struct bits {unsigned char rbsp[1024];size_t size,bit;int bad;};
static int unpack(struct bits *b,const unsigned char *p,size_t n,unsigned type){
 memset(b,0,sizeof(*b));
 if(!p||n<3||n>1024||(p[0]&129)||((p[0]>>1)&63)!=type||p[1]!=1)return -1;
 unsigned zeros=0;
 for(size_t i=2;i<n;i++){
  unsigned v=p[i];
  if(zeros>=2&&v==3){
   if(i+1==n||p[i+1]>3)return -1;
   zeros=0;continue;
  }
  b->rbsp[b->size++]=(unsigned char)v;zeros=v==0?zeros+1:0;
 }
 return 0;
}
static unsigned get(struct bits *b,unsigned n){
 if(n>32||b->bit>b->size*8||n>b->size*8-b->bit){b->bad=1;return 0;}
 unsigned v=0;while(n--){v=(v<<1)|((b->rbsp[b->bit/8]>>(7-b->bit%8))&1);b->bit++;}return v;
}
static unsigned ue(struct bits *b){
 unsigned zeros=0;
 while(!b->bad&&!get(b,1)){if(++zeros>24){b->bad=1;return 0;}}
 return ((1u<<zeros)-1)+get(b,zeros);
}
static int ptl(struct bits *b,unsigned char out[12]){
 for(unsigned i=0;i<12;i++)out[i]=(unsigned char)get(b,8);
 /* Main profile, no profile space. High tier is permitted. */
 return b->bad||(out[0]&0xdf)!=1?-1:0;
}
static void be16(unsigned char *p,unsigned v){p[0]=(unsigned char)(v>>8);p[1]=(unsigned char)v;}
int hevc_config_make(struct hevc_config *out,const void *vp,size_t nv,
                     const void *sp,size_t ns,const void *pp,size_t np){
 if(!out)return -1;
 memset(out,0,sizeof(*out));
 struct bits b;unsigned char vptl[12],sptl[12];
 if(unpack(&b,vp,nv,32))return -1;
 unsigned vid=get(&b,4);get(&b,2);
 unsigned layers=get(&b,6),sub=get(&b,3),nested=get(&b,1),reserved=get(&b,16);
 if(layers||sub||!nested||reserved!=65535||ptl(&b,vptl))return -1;
 if(unpack(&b,sp,ns,33))return -1;
 if(get(&b,4)!=vid)return -1;
 sub=get(&b,3);nested=get(&b,1);
 if(sub||!nested||ptl(&b,sptl)||memcmp(vptl,sptl,12))return -1;
 unsigned sid=ue(&b),chroma=ue(&b),width=ue(&b),height=ue(&b);
 if(sid>15||chroma!=1||!width||!height||width>65535||height>65535)return -1;
 unsigned left=0,right=0,top=0,bottom=0;
 if(get(&b,1)){left=ue(&b);right=ue(&b);top=ue(&b);bottom=ue(&b);}
 if(left>width/2||right>width/2||top>height/2||bottom>height/2||
    (left+right)*2>=width||(top+bottom)*2>=height)return -1;
 unsigned depth_y=ue(&b),depth_c=ue(&b),poc=ue(&b);
 if(depth_y||depth_c||poc>12)return -1;
 get(&b,1); /* With one temporal layer both ordering loops have one entry. */
 unsigned buffering=ue(&b),reorder=ue(&b);ue(&b);
 if(b.bad||buffering>16||reorder)return -1;
 if(unpack(&b,pp,np,34))return -1;
 unsigned pid=ue(&b),psid=ue(&b);
 if(b.bad||pid>63||psid!=sid)return -1;
 if(nv+ns+np+38>sizeof(out->hvcc))return -1;
 unsigned char *h=out->hvcc;h[0]=1;memcpy(h+1,sptl,12);
 h[13]=0xf0;h[14]=0; /* no spatial-segmentation restriction */
 h[15]=0xfc;h[16]=0xfd;h[17]=0xf8;h[18]=0xf8;
 h[19]=h[20]=0; /* source timestamps determine frame rate */
 h[21]=0x0f; /* one temporal layer, nested, four-byte NAL lengths */
 h[22]=3;size_t at=23;
 const void *sets[]={vp,sp,pp};size_t sizes[]={nv,ns,np};
 for(unsigned i=0;i<3;i++){
  h[at++]=(unsigned char)(128|32|i);be16(h+at,1);at+=2;
  be16(h+at,(unsigned)sizes[i]);at+=2;memcpy(h+at,sets[i],sizes[i]);at+=sizes[i];
 }
 out->size=at;out->width=width-(left+right)*2;out->height=height-(top+bottom)*2;return 0;
}
/* Read only records produced by the reviewed camera-profile builder. Rebuild
 * from parameter sets to verify dimensions and all advertised profile fields. */
int hevc_config_read(struct hevc_config *out,const void *data,size_t size){
 if(!out)return -1;
 memset(out,0,sizeof(*out));
 if(!data||size<23||size>sizeof(out->hvcc))return -1;
 const unsigned char *h=data,*sets[3];size_t sizes[3],at=23;
 if(h[22]!=3)return -1;
 for(unsigned i=0;i<3;i++){
  if(size-at<5||h[at]!=(128|32|i)||h[at+1]||h[at+2]!=1)return -1;
  size_t n=((size_t)h[at+3]<<8)|h[at+4];at+=5;
  if(n>size-at)return -1;
  sets[i]=h+at;sizes[i]=n;at+=n;
 }
 if(at!=size||hevc_config_make(out,sets[0],sizes[0],sets[1],sizes[1],sets[2],sizes[2]))return -1;
 if(out->size!=size||memcmp(out->hvcc,h,size)){memset(out,0,sizeof(*out));return -1;}
 return 0;
}
