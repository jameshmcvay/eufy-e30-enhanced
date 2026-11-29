#include "mp4_packets.h"
#include "recording_memory.h"
#include "annexb_scan.h"
int mp4_annexb_convert(const struct mp4_config *c,const void *data,size_t size,
                      void *scratch,size_t capacity,size_t *written,int *keyframe){
    if(!written||!keyframe)return -1;
    *written=0;*keyframe=0;
    if(!c||!c->sps||!c->pps||!data||!scratch||!size||size>2*1024*1024)return -1;
    const unsigned char *p=data;unsigned char *out=scratch;size_t used=0;int key=0,vcl=0;
    while(size){
        size_t prefix=annexb_prefix(p,size);if(!prefix)return -1;
        p+=prefix;size-=prefix;
        size_t n=annexb_next(p,size);
        size_t payload=n;while(payload&&p[payload-1]==0)payload--;
        if(!payload)return -1;
        unsigned type=p[0]&31;
        if(p[0]&0x80)return -1;
        if(type==7||type==8){
            const unsigned char *expected=type==7?c->sps:c->pps;
            size_t length=type==7?c->sps_size:c->pps_size;
            if(length!=payload||memcmp(p,expected,length))return -3;
        }else{
            if(type!=1&&type!=5&&type!=6&&type!=9&&type!=12)return -1;
            if(type==5)key=1;
            if(type==1||type==5)vcl=1;
            if(capacity-used<4||payload>capacity-used-4)return -1;
            out[used++]=(unsigned char)(payload>>24);out[used++]=(unsigned char)(payload>>16);
            out[used++]=(unsigned char)(payload>>8);out[used++]=(unsigned char)payload;
            memcpy(out+used,p,payload);used+=payload;
        }
        p+=n;size-=n;
    }
    if(!vcl)return -1;
    *written=used;*keyframe=key;return 0;
}
int mp4_annexb(struct mp4_writer *w,const struct mp4_config *c,uint64_t dts,
              uint32_t duration,const void *data,size_t size,void *scratch,size_t capacity){
    size_t used;int key;
    int r=mp4_annexb_convert(c,data,size,scratch,capacity,&used,&key);
    return r?r:mp4_sample(w,1,dts,duration,key,scratch,used);
}
int mp4_adts(struct mp4_writer *w,const struct mp4_config *c,uint64_t dts,const void *data,size_t size){
    if(!c||!data||size<8||size>8191)return -1;
    const unsigned char *p=data;
    static const unsigned rates[]={96000,88200,64000,48000,44100,32000,24000,22050,16000,12000,11025,8000,7350};
    unsigned index=(p[2]>>2)&15,channels=((p[2]&1)<<2)|(p[3]>>6);
    size_t frame=((size_t)(p[3]&3)<<11)|((size_t)p[4]<<3)|(p[5]>>5);
    if(p[0]!=255||(p[1]&0xf7)!=0xf1||(p[2]>>6)!=1||index>=13||
       rates[index]!=c->audio_rate||channels!=c->audio_channels||(p[6]&3)||frame!=size)return -1;
    return mp4_sample(w,2,dts,1024,1,p+7,size-7);
}

/* hvcC was validated by mp4_begin_hevc; still bounds-check every lookup so
 * this converter is safe to call independently on untrusted configuration. */
static int hevc_parameter(const unsigned char *h,size_t size,unsigned type,
                          const unsigned char *nal,size_t length){
    if(!h||size<23||h[0]!=1)return -1;
    size_t at=23;
    for(unsigned a=0;a<h[22];a++){
        if(size-at<3)return -1;
        unsigned kind=h[at]&63,count=((unsigned)h[at+1]<<8)|h[at+2];at+=3;
        for(unsigned i=0;i<count;i++){
            if(size-at<2)return -1;
            size_t n=((size_t)h[at]<<8)|h[at+1];at+=2;
            if(!n||n>size-at)return -1;
            /* Annex-B trailing_zero_8bits may be retained by an hvcC
             * producer. Parameter-set RBSP ends in a nonzero stop-bit byte. */
            size_t payload=n;while(payload&&h[at+payload-1]==0)payload--;
            if(kind==type&&payload==length&&!memcmp(h+at,nal,payload))return 0;
            at+=n;
        }
    }
    return -3;
}
int mp4_hevc_annexb_convert(const void *hvcc,size_t hvcc_size,const void *data,size_t size,
                            void *scratch,size_t capacity,size_t *written,int *keyframe){
    if(!written||!keyframe)return -1;
    *written=0;*keyframe=0;
    if(!hvcc||hvcc_size<23||hvcc_size>3072||!data||!scratch||!size||size>2*1024*1024)return -1;
    const unsigned char *p=data;unsigned char *out=scratch;size_t used=0;int key=0,vcl=0;
    while(size){
        size_t prefix=annexb_prefix(p,size);if(!prefix)return -1;
        p+=prefix;size-=prefix;
        size_t n=annexb_next(p,size);
        size_t payload=n;while(payload&&p[payload-1]==0)payload--;
        if(payload<2||(p[0]&129)||p[1]!=1)return -1;
        unsigned type=(p[0]>>1)&63;
        if(type>=32&&type<=34){
            int r=hevc_parameter(hvcc,hvcc_size,type,p,payload);if(r)return r;
        }else{
            if(type!=0&&type!=1&&type!=19&&type!=20&&type!=35&&
               type!=38&&type!=39&&type!=40)return -1;
            if(type==19||type==20)key=1;
            if(type<=20)vcl=1;
            if(capacity-used<4||payload>capacity-used-4)return -1;
            out[used++]=(unsigned char)(payload>>24);out[used++]=(unsigned char)(payload>>16);
            out[used++]=(unsigned char)(payload>>8);out[used++]=(unsigned char)payload;
            memcpy(out+used,p,payload);used+=payload;
        }
        p+=n;size-=n;
    }
    if(!vcl)return -1;
    *written=used;*keyframe=key;return 0;
}
