#include "stdafx.h"
#include <limits>
#include <type_traits>
#include <cmath>
#include <emmintrin.h>

#include "AudioProcessing.h"

// ASIO Int32LSB16/18/20/24 carries right-aligned signed PCM in four
// bytes. Read every integer format into a full-scale signed 32-bit word.
template<unsigned Bytes, unsigned Bits = Bytes * 8>
struct Pcm
{
    static constexpr unsigned bytes = Bytes;
    static constexpr unsigned bits = Bits;
    static constexpr unsigned padding = Bytes * 8 - Bits;

    static int32_t Read(const BYTE* data)
    {
        uint32_t value = 0;
        memcpy(reinterpret_cast<BYTE*>(&value) + 4 - bytes, data, bytes);
        return int32_t(value << padding);
    }
};

template<typename T>
static T ReadFloat(const BYTE* data)
{
    T value;
    memcpy(&value, data, sizeof(value));
    return value;
}

// Round half steps away from zero. Only the positive endpoint can overflow.
static inline int32_t RoundPcm(int32_t sample, unsigned bits)
{
    if (bits == 32) return sample;
    const unsigned shift = 32 - bits;
    const int64_t half = (int64_t(1) << shift) / 2;
    const int64_t limit = (int64_t(1) << (bits - 1)) - 1;
    return int32_t((std::min)(limit, (sample + half - (sample < 0)) >> shift));
}

static inline int32_t FloatToPcm(double sample, double scale)
{
    if (!std::isfinite(sample)) return 0;
    const double rounded = std::round(std::clamp(sample, -1., 1.) * scale);
    return int32_t((std::min)(scale - 1, rounded));
}

template<unsigned bytesPerSample>
static void CopyPcm(const BYTE* inData, const WORD inStride, BYTE* outData, const WORD outStride, DWORD numSamples)
{
	if (inStride == bytesPerSample && outStride == bytesPerSample)
	{
		memmove(outData, inData, (size_t)numSamples * bytesPerSample);
		return;
	}
	for (DWORD i = 0; i < numSamples; ++i, inData += inStride, outData += outStride)
		memcpy(outData, inData, bytesPerSample);
}

template<typename Src, typename Dst>
static void AudioCopyConvert(const BYTE* inData, WORD inStride, BYTE* outData, WORD outStride, DWORD numSamples)
{
    for (DWORD i = 0; i < numSamples; ++i, inData += inStride, outData += outStride)
    {
        int32_t sample = Src::Read(inData);
        if constexpr (Src::bits > Dst::bits)
            sample = RoundPcm(sample, Dst::bits);
        else
            sample >>= 32 - Dst::bits;
        memcpy(outData, &sample, Dst::bytes);
    }
}

static inline void StorePcm16(BYTE* out, __m128 x)
{
    const auto v = _mm_mul_ps(_mm_min_ps(_mm_max_ps(x, _mm_set1_ps(-1)), _mm_set1_ps(1)), _mm_set1_ps(32768));
    const auto whole = _mm_cvttps_epi32(v);
    const auto frac = _mm_sub_ps(v, _mm_cvtepi32_ps(whole));
    const auto pcm = _mm_add_epi32(whole, _mm_cvttps_epi32(_mm_add_ps(frac, frac)));
    _mm_storel_epi64((__m128i*)out, _mm_packs_epi32(pcm, pcm));
}

// Contiguous mono capture. Preserve all 32 input bits at unity, including
// samples one integer step either side of a PCM16 rounding boundary.
void AudioProcessing::CapturePcm16(const BYTE* src, BYTE* dst, DWORD frames, float gain)
{
    if (gain == 1.f) {
        for (; frames >= 4; frames -= 4, src += 16, dst += 8) {
            const auto x = _mm_loadu_si128((const __m128i*)src);
            const auto low = _mm_and_si128(x, _mm_set1_epi32(65535));
            const auto tie = _mm_sub_epi32(_mm_set1_epi32(32767), _mm_srai_epi32(x, 31));
            const auto pcm = _mm_sub_epi32(_mm_srai_epi32(x, 16), _mm_cmpgt_epi32(low, tie));
            _mm_storel_epi64((__m128i*)dst, _mm_packs_epi32(pcm, pcm));
        }
        return AudioCopyConvert<Pcm<4>, Pcm<2>>(src, 4, dst, 2, frames);
    }
    const auto volume = _mm_set1_ps(gain);
    for (; frames >= 4; frames -= 4, src += 16, dst += 8) {
        const auto x = _mm_cvtepi32_ps(_mm_loadu_si128((const __m128i*)src));
        StorePcm16(dst, _mm_mul_ps(_mm_mul_ps(x, _mm_set1_ps(0x1p-31f)), volume));
    }
    for (; frames; --frames, src += 4, dst += 2) {
        const float f = float(Pcm<4>::Read(src)) * 0x1p-31f * gain;
        const int16_t sample = int16_t(FloatToPcm(f, 32768.));
        memcpy(dst, &sample, 2);
    }
}

