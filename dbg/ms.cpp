#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <vector>
#include <cstring>
#pragma comment(lib,"d3d11")
#pragma comment(lib,"d3dcompiler")
using Microsoft::WRL::ComPtr;
ComPtr<ID3D11Device> d; ComPtr<ID3D11DeviceContext> c;
static const char kHlsl[]=R"(
Texture2DMS<float4> t : register(t0); RWBuffer<uint> u : register(u0);
[numthreads(8,8,1)] void main(uint3 i : SV_DispatchThreadID) { float4 a = t.Load(int2(i.xy), i.x & 3); u[i.x + i.y*8] = (uint)(a.x*255+0.5) | 0x100; }
)";
void test(const char*name,UINT W,UINT H,UINT samples,DXGI_FORMAT tf,const void*code,size_t size,bool ours){
  D3D11_TEXTURE2D_DESC td={W,H,1,1,tf,{samples,0},D3D11_USAGE_DEFAULT,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE,0,0};
  ComPtr<ID3D11Texture2D> t; HRESULT h=d->CreateTexture2D(&td,0,&t); if(h){printf("%s tex %08lx\n",name,h);return;}
  D3D11_RENDER_TARGET_VIEW_DESC rd={}; rd.Format=DXGI_FORMAT_R8G8B8A8_UNORM; rd.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2DMS; ComPtr<ID3D11RenderTargetView> rtv; d->CreateRenderTargetView(t.Get(),&rd,&rtv);
  D3D11_SHADER_RESOURCE_VIEW_DESC sd={}; sd.Format=rd.Format; sd.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DMS; ComPtr<ID3D11ShaderResourceView> srv; d->CreateShaderResourceView(t.Get(),&sd,&srv);
  float col[4]={64/255.f,128/255.f,1,1}; c->ClearRenderTargetView(rtv.Get(),col);
  D3D11_BUFFER_DESC bd={10485760,D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,0,0}; ComPtr<ID3D11Buffer> b,st; d->CreateBuffer(&bd,0,&b);
  bd.Usage=D3D11_USAGE_STAGING;bd.BindFlags=0;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ; d->CreateBuffer(&bd,0,&st);
  D3D11_UNORDERED_ACCESS_VIEW_DESC ud={}; ud.Format=DXGI_FORMAT_R32_UINT; ud.ViewDimension=D3D11_UAV_DIMENSION_BUFFER; ud.Buffer.NumElements=2621440; ComPtr<ID3D11UnorderedAccessView> uav; d->CreateUnorderedAccessView(b.Get(),&ud,&uav);
  UINT z[4]={0xEEEEEEEE,0,0,0}; c->ClearUnorderedAccessViewUint(uav.Get(),z);
  ComPtr<ID3D11ComputeShader> cs; h=d->CreateComputeShader(code,size,0,&cs); if(h){printf("%s cs %08lx\n",name,h);return;}
  c->CSSetShader(cs.Get(),0,0); c->CSSetShaderResources(0,1,srv.GetAddressOf()); c->CSSetUnorderedAccessViews(0,1,uav.GetAddressOf(),0);
  if(ours){ UINT cb[4]={0}; D3D11_BUFFER_DESC cd={16,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER}; UINT pit[4]={(4u<<10)|4u,0,0,0}; D3D11_SUBRESOURCE_DATA s0={cb},s1={pit}; ComPtr<ID3D11Buffer> c0,c1; d->CreateBuffer(&cd,&s0,&c0); d->CreateBuffer(&cd,&s1,&c1); ID3D11Buffer*cc[2]={c0.Get(),c1.Get()}; c->CSSetConstantBuffers(0,2,cc);}
  c->Dispatch(1,1,1); ID3D11UnorderedAccessView*n=0; c->CSSetUnorderedAccessViews(0,1,&n,0);
  c->CopyResource(st.Get(),b.Get()); D3D11_MAPPED_SUBRESOURCE m; c->Map(st.Get(),0,D3D11_MAP_READ,0,&m); const UINT*p=(const UINT*)m.pData;
  printf("%-24s",name); for(int i=0;i<6;++i)printf(" %08x",p[i]); int nz=0; for(int i=0;i<2621440;++i) nz+=p[i]==0xEEEEEEEE; printf("  written %d\n",2621440-nz); c->Unmap(st.Get(),0);
}
int main(int ac,char**av){
  bool dbg=ac>1; D3D_FEATURE_LEVEL fl=D3D_FEATURE_LEVEL_11_0;
  D3D_DRIVER_TYPE type=getenv("HW")?D3D_DRIVER_TYPE_HARDWARE:D3D_DRIVER_TYPE_WARP;
  HRESULT h=D3D11CreateDevice(0,type,0,dbg?D3D11_CREATE_DEVICE_DEBUG:0,&fl,1,D3D11_SDK_VERSION,&d,0,&c); printf("dev %08lx\n",h); if(h) return 1;
  FILE*f=fopen("dump0.bin","rb"); std::vector<char> o(100000); o.resize(fread(o.data(),1,o.size(),f)); fclose(f);
  ComPtr<ID3DBlob> b,e,t; h=D3DCompile(kHlsl,strlen(kHlsl),0,0,0,"main","cs_5_0",0,0,&b,&e); if(h) printf("%08lx\n",h);
  if(!dbg){ D3DDisassemble(b->GetBufferPointer(),b->GetBufferSize(),0,0,&t); if(t) puts((char*)t->GetBufferPointer()); t.Reset(); h=D3DDisassemble(o.data(),o.size(),0,0,&t); printf("%08lx\n",h); if(t) puts((char*)t->GetBufferPointer()); }
  for(UINT s:{2u,4u}) for(DXGI_FORMAT tf:{DXGI_FORMAT_R8G8B8A8_TYPELESS,DXGI_FORMAT_R8G8B8A8_UNORM}) for(UINT H:{256u,2344u}){ char n[64]; sprintf(n,"hlsl s%u f%u h%u",s,(UINT)tf,H); test(n,280,H,s,tf,b->GetBufferPointer(),b->GetBufferSize(),false); sprintf(n,"ours s%u f%u h%u",s,(UINT)tf,H); test(n,280,H,s,tf,o.data(),o.size(),true);}
  ComPtr<ID3D11InfoQueue> q; if(dbg&&!d.As(&q)) for(UINT64 i=0;i<q->GetNumStoredMessages()&&i<20;++i){ SIZE_T n=0; q->GetMessage(i,0,&n); std::vector<char> m(n); auto*g=(D3D11_MESSAGE*)m.data(); q->GetMessage(i,g,&n); puts(g->pDescription);}
}
