// decode_test <video> [outprefix] : times thumbnails and checks their timestamps.
#include "../src/decode.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
static double now(void){LARGE_INTEGER f,c;QueryPerformanceFrequency(&f);QueryPerformanceCounter(&c);return c.QuadPart*1000.0/f.QuadPart;}
static void save(const char*pre,const char*kind,int i,Thumb*t){char n[1100];snprintf(n,sizeof n,"%s%s%d.bmp",pre,kind,i);FILE*f=fopen(n,"wb");if(!f)return;
  BITMAPFILEHEADER h={0x4d42,54+t->w*t->h*4,0,0,54};BITMAPINFOHEADER b={40,t->w,-t->h,1,32};fwrite(&h,14,1,f);fwrite(&b,40,1,f);fwrite(t->px,4,t->w*t->h,f);fclose(f);}
int wmain(int c,wchar_t**wv){
  static char v[3][1024];for(int i=1;i<c&&i<3;i++)WideCharToMultiByte(CP_UTF8,0,wv[i],-1,v[i],1024,NULL,NULL);
  static const double pos[]={.5,.1,.9,.33,.335,.34,.75,.2,.62,.999};
  double t0=now();Decoder*d=dec_open(v[1],320,180,NULL,NULL);
  if(!d){printf("open failed (%.0f ms)\n",now()-t0);return 1;}
  printf("open %.0f ms, duration %.2f s\n",now()-t0,dec_duration(d));
  double ks=0,km=0,es=0,em=0;int bad=0,ne=0;
  for(int i=0;i<10;i++){double t=dec_duration(d)*pos[i],a=now();Thumb*k=dec_keyframe(d,t);double kt=now()-a;a=now();Thumb*e=dec_exact(d,t,1.5);double et=now()-a;
    ks+=kt;if(kt>km)km=kt;if(e){es+=et;ne++;if(et>em)em=et;}
    double off=e?e->time-t:k?k->time-t:NAN;int ok=k&&fabs(off)<0.06;if(!ok)bad++;
    printf("want %8.3f  key %8.3f %4.0f ms   exact %8.3f %4.0f ms  %s\n",t,k?k->time:NAN,kt,e?e->time:NAN,et,ok?"ok":"OFF");
    if(c>2){if(k)save(v[2],"k",i,k);if(e)save(v[2],"e",i,e);}
    free(k);free(e);}
  printf("KEY avg %.0f max %.0f | EXACT avg %.0f max %.0f | %d off\n",ks/10,km,ne?es/ne:0,em,bad);dec_close(d);return bad?2:0;}
