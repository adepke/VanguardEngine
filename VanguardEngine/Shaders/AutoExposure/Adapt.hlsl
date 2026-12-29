// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "AutoExposure/Common.hlsli"

struct BindData
{
	uint exposureBuffer;
	uint histogramBuffer;
	uint sampleCount;  // Without any samples, manual exposure is used instead.
	float manualExposure;
	uint jump;  // Ignores the previous frame.
	float deltaTime;  // Seconds.
	float speedBright;
	float speedDark;
	float adaptation;
	float compensation;
	float minLuminance;
};

ConstantBuffer<BindData> bindData : register(b0);

static const float middleGray = 0.18f;
static const float maxLuminance = 4.f;

// Average that a manual exposure of 10 puts at middle gray.
static const float referenceLuminance = log2(middleGray / 10.f);

// Middle gray on average is darker than most scenes should be, since tone mappers darken it too.
static const float brightness = 0.8f;

// Average log luminance, without the darkest and brightest 10%. This ignores the sun, small lights and fireflies.
float MeterHistogram()
{
	RWStructuredBuffer<uint> histogram = ResourceDescriptorHeap[bindData.histogramBuffer];

	uint total = 0;
	for (uint i = 0; i < exposureHistogramBins; ++i)
		total += histogram[i];

	const float lower = total * 0.1f;
	const float upper = total * 0.9f;

	uint accumulated = 0;
	float sum = 0.f;
	float weight = 0.f;
	for (uint j = 0; j < exposureHistogramBins; ++j)
	{
		const float begin = accumulated;
		accumulated += histogram[j];
		const float included = max(min(float(accumulated), upper) - max(begin, lower), 0.f);
		const float luminance = lerp(exposureHistogramMin, exposureHistogramMax, (j + 0.5f) / exposureHistogramBins);
		sum += luminance * included;
		weight += included;
	}

	// A few pixels in a black image shouldn't decide the exposure on their own.
	const float blackWeight = 0.01f;
	const float counted = total / (exposureSampleWeight * bindData.sampleCount);
	const float average = weight > 0.f ? sum / weight : bindData.minLuminance;
	const float result = (average * counted + bindData.minLuminance * blackWeight) / (counted + blackWeight);

	return clamp(result, bindData.minLuminance, maxLuminance);
}

[RootSignature(RS)]
[numthreads(1, 1, 1)]
void Main()
{
	RWStructuredBuffer<ExposureData> exposureBuffer = ResourceDescriptorHeap[bindData.exposureBuffer];

	ExposureData data;
	data.exposure = bindData.manualExposure;
	data.multiplier = 1.f;
	data.averageLuminance = referenceLuminance;
	data.padding = 0.f;

	if (bindData.sampleCount > 0)
	{
		const float target = MeterHistogram();
		const float previous = exposureBuffer[0].averageLuminance;

		// Written so that NaN is also invalid.
		const bool previousValid = previous >= exposureHistogramMin && previous <= exposureHistogramMax;

		data.averageLuminance = target;
		if (!bindData.jump && previousValid)
		{
			const float speed = target > previous ? bindData.speedBright : bindData.speedDark;
			data.averageLuminance = lerp(target, previous, exp(-bindData.deltaTime * speed));
		}

		data.exposure = middleGray * exp2(-data.averageLuminance);
		data.multiplier = exp2((1.f - bindData.adaptation) * (data.averageLuminance - referenceLuminance) + brightness + bindData.compensation);
	}

	exposureBuffer[0] = data;
}
