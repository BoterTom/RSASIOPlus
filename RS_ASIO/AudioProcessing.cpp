#include "stdafx.h"
#include <limits>
#include <cmath>

#include "AudioProcessing.h"

using TFuncConvert = void(const BYTE* inData, const WORD inStride, BYTE* outData, const WORD outStride, const DWORD numSamples);
using TFuncConvertMatrix = std::array<std::array<TFuncConvert*, ASIOSTLastEntry>, ASIOSTLastEntry>;

static const TFuncConvertMatrix& GetFuncConvertMatrix();

template<unsigned inSize, typename TIntRet>
static TIntRet ReadAudioSampleInt(const BYTE* inData)
{
	static_assert(inSize <= sizeof(TIntRet));
	TIntRet value = 0;
	memcpy(reinterpret_cast<BYTE*>(&value) + sizeof(value) - inSize, inData, inSize);
	return value;
}

template<unsigned size, typename TInt>
static void WriteAudioSampleInt(TInt value, BYTE* data)
{
	constexpr unsigned bytes = size < sizeof(value) ? size : sizeof(value);
	if constexpr (size > bytes) memset(data, 0, size - bytes);
	memcpy(data + size - bytes, reinterpret_cast<const BYTE*>(&value) + sizeof(value) - bytes, bytes);
}

static bool AudioBlit(const BYTE* inData, const WORD inStride, BYTE* outData, const WORD outStride, const unsigned bytesPerSample, const DWORD numSamples)
{
	if (inStride == bytesPerSample && outStride == bytesPerSample)
	{
		memmove(outData, inData, (size_t)numSamples * bytesPerSample);
		return true;
	}
	for (DWORD i = 0; i < numSamples; ++i, inData += inStride, outData += outStride)
		memcpy(outData, inData, bytesPerSample);
	return true;
}

template<unsigned inSampleSize, unsigned outSampleSize>
static void AudioCopyConvert(const BYTE* inData, const WORD inStride, BYTE* outData, const WORD outStride, const DWORD numSamples)
{
	using TSampleType = typename std::conditional<inSampleSize == 2,
		std::int16_t,
		std::int32_t>::type;

	for (DWORD i = 0; i < numSamples; ++i)
	{
		const auto sample = ReadAudioSampleInt<inSampleSize, TSampleType>(inData);
		WriteAudioSampleInt<outSampleSize>(sample, outData);
		inData += inStride;
		outData += outStride;
	}
}

template<typename TFloatType, unsigned outSampleSize>
static void AudioCopyConvertF2I(const BYTE* inData, const WORD inStride, BYTE* outData, const WORD outStride, const DWORD numSamples)
{
	constexpr double scale = double(1u << (8 * outSampleSize - 1));

	for (DWORD i = 0; i < numSamples; ++i)
	{
		double sample = (double)*(const TFloatType*)inData;
		if (!std::isfinite(sample))
			sample = 0.0;
		const double rounded = std::round(sample * scale);
		const int32_t pcm = (int32_t)(std::max)(-scale, (std::min)(scale - 1, rounded));
		memcpy(outData, &pcm, outSampleSize);
		inData += inStride;
		outData += outStride;
	}
}

template<unsigned inSampleSize, typename TFloatType>
static void AudioCopyConvertI2F(const BYTE* inData, const WORD inStride, BYTE* outData, const WORD outStride, const DWORD numSamples)
{
	using TSampleType = typename std::conditional<inSampleSize == 2,
		std::int16_t,
		std::int32_t>::type;

	const double scale = 1.0 / -(double)(std::numeric_limits<TSampleType>::min)();

	for (DWORD i = 0; i < numSamples; ++i)
	{
		const auto sample_i = ReadAudioSampleInt<inSampleSize, TSampleType>(inData);
		const double sample_f = (double)sample_i * scale;
		*(TFloatType*)outData = (TFloatType)sample_f;
		inData += inStride;
		outData += outStride;
	}
}

template<typename TInFloatType, typename TOutFloatType>
static void AudioCopyConvertF2F(const BYTE* inData, const WORD inStride, BYTE* outData, const WORD outStride, const DWORD numSamples)
{
	for (DWORD i = 0; i < numSamples; ++i)
	{
		const auto sample = *(const TInFloatType*)inData;
		*(TOutFloatType*)outData = (TOutFloatType)sample;
		inData += inStride;
		outData += outStride;
	}
}

bool AudioProcessing::CopyConvertFormat(const BYTE* inData, ASIOSampleType inSampleType, const WORD inStride, DWORD numFrames, BYTE* outData, ASIOSampleType outSampleType, const WORD outStride)
{
	const WORD inSampleSize = GetAsioSampleTypeNumBytes(inSampleType);
	const WORD outSampleSize = GetAsioSampleTypeNumBytes(outSampleType);

	if (!inData || !outData || (unsigned)inSampleType >= ASIOSTLastEntry ||
		(unsigned)outSampleType >= ASIOSTLastEntry || inSampleSize == 0 || outSampleSize == 0 ||
		inStride < inSampleSize || outStride < outSampleSize)
		return false;

	if (inSampleType == outSampleType)
		return AudioBlit(inData, inStride, outData, outStride, inSampleSize, numFrames);
	const auto convert = GetFuncConvertMatrix()[inSampleType][outSampleType];
	if (!convert) return false;
	convert(inData, inStride, outData, outStride, numFrames);
	return true;
}