template<typename TFloatType, typename Dst>
static void AudioCopyConvertF2I(const BYTE* inData, const WORD inStride, BYTE* outData, const WORD outStride, DWORD numSamples)
{
    if constexpr (std::is_same_v<TFloatType,float> && Dst::bytes==2) {
        if (inStride==4 && outStride==2) {
            for (; numSamples>=4; numSamples-=4,inData+=16,outData+=8) {
                const auto bits=_mm_loadu_si128((const __m128i*)inData);
                const auto finite=_mm_cmpgt_epi32(_mm_set1_epi32(0x7f800000),_mm_and_si128(bits,_mm_set1_epi32(0x7fffffff)));
                const auto x=_mm_castsi128_ps(_mm_and_si128(bits,finite));
                StorePcm16(outData, x);
            }
        }
    }
    constexpr double scale = double(1u << (Dst::bits - 1));
    for (DWORD i = 0; i < numSamples; ++i, inData += inStride, outData += outStride)
    {
        const int32_t pcm = FloatToPcm(ReadFloat<TFloatType>(inData), scale);
        memcpy(outData, &pcm, Dst::bytes);
    }
}

template<typename Src, typename TFloatType>
static void AudioCopyConvertI2F(const BYTE* inData, WORD inStride, BYTE* outData, WORD outStride, DWORD numSamples)
{
    constexpr unsigned inSampleSize = Src::bytes;
    if constexpr (std::is_same_v<TFloatType,float>) {
        if (inStride==inSampleSize && outStride==4) {
            const auto scale32=_mm_set1_ps(1.f/2147483648.f);
            if constexpr (inSampleSize==2) {
                for (;numSamples>=8;numSamples-=8,inData+=16,outData+=32) {
                    const auto x=_mm_loadu_si128(reinterpret_cast<const __m128i*>(inData));
                    _mm_storeu_ps((float*)outData,_mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_setzero_si128(),x)),scale32));
                    _mm_storeu_ps((float*)outData+4,_mm_mul_ps(_mm_cvtepi32_ps(_mm_unpackhi_epi16(_mm_setzero_si128(),x)),scale32));
                }
            }
            for (;numSamples>=4;numSamples-=4,inData+=4*inSampleSize,outData+=16) {
                __m128i x;
                if constexpr (inSampleSize==2)
                    x=_mm_unpacklo_epi16(_mm_setzero_si128(),_mm_loadl_epi64((const __m128i*)inData));
                else if constexpr (inSampleSize==4)
                    x=_mm_slli_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(inData)), Src::padding);
                else
                    x=_mm_setr_epi32(Pcm<3>::Read(inData),Pcm<3>::Read(inData+3),
                                     Pcm<3>::Read(inData+6),Pcm<3>::Read(inData+9));
                _mm_storeu_ps((float*)outData,_mm_mul_ps(_mm_cvtepi32_ps(x),scale32));
            }
        }
    }
    for (DWORD i = 0; i < numSamples; ++i, inData += inStride, outData += outStride)
    {
        const auto value = TFloatType(Src::Read(inData) * (1.0 / 2147483648.0));
        memcpy(outData, &value, sizeof(value));
    }
}

void AudioProcessing::CopyFinite(float* dst, const float* src, DWORD samples)
{
    const auto absMask = _mm_set1_epi32(0x7fffffff);
    const auto inf = _mm_set1_epi32(0x7f800000);
    for (; samples >= 4; samples -= 4, src += 4, dst += 4) {
        const auto bits = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
        const auto valid = _mm_cmpgt_epi32(inf, _mm_and_si128(bits, absMask));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_and_si128(bits, valid));
    }
    for (DWORD i = 0; i < samples; ++i)
    {
        float sample;
        memcpy(&sample, src + i, sizeof(sample));
        if (!std::isfinite(sample)) sample = 0.f;
        memcpy(dst + i, &sample, sizeof(sample));
    }
}

