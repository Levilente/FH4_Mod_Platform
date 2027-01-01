#include "fh4_log.h"
#include "fh4_platform_api.h"
// FH4 Sell Car: SELL CAR row above REMOVE in car popup, Yes/No confirm,
// price 50% base + 30% upgrades, credits + vanilla remove path.
// Data/vtable writes only (list append slot, closure invoke slot).
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <cstdlib>
static char g_dir[MAX_PATH];
static void lg(const char* fmt,...){ char p[MAX_PATH]; snprintf(p,sizeof p,"%s\\sellcar.log",g_dir); FILE* f=fopen(p,"a"); if(!f)return; SYSTEMTIME t; GetLocalTime(&t); fprintf(f,"[%02d:%02d:%02d.%03d] ",t.wHour,t.wMinute,t.wSecond,t.wMilliseconds); va_list a; va_start(a,fmt); vfprintf(f,fmt,a); va_end(a); fclose(f); }
static unsigned char* base(){ return (unsigned char*)GetModuleHandleW(nullptr); }
template<typename T> static T fn(unsigned rva){ return (T)(base()+rva); }
static int enabled(){ char p[MAX_PATH]; snprintf(p,sizeof p,"%s\\mods.ini",g_dir); return GetPrivateProfileIntA("sellcar","Enabled",1,p); }
// 5.1.8: Sell Price Percent slider (Mods page, type-1 row,
// [rows] sellcar_pricepercent=Sell Price Percent|1|10|100|5).
// Default 100 = unchanged price. Read fresh at confirm time so
// a page change applies without restart.
static int price_percent(){ char p[MAX_PATH]; snprintf(p,sizeof p,"%s\\mods.ini",g_dir);
 int v=GetPrivateProfileIntA("settings","sellcar_pricepercent",100,p);
 if(v<10)v=10; if(v>100)v=100; return v; }
