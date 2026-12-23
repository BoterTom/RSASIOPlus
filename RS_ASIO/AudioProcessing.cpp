#include "stdafx.h"
#include <limits>
#include <cmath>
#include <emmintrin.h>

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
		if constexpr (inSampleSize>outSampleSize) {
            constexpr unsigned shift=32-8*outSampleSize;
            constexpr int32_t hi=(1<<(8*outSampleSize-1))-1;
            // Nearest, with half steps away from zero. Widen before adding bias.
            const int64_t v=int64_t(sample)+(1<<(shift-1))-(sample<0);
            const int32_t rounded=(std::min)(hi,int32_t(v>>shift));
            memcpy(outData,&rounded,outSampleSize);
        } else WriteAudioSampleInt<outSampleSize>(sample, outData);
		inData += inStride;
		outData += outStride;
	}
}

template<typename TFloatType, unsigned outSampleSize>
static void AudioCopyConvertF2I(const BYTE* inData, const WORD inStride, BYTE* outData, const WORD outStride, DWORD numSamples)
{
    if constexpr (std::is_same_v<TFloatType,float> && outSampleSize==2) {
        if (inStride==4 && outStride==2) {
            for (; numSamples>=4; numSamples-=4,inData+=16,outData+=8) {
                const auto bits=_mm_loadu_si128((const __m128i*)inData);
                const auto finite=_mm_cmpgt_epi32(_mm_set1_epi32(0x7f800000),_mm_and_si128(bits,_mm_set1_epi32(0x7fffffff)));
                const auto x=_mm_castsi128_ps(_mm_and_si128(bits,finite));
                const auto v=_mm_mul_ps(_mm_min_ps(_mm_max_ps(x,_mm_set1_ps(-1)),_mm_set1_ps(1)),_mm_set1_ps(32768));
                const auto whole=_mm_cvttps_epi32(v);
                const auto frac=_mm_sub_ps(v,_mm_cvtepi32_ps(whole));
                const auto inc=_mm_castps_si128(_mm_cmpge_ps(frac,_mm_set1_ps(.5f)));
                const auto dec=_mm_castps_si128(_mm_cmple_ps(frac,_mm_set1_ps(-.5f)));
                const auto pcm=_mm_add_epi32(whole,_mm_sub_epi32(dec,inc));
                _mm_storel_epi64((__m128i*)outData,_mm_packs_epi32(pcm,pcm));
            }
        }
    }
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
static void AudioCopyConvertI2F(const BYTE* inData, const WORD inStride, BYTE* outData, const WORD outStride, DWORD numSamples)
{
	using TSampleType = typename std::conditional<inSampleSize == 2,
		std::int16_t,
		std::int32_t>::type;

    if constexpr (std::is_same_v<TFloatType,float> && inSampleSize<=3) {
        if (inStride==inSampleSize && outStride==4) {
            const auto scale32=_mm_set1_ps(1.f/2147483648.f);
            for (;numSamples>=4;numSamples-=4,inData+=4*inSampleSize,outData+=16) {
                __m128i x;
                if constexpr (inSampleSize==2)
                    x=_mm_unpacklo_epi16(_mm_setzero_si128(),_mm_loadl_epi64((const __m128i*)inData));
                else
                    x=_mm_setr_epi32(ReadAudioSampleInt<3,int32_t>(inData),ReadAudioSampleInt<3,int32_t>(inData+3),
                                     ReadAudioSampleInt<3,int32_t>(inData+6),ReadAudioSampleInt<3,int32_t>(inData+9));
                _mm_storeu_ps((float*)outData,_mm_mul_ps(_mm_cvtepi32_ps(x),scale32));
            }
        }
    }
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
		const TOutFloatType converted = (TOutFloatType)sample;
		*(TOutFloatType*)outData = std::isfinite(converted) ? converted : 0;
		inData += inStride;
		outData += outStride;
	}
}

template<unsigned size>
static void CopyPcm(const BYTE* in,WORD si,BYTE* out,WORD so,DWORD n)
{
    AudioBlit(in,si,out,so,size,n);
}

