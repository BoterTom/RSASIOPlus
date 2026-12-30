#pragma once

namespace AudioProcessing
{
	using Converter = void (*)(const BYTE*, WORD, BYTE*, WORD, DWORD);
    Converter GetConverter(ASIOSampleType src,ASIOSampleType dst);
    void CopyFinite(float* dst, const float* src, DWORD samples);
    void ExpandMono(BYTE* data, WORD sampleBytes, DWORD frames);
    void RoundValidBits(BYTE* data,unsigned count,unsigned bytes,unsigned valid);
    void Ramp(float* data,DWORD frames,float target,float& previous,unsigned& remaining,unsigned rate);
    void ScaleStereo(float* data, DWORD frames, float target, float& previous);
	void ToFloatStereo(const BYTE* src, ASIOSampleType type, WORD channels, DWORD frames, float* dst);
	bool CopyConvertFormat(const BYTE* inData, ASIOSampleType inSampleType, const WORD inStride, DWORD numFrames, BYTE* outData, ASIOSampleType outSampleType, const WORD outStride);
}