template<typename TInFloatType, typename TOutFloatType>
static void AudioCopyConvertF2F(const BYTE* inData, const WORD inStride, BYTE* outData, const WORD outStride, DWORD numSamples)
{
    if constexpr (std::is_same_v<TInFloatType,float> && std::is_same_v<TOutFloatType,float>) {
        if (inStride == 4 && outStride == 4)
            return AudioProcessing::CopyFinite((float*)outData, (const float*)inData, numSamples);
    }
	for (DWORD i = 0; i < numSamples; ++i)
	{
        const auto sample = ReadFloat<TInFloatType>(inData);
        constexpr auto limit = (std::numeric_limits<TOutFloatType>::max)();
        const auto converted = std::abs(sample) <= limit ? TOutFloatType(sample) : TOutFloatType(0);
        memcpy(outData, &converted, sizeof(converted));
		inData += inStride;
		outData += outStride;
	}
}

template<typename Src, typename Dst>
static constexpr AudioProcessing::Converter SelectConverter()
{
    if constexpr (std::is_floating_point_v<Src> && std::is_floating_point_v<Dst>)
        return AudioCopyConvertF2F<Src, Dst>;
    else if constexpr (std::is_floating_point_v<Src>)
        return AudioCopyConvertF2I<Src, Dst>;
    else if constexpr (std::is_floating_point_v<Dst>)
        return AudioCopyConvertI2F<Src, Dst>;
    else if constexpr (std::is_same_v<Src, Dst>)
        return CopyPcm<Src::bytes>;
    else
        return AudioCopyConvert<Src, Dst>;
}

// Quantize directly at the destination precision. Passing through a full
// container first could round twice near half-step boundaries.
template<typename Src>
static void WriteValidPcm(const BYTE* src, WORD inStride, DWORD count,
                          BYTE* dst, WORD outStride, WORD bytes, WORD valid)
{
    const unsigned shift = bytes * 8 - valid;
    for (DWORD i = 0; i < count; ++i, src += inStride, dst += outStride)
    {
        int32_t sample;
        if constexpr (std::is_floating_point_v<Src>)
            sample = FloatToPcm(ReadFloat<Src>(src), double(1u << (valid - 1)));
        else
            sample = RoundPcm(Src::Read(src), valid);

        const uint32_t aligned = uint32_t(sample) << shift;
        if (bytes == 4) memcpy(dst, &aligned, 4);
        else if (bytes == 3) memcpy(dst, &aligned, 3);
        else memcpy(dst, &aligned, 2);
    }
}

// Build only supported rows and columns, in ASIO enum order without gaps.
template<typename... Formats>
struct ConversionTable
{
    template<typename Src>
    static constexpr auto Row() { return std::array{SelectConverter<Src, Formats>()...}; }

    static constexpr auto matrix = std::array{Row<Formats>()...};
    static constexpr auto validPcm = std::array{&WriteValidPcm<Formats>...};
};

using Converters = ConversionTable<Pcm<2>, Pcm<3>, Pcm<4>, float, double,
                                   Pcm<4,16>, Pcm<4,18>, Pcm<4,20>, Pcm<4,24>>;

static int FormatIndex(ASIOSampleType type)
{
    if (type >= ASIOSTInt16LSB && type <= ASIOSTFloat64LSB) return type - ASIOSTInt16LSB;
    if (type >= ASIOSTInt32LSB16 && type <= ASIOSTInt32LSB24) return 5 + type - ASIOSTInt32LSB16;
    return -1;
}

AudioProcessing::Converter AudioProcessing::GetConverter(ASIOSampleType src, ASIOSampleType dst)
{
    const int from = FormatIndex(src), to = FormatIndex(dst);
    return from >= 0 && to >= 0 ? Converters::matrix[from][to] : nullptr;
}

void AudioProcessing::CopyToValidPcm(const BYTE* src, ASIOSampleType srcType, WORD inStride, DWORD count,
                                     BYTE* dst, WORD outStride, WORD outBytes, WORD validBits)
{
    const int from = FormatIndex(srcType);
    if (from < 0 || !src || !dst || inStride < GetAsioSampleTypeNumBytes(srcType) ||
        outBytes < 2 || outBytes > 4 || outStride < outBytes || !validBits || validBits > outBytes * 8)
        return;
    Converters::validPcm[from](src, inStride, count, dst, outStride, outBytes, validBits);
}

