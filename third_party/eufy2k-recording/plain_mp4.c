#include "plain_mp4.h"
#include "recording_memory.h"
#include <limits.h>

/* Initialization metadata is bounded regardless of recording length. */
struct box { unsigned char b[4096]; size_t n; int bad; };
static void bytes(struct box *b,const void *p,size_t n) {
    if(n>sizeof(b->b)-b->n){b->bad=1;return;}
    memcpy(b->b+b->n,p,n);b->n+=n;
}
static void u8(struct box *b,unsigned v){unsigned char c=(unsigned char)v;bytes(b,&c,1);}
static void u16(struct box *b,unsigned v){u8(b,v>>8);u8(b,v);}
static void u32(struct box *b,uint32_t v){u16(b,v>>16);u16(b,v);}
static void u64(struct box *b,uint64_t v){u32(b,(uint32_t)(v>>32));u32(b,(uint32_t)v);}
static void zeros(struct box *b,unsigned n){while(n--)u8(b,0);}
static size_t box(struct box *b,const char *name){size_t p=b->n;u32(b,0);bytes(b,name,4);return p;}
static void patch32(struct box *b,size_t p,uint32_t v){
    if(p+4>b->n){b->bad=1;return;}
    for(unsigned i=0;i<4;i++)b->b[p+i]=(unsigned char)(v>>(24-8*i));
}
static void end(struct box *b,size_t p){patch32(b,p,(uint32_t)(b->n-p));}
static size_t full(struct box *b,const char *s,uint32_t flags){size_t p=box(b,s);u32(b,flags);return p;}
static void matrix(struct box *b){
    static const uint32_t m[9]={0x10000,0,0,0,0x10000,0,0,0,0x40000000};
    for(unsigned i=0;i<9;i++)u32(b,m[i]);
}
static int rate_index(unsigned rate){
    static const unsigned rates[]={96000,88200,64000,48000,44100,32000,24000,22050,16000,12000,11025,8000,7350};
    for(unsigned i=0;i<13;i++)if(rate==rates[i])return (int)i;
    return -1;
}
static void track(struct box *b,const struct mp4_config *c,unsigned id,const void *hvcc,size_t hvcc_size,struct mp4_timing *timing){
    int audio=id==2;
    unsigned i=id-1;
    size_t tr=box(b,"trak"),tk=full(b,"tkhd",timing?0x1000007:7);
    zeros(b,timing?16:8);u32(b,id);u32(b,0);
    if(timing){timing->track_duration[i]=b->n;u64(b,0);}else u32(b,0);
    zeros(b,8);
    u16(b,0);u16(b,0);u16(b,audio?0x100:0);u16(b,0);matrix(b);
    u32(b,audio?0:c->width<<16);u32(b,audio?0:c->height<<16);end(b,tk);
    if(timing){
        size_t ed=box(b,"edts"),el=full(b,"elst",0x1000000);
        u32(b,timing->first[i]?2:1);
        if(timing->first[i]){
            u64(b,timing->first[i]*timing->factor[i]);u64(b,UINT64_MAX);u16(b,1);u16(b,0);
        }
        timing->edit_duration[i]=b->n;u64(b,0);u64(b,audio?timing->trim:0);u16(b,1);u16(b,0);
        end(b,el);end(b,ed);
    }
    size_t md=box(b,"mdia"),mh=full(b,"mdhd",timing?0x1000000:0);
    zeros(b,timing?16:8);u32(b,audio?c->audio_rate:90000);
    if(timing){timing->media_duration[i]=b->n;u64(b,0);}else u32(b,0);
    u16(b,0x55c4);u16(b,0);end(b,mh);
    size_t hd=full(b,"hdlr",0);u32(b,0);bytes(b,audio?"soun":"vide",4);zeros(b,12);u8(b,0);end(b,hd);
    size_t mi=box(b,"minf"),media=full(b,audio?"smhd":"vmhd",audio?0:1);
    zeros(b,audio?4:8);end(b,media);
    size_t di=box(b,"dinf"),dr=full(b,"dref",0);u32(b,1);
    size_t url=full(b,"url ",1);end(b,url);end(b,dr);end(b,di);
    size_t st=box(b,"stbl"),sd=full(b,"stsd",0);u32(b,1);
    size_t entry=box(b,audio?"mp4a":hvcc?"hvc1":"avc1");zeros(b,6);u16(b,1);
    if(audio){
        zeros(b,8);u16(b,c->audio_channels);u16(b,16);zeros(b,4);u32(b,c->audio_rate<<16);
        size_t es=full(b,"esds",0);
        u8(b,3);u8(b,25);u16(b,id);u8(b,0); /* ES_Descriptor */
        u8(b,4);u8(b,17);u8(b,0x40);u8(b,0x15);zeros(b,3);u32(b,0);u32(b,0);
        u8(b,5);u8(b,2);u16(b,(2<<11)|((unsigned)rate_index(c->audio_rate)<<7)|(c->audio_channels<<3));
        u8(b,6);u8(b,1);u8(b,2);end(b,es);
    }else{
        zeros(b,16);u16(b,c->width);u16(b,c->height);u32(b,0x480000);u32(b,0x480000);
        u32(b,0);u16(b,1);zeros(b,32);u16(b,0x18);u16(b,0xffff);
        if(hvcc){size_t h=box(b,"hvcC");bytes(b,hvcc,hvcc_size);end(b,h);}else{
        size_t av=box(b,"avcC");u8(b,1);bytes(b,c->sps+1,3);u8(b,0xff);u8(b,0xe1);
        u16(b,(unsigned)c->sps_size);bytes(b,c->sps,c->sps_size);
        u8(b,1);u16(b,(unsigned)c->pps_size);bytes(b,c->pps,c->pps_size);end(b,av);
        }
    }
    end(b,entry);end(b,sd);
    size_t t=full(b,"stts",0);u32(b,0);end(b,t);
    t=full(b,"stsc",0);u32(b,0);end(b,t);
    t=full(b,"stsz",0);u32(b,0);u32(b,0);end(b,t);
    t=full(b,"stco",0);u32(b,0);end(b,t);
    if(timing&&audio){
        t=full(b,"sgpd",0x1000000);bytes(b,"roll",4);u32(b,2);u32(b,1);u16(b,0xffff);end(b,t);
    }
    end(b,st);end(b,mi);end(b,md);end(b,tr);
}
static int emit(struct mp4_writer *w,const void *p,size_t n){
    if(w->write(w->opaque,p,n)){w->failed=1;return -2;}
    return 0;
}
static int begin(struct mp4_writer *w,const struct mp4_config *c,const void *hvcc,size_t hvcc_size,mp4_write_fn write,void *opaque,struct mp4_timing *timing){
    if(!w)return -1;
    memset(w,0,sizeof(*w));w->failed=1;
    if(!c||!write||(!hvcc&&(!c->sps||!c->pps||c->sps_size<4||c->sps_size>1024||
       c->pps_size<1||c->pps_size>1024||(c->sps[0]&31)!=7||(c->pps[0]&31)!=8))||
       !c->width||!c->height||c->width>65535||c->height>65535||
       (c->audio_rate&&(rate_index(c->audio_rate)<0||c->audio_rate>65535||!c->audio_channels||c->audio_channels>2))||
       (!c->audio_rate&&c->audio_channels))return -1;
    struct box b={0};size_t ft=box(&b,"ftyp");bytes(&b,"iso6",4);u32(&b,1);bytes(&b,"iso6isommp41",12);end(&b,ft);
    size_t mo=box(&b,"moov"),mv=full(&b,"mvhd",timing?0x1000000:0);
    zeros(&b,timing?16:8);u32(&b,timing?720000:1000);
    if(timing){timing->movie_duration=b.n;u64(&b,0);}else u32(&b,0);
    u32(&b,0x10000);u16(&b,0x100);zeros(&b,10);
    matrix(&b);zeros(&b,24);u32(&b,c->audio_rate?3:2);end(&b,mv);
    track(&b,c,1,hvcc,hvcc_size,timing);if(c->audio_rate)track(&b,c,2,0,0,timing);
    size_t ex=box(&b,"mvex");
    for(unsigned id=1;id<=(c->audio_rate?2u:1u);id++){
        size_t t=full(&b,"trex",0);u32(&b,id);u32(&b,1);zeros(&b,12);end(&b,t);
    }
    end(&b,ex);end(&b,mo);
    if(b.bad)return -1;
    w->write=write;w->opaque=opaque;w->sequence=1;w->audio=!!c->audio_rate;w->failed=0;w->hevc=!!hvcc;
    w->timing=timing;
    return emit(w,b.b,b.n);
}
int mp4_begin(struct mp4_writer *w,const struct mp4_config *c,mp4_write_fn write,void *opaque){
    return begin(w,c,0,0,write,opaque,0);
}
/* Structural validation only. The encoder/configuration parser owns profile,
 * dimensions and absence of reordered pictures. Bound all arrays before reads. */
