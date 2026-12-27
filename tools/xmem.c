#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mspack.h"
#include "system.h"
#include "lzx.h"
typedef struct { unsigned char *b; size_t n, p; } M;
static int rd(struct mspack_file*f,void*b,int n){M*m=(M*)f; size_t k=m->n-m->p; if(k>(size_t)n)k=n; memcpy(b,m->b+m->p,k); m->p+=k; return (int)k;}
static int wr(struct mspack_file*f,void*b,int n){M*m=(M*)f; if(m->p+n>m->n)return -1; memcpy(m->b+m->p,b,n); m->p+=n; return n;}
static void*al(struct mspack_system*s,size_t n){(void)s;return calloc(1,n);} static void fr(void*p){free(p);}
static void cp(void*s,void*d,size_t n){memcpy(d,s,n);} static void ms(struct mspack_file*f,const char*x,...){(void)f;(void)x;}
#define U32(o) ((unsigned)d[o]<<24|d[(o)+1]<<16|d[(o)+2]<<8|d[(o)+3])
int main(int c,char**v){ if(c<3)return 2; FILE*f=fopen(v[1],"rb"); fseek(f,0,2); size_t n=ftell(f); rewind(f); unsigned char*d=malloc(n+8); if(fread(d,1,n,f)!=n)return 2;
 unsigned win=U32(0x10), part=U32(0x14), total=U32(0x1c); int wb=0; while((1u<<wb)<win)wb++;
 unsigned char*out=calloc(1,total); size_t op=0,p=0x30; struct mspack_system sys={0}; sys.read=rd;sys.write=wr;sys.alloc=al;sys.free=fr;sys.copy=cp;sys.message=ms;
 while(op<total&&p+4<=n){ size_t bs=U32(p); p+=4; size_t e=p+bs; if(e>n){printf("bad block at %zx\n",p);break;}
  unsigned char*t=malloc(bs+64); size_t tn=0,want=0; size_t q=p;
  while(q+2<=e){ unsigned us=0x8000,cs; if(d[q]==0xff){us=d[q+1]<<8|d[q+2];cs=d[q+3]<<8|d[q+4];q+=5;} else {cs=d[q]<<8|d[q+1];q+=2;} if(!cs||q+cs>e)break; memcpy(t+tn,d+q,cs);tn+=cs;q+=cs;want+=us; }
  if(want>part)want=part; if(want>total-op)want=total-op; M in={t,tn,0},o={out+op,want,0};
  struct lzxd_stream*x=lzxd_init(&sys,(struct mspack_file*)&in,(struct mspack_file*)&o,wb,0,0x8000,(off_t)want,0);
  int r=x?lzxd_decompress(x,(off_t)want):-1; if(r){printf("err %d block out %zx got %zx/%zx\n",r,op,o.p,want);return 1;} lzxd_free(x); free(t); op+=want; p=e; }
 printf("%zx of %x\n",op,total); f=fopen(v[2],"wb"); fwrite(out,1,op,f); fclose(f); return op!=total; }
