/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A multiplayer hit on a moby, by hand: the matching C names globals after the story's $gp, and this level
 * has another: each is 0x6B710 further. The same C with the right
 * address (the tick it compares above) and the number of the 60 Hz patch (tables/pal60.tsv). */
#include "common.h"

int func_L40_0048C560(HitTargetMoby *m, HitReactionRecord *a, int special, int mode, int force)
{
 extern void func_L01_0044ABD0(HitTargetMoby *, HitReactionRecord *);
 extern void func_L01_00452E60(HitTargetMoby *, HitReactionRecord *);
 extern HitDamageRecord *func_L01_00447490(HitTargetMoby *, int, int);
 extern int func_0038CB00(void *);
 extern void func_0038CAD0(void *);
 extern float func_L01_004474E8(HitTargetMoby *, HitDamageRecord *);
 extern int func_L01_00452F30(HitTargetMoby *, HitReactionRecord *);
 extern void func_L01_00455E18(HitTargetMoby *, void *, HitHealthRecord *);
 extern void func_L01_00459BE8(HitTargetMoby *, int, float);
 extern void func_0038CE20(void *, void *, float);
 extern int func_003C56E0(HitTargetMoby *, HitReactionRecord *, void *, int, int);
 extern void func_L01_004450F0(HitTargetMoby *, int, int);
 extern void func_L01_00454370(HitTargetMoby *, HitReactionRecord *);
 extern void func_003C4A40(HitTargetMoby *, HitReactionRecord *);
 float v[4] __attribute__((aligned(16)));
 int result=0; short isTen; float old, damage; int one;
 HitHealthRecord *h; void *extra; HitDamageRecord *c;
 if (!(m->flags34 & 0x20)) return 0;
 h=m->state->health; extra=m->state->extra;
 if (!a || !h) return 0;
 func_L01_0044ABD0(m,a);
 one=1;
 func_L01_00452E60(m,a);
 old=0.0f;
 {int mask=0x10000;if(mode)mask=one;c=func_L01_00447490(m,mask,0);}
 if (!func_0038CB00((char *)h+6)) c=0;
 func_0038CAD0(&a->fBC);
 isTen=0;
 if(c){
  old=c->damage; isTen=(c->kind==10)?one:0;
  if(isTen && m->id==0x1b39 && h->health<=0.0f) isTen=0;
  if(a->fA8!=0.0f && c->owner && m->id==c->owner->id) c->damage*=a->fA8;
  if(special) c->damage*=a->fAC;
 }
 damage=func_L01_004474E8(m,c);
 m->bA8=255;
 if(func_L01_00452F30(m,a) || m->f18<a->f40){damage=h->health;c=0;}
 if(!isTen) h->health-=damage;
 if(extra)func_L01_00455E18(m,extra,h);
 if(damage==0.0f)return 0;
 func_L01_00459BE8(m,h->kind,damage);
 a->owner=-1;
 if(c && c->owner)a->owner=c->owner-D_L40_0024845C;
 {
 float t=h->threshold*a->f58;
 int n=300;
 if(t<=0.0f)n=90;
 if(!a->b77){long d=abs_asm(D_L40_0024112C-a->tick);
 if((n*5+2)/5<d && damage<t)damage=t;}
 if(isTen) result=3;
 else {
 if(h->health<=0.0f) result=4;
 else if(h->threshold*a->f5c<=damage)result=3;
 else if(h->threshold*a->f58<=damage)result=2;
 else if(damage!=0.0f && !a->b77 && c && c->owner && c->owner->id==0x47)result=2;
 else if(old!=0.0f)result=1;
 if(h->health<=0.0f && m->id==0x19db)result=5;
 if(c && c->owner && c->owner->id==0x1843 && !a->fB8){result=2;if(h->health<=0.0f)result=4;}
 if(special && (unsigned)(result-1)<=2)result=6;
 }
 }
 if(!result || (a->f38&3))return 0;
 if(m->b95==a->b48 && result<4){if(a->b75)return 0;if(a->b1A<2)return 0;}
 if(c && (c->flags&1))*(Q_0048C560 *)v=*(Q_0048C560 *)c->vector;
 else{func_0038CE20(v,m->vec,-1.0f);v[2]=1.0f;v[3]=5627.9248046875f;}
 {
 int allow=1;
 if((a->flagsB4&1) && (a->b10==255 || m->b20==a->b10) && (a->b48==255 || m->b95==a->b48)){if(result!=4)allow=0;}
 if((!a->fBC && !force) || h->health<=0.0f){
 if(allow){
 if(func_003C56E0(m,a,v,result,-1)){
 a->tick=D_L40_0024112C;
 if(a->b48!=255 && a->b48)func_L01_004450F0(m,a->b10,a->b48);
 else if(a->b10!=255 && a->b10)func_L01_004450F0(m,a->b10,-1);
 a->b1A=0;func_L01_00454370(m,a);
 }
 return result;
 }
 }
 a->b07=255;func_003C4A40(m,a);
 }
 return result;
}
