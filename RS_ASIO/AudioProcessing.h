#pragma once

namespace AudioProcessing
{
	using Converter = void (*)(const BYTE*, WORD, BYTE*, WORD, DWORD);
    Converter GetConverter(ASIOSampleType src,ASIOSampleType dst);
    void CopyFinite(float* dst, const float* src, DWORD samples);
    void CapturePcm16(const BYTE* src, BYTE* dst, DWORD frames, float gain);
    void ExpandMono(BYTE* data, WORD sampleBytes, DWORD frames);
    // WAVEFORMATEXTENSIBLE PCM stores the valid bits at the top of its container.
    void CopyToValidPcm(const BYTE* src, ASIOSampleType srcType, WORD inStride, DWORD count,
                        BYTE* dst, WORD outStride, WORD outBytes, WORD validBits);
    void Ramp(float* data,DWORD frames,float target,float& previous,unsigned& remaining,unsigned rate, bool mono=false);
	void ToFloatStereo(const BYTE* src, ASIOSampleType type, WORD channels, DWORD frames, float* dst);
	bool CopyConvertFormat(const BYTE* inData, ASIOSampleType inSampleType, const WORD inStride, DWORD numFrames, BYTE* outData, ASIOSampleType outSampleType, const WORD outStride);
}
