// 用内存中的 DirectShow 模拟源检查 Windows 控制请求和错误返回，不访问相机。
// Offline only. No real moniker access. Mock DirectShow filter for win_transport.cpp.
#include "win_transport.cpp"
#include <stdio.h>
#define H HRESULT STDMETHODCALLTYPE
#define CHECK(expr) do { if (!(expr)){printf("FAIL %d %s\n",__LINE__,#expr);exit(3);} checks++; } while(0)
int checks=0;
struct Filter : IBaseFilter, IKsTopologyInfo, IKsControl, IKsPropertySet, IAMCameraControl, IAMVideoProcAmp {
 ULONG refs=1, count=3;
 bool duplicate=false, shortRead=false, noXu=false, failSet=false, props=true;
 LONG key=-1,flags=-1,val=0,freq=1,light=0;
 int sets=0,readCount=0;
 H QueryInterface(REFIID id,void **obj) override {
  *obj=nullptr;
  if (IsEqualGUID(id,__uuidof(IKsTopologyInfo))) *obj=static_cast<IKsTopologyInfo*>(this);
  if (IsEqualGUID(id,__uuidof(IBaseFilter)) || IsEqualGUID(id,__uuidof(IUnknown))) *obj=static_cast<IBaseFilter*>(this);
  if (IsEqualGUID(id,ksControl)) *obj=static_cast<IKsControl*>(this);
  if (IsEqualGUID(id,__uuidof(IKsPropertySet)) && props) *obj=static_cast<IKsPropertySet*>(this);
  if (IsEqualGUID(id,__uuidof(IAMCameraControl))) *obj=static_cast<IAMCameraControl*>(this);
  if (IsEqualGUID(id,__uuidof(IAMVideoProcAmp))) *obj=static_cast<IAMVideoProcAmp*>(this);
  if (!*obj) return E_NOINTERFACE;
  AddRef();return S_OK;
 }
 ULONG STDMETHODCALLTYPE AddRef() override{return ++refs;}
 ULONG STDMETHODCALLTYPE Release() override{CHECK(refs>1);return --refs;}
 H GetClassID(CLSID*)override{return E_NOTIMPL;}
 H Stop()override{return E_NOTIMPL;}
 H Pause()override{return E_NOTIMPL;}
 H Run(REFERENCE_TIME)override{return E_NOTIMPL;}
 H GetState(DWORD,FILTER_STATE*)override{return E_NOTIMPL;}
 H SetSyncSource(IReferenceClock*)override{return E_NOTIMPL;}
 H GetSyncSource(IReferenceClock**)override{return E_NOTIMPL;}
 H EnumPins(IEnumPins**)override{return E_NOTIMPL;}
 H FindPin(LPCWSTR,IPin**)override{return E_NOTIMPL;}
 H QueryFilterInfo(FILTER_INFO*)override{return E_NOTIMPL;}
 H JoinFilterGraph(IFilterGraph*,LPCWSTR)override{return E_NOTIMPL;}
 H QueryVendorInfo(LPWSTR*)override{return E_NOTIMPL;}
 H get_NumCategories(DWORD*)override{return E_NOTIMPL;}
 H get_Category(DWORD,GUID*)override{return E_NOTIMPL;}
 H get_NumConnections(DWORD*)override{return E_NOTIMPL;}
 H get_ConnectionInfo(DWORD,KSTOPOLOGY_CONNECTION*)override{return E_NOTIMPL;}
 H get_NodeName(DWORD,WCHAR*,DWORD,DWORD*)override{return E_NOTIMPL;}
 H CreateNodeInstance(DWORD,REFIID,void**)override{return E_NOTIMPL;}
 H get_NumNodes(DWORD *n)override{*n=count;return S_OK;}
 H get_NodeType(DWORD i,GUID *id)override{*id=i==2 || (duplicate && i==1)?deviceSpecific:ksControl;return S_OK;}
 H KsEvent(PKSEVENT,ULONG,void*,ULONG,ULONG*)override{return E_NOTIMPL;}
 H KsMethod(PKSMETHOD,ULONG,void*,ULONG,ULONG*)override{return E_NOTIMPL;}
 H GetRange(LONG k,LONG *lo,LONG *hi,LONG *step,LONG *d,LONG *caps)override{
  key=k;*lo=-12;*hi=-4;*step=1;*d=-8;*caps=3;return S_OK;
 }
 H Get(LONG k,LONG *v,LONG *f)override{key=k;*v=val;*f=flags;return S_OK;}
 H Set(LONG k,LONG v,LONG f)override{key=k;flags=f;val=v;return S_OK;}
 H KsProperty(PKSPROPERTY req,ULONG size,void *data,ULONG n,ULONG *copied)override{
  if (req->Flags & KSPROPERTY_TYPE_TOPOLOGY) {
   if (noXu)return E_NOTIMPL;
   CHECK(size==32 && IsEqualGUID(req->Set,extension));
   CHECK(((KSP_NODE*)req)->NodeId==2 || duplicate);
   if (req->Flags&2) {sets++;return failSet?E_ACCESSDENIED:S_OK;}
   readCount++;
   memset(data,0,n);
   if (req->Id==8) *(BYTE*)data=147;
   *copied=shortRead?n-1:n;
   return S_OK;
  }
  if(req->Flags&1) return Get(req->Set,req->Id,req,size,data,n,copied);
  return Set(req->Set,req->Id,req,size,data,n);
 }
 H QuerySupported(REFGUID,DWORD,LPDWORD s)override{*s=3;return S_OK;}
 H Get(REFGUID set,DWORD id,LPVOID a,DWORD n,LPVOID p,DWORD k,DWORD *copied)override{
  CHECK(n==40 && ((KsValue*)a)->property.Flags==1);
  readCount++;
  if(id==13){CHECK(IsEqualGUID(set,__uuidof(IAMVideoProcAmp)) && k==40);
   ((KsValue*)p)->value=freq;((KsValue*)p)->flags=2;*copied=40;}
  else {CHECK(IsEqualGUID(set,__uuidof(IAMCameraControl)) && id==19 && (k==40 || k==4));*(DWORD*)p=light;*copied=4;}
  return S_OK;
 }
 H Set(REFGUID,DWORD id,LPVOID a,DWORD n,LPVOID p,DWORD k)override{
  CHECK(n==40 && ((KsValue*)a)->property.Flags==2);
  sets++;
  if(failSet)return E_ACCESSDENIED;
  if(id==13){CHECK(k==40);freq=((KsValue*)p)->value;}
  else {CHECK(id==19 && k==4);light=*(DWORD*)p;}
  return S_OK;
 }
};
int main(){
 const wchar_t *p=L"\\\\?\\usb#vid_303a&pid_8000&mi_00#123";
 CHECK(matches_path(p,nullptr));
 CHECK(matches_path(p,L"@device:pnp:\\\\?\\USB#VID_303A&PID_8000&MI_00#123"));
 CHECK(!matches_path(p,L"123"));
 CHECK(!matches_path(p,L"\\\\?\\usb#vid_303a&pid_8000&mi_00#456"));
 CHECK(!matches_path(L"\\\\?\\usb#vid_303a&pid_8000&mi_02#123",nullptr));
 CHECK(!matches_path(L"\\\\?\\usb#vid_303a&pid_1234&mi_00#123",nullptr));
 CHECK(!matches_path(L"\\\\?\\usb#vid_1234&pid_8000&mi_00#123",nullptr));
 for(int i=0;i<2;i++){
  if(i)CHECK(CoInitializeEx(nullptr,COINIT_MULTITHREADED)==S_OK);
  Transport io={};
  Filter f;
  f.props=!i;
  f.duplicate=true;
  CHECK(platform_open(&io,nullptr,&f)==CAM_E_MULTIPLE && f.refs==1 && !f.sets);
  f.duplicate=false;
  f.noXu=true;
  CHECK(platform_open(&io,nullptr,&f)==CAM_E_UNSUPPORTED && f.refs==1 && !f.sets);
  f.noXu=false;
  f.shortRead=true;
  CHECK(platform_open(&io,nullptr,&f)==CAM_E_DATA && f.refs==1 && !f.sets);
  f.shortRead=false;
  f.count=257;
  CHECK(platform_open(&io,nullptr,&f)==CAM_E_DATA && f.refs==1 && !f.sets);
  f.count=3;
  CHECK(platform_open(&io,nullptr,&f)==CAM_OK && f.refs>1 && !f.sets);
  int keys[]={0,1,2,3,4,5,7,8,9,4,3,0,1,2};
  for(int id=0;id<14;id++){
   CameraRange r={};int32_t a=0,v=0;
   CHECK(io.range(io.ctx,id,&r)==0 && f.key==keys[id] && r.max_value==(id==CAM_EXPOSURE?-5:-4));
   int aut=id==CAM_EXPOSURE || id==CAM_WB;
   CHECK(io.set(io.ctx,id,-8,aut)==0 && f.key==keys[id] && f.flags==(aut?1:2));
   CHECK(io.get(io.ctx,id,&v,&a)==0 && f.key==keys[id] && v==-8 && a==aut);
  }
  f.flags=3;int32_t a=0,v=0;
  CHECK(io.get(io.ctx,CAM_BRIGHTNESS,&v,&a)==CAM_E_DATA);
  CHECK(io.set(io.ctx,CAM_FREQUENCY,2,0)==0 && f.freq==2);
  CHECK(io.set(io.ctx,CAM_LOW_LIGHT,1,0)==0 && f.light==1);
  CHECK(io.get(io.ctx,CAM_LOW_LIGHT,&v,&a)==0 && v==1 && a==0);
  CHECK(io.get(io.ctx,CAM_FREQUENCY,&v,&a)==0 && v==2 && a==0);
  f.failSet=true;
  CHECK(io.set(io.ctx,CAM_LOW_LIGHT,0,0)==CAM_E_PERMISSION && f.sets==3 && io.error(io.ctx)==E_ACCESSDENIED);
  uint8_t b[4]={};
  CHECK(io.xu(io.ctx,0,8,b,1)==0 && b[0]==147);
  CHECK(io.xu(io.ctx,1,8,b,1)==CAM_E_ARGUMENT && f.sets==3);
  CHECK(io.xu(io.ctx,1,3,b,3)==CAM_E_PERMISSION && f.sets==4 && io.error(io.ctx)==E_ACCESSDENIED);
  CHECK(io.xu(io.ctx,1,4,b,1)==CAM_E_ARGUMENT && f.sets==4);
  f.failSet=false;
  b[0]=1;
  CHECK(io.xu(io.ctx,1,4,b,1)==CAM_OK && f.sets==5);
  f.shortRead=true;
  CHECK(io.xu(io.ctx,0,1,b,4)==CAM_E_DATA);
  io.close(io.ctx);CHECK(f.refs==1);
  if (i) { CHECK(CoInitializeEx(nullptr,COINIT_MULTITHREADED)==S_FALSE); CoUninitialize(); CoUninitialize(); }
  CHECK(CoInitializeEx(nullptr,COINIT_MULTITHREADED)==S_OK);CoUninitialize();
 }
 printf("PASS mock DirectShow, KS, XU, COM lifecycle, path selection (%d assertions)\n",checks);
}

