// Native call catalog used by InvokeDirectCpu. Keep project-specific HLE
// address mappings here; abi_bridge.h contains only the generic ABI machinery.
//
// This is a .inc, not a header: it has no includes of its own and references
// CpuContext, KnownTypedNativeCpuCall<> and KnownNativeCpuCall<>, all of which
// are declared above its single mid-file include site in abi_bridge.h. It
// cannot compile standalone and must never be included anywhere else.

extern "C" void nw4r__lyt__detail__DrawQuad_800847c0(CpuContext* ctx);
extern "C" void nw4r__lyt__detail__DrawQuad_80084d20(CpuContext* ctx);

extern "C" void GX__SetVtxDesc_8016d3a4(uint32_t a, uint32_t t);
extern "C" void GX__ClearVtxDesc_8016dc34();
extern "C" void GX__SetVtxAttrFmt_8016dc68(uint32_t vf, uint32_t a, uint32_t c, uint32_t t, uint32_t fr);
extern "C" void GX__SetTexCoordGen2_8016e37c(uint32_t dc, uint32_t f, uint32_t sp, uint32_t m, uint32_t n, uint32_t pm);
extern "C" void GX__SetNumTexGens_8016e5a4(uint32_t n);
extern "C" void GX__DrawDone_8016eab0();
extern "C" void GX__Begin_8016f0f0(uint32_t t, uint32_t vf, uint32_t nv);
extern "C" void GX__SetLineWidth_8016f314(uint32_t width, uint32_t texOffsets);
extern "C" void GX__SetPointSize_8016f348(uint32_t pointSize, uint32_t texOffsets);
extern "C" void GX__SetCullMode_8016f3b8(uint32_t m);
extern "C" void GX__SetNumChans_8017054c(uint32_t n);
extern "C" void GX__SetChanCtrl_80170570(uint32_t ch, uint32_t en, uint32_t as, uint32_t ms, uint32_t lm, uint32_t df, uint32_t af);
extern "C" void GX__InitTexObj_801707f8(uint32_t oa, uint32_t da, uint32_t w, uint32_t h, uint32_t f, uint32_t ws, uint32_t wt, uint32_t m);
extern "C" void GX__InitTexObjLOD_80170a4c(uint32_t oa, uint32_t mif, uint32_t maf, float mil, float mal, float lb, uint32_t bc, uint32_t el, uint32_t ma);
extern "C" void GX__InvalidateTexAll_80171110();
extern "C" void GX__LoadTexObj_80170f2c(uint32_t oa, uint32_t tid);
extern "C" void GX__SetNumIndStages_80171b38(uint32_t n);
extern "C" void GX__SetTevDirect_80171b58(uint32_t s);
extern "C" void GX__SetTevColorIn_80171ce0(uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
extern "C" void GX__SetTevAlphaIn_80171d20(uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
extern "C" void GX__SetTevColorOp_80171d60(uint32_t s, uint32_t op, uint32_t b, uint32_t sc, uint32_t cl, uint32_t or_);
extern "C" void GX__SetTevAlphaOp_80171db8(uint32_t s, uint32_t op, uint32_t b, uint32_t sc, uint32_t cl, uint32_t or_);
extern "C" void GX__SetTevColorS10_80171e70(uint32_t id, uint32_t cp);
extern "C" void GX__SetTevKColor_80171ed4(uint32_t id, uint32_t cp);
extern "C" void GX__SetTevKColorSel_80171f30(uint32_t s, uint32_t sel);
extern "C" void GX__SetTevKAlphaSel_80171f80(uint32_t s, uint32_t sel);
extern "C" void GX__SetTevSwapMode_80171fd0(uint32_t s, uint32_t rs, uint32_t ts);
extern "C" void GX__SetTevSwapModeTable_8017200c(uint32_t id, uint32_t r, uint32_t g, uint32_t b, uint32_t a);
extern "C" void GX__SetTevOrder_8017214c(uint32_t s, uint32_t c, uint32_t m, uint32_t col);
extern "C" void GX__SetNumTevStages_801722a8(uint32_t n);
extern "C" void GX__SetBlendMode_8017277c(uint32_t t, uint32_t s, uint32_t d, uint32_t op);
extern "C" void GX__LoadPosMtxImm_8017310c(uint32_t ma, uint32_t id);
extern "C" void GX__SetCurrentMtx_80173214(uint32_t id);

// Leaf natives added 2026-10-11 (see MKW_KNOWN_LEAF_NATIVE below).
extern "C" int32_t OS__DisableInterrupts_801a65ac();
extern "C" int32_t OS__EnableInterrupts_801a65c0();
extern "C" int32_t OS__RestoreInterrupts_801a65d4(int32_t level);
// The same two as called by translated code: a guest-level return to "interrupts on" is also where
// the emulation thread stops for the sound host thread when that one asks (sound_core.h).
extern "C" int32_t OS__EnableInterrupts_FromGuest();
extern "C" int32_t OS__RestoreInterrupts_FromGuest(int32_t level);
extern "C" void GX__LoadNrmMtxImm_80173188(uint32_t ma, uint32_t id);
extern "C" void GX__LoadTexMtxImm_80173234(uint32_t ma, uint32_t id, uint32_t t);
extern "C" void GX__LoadPosMtxIndx_8017315c(uint32_t mi, uint32_t id);
extern "C" void GX__LoadNrmMtxIndx3x3_801731e0(uint32_t mi, uint32_t id);
extern "C" void GX__SetArray_8016e32c(uint32_t a, uint32_t ba, uint32_t str);
extern "C" void GX__SetArray_8016e1c4(uint32_t a, uint32_t b, uint32_t s);
extern "C" void GX__GetVtxDesc_8016d9f0(uint32_t a, uint32_t tp);
extern "C" void GX__GetVtxDescv_8016dba4(uint32_t la);
extern "C" void GX__SetVtxDescv_8016d608(uint32_t la);
extern "C" void GX__SetVtxAttrFmtv_8016de08(uint32_t vf, uint32_t la);
extern "C" void GX__GetVtxAttrFmt_8016e04c(uint32_t vf, uint32_t a, uint32_t cp, uint32_t tp, uint32_t fp);
extern "C" void GX__GetVtxAttrFmtv_8016e2b8(uint32_t vf, uint32_t la);
extern "C" void GX__EnableTexOffsets_8016f37c(uint32_t coord, uint32_t lineEnable, uint32_t pointEnable);
extern "C" void GX__SetZMode_80172824(uint32_t ce, uint32_t f, uint32_t ue);
extern "C" void GX__SetZCompLoc_80172858(uint32_t bt);
extern "C" void GX__SetAlphaCompare_80172088(uint32_t c0, uint32_t r0, uint32_t op, uint32_t c1, uint32_t r1);
extern "C" void GX__SetColorUpdate_801727cc(uint32_t en);
extern "C" void GX__SetAlphaUpdate_801727f8(uint32_t en);
extern "C" void GX__SetDstAlpha_8017295c(uint32_t en, uint32_t a);
extern "C" void GX__SetFog_801722cc(uint32_t t, float sz, float ez, float nz, float fz, uint32_t cp);
extern "C" void GX__SetZTexture_801720c0(uint32_t op, uint32_t f, uint32_t b);
extern "C" void GX__SetChanAmbColor_8017039c(uint32_t c, uint32_t cp);
extern "C" void GX__SetChanMatColor_80170474(uint32_t c, uint32_t cp);
extern "C" void GX__LoadLightObjImm_80170320(uint32_t la, uint32_t lid);
extern "C" void GX__SetTevOp_80171c4c(uint32_t s, uint32_t m);
extern "C" void GX__SetTevColor_80171e10(uint32_t id, uint32_t cp);
extern "C" void GX__SetIndTexOrder_80171a6c(uint32_t s, uint32_t c, uint32_t m);
extern "C" void GX__SetIndTexCoordScale_80171968(uint32_t s, uint32_t ss, uint32_t ts);
extern "C" void GX__SetIndTexMtx_80171814(uint32_t id, uint32_t ma, uint32_t se);
extern "C" void GX__SetTevIndWarp_80171ba0(uint32_t ts, uint32_t is, uint32_t so, uint32_t rm, uint32_t ms);
extern "C" void GX__SetTexCoordScaleManually_80171180(uint32_t c, uint32_t en, uint32_t ss, uint32_t ts);
extern "C" void GX__SetTexCoordBias_801711fc(uint32_t c, uint32_t se, uint32_t te);
extern "C" void GX__LoadTlut_80170fa8(uint32_t oa, uint32_t tl);
extern "C" void GX__InitTlutObj_80170f80(uint32_t oa, uint32_t da, uint32_t f, uint32_t e);
extern "C" void GX__InitTexObjWrapMode_80170b50(uint32_t oa, uint32_t ws, uint32_t wt);
extern "C" void GX__InitTexObjTlut_80170b64(uint32_t oa, uint32_t tl);
extern "C" void GX__InitTexObjFilter_80170b6c(uint32_t oa, uint32_t minFilter, uint32_t magFilter);
extern "C" void GX__InitTexObjLODBias_80170b94(uint32_t oa, float bias);
extern "C" void GX__InitTexObjUserData_80170be8(uint32_t oa, uint32_t userData);
extern "C" void GX__SetProjection_8017301c(uint32_t ma, uint32_t pt);
extern "C" void GX__SetProjectionv_80173080(uint32_t pa);
extern "C" void GX__GetProjectionv_801730cc(uint32_t pa);
extern "C" void GX__SetScissor_80173430(uint32_t l, uint32_t t, uint32_t w, uint32_t h);
extern "C" void GX__SetViewport_801733b4(float l, float t, float w, float h, float nz, float fz);
extern "C" void GX__SetViewportJitter_80173378(float l, float t, float w, float h, float nz, float fz, uint32_t f);
extern "C" void GX__GetViewportv_801733e0(uint32_t oa);

// Keyed by the translated region's addresses (the arguments are PAL addresses, guest_abi/guest_region.h),
// so only translated code sees these; runtime calls resolve through the registry.
#if defined(MKW_TRANSLATED_GUEST_REGION)

#define MKW_KNOWN_TYPED_NATIVE(addr, fn, ...) \
template <> struct KnownTypedNativeCpuCall<MKW_GADDR_CT(addr)> { \
    static constexpr bool kAvailable = true; \
    static constexpr bool kLeaf = false; \
    static void Invoke(CpuContext* cpu) { (void)cpu; fn(__VA_ARGS__); } \
}

// A leaf native takes its arguments by value, never sees the CpuContext, and neither runs guest
// code nor lets another guest thread run before it returns. It therefore cannot change r14-r31,
// so InvokeDirectCpu calls it bare: no copy of the 18 nonvolatile registers out and back, no
// context-scope test. These are the natives translated code calls thousands of times a frame
// (every material's GX state, and the interrupt disable/restore pairs around almost everything
// nw4r::snd does), where that bookkeeping cost more than the call. Do NOT list a native here
// that can reach the scheduler, a guest callback or the frame/timing services (GXBegin,
// GXCallDisplayList, GXDrawDone, GXCopyDisp, anything that can sleep).
#define MKW_KNOWN_LEAF_NATIVE(addr, fn, ...) \
template <> struct KnownTypedNativeCpuCall<MKW_GADDR_CT(addr)> { \
    static constexpr bool kAvailable = true; \
    static constexpr bool kLeaf = true; \
    static void Invoke(CpuContext* cpu) { (void)cpu; fn(__VA_ARGS__); } \
}
#define MKW_KNOWN_LEAF_NATIVE_RET(addr, fn, ...) \
template <> struct KnownTypedNativeCpuCall<MKW_GADDR_CT(addr)> { \
    static constexpr bool kAvailable = true; \
    static constexpr bool kLeaf = true; \
    static void Invoke(CpuContext* cpu) { cpu->gpr[3] = static_cast<uint32_t>(fn(__VA_ARGS__)); } \
}

MKW_KNOWN_LEAF_NATIVE(8016D3A4, GX__SetVtxDesc_8016d3a4, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(8016DC34, GX__ClearVtxDesc_8016dc34);
MKW_KNOWN_LEAF_NATIVE(8016DC68, GX__SetVtxAttrFmt_8016dc68, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6], cpu->gpr[7]);
MKW_KNOWN_LEAF_NATIVE(8016E37C, GX__SetTexCoordGen2_8016e37c, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6], cpu->gpr[7], cpu->gpr[8]);
MKW_KNOWN_LEAF_NATIVE(8016E5A4, GX__SetNumTexGens_8016e5a4, cpu->gpr[3]);
MKW_KNOWN_TYPED_NATIVE(8016EAB0, GX__DrawDone_8016eab0);
MKW_KNOWN_TYPED_NATIVE(8016F0F0, GX__Begin_8016f0f0, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(8016F314, GX__SetLineWidth_8016f314, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(8016F348, GX__SetPointSize_8016f348, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(8016F3B8, GX__SetCullMode_8016f3b8, cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(8017054C, GX__SetNumChans_8017054c, cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(80170570, GX__SetChanCtrl_80170570, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6], cpu->gpr[7], cpu->gpr[8], cpu->gpr[9]);
MKW_KNOWN_LEAF_NATIVE(801707F8, GX__InitTexObj_801707f8, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6], cpu->gpr[7], cpu->gpr[8], cpu->gpr[9], cpu->gpr[10]);
MKW_KNOWN_LEAF_NATIVE(80170A4C, GX__InitTexObjLOD_80170a4c, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], static_cast<float>(cpu->fpr[1].d), static_cast<float>(cpu->fpr[2].d), static_cast<float>(cpu->fpr[3].d), cpu->gpr[6], cpu->gpr[7], cpu->gpr[8]);
MKW_KNOWN_LEAF_NATIVE(80171110, GX__InvalidateTexAll_80171110);
MKW_KNOWN_LEAF_NATIVE(80170F2C, GX__LoadTexObj_80170f2c, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80171B38, GX__SetNumIndStages_80171b38, cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(80171B58, GX__SetTevDirect_80171b58, cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(80171CE0, GX__SetTevColorIn_80171ce0, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6], cpu->gpr[7]);
MKW_KNOWN_LEAF_NATIVE(80171D20, GX__SetTevAlphaIn_80171d20, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6], cpu->gpr[7]);
MKW_KNOWN_LEAF_NATIVE(80171D60, GX__SetTevColorOp_80171d60, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6], cpu->gpr[7], cpu->gpr[8]);
MKW_KNOWN_LEAF_NATIVE(80171DB8, GX__SetTevAlphaOp_80171db8, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6], cpu->gpr[7], cpu->gpr[8]);
MKW_KNOWN_LEAF_NATIVE(80171E70, GX__SetTevColorS10_80171e70, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80171ED4, GX__SetTevKColor_80171ed4, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80171F30, GX__SetTevKColorSel_80171f30, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80171F80, GX__SetTevKAlphaSel_80171f80, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80171FD0, GX__SetTevSwapMode_80171fd0, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(8017200C, GX__SetTevSwapModeTable_8017200c, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6], cpu->gpr[7]);
MKW_KNOWN_LEAF_NATIVE(8017214C, GX__SetTevOrder_8017214c, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6]);
MKW_KNOWN_LEAF_NATIVE(801722A8, GX__SetNumTevStages_801722a8, cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(8017277C, GX__SetBlendMode_8017277c, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6]);
MKW_KNOWN_LEAF_NATIVE(8017310C, GX__LoadPosMtxImm_8017310c, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80173214, GX__SetCurrentMtx_80173214, cpu->gpr[3]);

