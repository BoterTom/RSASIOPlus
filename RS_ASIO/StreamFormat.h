#pragma once
// Final endpoint quantization. Keep floating point and digital silence lossless.
namespace
{
	static uint32_t NextRandom(uint32_t& state)
	{
		// xorshift32; deterministic, allocation-free and used only on the WASAPI worker.
		state ^= state << 13;
		state ^= state >> 17;
		state ^= state << 5;
		return state;
	}

	static double TpdfDither(uint32_t& state)
	{
		const double a = (double)(NextRandom(state) >> 8) / 16777216.0;
		const double b = (double)(NextRandom(state) >> 8) / 16777216.0;
		return a - b;
	}

	static void WriteSample(BYTE* destination, float input, bool isFloat,
		WORD containerBitsPerSample, WORD validBitsPerSample,
		uint32_t& ditherState)
	{
		double sample = (double)input;
		if (!std::isfinite(sample))
		{
			sample = 0.0;
		}

		// Float endpoints retain headroom above +/-1.0. Integer PCM cannot, so
		// saturation is applied only at that boundary.
		if (isFloat)
		{
			if (containerBitsPerSample == 32)
			{
				const float value = (float)sample;
				memcpy(destination, &value, sizeof(value));
			}
			else
			{
				memcpy(destination, &sample, sizeof(sample));
			}
			return;
		}

		sample = (std::max)(-1.0, (std::min)(1.0, sample));
		const double dither = sample == 0.0 || validBitsPerSample > 24 ? 0.0 : TpdfDither(ditherState);

		const int64_t negativeLimit = -(int64_t)(1ULL << (validBitsPerSample - 1));
		const int64_t positiveLimit = (int64_t)((1ULL << (validBitsPerSample - 1)) - 1);
		const double scale = (double)(-negativeLimit);
		const int64_t quantized = (int64_t)std::floor(sample * scale + dither + 0.5);
		const int64_t value = (std::max)(negativeLimit, (std::min)(positiveLimit, quantized));
		const unsigned alignment = containerBitsPerSample - validBitsPerSample;

		if (containerBitsPerSample == 8)
		{
			const uint64_t unsignedValue = (uint64_t)(value - negativeLimit) << alignment;
			destination[0] = (BYTE)unsignedValue;
			return;
		}

		const int64_t encoded = value * (int64_t)(1ULL << alignment);
		const uint64_t bits = (uint64_t)encoded;
		for (WORD byte = 0; byte < containerBitsPerSample / 8; ++byte)
			destination[byte] = (BYTE)(bits >> (byte * 8));
	}

}
