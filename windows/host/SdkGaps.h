#pragma once
// Windows SDK declarations that mingw-w64's headers lack. Include after the SDK header
// that owns them. MSVC builds see nothing from this file.
#ifdef __MINGW32__
#ifdef __MFAPI_H__
#define MFT_ENUM_ADAPTER_LUID tvMftEnumAdapterLuid
static const GUID tvMftEnumAdapterLuid =
    {0x1d39518c, 0xe220, 0x4da8, {0xa0, 0x7f, 0xba, 0x17, 0x25, 0x52, 0xd6, 0xb1}};
extern "C" HRESULT WINAPI MFTEnum2(GUID category, UINT32 flags, const MFT_REGISTER_TYPE_INFO* inputType,
    const MFT_REGISTER_TYPE_INFO* outputType, IMFAttributes* attributes, IMFActivate*** activate, UINT32* count);
#endif
#ifdef __ICodecAPI_INTERFACE_DEFINED__
// strmif.h declares the interface without its uuid; icodecapi.h has it but clashes with strmif.h.
__CRT_UUID_DECL(ICodecAPI, 0x901db4c7, 0x31ce, 0x41a2, 0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda)
#endif
#ifdef __wincodec_h__
#define WICBitmapInterpolationModeHighQualityCubic static_cast<WICBitmapInterpolationMode>(4)
#endif
#endif