MKW_KNOWN_LEAF_NATIVE_RET(801A65AC, OS__DisableInterrupts_801a65ac);
MKW_KNOWN_LEAF_NATIVE_RET(801A65C0, OS__EnableInterrupts_FromGuest);
MKW_KNOWN_LEAF_NATIVE_RET(801A65D4, OS__RestoreInterrupts_FromGuest, static_cast<int32_t>(cpu->gpr[3]));
MKW_KNOWN_LEAF_NATIVE(80173188, GX__LoadNrmMtxImm_80173188, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80173234, GX__LoadTexMtxImm_80173234, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(8017315C, GX__LoadPosMtxIndx_8017315c, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(801731E0, GX__LoadNrmMtxIndx3x3_801731e0, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(8016E32C, GX__SetArray_8016e32c, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(8016E1C4, GX__SetArray_8016e1c4, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(8016D9F0, GX__GetVtxDesc_8016d9f0, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(8016DBA4, GX__GetVtxDescv_8016dba4, cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(8016D608, GX__SetVtxDescv_8016d608, cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(8016DE08, GX__SetVtxAttrFmtv_8016de08, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(8016E04C, GX__GetVtxAttrFmt_8016e04c, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6], cpu->gpr[7]);
MKW_KNOWN_LEAF_NATIVE(8016E2B8, GX__GetVtxAttrFmtv_8016e2b8, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(8016F37C, GX__EnableTexOffsets_8016f37c, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(80172824, GX__SetZMode_80172824, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(80172858, GX__SetZCompLoc_80172858, cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(80172088, GX__SetAlphaCompare_80172088, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6], cpu->gpr[7]);
MKW_KNOWN_LEAF_NATIVE(801727CC, GX__SetColorUpdate_801727cc, cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(801727F8, GX__SetAlphaUpdate_801727f8, cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(8017295C, GX__SetDstAlpha_8017295c, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(801722CC, GX__SetFog_801722cc, cpu->gpr[3], static_cast<float>(cpu->fpr[1].d), static_cast<float>(cpu->fpr[2].d), static_cast<float>(cpu->fpr[3].d), static_cast<float>(cpu->fpr[4].d), cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(801720C0, GX__SetZTexture_801720c0, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(8017039C, GX__SetChanAmbColor_8017039c, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80170474, GX__SetChanMatColor_80170474, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80170320, GX__LoadLightObjImm_80170320, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80171C4C, GX__SetTevOp_80171c4c, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80171E10, GX__SetTevColor_80171e10, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80171A6C, GX__SetIndTexOrder_80171a6c, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(80171968, GX__SetIndTexCoordScale_80171968, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(80171814, GX__SetIndTexMtx_80171814, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(80171BA0, GX__SetTevIndWarp_80171ba0, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6], cpu->gpr[7]);
MKW_KNOWN_LEAF_NATIVE(80171180, GX__SetTexCoordScaleManually_80171180, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6]);
MKW_KNOWN_LEAF_NATIVE(801711FC, GX__SetTexCoordBias_801711fc, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(80170FA8, GX__LoadTlut_80170fa8, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80170F80, GX__InitTlutObj_80170f80, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6]);
MKW_KNOWN_LEAF_NATIVE(80170B50, GX__InitTexObjWrapMode_80170b50, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(80170B64, GX__InitTexObjTlut_80170b64, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80170B6C, GX__InitTexObjFilter_80170b6c, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5]);
MKW_KNOWN_LEAF_NATIVE(80170B94, GX__InitTexObjLODBias_80170b94, cpu->gpr[3], static_cast<float>(cpu->fpr[1].d));
MKW_KNOWN_LEAF_NATIVE(80170BE8, GX__InitTexObjUserData_80170be8, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(8017301C, GX__SetProjection_8017301c, cpu->gpr[3], cpu->gpr[4]);
MKW_KNOWN_LEAF_NATIVE(80173080, GX__SetProjectionv_80173080, cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(801730CC, GX__GetProjectionv_801730cc, cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(80173430, GX__SetScissor_80173430, cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6]);
MKW_KNOWN_LEAF_NATIVE(801733B4, GX__SetViewport_801733b4, static_cast<float>(cpu->fpr[1].d), static_cast<float>(cpu->fpr[2].d), static_cast<float>(cpu->fpr[3].d), static_cast<float>(cpu->fpr[4].d), static_cast<float>(cpu->fpr[5].d), static_cast<float>(cpu->fpr[6].d));
MKW_KNOWN_LEAF_NATIVE(80173378, GX__SetViewportJitter_80173378, static_cast<float>(cpu->fpr[1].d), static_cast<float>(cpu->fpr[2].d), static_cast<float>(cpu->fpr[3].d), static_cast<float>(cpu->fpr[4].d), static_cast<float>(cpu->fpr[5].d), static_cast<float>(cpu->fpr[6].d), cpu->gpr[3]);
MKW_KNOWN_LEAF_NATIVE(801733E0, GX__GetViewportv_801733e0, cpu->gpr[3]);

#undef MKW_KNOWN_TYPED_NATIVE
#undef MKW_KNOWN_LEAF_NATIVE
#undef MKW_KNOWN_LEAF_NATIVE_RET

#define MKW_KNOWN_NATIVE_CPU_CALL(addr, fn) \
template <> struct KnownNativeCpuCall<MKW_GADDR_CT(addr)> { \
    static constexpr bool kAvailable = true; \
    static constexpr uint32_t kNonvolatileFprWriteMask = 0; \
    static constexpr void (*Entry)(CpuContext*) = &fn; \
}

MKW_KNOWN_NATIVE_CPU_CALL(800847C0, nw4r__lyt__detail__DrawQuad_800847c0);
MKW_KNOWN_NATIVE_CPU_CALL(80084D20, nw4r__lyt__detail__DrawQuad_80084d20);

#undef MKW_KNOWN_NATIVE_CPU_CALL

#endif // MKW_TRANSLATED_GUEST_REGION
