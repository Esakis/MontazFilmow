#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>
#include <windows.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <vector>
int wmain(int argc, wchar_t** argv) {
 try {
  if(argc!=3) return 2;
  auto module=LoadLibraryExW(argv[2],nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32); if(!module) return 6;
  auto entry=reinterpret_cast<decltype(&OrtGetApiBase)>(GetProcAddress(module,"OrtGetApiBase"));
  if(!entry) return 7; const auto* base=entry(); if(!base) return 8;
  const auto* api=base->GetApi(ORT_API_VERSION); if(!api) return 9; Ort::InitApi(api);
  Ort::Env env(ORT_LOGGING_LEVEL_WARNING,"r31"); Ort::SessionOptions options; options.SetIntraOpNumThreads(1);
  Ort::Session session(env,argv[1],options); Ort::AllocatorWithDefaultOptions allocator;
  auto in=session.GetInputNameAllocated(0,allocator), out=session.GetOutputNameAllocated(0,allocator);
  auto shape=session.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
  if(shape!=std::vector<int64_t>({1,3,192,192})) return 3;
  std::vector<float> input(3*192*192,0.0f); auto memory=Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,OrtMemTypeDefault);
  auto tensor=Ort::Value::CreateTensor<float>(memory,input.data(),input.size(),shape.data(),shape.size());
  const char* names[]={in.get()}, *outputs[]={out.get()};
  auto result=session.Run(Ort::RunOptions{nullptr},names,&tensor,1,outputs,1);
  auto info=result[0].GetTensorTypeAndShapeInfo(); auto dims=info.GetShape(); auto n=info.GetElementCount(); auto data=result[0].GetTensorData<float>();
  if(dims!=std::vector<int64_t>({1,2,192,192}) || n!=2*192*192) return 4;
  if(!std::all_of(data,data+n,[](float x){ return std::isfinite(x); })) return 5;
  auto mm=std::minmax_element(data,data+n); if(!std::isfinite(*mm.first)||!std::isfinite(*mm.second)) return 5;
  std::cout << "input 1x3x192x192 output " << dims[0] << 'x' << dims[1] << 'x' << dims[2] << 'x' << dims[3] << " min " << *mm.first << " max " << *mm.second << '\n'; return 0;
 } catch(const std::exception& e){ std::cerr << e.what() << '\n'; return 1; }
}