static int hvcc_valid(const unsigned char *p,size_t n){
    if(!p||n<23||n>3072||p[0]!=1||(p[21]&3)!=3||p[22]!=3)return 0;
    size_t at=23;unsigned seen=0;
    for(unsigned a=0;a<3;a++){
        if(n-at<3)return 0;
        unsigned type=p[at]&63;
        if(!(p[at]&128)||(p[at]&64)||type<32||type>34||
           (seen&(1u<<(type-32))))return 0;
        seen|=1u<<(type-32);
        unsigned count=((unsigned)p[at+1]<<8)|p[at+2];at+=3;
        if(count!=1)return 0;
        if(n-at<2)return 0;
        size_t len=((size_t)p[at]<<8)|p[at+1];at+=2;
        if(len<3||len>1024||len>n-at||p[at]&128||
           ((p[at]>>1)&63)!=type||(p[at]&1)||p[at+1]!=1)return 0;
        at+=len;
    }
    return at==n&&seen==7;
}
int mp4_begin_hevc(struct mp4_writer *w,const struct mp4_config *c,
                   const void *hvcc,size_t size,mp4_write_fn write,void *opaque){
    if(!hvcc_valid(hvcc,size)){
        if(w){memset(w,0,sizeof(*w));w->failed=1;}
        return -1;
    }
    return begin(w,c,hvcc,size,write,opaque,0);
}
int mp4_begin_timed(struct mp4_writer *w,struct mp4_timing *t,const struct mp4_config *c,
                   const void *hvcc,size_t size,const uint64_t first[2],unsigned preroll,
                   mp4_write_fn write,mp4_write_at_fn write_at,void *opaque){
    if(w){memset(w,0,sizeof(*w));w->failed=1;}
    if(!w||!t||!c||!first||!write_at||preroll>8||
       (c->audio_rate&&c->audio_rate!=16000&&c->audio_rate!=48000)||
       (!c->audio_rate&&(preroll||first[1]))||
       (hvcc?!hvcc_valid(hvcc,size):size!=0))return -1;
    memset(t,0,sizeof(*t));t->factor[0]=8;t->factor[1]=c->audio_rate?720000/c->audio_rate:1;
    for(unsigned i=0;i<2;i++){
        if(first[i]>UINT64_MAX/t->factor[i])return -1;
        t->first[i]=first[i];
    }
    t->trim=(uint64_t)preroll*1024;t->write_at=write_at;
    return begin(w,c,hvcc,size,write,opaque,t);
}
static int update_duration(struct mp4_writer *w,size_t at,uint64_t value){
    unsigned char b[8];
    for(unsigned i=0;i<8;i++)b[i]=(unsigned char)(value>>(56-8*i));
    if(w->timing->write_at(w->opaque,at,b,8)){w->failed=1;return -2;}
    return 0;
}
int mp4_timed_ready(const struct mp4_writer *w){
    if(!w||w->failed||!w->timing||!w->write||w->audio>1)return -1;
    const struct mp4_timing *t=w->timing;int ready=1;
    for(unsigned i=0;i<1+w->audio;i++){
        if(!t->factor[i])return -1;
        if(!w->started[i]){if(w->next[i])return -1;ready=0;continue;}
        if(w->next[i]<t->first[i]||w->next[i]>UINT64_MAX/t->factor[i])return -1;
        if(w->next[i]-t->first[i]<=(i?t->trim:0))ready=0;
    }
    return ready;
}
int mp4_finish_timed(struct mp4_writer *w){
    if(!w||w->failed||!w->timing||!w->write)return -2;
    struct mp4_timing *t=w->timing;
    if(t->finished)return 0;
    uint64_t movie=0;
    /* Validate all tracks before the first mutation. Missing audio is left
     * incomplete, not silently declared a finished audio-bearing recording. */
    if(mp4_timed_ready(w)!=1)return -1;
    for(unsigned i=0;i<1+w->audio;i++){
        uint64_t media=w->next[i]-t->first[i],trim=i?t->trim:0;
        uint64_t end=(w->next[i]-trim)*t->factor[i];
        if(end>movie)movie=end;
        if(update_duration(w,t->media_duration[i],media)||
           update_duration(w,t->edit_duration[i],(media-trim)*t->factor[i])||
           update_duration(w,t->track_duration[i],end))return -2;
    }
    if(update_duration(w,t->movie_duration,movie))return -2;
    t->finished=1;return 0;
}
static int hevc_valid(const unsigned char *p,size_t n,int keyframe){
    int idr=0,vcl=0;
    while(n){
        if(n<6)return 0;
        uint32_t z=((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
        p+=4;n-=4;
        if(z<2||z>n||(p[0]&129)||p[1]!=1)return 0;
        unsigned type=(p[0]>>1)&63;
        /* TRAIL, IDR, AUD, filler and SEI only. No RASL/CRA/open GOP. */
        if(type!=0&&type!=1&&type!=19&&type!=20&&type!=35&&
           type!=38&&type!=39&&type!=40)return 0;
        if(type==19||type==20)idr=1;
        if(type<=20)vcl=1;
        p+=z;n-=z;
    }
    return vcl&&idr==!!keyframe;
}
static int avc_valid(const unsigned char *p,size_t n,int keyframe){
    int idr=0,vcl=0;
    while(n){
        if(n<5)return 0;
        uint32_t z=((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
        p+=4;n-=4;if(!z||z>n||(p[0]&0x80))return 0;
        unsigned type=p[0]&31;
        if(type==5)idr=1;
        if(type==1||type==5)vcl=1;
        /* No new parameter sets inside a segment: caller rotates on changes. */
        if(type!=1&&type!=5&&type!=6&&type!=9&&type!=12)return 0;
        p+=z;n-=z;
    }
    return vcl&&idr==!!keyframe;
}
int mp4_sample(struct mp4_writer *w,unsigned track_id,uint64_t dts,uint32_t duration,
               int keyframe,const void *data,size_t size){
    if(!w||w->failed||!w->write)return -2;
    if(w->timing&&w->timing->finished)return -1;
    if(track_id<1||track_id>2||(track_id==2&&!w->audio)||!data||!size||size>2*1024*1024||
       !duration||dts>UINT64_MAX-duration||w->sequence==UINT32_MAX)return -1;
    unsigned i=track_id-1;
    if(w->timing&&((!w->started[i]&&dts!=w->timing->first[i])||
       dts+duration>UINT64_MAX/w->timing->factor[i]))return -1;
    if((w->started[i]&&dts<w->next[i])||
       (i==0&&(!w->started[0]&&!keyframe))||
       (i==0&&!(w->hevc?hevc_valid(data,size,keyframe):avc_valid(data,size,keyframe)))||
       (i==1&&(duration!=1024||size>8191||!w->started[0])))return -1;
    struct box b={0};size_t mo=box(&b,"moof"),mf=full(&b,"mfhd",0);u32(&b,w->sequence);end(&b,mf);
    size_t tr=box(&b,"traf"),tf=full(&b,"tfhd",0x20000);u32(&b,track_id);end(&b,tf);
    size_t dt=full(&b,"tfdt",0x1000000);u64(&b,w->timing?dts-w->timing->first[i]:dts);end(&b,dt);
    size_t ru=full(&b,"trun",0x701);u32(&b,1);size_t offset=b.n;u32(&b,0);
    u32(&b,duration);u32(&b,(uint32_t)size);u32(&b,(i||keyframe)?0x02000000:0x01010000);
    end(&b,ru);
    if(w->timing&&i){size_t sg=full(&b,"sbgp",0);bytes(&b,"roll",4);u32(&b,1);u32(&b,1);u32(&b,1);end(&b,sg);}
    end(&b,tr);end(&b,mo);patch32(&b,offset,(uint32_t)b.n+8);
    u32(&b,(uint32_t)size+8);bytes(&b,"mdat",4);
    if(b.bad)return -1;
    if(w->write_pair){
        if(w->write_pair(w->opaque,b.b,b.n,data,size)){w->failed=1;return -2;}
    }else if(emit(w,b.b,b.n)||emit(w,data,size))return -2;
    w->next[i]=dts+duration;w->started[i]=1;w->sequence++;
    return 0;
}
