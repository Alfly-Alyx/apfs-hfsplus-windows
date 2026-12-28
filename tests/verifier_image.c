// SPDX-License-Identifier: GPL-2.0-only
/*
 * Verification et reparation HFS+ et HFS sur une image, et coupures pendant la reparation.
 *   verifier_image IMAGE [r [COUPURES [GRAINE]]]
 * r : repare, resultat dans IMAGE.rep. Une coupure rejoue le debut des ecritures puis un sous-ensemble au
 * hasard des secteurs ecrits depuis le dernier flush ; une nouvelle reparation doit rendre les memes
 * nombres de fichiers et de dossiers.
 * ZONES (zones.h) : comme sous BitLocker ; sans le fichier qui prend ces zones, la reparation est refusee (code 4).
 * CLE=mot de passe : volume chiffre par CoreStorage ; FAUSSE=1 : sans sa cle.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/hfsp_check.h"
#include "../core/cs.h"
#include "zones.h"
const char *__asan_default_options(void); const char *__asan_default_options(void) { return "detect_leaks=0"; }
static uint8_t *d; static uint64_t sz, wrote; static int rep;
struct wr { uint64_t o; uint32_t n; uint8_t *d; }; static struct wr *wl; static size_t nw, cw;
static void add(uint64_t o,const void*b,uint32_t n){ if(nw==cw){cw=cw?cw*2:4096;wl=realloc(wl,cw*sizeof*wl);} wl[nw].o=o;wl[nw].n=n;wl[nw].d=n?malloc(n):0; if(n)memcpy(wl[nw].d,b,n); nw++; }
static int rd(void*c,uint64_t o,void*b,uint32_t n){(void)c;if(o>sz||n>sz-o)return HFSP_E_IO;memcpy(b,d+o,n);return 0;}
static int wt(void*c,uint64_t o,const void*b,uint32_t n){(void)c;if(!rep||o%512||n%512||o>sz||n>sz-o){printf("ECRITURE INVALIDE\n");exit(3);}zones_hors(o,n,"reparation");memcpy(d+o,b,n);add(o,b,n);wrote+=n;return 0;}
static int fl(void*c){(void)c;add(0,0,0);return 0;}
static void*al(void*c,size_t n){(void)c;return malloc(n);} static void fr(void*c,void*p){(void)c;free(p);}
static const struct hfsp_ops ops={rd,al,fr,wt,fl,0};
static void say(void*c,const char*l){ if(!c) printf("  %s\n",l);}
/* Comme l'utilitaire : par la couche CoreStorage si le volume en a une. */
static int check(struct hfsp_check *r){
 static struct cs_vol c; uint8_t key[32]; const char *p=getenv("CLE"); int e;
 if(!p)return hfsp_check(&ops,0,sz,r);
 e=cs_open(&c,&ops,0,sz); if(e)return e;
 if(c.shut==HFSP_E_LOCKED&&!getenv("FAUSSE")){ e=cs_find_key(&c,(const uint8_t*)p,strlen(p),key); if(!e)e=cs_set_key(&c,key); if(e)return e; }
 e=c.shut?c.shut:r->repair&&!c.writable?HFSP_E_UNSUPPORTED:hfsp_check(&cs_ops,&c,c.size,r);
 cs_close(&c); return e;}
static void save(const char*n){FILE*f=fopen(n,"wb");fwrite(d,1,sz,f);fclose(f);}
int main(int a,char**v){
 struct hfsp_check r={0}; FILE*f=fopen(v[1],"rb"); int e,i,k=a>3?atoi(v[3]):0,badc=0; uint8_t*b0; char n[300];
 fseek(f,0,SEEK_END);sz=ftell(f);rewind(f);d=malloc(sz);b0=malloc(sz);if(fread(d,1,sz,f)!=sz)return 9;fclose(f);memcpy(b0,d,sz);
 zones_lire();
 rep=a>2&&v[2][0]=='r'; r.repair=rep;r.sector=512;r.now_gmt=r.now_local=3900000000u;r.say=say;
 if(nzone&&rep&&zones_tenues(&ops,sz,getenv("CLE"))){ /* illisible avant : essai en memoire, comme l'utilitaire */
  r.say_ctx=d; e=check(&r); if(e||(e=zones_tenues(&ops,sz,getenv("CLE")))){printf("refus, zones non tenues : %d\n",e);return 4;}
  printf("  essai en memoire\n"); memcpy(d,b0,sz);nw=0;wrote=0;memset(&r,0,sizeof r);r.repair=1;r.sector=512;r.now_gmt=r.now_local=3900000000u;r.say=say; }
 e=check(&r); printf("%s : e=%d trouve %u reste %u ; %u fichiers %u dossiers ; %llu ecrits\n",v[1],e,r.found,r.left,r.files,r.folders,(unsigned long long)wrote);
 if(nzone&&rep&&!e&&(i=zones_tenues(&ops,sz,getenv("CLE")))){printf("ZONES PERDUES %d\n",i);return 5;}
 if(rep){snprintf(n,300,"%s.rep",v[1]);save(n);}
 if(k&&nw){ struct wr*L=wl;size_t N=nw; uint32_t F=r.files,D=r.folders; srand(a>4?atoi(v[4]):1);
  for(i=0;i<k;i++) { size_t cut=rand()%N,s=cut,j;uint32_t q; memcpy(d,b0,sz); while(s&&L[s-1].n)s--;
   for(j=0;j<s;j++)if(L[j].n)memcpy(d+L[j].o,L[j].d,L[j].n);
   for(;j<=cut;j++)for(q=0;q<L[j].n;q+=512)if(rand()&1)memcpy(d+L[j].o+q,L[j].d+q,512);
   wl=0;nw=cw=0;memset(&r,0,sizeof r);r.repair=1;r.sector=512;r.now_gmt=r.now_local=1;r.say=say;r.say_ctx=d; e=check(&r);
   if(!e&&nzone)e=zones_tenues(&ops,sz,getenv("CLE"));
   if(e||r.left||r.files!=F||r.folders!=D){badc++;printf("COUPURE %zu/%zu : e=%d reste %u fichiers %u/%u dossiers %u/%u\n",cut,N,e,r.left,r.files,F,r.folders,D);}
   for(j=0;j<nw;j++)free(wl[j].d);
   free(wl);
  } printf("%d coupures, %d mauvaises\n",k,badc);}
 return e?2:r.left?1:0; }