bool AudioProcessing::CopyConvertFormat(const BYTE* inData, ASIOSampleType inSampleType, const WORD inStride, DWORD numFrames, BYTE* outData, ASIOSampleType outSampleType, const WORD outStride)
{
	const WORD inSampleSize = GetAsioSampleTypeNumBytes(inSampleType);
	const WORD outSampleSize = GetAsioSampleTypeNumBytes(outSampleType);

	if (!inData || !outData || (unsigned)inSampleType >= ASIOSTLastEntry ||
		(unsigned)outSampleType >= ASIOSTLastEntry || inSampleSize == 0 || outSampleSize == 0 ||
		inStride < inSampleSize || outStride < outSampleSize)
		return false;

	const auto convert = GetConverter(inSampleType, outSampleType);
	if (!convert) return false;
	convert(inData, inStride, outData, outStride, numFrames);
	return true;
}

// The first half of the destination contains converted mono samples.
// Expand backwards so no write can overwrite a sample still to be read.
template<unsigned bytes>
static void ExpandMonoInPlace(BYTE* data, DWORD frames)
{
    if constexpr (bytes == 4) {
        while (frames >= 4) {
            frames -= 4;
            const auto x = _mm_loadu_si128((const __m128i*)(data + 4 * frames));
            auto* out = (__m128i*)(data + 8 * frames);
            _mm_storeu_si128(out, _mm_unpacklo_epi32(x, x));
            _mm_storeu_si128(out + 1, _mm_unpackhi_epi32(x, x));
        }
    }
    while (frames) {
        --frames;
        BYTE* dst = data + 2 * bytes * frames;
        if (frames) memcpy(dst, data + bytes * frames, bytes);
        memcpy(dst + bytes, dst, bytes);
    }
}

void AudioProcessing::ExpandMono(BYTE* data, WORD sampleBytes, DWORD frames)
{
    switch (sampleBytes) {
    case 2: return ExpandMonoInPlace<2>(data, frames);
    case 3: return ExpandMonoInPlace<3>(data, frames);
    case 4: return ExpandMonoInPlace<4>(data, frames);
    case 8: return ExpandMonoInPlace<8>(data, frames);
    }
}

void AudioProcessing::ToFloatStereo(const BYTE* src, ASIOSampleType type, WORD channels, DWORD frames, float* dst)
{
    const WORD bytes = GetAsioSampleTypeNumBytes(type);
    if (!frames) return;
    if (channels == 2)
        CopyConvertFormat(src, type, bytes, frames * 2, (BYTE*)dst, ASIOSTFloat32LSB, sizeof(float));
    else
    {
        CopyConvertFormat(src, type, bytes, frames, (BYTE*)dst, ASIOSTFloat32LSB, sizeof(float));
        ExpandMonoInPlace<sizeof(float)>((BYTE*)dst, frames);
    }
}

template<unsigned channels>
static void Scale(float* data, DWORD frames, float target, float& previous)
{
    if (!frames) return;
    if (!std::isfinite(target)) target = 0.f;
    if (previous >= 0 && previous != target)
    {
        const float delta = (target - previous) / frames;
        for (DWORD i = 0; i < frames; ++i)
        {
            const float gain = previous + delta * (i + 1);
            data[channels*i] *= gain;
            if constexpr (channels == 2) data[channels*i+1] *= gain;
        }
        previous = target;
        return;
    }
    previous = target;
    if (target == 1.f) return;
    const auto gain = _mm_set1_ps(target);
    DWORD samples = frames * channels;
    for (; samples >= 4; samples -= 4, data += 4)
        _mm_storeu_ps(data, _mm_mul_ps(_mm_loadu_ps(data), gain));
    for (DWORD j = 0; j < samples; ++j) data[j] *= target;
}

// Gain transitions last one millisecond across block boundaries.
void AudioProcessing::Ramp(float* data, DWORD frames, float target, float& previous,
                           unsigned& remaining, unsigned rate, bool mono)
{
    if (!std::isfinite(target)) target = 0;
    const auto scale = mono ? Scale<1> : Scale<2>;
    if (previous < 0 || previous == target) {
        remaining = 0;
        scale(data, frames, target, previous);
        return;
    }
    if (!remaining) remaining = (std::max)(1u, rate / 1000);
    const unsigned n = (std::min)(unsigned(frames), remaining);
    const float end = n == remaining ? target : previous + (target - previous) * n / remaining;
    scale(data, n, end, previous);
    remaining -= n;
    if (frames > n) scale(data + (mono ? n : 2*n), frames - n, target, previous);
}
