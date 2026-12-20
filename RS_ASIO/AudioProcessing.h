#pragma once

namespace AudioProcessing
{
	void ScaleStereo(float* data, DWORD frames, float target, float& previous);
	void ToFloatStereo(const BYTE* src, ASIOSampleType type, WORD channels, DWORD frames, float* dst);
	bool CopyConvertFormat(const BYTE* inData, ASIOSampleType inSampleType, const WORD inStride, DWORD numFrames, BYTE* outData, ASIOSampleType outSampleType, const WORD outStride);
}