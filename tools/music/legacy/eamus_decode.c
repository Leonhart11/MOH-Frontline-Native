/* Decode EA SCHl streams (EA-XA, GameCube Medal of Honor: Frontline main.mus / .asf) to WAV.
 * usage: eamus_decode <in> <outprefix> [historder]   -> <outprefix>_NN.wav (one per SCHl), prints offsets */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
static uint8_t *d; static long n;
static uint32_t le32(long i){return d[i]|d[i+1]<<8|d[i+2]<<16|(uint32_t)d[i+3]<<24;}
static uint32_t be32(long i){return (uint32_t)d[i]<<24|d[i+1]<<16|d[i+2]<<8|d[i+3];}
static int16_t be16(long i){return (int16_t)(d[i]<<8|d[i+1]);}
static const int T[4][2]={{0,0},{240,0},{460,-208},{392,-220}};
static int clamp(int v){return v<-32768?-32768:v>32767?32767:v;}
static void wav(FILE*f,int ch,int rate,long frames){
  long bytes=frames*ch*2; uint32_t h[11]; memcpy(h,"RIFF",4); h[1]=36+bytes; memcpy(&h[2],"WAVEfmt ",8);
  h[4]=16; h[5]=1|ch<<16; h[6]=rate; h[7]=rate*ch*2; h[8]=(ch*2)|16<<16; memcpy(&h[9],"data",4); h[10]=bytes; fwrite(h,4,11,f);}
int main(int c,char**v){
  FILE*f=fopen(v[1],"rb"); if(!f) return 1; fseek(f,0,2); n=ftell(f); fseek(f,0,0); d=malloc(n); fread(d,1,n,f); fclose(f);
  int ho = c>3 ? atoi(v[3]) : 0;
  long i=0; int idx=0;
  while(i+8<n){
    if(memcmp(d+i,"SCHl",4)){ i+=4; continue; }
    long start=i; uint32_t hs=le32(i+4); long p=i+12; /* after "PT\0\0"? */
    int ch=1,rate=22050,codec=-1; long ns=0;
    p=i+8; if(!memcmp(d+p,"PT",2)) p+=4;
    while(p<i+hs){ int t=d[p++]; if(t==0xFF) break; if(t==0xFC||t==0xFD||t==0xFE) continue;
      int l=d[p++]; long val=0; for(int k=0;k<l;k++) val=val<<8|d[p+k]; p+=l;
      if(t==0x82) ch=val; else if(t==0x84) rate=val; else if(t==0x85) ns=val; else if(t==0xA0) codec=val; }
    i+=hs;
    int16_t *out=malloc((ns+100000)*ch*2); long got=0;
    while(i+8<n){
      uint32_t bs=le32(i+4);
      if(!memcmp(d+i,"SCEl",4)){ i+=bs; break; }
      if(!memcmp(d+i,"SCDl",4)){
        long bn=be32(i+8);
        for(int k=0;k<ch;k++){
          long o=i+12+ch*4+be32(i+12+k*4);
          int h1,h2; if(ho){h2=be16(o);h1=be16(o+2);}else{h1=be16(o);h2=be16(o+2);} o+=4;
          long s=0;
          while(s<bn){ int fi=d[o]; int c1=T[fi>>4&3][0],c2=T[fi>>4&3][1],sh=(fi&15)+8; 
            for(int b=0;b<14&&s<bn;b++){ int by=d[o+1+b];
              for(int q=0;q<2&&s<bn;q++){ int nib = q? (by&15):(by>>4); int32_t x=(int32_t)((uint32_t)nib<<28)>>sh;
                int y=clamp((x+c1*h1+c2*h2+128)>>8); h2=h1; h1=y; if(got+s<ns+100000) out[(got+s)*ch+k]=y; s++; } }
            o+=15; }
        }
        got+=bn;
      }
      i+=bs;
    }
    char fn[1024]; sprintf(fn,"%s_%02d.wav",v[2],idx);
    FILE*w=fopen(fn,"wb"); wav(w,ch,rate,got); fwrite(out,2,got*ch,w); fclose(w); free(out);
    printf("%d off=0x%lX ch=%d rate=%d codec=%d samples=%ld decoded=%ld sec=%.2f\n",idx,start,ch,rate,codec,ns,got,(double)got/rate);
    idx++;
    while(i<n && memcmp(d+i,"SCHl",4)) i+=4;  /* skip padding */
  }
  return 0;
}