static wchar_t g_msg[128];
static void* g_label_obj=nullptr;
typedef void (*AppendFn)(void* list,int prop,void* item);
static AppendFn g_orig_append=nullptr;
static void* g_last_list=nullptr; static unsigned g_ids_seen=0;
static int g_append_calls=0;
static void append_hook(void* list,int prop,void* item){
 if(g_append_calls<100){ g_append_calls++; lg("append entry list=%p prop=%d item=%p\n",list,prop,item); }
 if(!list||IsBadReadPtr(list,0x50)||!item||IsBadReadPtr(item,0x58)||IsBadReadPtr(*(void**)item,8)||*(void**)item!=base()+0x4F7BA60){ g_orig_append(list,prop,item); return; }
 int id=*(int*)((char*)item+0x48);
 if(list!=g_last_list||id==0){ g_last_list=list; g_ids_seen=0; }
 bool car_popup=(g_ids_seen&((1u<<0)|(1u<<6)|(1u<<7)))&&(g_ids_seen&((1u<<5)|(1u<<3)));
 if(id==2&&car_popup&&enabled()){
   lg("sell step1 literal label make SELL CAR (API popup item)\n");
   void* sell=FH4PlatformMakePopupItem(10,L"SELL CAR");
   lg("sell step5 item alloc=%p\n",sell);
   if(sell){
     lg("sell step7 ctor done vt=%p id=%d label50=%p\n",*(void**)sell,*(int*)((char*)sell+0x48),*(void**)((char*)sell+0x50));
     // Append slot 0x1755B90 is insert-at-index (edx=index, shifts tail).
     // Builder passes count 0..4. SELL at prop, REMOVE at prop+1, else
     // REMOVE insert at same index shifts SELL below it (4.4.5 screenshot).
     lg("sell step8 append prop=%d ids_seen=0x%x\n",prop,g_ids_seen);
     g_orig_append(list,prop,sell);
     lg("sell step9 SELL appended at %d, REMOVE next at %d\n",prop,prop+1);
     if(id>=0&&id<31) g_ids_seen|=(1u<<id);
     g_orig_append(list,prop+1,item);
     lg("sell step10 REMOVE inserted\n");
     return;
   }
 }
 if(id>=0&&id<31) g_ids_seen|=(1u<<id);
 g_orig_append(list,prop,item);
}
// 0x1DE2350 takes a std::function<void()> (0x40 bytes): SBO callable at
// +0, manager ptr at +0x38 pointing at the callable itself. Manager vt
// 0x5045CE0 slot0 clone copies only +8/+0x10/+0x18 qwords, slot2 invoke
// is add rcx,8. So price must pack into +0x1C (same qword as garage_id)
// and the buffer must be 0x40 zeroed with +0x38=self; 4.4.5 passed a
// 0x28-byte calloc, +0x38 read heap garbage as manager -> crash after
// "confirm popup=" log, before "yes closure registered".
struct YesClosure{ void* vt; void* page; void* record; int garage_id; int price; char pad[0x18]; void* manager; };
static_assert(sizeof(YesClosure)==0x40,"std::function size");
static void* g_yes_vt[8];
// Original clone/move (0x1BC3630/0x1BC4B10) hardcode vt=0x5045CE0 into
// the copy, which would restore vanilla remove invoke. Override both.
static void* yes_clone(YesClosure* src,YesClosure* dst){
 dst->vt=g_yes_vt; dst->page=src->page; dst->record=src->record;
 dst->garage_id=src->garage_id; dst->price=src->price; return dst;
}
static int g_sold_garage=-1;
static void yes_handler(YesClosure* c){
 if(g_sold_garage==c->garage_id){ lg("sell YES ignored, already sold garage=%d\n",c->garage_id); return; }
 // sold flag set ONLY after credits+remove succeed; abort resets it.
 lg("sell YES garage=%d price=%d page=%p record=%p\n",c->garage_id,c->price,c->page,c->record);
 int after=FH4PlatformCreditsAdd(c->price,"SellCar");
 if(after<0){ lg("credits add failed, abort sell, sold flag reset\n"); g_sold_garage=-1; return; }
 lg("credits now %d\n",after);
 typedef void (*RemoveFn)(void*);
 struct This{ void* page; void* record; int garage_id; int pad; } th{c->page,c->record,c->garage_id,0};
 lg("yes step8 remove call this=%p page=%p record=%p garage=%d\n",(void*)&th,th.page,th.record,th.garage_id);
 fn<RemoveFn>(0x1BB4EC0)(&th);
 g_sold_garage=c->garage_id; lg("yes step9 remove path done, sold flag set garage=%d\n",c->garage_id);
}
static void* g_pend_page=nullptr; static void* g_pend_record=nullptr;
static int g_pend_gid=-1; static int g_pend_price=0;
typedef void (*InvokeFn)(void* closure);
static InvokeFn g_orig_invoke=nullptr;
static void invoke_hook(void* closure){
 void* popup=*(void**)((char*)closure+0x10); if(!popup){ lg("invoke: popup null, forward\n"); g_orig_invoke(closure); return; }
 typedef void* (*SelFn)(void*);
 void* item=fn<SelFn>(0x1E30330)(popup);
 if(!item){ g_orig_invoke(closure); return; }
 int id=*(int*)((char*)item+0x48);
 lg("popup select id=%d\n",id);
 if(id==11||id==12){
   lg("confirm select id=%d (%s) garage=%d price=%d\n",id,id==11?"YES":"NO",g_pend_gid,g_pend_price);
   if(id==11){ YesClosure yc{}; yc.page=g_pend_page; yc.record=g_pend_record; yc.garage_id=g_pend_gid; yc.price=g_pend_price; yes_handler(&yc); }
   g_pend_gid=-1; return;
 }
 if(id!=10){ g_orig_invoke(closure); return; }
 void* page=*(void**)((char*)closure+8);
 void* record=*(void**)((char*)closure+0x18);
 int gid=FH4PlatformRecordInt(record,"Id"), bc=FH4PlatformRecordInt(record,"BaseCost"), pv=FH4PlatformRecordInt(record,"PartsValue"),
     cv=FH4PlatformRecordInt(record,"CarValue"), mid=FH4PlatformRecordInt(record,"ModelId");
 int price=(bc>0)?(bc/2+pv*3/10):(cv/2);
 int pct=price_percent(); int full_price=price; price=price*pct/100;
 lg("sell confirm garage=%d base=%d parts=%d carvalue=%d model=%d full_price=%d price_percent=%d price=%d\n",gid,bc,pv,cv,mid,full_price,pct,price);
 if(price<=0){ lg("price<=0, not selling (record columns missing?)\n"); return; }
 swprintf(g_msg,128,L"Sell this car for %d CR?",price);
 lg("sell confirm text: %ls\n",g_msg);
 g_pend_page=page; g_pend_record=record; g_pend_gid=gid; g_pend_price=price;
 void* confirm=FH4PlatformShowConfirmPopup(page,L"SELL CAR",g_msg,11,12,record);
 lg("confirm popup=%p Yes/No rows shown\n",confirm);
}
extern "C" __declspec(dllexport) int FH4SellCarPrice(int b,int p){ return b/2+p*3/10; }
extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir){ fh4log::init_start("sellcar",mods_dir);
 strncpy(g_dir,mods_dir,sizeof g_dir-1);
 lg("sellcar init enabled=%d\n",enabled()); FH4_STAGE("sellcar-hook-append-start");
 FH4PlatformRegister("Sell Car","1.0.0");
 FH4PlatformAddSettingRow("sellcar","pricepercent","Sell Price Percent",
   FH4_ROW_SLIDER,100,10,100,nullptr);
 g_orig_append=(AppendFn)FH4PlatformHookVtableSlot(0x4EEA0F0,9,(void*)append_hook);
 g_orig_invoke=(InvokeFn)FH4PlatformHookVtableSlot(0x5045C00,2,(void*)invoke_hook);
 FH4_STAGE("sellcar-hooks-installed idle"); fh4log::init_end(); lg("hooks installed append orig=%p invoke orig=%p\n",(void*)g_orig_append,(void*)g_orig_invoke);
}
