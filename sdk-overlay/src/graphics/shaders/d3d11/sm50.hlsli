// Xenia's shader sources declare resources with register spaces, which need the shader model
// 5.1. All of them are in the space 0, so it's just removed here.
#ifndef REX_GRAPHICS_SHADERS_D3D11_SM50_HLSLI_
#define REX_GRAPHICS_SHADERS_D3D11_SM50_HLSLI_

#include "xenia/ui/shaders/xesl.xesli"

#undef push_const_begin_xe
#define push_const_begin_xe(hlsl_b, hlsl_b_space) \
    cbuffer push_consts_xe : register(hlsl_b) {

#endif