AudioProcessing::Converter AudioProcessing::GetConverter(ASIOSampleType src,ASIOSampleType dst)
{
    if (unsigned(src)>=ASIOSTLastEntry || unsigned(dst)>=ASIOSTLastEntry) return nullptr;
    if (src!=dst) return GetFuncConvertMatrix()[src][dst];
    switch (src) {
    case ASIOSTFloat32LSB: return AudioCopyConvertF2F<float,float>;
    case ASIOSTFloat64LSB: return AudioCopyConvertF2F<double,double>;
    case ASIOSTInt16LSB: return CopyPcm<2>;
    case ASIOSTInt24LSB: return CopyPcm<3>;
    case ASIOSTInt32LSB: return CopyPcm<4>;
    default: return nullptr;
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

	if (inSampleType == outSampleType && inSampleType != ASIOSTFloat32LSB && inSampleType != ASIOSTFloat64LSB)
		return AudioBlit(inData, inStride, outData, outStride, inSampleSize, numFrames);
	if (inSampleType == outSampleType)
	{
		if (inSampleType == ASIOSTFloat32LSB)
		{
			if (inStride == 4 && outStride == 4)
			{
				const auto absMask = _mm_set1_epi32(0x7fffffff);
				const auto inf = _mm_set1_epi32(0x7f800000);
				for (; numFrames >= 4; numFrames -= 4, inData += 16, outData += 16)
				{
					const auto bits = _mm_loadu_si128((const __m128i*)inData);
					const auto valid = _mm_cmpgt_epi32(inf, _mm_and_si128(bits, absMask));
					_mm_storeu_si128((__m128i*)outData, _mm_and_si128(bits, valid));
				}
			}
			AudioCopyConvertF2F<float,float>(inData,inStride,outData,outStride,numFrames);
		}
		else AudioCopyConvertF2F<double,double>(inData,inStride,outData,outStride,numFrames);
		return true;
	}
	const auto convert = GetFuncConvertMatrix()[inSampleType][outSampleType];
	if (!convert) return false;
	convert(inData, inStride, outData, outStride, numFrames);
	return true;
}

void AudioProcessing::ToFloatStereo(const BYTE* src, ASIOSampleType type, WORD channels, DWORD frames, float* dst)
{
    const WORD bytes = GetAsioSampleTypeNumBytes(type);
    if (type == ASIOSTInt16LSB && channels == 2)
    {
        const __m128 scale = _mm_set1_ps(1.f / 2147483648.f);
        for (; frames >= 4; frames -= 4, src += 16, dst += 8)
        {
            const auto x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
            _mm_storeu_ps(dst, _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_setzero_si128(), x)), scale));
            _mm_storeu_ps(dst+4, _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpackhi_epi16(_mm_setzero_si128(), x)), scale));
        }
    }
    if (!frames) return;
    if (channels == 2)
        CopyConvertFormat(src, type, bytes, frames * 2, (BYTE*)dst, ASIOSTFloat32LSB, sizeof(float));
    else
    {
        CopyConvertFormat(src, type, bytes, frames, (BYTE*)dst, ASIOSTFloat32LSB, 2*sizeof(float));
        for (DWORD i = 0; i < frames; ++i) dst[2*i+1] = dst[2*i];
    }
}

void AudioProcessing::RoundValidBits(BYTE* data,unsigned count,unsigned bytes,unsigned valid)
{
    const unsigned shift=bytes*8-valid;
    const int64_t half=int64_t(1)<<(shift-1);
    const int64_t limit=(int64_t(1)<<(valid-1))-1;
    for (unsigned i=0;i<count;++i,data+=bytes) {
        int32_t sample=0;
        memcpy((BYTE*)&sample+4-bytes,data,bytes);
        sample >>= 32-bytes*8;
        const auto value=(std::min)(limit,(sample+half-(sample<0))>>shift);
        const uint32_t result=uint32_t(value)<<shift;
        memcpy(data,&result,bytes);
    }
}

// Gain transitions last one millisecond across block boundaries.
void AudioProcessing::Ramp(float* data,DWORD frames,float target,float& previous,unsigned& remaining,unsigned rate)
{
    if (!std::isfinite(target)) target=0;
    if (previous<0 || previous==target) {
        remaining=0;
        ScaleStereo(data,frames,target,previous);
        return;
    }
    if (!remaining) remaining=(std::max)(1u,rate/1000);
    const unsigned n=(std::min)(unsigned(frames),remaining);
    const float end=n==remaining ? target : previous+(target-previous)*n/remaining;
    ScaleStereo(data,n,end,previous);
    remaining-=n;
    if (frames>n) ScaleStereo(data+2*n,frames-n,target,previous);
}

void AudioProcessing::ScaleStereo(float* data, DWORD frames, float target, float& previous)
{
    if (!frames) return;
    if (!std::isfinite(target)) target = 0.f;
    if (previous >= 0 && previous != target)
    {
        const float delta = (target - previous) / frames;
        for (DWORD i = 0; i < frames; ++i)
        {
            const float gain = previous + delta * (i + 1);
            data[2*i] *= gain;
            data[2*i+1] *= gain;
        }
        previous = target;
        return;
    }
    previous = target;
    if (target == 1.f) return;
    const auto gain = _mm_set1_ps(target);
    for (; frames >= 2; frames -= 2, data += 4)
        _mm_storeu_ps(data, _mm_mul_ps(_mm_loadu_ps(data), gain));
    if (frames) { data[0] *= target; data[1] *= target; }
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