template<unsigned bytes>
static bool ApplyPcmGain(BYTE* data, DWORD count, double gain)
{
	constexpr double limit = double(1u << (8 * bytes - 1));
	for (; count; --count, data += bytes)
	{
		const int32_t value = ReadAudioSampleInt<bytes, int32_t>(data) >> (32 - 8 * bytes);
		const double scaled = std::round(value * gain);
		const int32_t result = (int32_t)(std::max)(-limit, (std::min)(limit - 1, scaled));
		memcpy(data, &result, bytes);
	}
	return true;
}

bool AudioProcessing::DoSoftwareVolumeDsp(BYTE* data, ASIOSampleType inSampleType, DWORD numSamples, float fVolumeScalar)
{
	if (!data || !std::isfinite(fVolumeScalar)) return false;
	if (fVolumeScalar == 1.0f) return true;
	if (inSampleType == ASIOSTInt16LSB) return ApplyPcmGain<2>(data, numSamples, fVolumeScalar);
	if (inSampleType == ASIOSTInt24LSB) return ApplyPcmGain<3>(data, numSamples, fVolumeScalar);
	if (inSampleType == ASIOSTInt32LSB) return ApplyPcmGain<4>(data, numSamples, fVolumeScalar);
	if (inSampleType == ASIOSTFloat32LSB)
	{
		for (DWORD i = 0; i < numSamples; ++i, data += 4)
		{
			(*(float*)data) *= fVolumeScalar;
		}
		return true;
	}
	else if (inSampleType == ASIOSTFloat64LSB)
	{
		const double v = (double)fVolumeScalar;
		for (DWORD i = 0; i < numSamples; ++i, data += 8)
		{
			(*(double*)data) *= v;
		}
		return true;
	}
	return false;
}

static const TFuncConvertMatrix& GetFuncConvertMatrix()
{
	static const TFuncConvertMatrix matrix = []()
	{
		TFuncConvertMatrix m{};
		m[ASIOSTInt16LSB][ASIOSTInt24LSB] = &AudioCopyConvert<2, 3>;
		m[ASIOSTInt16LSB][ASIOSTInt32LSB] = &AudioCopyConvert<2, 4>;
		m[ASIOSTInt16LSB][ASIOSTFloat32LSB] = &AudioCopyConvertI2F<2, float>;
		m[ASIOSTInt16LSB][ASIOSTFloat64LSB] = &AudioCopyConvertI2F<2, double>;

		m[ASIOSTInt24LSB][ASIOSTInt16LSB] = &AudioCopyConvert<3, 2>;
		m[ASIOSTInt24LSB][ASIOSTInt32LSB] = &AudioCopyConvert<3, 4>;
		m[ASIOSTInt24LSB][ASIOSTFloat32LSB] = &AudioCopyConvertI2F<3, float>;
		m[ASIOSTInt24LSB][ASIOSTFloat64LSB] = &AudioCopyConvertI2F<3, double>;

		m[ASIOSTInt32LSB][ASIOSTInt16LSB] = &AudioCopyConvert<4, 2>;
		m[ASIOSTInt32LSB][ASIOSTInt24LSB] = &AudioCopyConvert<4, 3>;
		m[ASIOSTInt32LSB][ASIOSTFloat32LSB] = &AudioCopyConvertI2F<4, float>;
		m[ASIOSTInt32LSB][ASIOSTFloat64LSB] = &AudioCopyConvertI2F<4, double>;

		m[ASIOSTFloat32LSB][ASIOSTInt16LSB] = &AudioCopyConvertF2I<float, 2>;
		m[ASIOSTFloat32LSB][ASIOSTInt24LSB] = &AudioCopyConvertF2I<float, 3>;
		m[ASIOSTFloat32LSB][ASIOSTInt32LSB] = &AudioCopyConvertF2I<float, 4>;
		m[ASIOSTFloat32LSB][ASIOSTFloat64LSB] = &AudioCopyConvertF2F<float, double>;

		m[ASIOSTFloat64LSB][ASIOSTInt16LSB] = &AudioCopyConvertF2I<double, 2>;
		m[ASIOSTFloat64LSB][ASIOSTInt24LSB] = &AudioCopyConvertF2I<double, 3>;
		m[ASIOSTFloat64LSB][ASIOSTInt32LSB] = &AudioCopyConvertF2I<double, 4>;
		m[ASIOSTFloat64LSB][ASIOSTFloat32LSB] = &AudioCopyConvertF2F<double, float>;
		return m;
	}();
	return matrix;
}
