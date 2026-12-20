#include "SampleApp.h"

// imgui
#include <imgui.h>
#include <backends/imgui_impl_win32.h>
#include <backends/imgui_impl_dx12.h>

// stl
#include <sstream>

// DirectX libraries
#include <DirectXMath.h>
#include <CommonStates.h>
#include <DirectXHelpers.h>
#include <d3dx12.h>

// Pix
#include <pix3.h>

// nvapi
#include "nvapi.h"
#pragma comment(lib, "nvapi64.lib")

// Framework
#include "FileUtil.h"
#include "Logger.h"
#include "Mesh.h"
#include "Material.h"
#include "InlineUtil.h"
#include "RootSignature.h"
#include "RenderModel.h"
#include "ResMesh.h"

using namespace DirectX::SimpleMath;

enum class COLOR_SPACE : int
{
	BT709,
	BT2100_PQ,
};

enum class TONE_MAP : int
{
	NONE = 0,
	REINHARD,
	GRAN_TURISMO,
	KHRONOS_PBR_NEUTRAL,
};

enum class DEBUG_VIEW_MODE : int
{
	NONE = 0,
	DEPTH,
	BASECOLOR,
	NORMAL,
	METALLIC_ROUGHNESS,
	EMISSIVE,
	VELOCITY,
	SSAO_FULL_RES,
	SSAO_HALF_RES,
	SSGI,
	DEBUG_VIEW_TYPE_NONE,
	TRIANGLE_INDEX,
	MESHLET_INDEX,
	MESHLET_AABB,
	TEXCOORD,
};

namespace
{
	static constexpr float CAMERA_FOV_Y_DEGREE = 37.5f;
	static constexpr float CAMERA_NEAR = 0.1f;
	// SceneDepthにReverseZを使っているのでカメラFarは決める必要がない

	static constexpr Vector3 CAMERA_START_POSITION = Vector3(5.0f, 1.0f, 0.0f);
	static constexpr Vector3 CAMERA_START_TARGET = Vector3(0.0f, 1.0f, 0.0f);

	// Directional Lightには位置はないが、この2つの位置から方向を指定する
	static constexpr Vector3 DIRECTIONAL_LIGHT_START_POSITION = Vector3(1.0f, 10.0f, 1.0f);
	static constexpr Vector3 DIRECTIONAL_LIGHT_START_TARGET = Vector3(0.0f, 0.0f, 0.0f);
	
	//0.5357 degreeが太陽の直径角度。これを半分にしてcosを取る。
	const float SUN_LIGHT_DISC_COS_HALF_APEX_ANGLE = cos(0.5f * 0.5357f * DirectX::XM_PI / 180.0f);

	static constexpr uint32_t DIRECTIONAL_LIGHT_SHADOW_MAP_SIZE = 2048; // TODO:ModelViewerを参考にした
	static constexpr uint32_t SPOT_LIGHT_SHADOW_MAP_SIZE = 512; // TODO:ModelViewerを参考にした

	static constexpr uint32_t SKY_TRANSMITTANCE_LUT_WIDTH = 256; // UEを参考にした
	static constexpr uint32_t SKY_TRANSMITTANCE_LUT_HEIGHT = 64; // UEを参考にした
	static constexpr uint32_t SKY_MULTI_SCATTERING_LUT_WIDTH = 32; // UEを参考にした
	static constexpr uint32_t SKY_MULTI_SCATTERING_LUT_HEIGHT = 32; // UEを参考にした
	static constexpr uint32_t SKY_VIEW_LUT_WIDTH = 192; // UEを参考にした
	static constexpr uint32_t SKY_VIEW_LUT_HEIGHT = 104; // UEを参考にした
	static constexpr float PLANET_BOTTOM_RADIUS_KM = 6360.0f;
	static constexpr float PLANET_TOP_RADIUS_KM = 6420.0f;
	static constexpr float M_TO_KM = 0.001f;

	static constexpr uint32_t CLOUD_MAIN_DOWN_SAMPLE_FACTOR = 2; // UEを参考にした
	static constexpr uint32_t CLOUD_TRACE_DOWN_SAMPLE_FACTOR = 2; // UEを参考にした
	static constexpr float HALF_MAX = 65504; // halfの表現できる最大値

	static constexpr uint32_t HCB_MAX_NUM_OUTPUT_MIP = 5; // UEを参考にした
	static constexpr uint32_t HZB_MAX_NUM_OUTPUT_MIP = 4; // UEを参考にした

	static constexpr uint32_t VOLUMETRIC_FOG_GRID_PIXEL_SIZE = 8; // UEを参考にした
	static constexpr uint32_t VOLUMETRIC_FOG_GRID_SIZE_Z = 128; // UEを参考にした
	static constexpr float VOLUMETRIC_FOG_FROXEL_NEAR = CAMERA_NEAR; // とりあえずCameraのNearと同じ値に
	static constexpr float VOLUMETRIC_FOG_FROXEL_FAR = 100.0f;

	static constexpr uint32_t TEMPORAL_AA_SAMPLES = 8; // UEを参考にした
	static constexpr uint32_t TEMPORAL_AA_NUM_PLUS_SAMPLE = 5; // UEを参考にした
	static constexpr uint32_t TEMPORAL_AA_NUM_PLUS_VECTOR4 = (TEMPORAL_AA_NUM_PLUS_SAMPLE + 3) / 4; // 切り上げ

	static constexpr float TEMPORAL_AA_NEIGHBORHOOD_SAMPLE_OFFSETS[TEMPORAL_AA_NUM_PLUS_SAMPLE][2] =
	{
		{0, -1}, // top
		{-1, 0}, // left
		{0, 0}, // center
		{1, 0}, // right
		{0, 1}, // bottom
	};

	// シェーダ側のマクロ定数と同じ値である必要がある
	// 定数バッファ内配列のfloat4へのパッキングルールがあるので4の倍数である必要がある
	static constexpr uint32_t GAUSSIAN_FILTER_SAMPLES = 32;

	// カメラのフラスタムカリングにかからないようnear以上far以下になるように注意が必要
	static constexpr float SKY_BOX_HALF_EXTENT = 50.0f;

	struct alignas(256) CbMesh
	{
		Matrix World;
	};

	struct alignas(256) CbShadowTransform
	{
		Matrix WorldToDirLightShadowMap;
		Matrix WorldToSpotLight1ShadowMap;
		Matrix WorldToSpotLight2ShadowMap;
		Matrix WorldToSpotLight3ShadowMap;
	};

	struct alignas(256) CbDirectionalLight
	{
		Vector3 LightColor; // Intensityも含む
		float Padding1[1];
		Vector3 LightForward;
		float Padding2[1];
		Vector2 ShadowMapSize; // x is pixel size, y is texel size on UV.
		float Padding3[2];
	};

	struct alignas(256) CbPointLight
	{
		Vector3 LightPosition;
		float LightInvSqrRadius;
		Vector3 LightColor;
		float LightIntensity;
	};

	struct alignas(256) CbSpotLight
	{
		Vector3 LightPosition;
		float LightInvSqrRadius;
		Vector3 LightColor;
		float LightIntensity;
		Vector3 LightForward;
		float LightAngleScale;
		float LightAngleOffset;
		int LightType;
		Vector2 ShadowMapSize; // x is pixel size, y is texel size on UV.
	};

	struct alignas(256) CbSkyAtmosphere
	{
		int TransmittanceLUT_Width;
		int TransmittanceLUT_Height;
		int MultiScatteringLUT_Width;
		int MultiScatteringLUT_Height;
		int ViewLUT_Width;
		int ViewLUT_Height;
		float BottomRadiusKm;
		float TopRadiusKm;
		Matrix SkyViewLutReferential;
		Vector3 AtmosphereLightDirection;
		float Padding[1];
		Vector3 AtmosphereLightIlluminanceOuterSpace;
		float Padding2[1];
	};

	//TODO: CbCameraを利用して削除できる
	struct alignas(256) CbVolumetricCloud
	{
		int Width;
		int Height;
		float Padding[2];
	};

	struct alignas(256) CbCamera
	{
		Matrix ViewProj;
		Vector3 CameraPosition;
		// TODO: 新規にCBを作りたくないので間借り。デバッグ系変数が増えたら新規CBを作る。
		unsigned int DebugViewType;
		Matrix ViewMatrix;
		Matrix InvProjMatrix;
		Matrix InvViewProjMatrix;
		unsigned int Width;
		unsigned int Height;
		float Near;
		float Padding[1];
		Matrix ProjMatrix;
		Matrix ClipToPrevClip;
	};

	struct alignas(256) CbMaterial
	{
		Vector3 BaseColorFactor;
		float MetallicFactor;
		float RoughnessFactor;
		Vector3 EmissiveFactor;
		float AlphaCutoff;
		int bExistEmissiveTex;
		int bExistAOTex;
		// GBuffer用のPSOに割り振るIDだが一般にMaterialIDという用語なのでそうしている
		unsigned int MaterialID;
	};

	struct alignas(256) CbCulling
	{
		unsigned int bEnableFrustumCulling;
		unsigned int bEnableOcclusionCulling;
		unsigned int bEnableBackFaceCulling;
		float Padding[1];
	};

	struct alignas(256) CbHZB
	{
		int DstMip0Width;
		int DstMip0Height;
		float HeightScale;
		int NumOutputMip;
	};

	struct alignas(256) CbObjectVelocity
	{
		Matrix CurWVPWithJitter;
		Matrix CurWVPNoJitter;
		Matrix PrevWVPNoJitter;
	};

	//TODO: CbCameraを利用して削除できる
	struct alignas(256) CbCameraVelocity
	{
		Matrix ClipToPrevClip;
	};

	//TODO: CbCameraを利用して削除できる
	struct alignas(256) CbSSAOSetup
	{
		int Width;
		int Height;
		float Near;
		float Padding[1];
	};

	//TODO: CbCameraを併用すればメンバ変数を減らせる
	struct alignas(256) CbSSAO
	{
		Matrix ViewMatrix;
		Matrix InvProjMatrix;
		int Width;
		int Height;
		Vector2 RandomationSize;
		Vector2 TemporalOffset;
		float Near;
		float InvTanHalfFov;
		int bHalfRes;
		float Contrast;
		float Intensity;
		float Padding[1];
	};

	//TODO: CbCameraを併用すればメンバ変数を減らせる
	struct alignas(256) CbSSGI
	{
		Matrix ProjMatrix;
		Matrix VRotPMatrix;
		Matrix InvVRotPMatrix;
		float Near;
		int Width;
		int Height;
		int FrameSampleIndex;
		float Intensity;
		float Padding[3];
	};

	//TODO: CbCameraを利用して削除できる
	struct alignas(256) CbSSGI_Denoise
	{
		int Width;
		int Height;
		float Padding[2];
	};

	//TODO: CbCameraを併用すればメンバ変数を減らせる
	struct alignas(256) CbSSR
	{
		Matrix ProjMatrix;
		Matrix VRotPMatrix;
		Matrix InvVRotPMatrix;
		float Near;
		int Width;
		int Height;
		int FrameSampleIndex;
		float Intensity;
		int bDebugViewSSR;
		float Padding[2];
	};

	struct alignas(256) CbVolumetricFog
	{
		Matrix InvVRotPMatrix;
		Matrix ClipToPrevClip;
		int GridSizeX;
		int GridSizeY;
		int GridSizeZ;
		float Near;
		float Far;
		Vector3 FrameJitterOffsetValue;
		float DirectionalLightScatteringIntensity;
		float SpotLightScatteringIntensity;
		float Padding[2];
	};

	//TODO: CbCameraを併用すればメンバ変数を減らせる
	struct alignas(256) CbTemporalAA
	{
		Vector4 PlusWeights[TEMPORAL_AA_NUM_PLUS_VECTOR4];
		int Width;
		int Height;
		int bEnableTemporalAA;
		float Padding;
	};

	//TODO: CbCameraを併用すればメンバ変数を減らせる
	struct alignas(256) CbMotionBlur
	{
		int Width;
		int Height;
		float Scale;
		float Padding[1];
	};

	struct alignas(256) CbTonemap
	{
		int Type;
		int ColorSpace;
		float BaseLuminance;
		float MaxLuminance;
		float BloomIntensity;
		float Padding[3];
	};

	//TODO: CbCameraを併用すればメンバ変数を減らせる
	struct alignas(256) CbFXAA
	{
		int Width;
		int Height;
		int bEnableFXAA;
		int bEnableFXAAHighQuality;
	};

	struct alignas(256) CbDownsample
	{
		int SrcWidth;
		int SrcHeight;
		float Padding[2];
	};

	struct alignas(256) CbFilter
	{
		Vector4 SampleOffsets[GAUSSIAN_FILTER_SAMPLES / 2];
		Vector4 SampleWeights[GAUSSIAN_FILTER_SAMPLES]; // RGBAそれぞれでウェイトをもてるようにしている
		int NumSample;
		int bEnableAdditveTexture;
		float Padding[2]; // TODO:GAUSSIAN_FILTER_SAMPLESが4の倍数なのを前提としている
	};

	struct alignas(256) CbSampleTexture
	{
		int bOnlyRedChannel;
		float Contrast;
		float Scale;
		float Bias;
	};

	struct alignas(256) CbIBL
	{
		float TextureSize;
		float MipCount;
		float LightIntensity;
		float Padding0;
	};

	uint32_t DivideAndRoundUp(uint32_t dividend, uint32_t divisor)
	{
		return (dividend + divisor - 1) / divisor;
	}

	size_t AlignTo(size_t value, size_t alignment)
	{
		// (value + (alignment - 1)) / alignment * alignment;
		return (value + (alignment - 1)) & ~(alignment - 1);
	}

	UINT16 inline GetChromaticityCoord(double value)
	{
		return UINT16(value * 50000);
	}

	// https://shikihuiku.github.io/post/projection_matrix/
	// Matrix::CreatePerspectiveFieldOfView()を参考にしている
	Matrix CreatePerspectiveFieldOfViewInfinityFarReverseZ(float fovAngleY, float aspectRatio, float nearZ)
	{
		assert(nearZ > 0.f);
		assert(!DirectX::XMScalarNearEqual(fovAngleY, 0.0f, 0.00001f * 2.0f));
		assert(!DirectX::XMScalarNearEqual(aspectRatio, 0.0f, 0.00001f));

		// TODO:Matrix::CreatePerspectiveFieldOfView()と違いIntrinsics未対応
		float    SinFov;
		float    CosFov;
		DirectX::XMScalarSinCos(&SinFov, &CosFov, 0.5f * fovAngleY);

		float Height = CosFov / SinFov;
		float Width = Height / aspectRatio;

		Matrix mat;
		mat.m[0][0] = Width;
		mat.m[0][1] = 0.0f;
		mat.m[0][2] = 0.0f;
		mat.m[0][3] = 0.0f;

		mat.m[1][0] = 0.0f;
		mat.m[1][1] = Height;
		mat.m[1][2] = 0.0f;
		mat.m[1][3] = 0.0f;

		mat.m[2][0] = 0.0f;
		mat.m[2][1] = 0.0f;
		mat.m[2][2] = 0.0f;
		mat.m[2][3] = -1.0f;

		mat.m[3][0] = 0.0f;
		mat.m[3][1] = 0.0f;
		mat.m[3][2] = nearZ;
		mat.m[3][3] = 0.0f;

		return mat;
	}

	CbPointLight ComputePointLight(const Vector3& pos, float radius, const Vector3& color, float intensity)
	{
		CbPointLight result;
		result.LightPosition = pos;
		result.LightInvSqrRadius = 1.0f / (radius * radius);
		result.LightColor = color;
		result.LightIntensity = intensity;
		return result;
	}

	CbSpotLight ComputeSpotLight
	(
		int lightType,
		const Vector3& dir,
		const Vector3& pos,
		float radius,
		const Vector3& color,
		float intensity,
		float innerAngle,
		float outerAngle,
		uint32_t shadowMapSize
	)
	{
		float cosInnerAngle = cosf(innerAngle);
		float cosOuterAngle = cosf(outerAngle);

		CbSpotLight result;
		result.LightPosition = pos;
		result.LightInvSqrRadius = 1.0f / (radius * radius);
		result.LightColor = color;
		result.LightIntensity = intensity;
		Vector3 normalizedDir = dir;
		normalizedDir.Normalize();
		result.LightForward = normalizedDir;
		// 0除算が発生しないよう、cosInnerとcosOuterの差は下限を0.001に設定しておく
		result.LightAngleScale = 1.0f / DirectX::XMMax(0.001f, (cosInnerAngle - cosOuterAngle));
		result.LightAngleOffset = -cosOuterAngle * result.LightAngleScale;
		result.ShadowMapSize = Vector2((float)shadowMapSize, 1.0f / shadowMapSize);
		result.LightType = lightType;
		return result;
	}

	Matrix ComputeSpotLightViewProj
	(
		const Vector3& dir,
		const Vector3& pos,
		float radius,
		float outerAngle
	)
	{
		Vector3 normalizedDir = dir;
		normalizedDir.Normalize();
		const Matrix& spotLightShadowView = Matrix::CreateLookAt(pos, pos + normalizedDir * radius, Vector3::UnitY);
		const Matrix& spotLightShadowProj = Matrix::CreatePerspectiveFieldOfView(outerAngle * 2.0f, 1.0f, radius * 0.05f, radius * 1.0f); // パラメータはModelViewerを参考にした
		return spotLightShadowView * spotLightShadowProj; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
	}

	//TODO: UEはより最適化された実装だが、ここでは可読性を重視する
	uint32_t RoundDownToPowerOfTwo(uint32_t value)
	{
		assert(value > 0);

		// 1の値になっている最大の桁。一番右は0とするので1の場合は0。
		uint32_t maxDigit = 0;

		for (; value > 1; value >>= 1)
		{
			maxDigit++;
		}

		assert(maxDigit < 32);
		return 1 << maxDigit;
	}

	// @param x assumed to be in this range: -1..1
	// @return 0..255
	uint8_t Quantize8SignedByte(float x)
	{
		// -1..1 -> 0..1
		float y = x * 0.5f + 0.5f;

		uint32_t ret = (uint32_t)(y * 255.0f + 0.5f);
		return (uint8_t)ret;
	}

	// [ Halton 1964, "Radical-inverse quasi-random point sequence" ]
	float Halton(uint32_t index, uint32_t base)
	{
		float result = 0.0f;
		float invBase = 1.0f / float(base);
		float fraction = invBase;

		while (index > 0)
		{
			result += float(index % base) * fraction;
			index /= base;
			fraction *= invBase;
		}

		return result;
	}

	Vector3 VolumetricFogTemporalRandom(uint32_t frameNumber)
	{
		return Vector3(Halton(frameNumber & 1023, 2), Halton(frameNumber & 1023, 3), Halton(frameNumber & 1023, 5));
	}

	// Refered UE's SceneVisibility.cpp
	void CalculateTemporalJitterPixels(uint32_t temporalAASampleIndex, float& sampleX, float& sampleY)
	{
		float u1 = Halton(temporalAASampleIndex + 1, 2);
		float u2 = Halton(temporalAASampleIndex + 1, 3);

		// Generates samples in normal distribution
		// exp( x^2 / Sigma^2 )

		// Scale distribution to set non-unit variance
		// Variance = Sigma^2
		float sigma = 0.47f;

		// Window to [-0.5, 0.5] output
		// Without windowing we could generate samples far away on the infinite tails.
		float outWindow = 0.5f;
		float inWindow = expf(-0.5f * sqrt(outWindow * sigma));

		// Box-Muller transform
		float theta = 2.0f * DirectX::XM_PI * u2;
		float r = sigma * sqrt(-2.0f * log((1.0f - u1) * inWindow + u1));

		sampleX = r * cos(theta);
		sampleY = r * sin(theta);
	}

	uint32_t Compute1DGaussianFilterKernel(uint32_t kernelRadius, float outOffsets[GAUSSIAN_FILTER_SAMPLES], float outWeights[GAUSSIAN_FILTER_SAMPLES])
	{
		int32_t clampedKernelRadius = kernelRadius;
		if (clampedKernelRadius > GAUSSIAN_FILTER_SAMPLES - 1)
		{
			clampedKernelRadius = GAUSSIAN_FILTER_SAMPLES - 1;
		}

		const float CLIP_SCALE_BY_KERNEL_RADIUS_WINDOW = -16.7f;

		uint32_t sampleCount = 0;
		float weightSum = 0.0f;
		for (int32_t i = -clampedKernelRadius; i <= clampedKernelRadius; i += 2)
		{
			float dx = fabsf((float)i);
			float invSigma = 1.0f / clampedKernelRadius;
			float gaussian = expf(CLIP_SCALE_BY_KERNEL_RADIUS_WINDOW * dx * dx * invSigma * invSigma);

			outOffsets[sampleCount] = i * 0.5f; // ループが2ずつインクリメントしているので
			outWeights[sampleCount] = gaussian;
			weightSum += gaussian;

			sampleCount++;
		}

		for (uint32_t i = 0; i < sampleCount; i++)
		{
			outWeights[i] /= weightSum;
		}

		return sampleCount;
	}

	// UEのSkyAtmosphereRendering.cppのGetOuterSpaceIlluminance()を参考にした
	Vector3 GetSunLightOuterSpaceIlluminance(const float intensity, const Vector3& color)
	{
		return intensity * color;
	}

	// UEのSkyAtmosphereRendering.cppのGetSunLightDiscLuminance()を参考にした
	Vector3 GetSunLightDiscLuminance(const float intensity, const Vector3& color)
	{
		// Solid angle from aperture https://en.wikipedia.org/wiki/Solid_angle 
		float sunSolidAngle = 2.0f * DirectX::XM_PI * (1.0f - SUN_LIGHT_DISC_COS_HALF_APEX_ANGLE);
		// TODO:なぜ逆数でOKなのか不明
		return GetSunLightOuterSpaceIlluminance(intensity, color) / sunSolidAngle; // approximation
	}

	// UEのSkyAtmosphereRendering.cppのGetTransmittanceAtGroundLevel()を参考にした
	Vector3 GetTransmittanceAtGroundLevel(const Vector3& cameraPos, const Vector3& sunDirection)
	{
		// The following code is from SkyXxxx.hlsl and has been converted to lambda functions. 
		// It compute transmittance from the origin towards a sun direction. 

		const auto& RayIntersectSphere = [&](const Vector3& rayOrigin, const Vector3& rayDirection, const Vector3& sphereOrigin, float sphereRadius)
		{
			const Vector3& localPosition = rayOrigin - sphereOrigin;
			float localPositionSqr = localPosition.Dot(localPosition);

			Vector3 quadraticCoef;
			quadraticCoef.x = rayDirection.Dot(rayDirection);
			quadraticCoef.y = 2 * rayDirection.Dot(localPosition);
			quadraticCoef.z = localPositionSqr - sphereRadius * sphereRadius;

			float discriminant = quadraticCoef.y * quadraticCoef.y - 4 * quadraticCoef.x * quadraticCoef.z;
			// 初期値が-1というのは問題がある気がするが、使う側で気を付ける
			Vector2 intersections = Vector2(-1, -1);

			// Only continue if the ray intersects the sphere
			if (discriminant >= 0)
			{
				float sqrtDiscriminant = sqrt(discriminant);
				intersections = (Vector2(-quadraticCoef.y) + Vector2(-1, 1) * sqrtDiscriminant) / (2 * quadraticCoef.x);
			}

			return intersections;
		};

		const auto& RaySphereIntersectNearest = [&](const Vector3& rayOrigin, const Vector3& rayDir, const Vector3& sphereCenter, float sphereRadius)
		{
			Vector2 sol = RayIntersectSphere(rayOrigin, rayDir, sphereCenter, sphereRadius);
			float sol0 = sol.x;
			float sol1 = sol.y;
			if (sol0 < 0.0f && sol1 < 0.0f)
			{
				return -1.0f;
			}
			if (sol0 < 0.0f)
			{
				return DirectX::XMMax(0.0f, sol1);
			}
			else if (sol1 < 0.0f)
			{
				return DirectX::XMMax(0.0f, sol0);
			}
			return DirectX::XMMax(0.0f, DirectX::XMMin(sol0, sol1));
		};

		// SkyCommon.hlsliで同じ定義をしているのに注意
		static const float EARTH_RAYLEIGH_SCALE_HEIGHT = 8.0f; // referenced UE.
		static const float EARTH_MIE_SCALE_HEIGHT = 1.2f; // referenced UE.
		static const float RAYLEIGH_DENSITY_EXP_SCALE = -1.0f / EARTH_RAYLEIGH_SCALE_HEIGHT; // referenced UE.
		static const float MIE_DENSITY_EXP_SCALE = -1.0f / EARTH_MIE_SCALE_HEIGHT; // referenced UE.

		static const Vector3& MIE_SCATTERING = Vector3::One; // TODO:sRGB
		static const float MIE_SCATTERING_SCALE = 0.003996f;
		static const Vector3& MIE_ABSORPTION = Vector3::One; // TODO:sRGB
		static const float MIE_ABSORPTION_SCALE = 0.000444f;
		static const Vector3& MIE_EXTINCTION = MIE_SCATTERING * MIE_SCATTERING_SCALE + MIE_ABSORPTION * MIE_ABSORPTION_SCALE;

		// Float to a u8 rgb + float length can lose some precision but it is better UI wise.
		static const Vector3& RAYLEIGH_SCATTERING = Vector3(0.005802f, 0.013558f, 0.033100f); // TODO:sRGB

		static const Vector3& OZON_ABSORPTION = Vector3(0.000650f, 0.001881f, 0.000085f); // TODO:sRGB
		static const float OZON_TIP_ALTITUDE = 25.0f;
		static const float OZON_TIP_VALUE = 1.0f;
		static const float OZON_WIDTH = 15.0f;
		static const float ABSORPTION_DENSITY0_LAYER_WIDTH = OZON_TIP_ALTITUDE;
		static const float ABSORPTION_DENSITY0_LINEAR_TERM = OZON_TIP_VALUE / OZON_WIDTH;
		static const float ABSORPTION_DENSITY0_CONSTANT_TERM = OZON_TIP_VALUE - OZON_TIP_ALTITUDE * ABSORPTION_DENSITY0_LINEAR_TERM;
		static const float ABSORPTION_DENSITY1_LINEAR_TERM = -ABSORPTION_DENSITY0_LINEAR_TERM;
		static const float ABSORPTION_DENSITY1_CONSTANT_TERM = OZON_TIP_VALUE - OZON_TIP_ALTITUDE * ABSORPTION_DENSITY1_LINEAR_TERM;

		const auto& OpticalDepth = [&](const Vector3& rayOrigin, const Vector3& rayDirection)
		{
			float tMax = RaySphereIntersectNearest(rayOrigin, rayDirection, Vector3::Zero, PLANET_TOP_RADIUS_KM);

			Vector3 opticalDepthRGB = Vector3::Zero;
			if (tMax > 0)
			{
				const float sampleCount = 15;
				const float sampleStep = 1 / sampleCount;
				const float sampleLength = sampleStep * tMax;

				for (float sampleT = 0; sampleT < 1; sampleT += sampleStep)
				{
					const Vector3& pos = rayOrigin + rayDirection * (tMax * sampleT);
					const float viewHeight = pos.Length() - PLANET_BOTTOM_RADIUS_KM;

					const float densityMie = DirectX::XMMax(0.0f, expf(MIE_DENSITY_EXP_SCALE * viewHeight));
					const float densityRay = DirectX::XMMax(0.0f, expf(RAYLEIGH_DENSITY_EXP_SCALE * viewHeight));
					const float densityOzo = DirectX::XMMax(DirectX::XMMin(viewHeight < ABSORPTION_DENSITY0_LAYER_WIDTH ? ABSORPTION_DENSITY0_LINEAR_TERM * viewHeight + ABSORPTION_DENSITY0_CONSTANT_TERM : ABSORPTION_DENSITY1_LINEAR_TERM * viewHeight + ABSORPTION_DENSITY1_CONSTANT_TERM, 1.0f), 0.0f);

					const Vector3& sampleExtinction = densityMie * MIE_EXTINCTION + densityRay * RAYLEIGH_SCATTERING + densityOzo * OZON_ABSORPTION;
					opticalDepthRGB += sampleLength * sampleExtinction;
				}
			}

			return opticalDepthRGB;
		};

		const Vector3& worldPos = Vector3(0, cameraPos.y * M_TO_KM + PLANET_BOTTOM_RADIUS_KM, 0);
		const Vector3& worldDir = sunDirection; // 太陽の光線方向でなくカメラから太陽の方向
		const Vector3& opticalepthRGB = OpticalDepth(worldPos, worldDir);
		return Vector3(expf(-opticalepthRGB.x), expf(-opticalepthRGB.y), expf(-opticalepthRGB.z));
	}
}

SampleApp::SampleApp(int argc, wchar_t** argv, uint32_t width, uint32_t height)
: App(width, height, DXGI_FORMAT_R10G10B10A2_UNORM)
, m_drawSponza(true)
, m_useMeshlet(false)
, m_ToneMapType(TONE_MAP::GRAN_TURISMO)
, m_ColorSpace(COLOR_SPACE::BT709)
, m_BaseLuminance(100.0f)
, m_MaxLuminance(100.0f)
, m_PrevCursorX(0)
, m_PrevCursorY(0)
, m_RotateAngle(0.0f)
, m_DirLightShadowMapViewport({})
, m_DirLightShadowMapScissor({})
, m_SpotLightShadowMapViewport({})
, m_SpotLightShadowMapScissor({})
, m_FrameNumber(0)
, m_TemporalAASampleIndex(0)
, m_PrevWorldForMovable(Matrix::Identity)
, m_PrevViewProjNoJitter(Matrix::Identity)
, m_PrevViewProjNoJitterForVolumetricFog(Matrix::Identity)
, m_debugViewMode(DEBUG_VIEW_MODE::NONE)
, m_enableFrustumCulling(true)
, m_enableOcclusionCulling(true)
, m_enableBackFaceCulling(true)
, m_freezeCulling(false)
, m_directionalLightIntensity(10.0f)
, m_pointLightIntensity(100.0f)
, m_spotLightIntensity(1000.0f)
, m_enableVelocity(true)
, m_SSAO_Contrast(1.0f)
, m_SSAO_Intensity(0.5f)
, m_SSGI_Intensity(0.0f)
, m_debugViewContrast(1.0f)
, m_SSR_Intensity(1.0f)
, m_debugViewSSR(false)
, m_BloomIntensity(1.0f)
, m_motionBlurScale(1.0f)
, m_moveFlowerVase(false)
, m_directionalLightVolumetricFogScatteringIntensity(1.0f)
, m_spotLightVolumetricFogScatteringIntensity(10000.0f)
, m_enableTemporalAA(true)
, m_enableFXAA(false)
, m_enableFXAA_HighQuality(true)
, m_isLightManipulateMode(false)
{
	for (int a = 0; a < argc; a++)
	{
		if (_wcsicmp(argv[a], L"--debuglayer") == 0)
		{
			m_enableDebugLayer = true;
		}
		if (_wcsicmp(argv[a], L"--gpuvalidation") == 0)
		{
			m_enableGpuBaseValidation = true;
		}
		if (_wcsicmp(argv[a], L"--ibl") == 0)
		{
			m_drawSponza = false;
		}
		else if (_wcsicmp(argv[a], L"--meshlet") == 0)
		{
			m_useMeshlet = true;
		}
		else if (_wcsicmp(argv[a], L"--metis") == 0)
		{
			m_useMetis = true;
		}
		else if (_wcsicmp(argv[a], L"--swrasterizer") == 0)
		{
			m_useSWRasterizer = true;
			m_useMeshlet = true;
		}
		else if (_wcsicmp(argv[a], L"--pathtracing") == 0)
		{
			m_usePathTracing = true;
			m_useMeshlet = true;
		}
		else if (_wcsicmp(argv[a], L"--nvclas") == 0)
		{
			m_useNvCLAS = true;
			m_usePathTracing = true;
			m_useMeshlet = true;
		}
		else if (_wcsicmp(argv[a], L"--dxrclas") == 0)
		{
			m_useDxrCLAS = true;
			m_usePathTracing = true;
			m_useMeshlet = true;
		}
	}
}

SampleApp::~SampleApp()
{
}

bool SampleApp::OnInit(HWND hWnd)
{
	m_CameraManipulator.Reset(CAMERA_START_POSITION, CAMERA_START_TARGET);
	m_DirLightManipulator.Reset(DIRECTIONAL_LIGHT_START_POSITION, DIRECTIONAL_LIGHT_START_TARGET);

	m_ShaderCompiler.Init();

	if (ShouldUseNvAPI())
	{
		NvAPI_Status status = NVAPI_OK;
		NvAPI_ShortString szError = {0};
		status = NvAPI_Initialize();
		if (status != NVAPI_OK)
		{
			NvAPI_GetErrorMessage(status, szError);
			ELOG("Error : NvAPI_Initialize() Failed. status = %d, error message = %s", status, szError);
			return false;
		}

		status = NvAPI_D3D12_EnableRaytracingValidation(m_pDevice.Get(), NVAPI_D3D12_RAYTRACING_VALIDATION_FLAG_NONE);
		if (status != NVAPI_OK)
		{
			NvAPI_GetErrorMessage(status, szError);
			ELOG("Error : NvAPI_Initialize() Failed. status = %d, error message = %s", status, szError);
			return false;
		}

		void* unregisterHandle = nullptr;
		status = NvAPI_D3D12_RegisterRaytracingValidationMessageCallback
		(
			m_pDevice.Get(),
			[](void* pUserData, NVAPI_D3D12_RAYTRACING_VALIDATION_MESSAGE_SEVERITY severity, const char* messageCode, const char* message, const char* messageDetails)
			{
				const char* severityString = "unknown";
				switch (severity)
				{
				case NVAPI_D3D12_RAYTRACING_VALIDATION_MESSAGE_SEVERITY_ERROR:
					severityString = "error";
					break;
				case NVAPI_D3D12_RAYTRACING_VALIDATION_MESSAGE_SEVERITY_WARNING:
					severityString = "warning";
					break;
				}

				ELOG("Ray Tracing Validation message: %s: [%s] %s\n%s", severityString, messageCode, message, messageDetails);
			},
			nullptr,
			&unregisterHandle 
		);
		if (status != NVAPI_OK)
		{
			NvAPI_GetErrorMessage(status, szError);
			ELOG("Error : NvAPI_Initialize() Failed. status = %d, error message = %s", status, szError);
			return false;
		}
	}

	// imgui初期化
	{
		// https://github.com/ocornut/imgui/wiki/Getting-Started#example-if-you-are-using-raw-win32-api--directx12を参考にしている
		IMGUI_CHECKVERSION();
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;     // Enable Keyboard Controls
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;      // Enable Gamepad Controls

		if (!ImGui_ImplWin32_Init(hWnd))
		{
			ELOG("Error : ImGui_ImplWin32_Init() Failed.");
			return false;
		}

		DescriptorHandle* pHandleSRV = m_pPool[POOL_TYPE_RES_GPU_VISIBLE]->AllocHandle();
		if (pHandleSRV == nullptr)
		{
			ELOG("Error : DescriptorPool::AllocHandle() Failed.");
			return false;
		}

		if (!ImGui_ImplDX12_Init(m_pDevice.Get(), 1, m_BackBufferFormat, m_pPool[POOL_TYPE_RES_GPU_VISIBLE]->GetHeap(), pHandleSRV->HandleCPU, pHandleSRV->HandleGPU))
		{
			ELOG("Error : ImGui_ImplDX12_Init() Failed.");
			return false;
		}
	}

	// テクスチャがないがドローコールで必要とされたときのためのダミーテクスチャを用意する
	{
		ID3D12GraphicsCommandList* pCmd = m_CommandList.Reset();

		// normal mapのデフォルトテクスチャとして使えるように(0.5,0.5,1)にする
		// metallic roughness mapはgとbを使うので0.5と1
		// TODO:いずれ種類ごとに別のデフォルトテクスチャが必要になったら対応する
		uint32_t normalBlue = 0x00FF8080;
		if (!m_DummyTexture.InitFromData(m_pDevice.Get(), pCmd, m_pPool[POOL_TYPE_RES_GPU_VISIBLE], 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, &normalBlue))
		{
			ELOG("Error : Texture::Init() Failed.");
			return false;
		}

		pCmd->Close();
		ID3D12CommandList* pLists[] = {pCmd};
		m_pQueue->ExecuteCommandLists(1, pLists);
		m_Fence.Wait(m_pQueue.Get(), INFINITE);
	}

	// モデルをロード
	{
		std::wstring path;
		if (m_drawSponza)
		{
			if (!SearchFilePath(L"res/SponzaKhronos/glTF/Sponza.gltf", path))
			{
				ELOG("Error : File Not Found.");
				return false;
			}
		}
		else
		{
			//if (!SearchFilePath(L"res/MetalRoughSpheres/glTF/MetalRoughSpheres.gltf", path))
			if (!SearchFilePath(L"res/DamagedHelmet/glTF/DamagedHelmet.gltf", path))
			{
				ELOG("Error : File Not Found.");
				return false;
			}
		}

		std::vector<ResMesh> resMesh;
		std::vector<ResMaterial> resMaterial;
		if (!LoadMesh(path.c_str(), m_useMeshlet, m_useMetis, resMesh, resMaterial))
		{
			ELOG("Error : Load Mesh Failed. filepath = %ls", path.c_str());
			return false;
		}

		ID3D12GraphicsCommandList* pCmd = m_CommandList.Reset();

		if (m_useMeshlet)
		{
			if (!m_MeshManager.RegisterModel(path, Matrix::Identity, m_useMetis))
			{
				ELOG("Error : MeshManager::RegisterModel() failed.");
				return false;
			}
		}
		else
		{
			std::vector<Mesh*> pMeshes;
			pMeshes.reserve(resMesh.size());

			for (size_t i = 0; i < resMesh.size(); i++)
			{
				Mesh* mesh = new (std::nothrow) Mesh();
				if (mesh == nullptr)
				{
					ELOG("Error : Out of memory.");
					return false;
				}

				if (!mesh->Init<CbMesh>(m_pDevice.Get(), pCmd, m_pPool[POOL_TYPE_RES_GPU_VISIBLE], resMesh[i]))
				{
					ELOG("Error : Mesh Initialize Failed.");
					delete mesh;
					return false;
				}

				for (uint32_t frameIndex = 0; frameIndex  < FRAME_COUNT; frameIndex++)
				{
					CbMesh* ptr = mesh->MapConstantBuffer<CbMesh>(frameIndex);
					ptr->World = Matrix::Identity;
					mesh->UnmapConstantBuffer(frameIndex);
				}

				pMeshes.push_back(mesh);
			}

			pMeshes.shrink_to_fit();

			//TODO: Velocityのテストとして2番のメッシュをMovableとする
			if (m_drawSponza)
			{
				if (pMeshes.size() > 2)
				{
					pMeshes[2]->SetMobility(Mobility::Movable);
				}
			}

			Model* model = new (std::nothrow) Model();
			if (model == nullptr)
			{
				ELOG("Error : Out of memory.");
				return false;
			}
			model->SetMeshes(pMeshes);

			std::vector<Material*> pMaterials;
			pMaterials.reserve(resMaterial.size());

			for (size_t i = 0; i < resMaterial.size(); i++)
			{
				Material* material = new (std::nothrow) Material();
				if (material == nullptr)
				{
					ELOG("Error : Out of memory.");
					return false;
				}

				if (!material->Init<CbMaterial>(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], &m_DummyTexture))
				{
					ELOG("Error : Material Initialize Failed.");
					delete material;
					return false;
				}

				pMaterials.push_back(material);
			}

			pMaterials.shrink_to_fit();

			// 全マテリアルの全テクスチャでバッチ処理を走らせるために、SetTexture()を
			// Material::Init()の中で行っていない
			DirectX::ResourceUploadBatch batch(m_pDevice.Get());
			batch.Begin();

			const std::wstring& dir = GetDirectoryPath(path.c_str());
			for (size_t i = 0; i < resMaterial.size(); i++)
			{
				Material* pMaterial = pMaterials[i];
				const ResMaterial& resMat = resMaterial[i];

				// ResMaterialにBaseColorMapとDiffuseMapがあったらBaseColorMapを優先して採用する
				if (resMat.BaseColorMap.size() > 0)
				{
					pMaterial->SetTexture(Material::TEXTURE_USAGE_BASE_COLOR, dir + resMat.BaseColorMap, batch);
				}
				else
				{
					pMaterial->SetTexture(Material::TEXTURE_USAGE_BASE_COLOR, dir + resMat.DiffuseMap, batch);
				}
				pMaterial->SetTexture(Material::TEXTURE_USAGE_METALLIC_ROUGHNESS, dir + resMat.MetallicRoughnessMap, batch);
				pMaterial->SetTexture(Material::TEXTURE_USAGE_NORMAL, dir + resMat.NormalMap, batch);
				pMaterial->SetTexture(Material::TEXTURE_USAGE_EMISSIVE, dir + resMat.EmissiveMap, batch);
				pMaterial->SetTexture(Material::TEXTURE_USAGE_AMBIENT_OCCLUSION, dir + resMat.AmbientOcclusionMap, batch);

				pMaterial->SetDoubleSided(resMat.DoubleSided);

				CbMaterial cbMat = {};
				cbMat.BaseColorFactor = resMat.BaseColor;
				cbMat.MetallicFactor = resMat.MetallicFactor;
				cbMat.RoughnessFactor = resMat.RoughnessFactor;
				cbMat.EmissiveFactor = resMat.EmissiveFactor;
				cbMat.AlphaCutoff = resMat.AlphaCutoff;
				cbMat.bExistEmissiveTex = resMat.EmissiveMap.empty() ? 0 : 1;
				cbMat.bExistAOTex = resMat.AmbientOcclusionMap.empty() ? 0 : 1;
				// 現状、DynamicResourceを考慮するとGBuffer描画には一種類のパイプラインしか使っていない
				cbMat.MaterialID = 0;
				if (!pMaterial->UploadConstantBufferData<CbMaterial>(m_pDevice.Get(), pCmd, cbMat))
				{
					ELOG("Error : Material::UploadConstantBufferData() Failed.");
					return false;
				}
			}

			std::future<void> future = batch.End(m_pQueue.Get());
			future.wait();

			model->SetMaterials(pMaterials);

			m_pModels.push_back(model);
		}

		pCmd->Close();

		ID3D12CommandList* pLists[] = {pCmd};
		m_pQueue->ExecuteCommandLists(1, pLists);

		// Wait command queue finishing.
		m_Fence.Wait(m_pQueue.Get(), INFINITE);
	}

	// 2つ目のモデルをロード
	if (m_drawSponza)
	{
		std::wstring path;
		//if (!SearchFilePath(L"res/MetalRoughSpheres/glTF/MetalRoughSpheres.gltf", path))
		if (!SearchFilePath(L"res/DamagedHelmet/glTF/DamagedHelmet.gltf", path))
		{
			ELOG("Error : File Not Found.");
			return false;
		}

		std::vector<ResMesh> resMesh;
		std::vector<ResMaterial> resMaterial;
		if (!LoadMesh(path.c_str(), m_useMeshlet, m_useMetis, resMesh, resMaterial))
		{
			ELOG("Error : Load Mesh Failed. filepath = %ls", path.c_str());
			return false;
		}

		//const Matrix& worldMat = Matrix::CreateScale(0.25f) * Matrix::CreateRotationY(DirectX::XM_PI * 0.5f) * Matrix::CreateTranslation(0, 1.5f, 0.0f);
		const Matrix& worldMat = Matrix::CreateRotationY(DirectX::XM_PI * 0.5f) * Matrix::CreateTranslation(0, 1.0f, 0.0f);

		if (m_useMeshlet)
		{
			if (!m_MeshManager.RegisterModel(path, worldMat, m_useMetis))
			{
				ELOG("Error : MeshManager::RegisterModel() failed.");
				return false;
			}
		}
		else
		{
			ID3D12GraphicsCommandList* pCmd = m_CommandList.Reset();

			std::vector<Mesh*> pMeshes;
			pMeshes.reserve(resMesh.size());

			for (size_t i = 0; i < resMesh.size(); i++)
			{
				Mesh* mesh = new (std::nothrow) Mesh();
				if (mesh == nullptr)
				{
					ELOG("Error : Out of memory.");
					return false;
				}

				if (!mesh->Init<CbMesh>(m_pDevice.Get(), pCmd, m_pPool[POOL_TYPE_RES_GPU_VISIBLE], resMesh[i]))
				{
					ELOG("Error : Mesh Initialize Failed.");
					delete mesh;
					return false;
				}

				for (uint32_t frameIndex = 0; frameIndex  < FRAME_COUNT; frameIndex++)
				{
					CbMesh* ptr = mesh->MapConstantBuffer<CbMesh>(frameIndex);
					ptr->World = worldMat;
					mesh->UnmapConstantBuffer(frameIndex);
				}

				pMeshes.push_back(mesh);
			}

			pMeshes.shrink_to_fit();

			// Wait command queue finishing.
			m_Fence.Wait(m_pQueue.Get(), INFINITE);

			Model* model = new (std::nothrow) Model();
			if (model == nullptr)
			{
				ELOG("Error : Out of memory.");
				return false;
			}
			model->SetMeshes(pMeshes);

			std::vector<Material*> pMaterials;
			pMaterials.reserve(resMaterial.size());

			for (size_t i = 0; i < resMaterial.size(); i++)
			{
				Material* material = new (std::nothrow) Material();
				if (material == nullptr)
				{
					ELOG("Error : Out of memory.");
					return false;
				}

				if (!material->Init<CbMaterial>(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], &m_DummyTexture))
				{
					ELOG("Error : Material::Init() Failed.");
					delete material;
					return false;
				}

				pMaterials.push_back(material);
			}

			pMaterials.shrink_to_fit();

			// 全マテリアルの全テクスチャでバッチ処理を走らせるために、SetTexture()を
			// Material::Init()の中で行っていない
			DirectX::ResourceUploadBatch batch(m_pDevice.Get());
			batch.Begin();

			const std::wstring& dir = GetDirectoryPath(path.c_str());
			for (size_t i = 0; i < resMaterial.size(); i++)
			{
				Material* pMaterial = pMaterials[i];
				const ResMaterial& resMat = resMaterial[i];

				pMaterial->SetTexture(Material::TEXTURE_USAGE_BASE_COLOR, dir + resMat.BaseColorMap, batch);
				pMaterial->SetTexture(Material::TEXTURE_USAGE_METALLIC_ROUGHNESS, dir + resMat.MetallicRoughnessMap, batch);
				pMaterial->SetTexture(Material::TEXTURE_USAGE_NORMAL, dir + resMat.NormalMap, batch);
				pMaterial->SetTexture(Material::TEXTURE_USAGE_EMISSIVE, dir + resMat.EmissiveMap, batch);
				pMaterial->SetTexture(Material::TEXTURE_USAGE_AMBIENT_OCCLUSION, dir + resMat.AmbientOcclusionMap, batch);

				pMaterial->SetDoubleSided(resMat.DoubleSided);

				CbMaterial cbMat = {};
				cbMat.BaseColorFactor = resMat.BaseColor;
				cbMat.MetallicFactor = resMat.MetallicFactor;
				cbMat.RoughnessFactor = resMat.RoughnessFactor;
				cbMat.EmissiveFactor = resMat.EmissiveFactor;
				cbMat.AlphaCutoff = resMat.AlphaCutoff;
				cbMat.bExistEmissiveTex = resMat.EmissiveMap.empty() ? 0 : 1;
				cbMat.bExistAOTex = resMat.AmbientOcclusionMap.empty() ? 0 : 1;
				// 現状、DynamicResourceを考慮するとGBuffer描画には一種類のパイプラインしか使っていない
				cbMat.MaterialID = 0;
				if (!pMaterial->UploadConstantBufferData<CbMaterial>(m_pDevice.Get(), pCmd, cbMat))
				{
					ELOG("Error : Material::UploadConstantBufferData() Failed.");
					return false;
				}
			}

			std::future<void> future = batch.End(m_pQueue.Get());
			future.wait();

			model->SetMaterials(pMaterials);

			m_pModels.push_back(model);

			pCmd->Close();

			ID3D12CommandList* pLists[] = {pCmd};
			m_pQueue->ExecuteCommandLists(1, pLists);

			// Wait command queue finishing.
			m_Fence.Wait(m_pQueue.Get(), INFINITE);
		}
	}

	m_pModels.shrink_to_fit();

	if (m_useMeshlet)
	{
		ID3D12GraphicsCommandList6* pCmd = m_CommandList.Reset();
		ID3D12CommandListRaytracing2* pRTCmdList = m_CommandList.GetRTCommandList();

		if (!m_MeshManager.Update
		(
			m_pDevice.Get(),
			m_pRTDevice.Get(),
			m_pQueue.Get(),
			pCmd,
			pRTCmdList,
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_pPool[POOL_TYPE_RES_CPU_VISIBLE],
			m_DummyTexture,
			m_usePathTracing && !m_useNvCLAS && !m_useDxrCLAS,
			m_useNvCLAS,
			m_useDxrCLAS
		))
		{
			ELOG("Error : MeshManager::Update() failed.");
			return false;
		}

		pCmd->Close();

		ID3D12CommandList* pLists[] = {pCmd};
		m_pQueue->ExecuteCommandLists(1, pLists);

		// Wait command queue finishing.
		m_Fence.Wait(m_pQueue.Get(), INFINITE);
	}

	// カリングフラグ定数バッファの生成
	if (m_useMeshlet)
	{
		if (!m_CullingCB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbCulling), L"CbCulling"))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbCulling* ptr = m_CullingCB.GetPtr<CbCulling>();
		ptr->bEnableFrustumCulling = m_enableFrustumCulling ? 1 : 0;
		ptr->bEnableOcclusionCulling = m_enableOcclusionCulling ? 1 : 0;
		ptr->bEnableBackFaceCulling = m_enableBackFaceCulling ? 1 : 0;
	}

	if (m_drawSponza)
	{
		// ディレクショナルライトバッファの設定
		{
			for (uint32_t i = 0u; i < FRAME_COUNT; i++)
			{
				if (!m_DirectionalLightCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbDirectionalLight), L"CbDirectionalLight"))
				{
					ELOG("Error : ConstantBuffer::Init() Failed.");
					return false;
				}
			}
		}

		// ポイントライトバッファの設定
		{
			for (uint32_t i = 0u; i < NUM_POINT_LIGHTS; i++)
			{
				if (!m_PointLightCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbPointLight), L"CbPointLight"))
				{
					ELOG("Error : ConstantBuffer::Init() Failed.");
					return false;
				}
			}

			// ポイントライトは動かさないないので毎フレームの更新はしない

			CbPointLight* ptr = m_PointLightCB[0].GetPtr<CbPointLight>();
			// 少し黄色っぽい光
			//*ptr = ComputePointLight(Vector3(-4.95f, 1.10f, 1.15f), 5.0f, Vector3(1.0f, 1.0f, 0.5f), 100.0f);
			*ptr = ComputePointLight(Vector3(-4.95f, 1.10f, 1.15f), 20.0f, Vector3(1.0f, 1.0f, 0.5f), m_pointLightIntensity);

			ptr = m_PointLightCB[1].GetPtr<CbPointLight>();
			// 少し黄色っぽい光
			//*ptr = ComputePointLight(Vector3(-4.95f, 1.10f, -1.75f), 5.0f, Vector3(1.0f, 1.0f, 0.5f), 100.0f);
			*ptr = ComputePointLight(Vector3(-4.95f, 1.10f, -1.75f), 20.0f, Vector3(1.0f, 1.0f, 0.5f), m_pointLightIntensity);

			ptr = m_PointLightCB[2].GetPtr<CbPointLight>();
			// 少し黄色っぽい光
			//*ptr = ComputePointLight(Vector3(3.90f, 1.10f, 1.15f), 5.0f, Vector3(1.0f, 1.0f, 0.5f), 100.0f);
			*ptr = ComputePointLight(Vector3(3.90f, 1.10f, 1.15f), 20.0f, Vector3(1.0f, 1.0f, 0.5f), m_pointLightIntensity);

			ptr = m_PointLightCB[3].GetPtr<CbPointLight>();
			// 少し黄色っぽい光
			//*ptr = ComputePointLight(Vector3(3.90f, 1.10f, -1.75f), 5.0f, Vector3(1.0f, 1.0f, 0.5f), 100.0f);
			*ptr = ComputePointLight(Vector3(3.90f, 1.10f, -1.75f), 20.0f, Vector3(1.0f, 1.0f, 0.5f), m_pointLightIntensity);
		}

		// スポットライトバッファの設定
		{
			for (uint32_t i = 0u; i < NUM_SPOT_LIGHTS; i++)
			{
				if (!m_SpotLightCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbSpotLight), L"CbSpotLight"))
				{
					ELOG("Error : ConstantBuffer::Init() Failed.");
					return false;
				}

				if (!m_SpotLightCameraCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbCamera)))
				{
					ELOG("Error : ConstantBuffer::Init() Failed.");
					return false;
				}
			}

			const Vector3& SpotLight1Dir = Vector3(-20.0f, -4.0f, 0.0f);
			const Vector3& SpotLight1Pos = Vector3(0.0f, 4.0f, 0.0f);
			CbSpotLight* ptr = m_SpotLightCB[0].GetPtr<CbSpotLight>();
			// 少し赤っぽい光
			*ptr = ComputeSpotLight(0, SpotLight1Dir, SpotLight1Pos, 20.0f, Vector3(1.0f, 0.5f, 0.5f), m_spotLightIntensity, DirectX::XMConvertToRadians(5.0f), DirectX::XMConvertToRadians(10.0f), SPOT_LIGHT_SHADOW_MAP_SIZE);
			CbCamera* tptr = m_SpotLightCameraCB[0].GetPtr<CbCamera>();
			tptr->ViewProj = ComputeSpotLightViewProj(SpotLight1Dir, SpotLight1Pos, 20.0f, DirectX::XMConvertToRadians(10.0f));

			const Vector3& SpotLight2Dir = Vector3(0.0f, -10.0f, 2.0f);
			const Vector3& SpotLight2Pos = Vector3(0.0f, 10.0f, 0.0f);
			ptr = m_SpotLightCB[1].GetPtr<CbSpotLight>();
			// 少し緑っぽい光
			*ptr = ComputeSpotLight(0, SpotLight2Dir, SpotLight2Pos, 20.0f, Vector3(0.5f, 1.0f, 0.5f), m_spotLightIntensity, DirectX::XMConvertToRadians(5.0f), DirectX::XMConvertToRadians(10.0f), SPOT_LIGHT_SHADOW_MAP_SIZE);

			tptr = m_SpotLightCameraCB[1].GetPtr<CbCamera>();
			tptr->ViewProj = ComputeSpotLightViewProj(SpotLight2Dir, SpotLight2Pos, 20.0f, DirectX::XMConvertToRadians(10.0f));

			const Vector3& SpotLight3Dir = Vector3(20.0f, -4.0f, 0.0f);
			const Vector3& SpotLight3Pos = Vector3(0.0f, 4.0f, 0.0f);
			ptr = m_SpotLightCB[2].GetPtr<CbSpotLight>();
			// 少し青っぽい光
			*ptr = ComputeSpotLight(0, SpotLight3Dir, SpotLight3Pos, 20.0f, Vector3(0.5f, 0.5f, 1.0f), m_spotLightIntensity, DirectX::XMConvertToRadians(5.0f), DirectX::XMConvertToRadians(10.0f), SPOT_LIGHT_SHADOW_MAP_SIZE);

			tptr = m_SpotLightCameraCB[2].GetPtr<CbCamera>();
			tptr->ViewProj = ComputeSpotLightViewProj(SpotLight3Dir, SpotLight3Pos, 20.0f, DirectX::XMConvertToRadians(10.0f));
		}

		// 空の描画用のバッファの設定
		{
			for (uint32_t i = 0u; i < FRAME_COUNT; i++)
			{
				if (!m_SkyAtmosphereCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbSkyAtmosphere)))
				{
					ELOG("Error : ConstantBuffer::Init() Failed.");
					return false;
				}

				CbSkyAtmosphere* ptr = m_SkyAtmosphereCB[i].GetPtr<CbSkyAtmosphere>();
				ptr->TransmittanceLUT_Width = SKY_TRANSMITTANCE_LUT_WIDTH;
				ptr->TransmittanceLUT_Height = SKY_TRANSMITTANCE_LUT_HEIGHT;
				ptr->MultiScatteringLUT_Width = SKY_MULTI_SCATTERING_LUT_WIDTH;
				ptr->MultiScatteringLUT_Height = SKY_MULTI_SCATTERING_LUT_HEIGHT;
				ptr->ViewLUT_Width = SKY_VIEW_LUT_WIDTH;
				ptr->ViewLUT_Height = SKY_VIEW_LUT_HEIGHT;
				ptr->BottomRadiusKm = PLANET_BOTTOM_RADIUS_KM;
				ptr->TopRadiusKm = PLANET_TOP_RADIUS_KM;
				ptr->SkyViewLutReferential = Matrix::Identity;
				ptr->AtmosphereLightDirection = Vector3(0, -1, 0); // TODO: 後から制御可能にする
				ptr->AtmosphereLightIlluminanceOuterSpace = m_directionalLightIntensity * Vector3(1, 1, 1);
			}
		}

		// 雲のレイマーチング用のバッファの設定
		{
			if (!m_VolumetricCloudCB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbVolumetricCloud)))
			{
				ELOG("Error : ConstantBuffer::Init() Failed.");
				return false;
			}

			CbVolumetricCloud* ptr = m_VolumetricCloudCB.GetPtr<CbVolumetricCloud>();
			ptr->Width = m_Width / CLOUD_MAIN_DOWN_SAMPLE_FACTOR / CLOUD_TRACE_DOWN_SAMPLE_FACTOR;
			ptr->Height = m_Height / CLOUD_MAIN_DOWN_SAMPLE_FACTOR / CLOUD_TRACE_DOWN_SAMPLE_FACTOR;
		}
	}

	// カメラバッファの設定
	{
		for (uint32_t i = 0u; i < FRAME_COUNT; i++)
		{
			if (!m_CameraCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbCamera), L"CbCamera"))
			{
				ELOG("Error : ConstantBuffer::Init() Failed.");
				return false;
			}

			constexpr float fovY = DirectX::XMConvertToRadians(CAMERA_FOV_Y_DEGREE);
			float aspect = static_cast<float>(m_Width) / static_cast<float>(m_Height);

			const Matrix& view = m_CameraManipulator.GetView();
			const Matrix& proj = CreatePerspectiveFieldOfViewInfinityFarReverseZ(fovY, aspect, CAMERA_NEAR);

			CbCamera* ptr = m_CameraCB[i].GetPtr<CbCamera>();
			ptr->ViewProj = view * proj; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
			ptr->CameraPosition = m_CameraManipulator.GetPosition();
			ptr->DebugViewType = std::max(0, (static_cast<int>(m_debugViewMode) - static_cast<int>(DEBUG_VIEW_MODE::DEBUG_VIEW_TYPE_NONE)));
			ptr->ViewMatrix = view;
			ptr->InvProjMatrix = proj.Invert();
			ptr->InvViewProjMatrix = ptr->ViewProj.Invert();
			ptr->Width = m_Width;
			ptr->Height = m_Height;
			ptr->Near = CAMERA_NEAR;
			ptr->ProjMatrix = proj;
			ptr->ClipToPrevClip = Matrix::Identity;
		}
	}

	if (m_drawSponza)
	{
		// ディレクショナルライト用デプスターゲットの生成
		{
			if (!m_DirLightShadowMapTarget.Init
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_DSV],
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE], // シャドウマップなのでSRVも作る
				DIRECTIONAL_LIGHT_SHADOW_MAP_SIZE,
				DIRECTIONAL_LIGHT_SHADOW_MAP_SIZE,
				DXGI_FORMAT_D16_UNORM, // TODO:ModelViewerを参考にした
				1.0f,
				0,
				L"DirLightShadowMap"
			))
			{
				ELOG("Error : DepthTarget::Init() Failed.");
				return false;
			}

			{
				m_DirLightShadowMapViewport.TopLeftX = 0;
				m_DirLightShadowMapViewport.TopLeftY = 0;
				m_DirLightShadowMapViewport.Width = static_cast<float>(m_DirLightShadowMapTarget.GetDesc().Width);
				m_DirLightShadowMapViewport.Height = static_cast<float>(m_DirLightShadowMapTarget.GetDesc().Height);
				m_DirLightShadowMapViewport.MinDepth = 0.0f;
				m_DirLightShadowMapViewport.MaxDepth = 1.0f;
			}

			// TODO:ModelViewerだと内部で以下の処理がある
			//// Prevent drawing to the boundary pixels so that we don't have to worry about shadows stretching
			//m_Scissor.left = 1;
			//m_Scissor.top = 1;
			//m_Scissor.right = (LONG)Width - 2;
			//m_Scissor.bottom = (LONG)Height - 2;
			{
				m_DirLightShadowMapScissor.left = 0;
				m_DirLightShadowMapScissor.right = (LONG)m_DirLightShadowMapTarget.GetDesc().Width;
				m_DirLightShadowMapScissor.top = 0;
				m_DirLightShadowMapScissor.bottom = (LONG)m_DirLightShadowMapTarget.GetDesc().Height;
			}
		}

		// スポットライト用デプスターゲットの生成
		{
			for (uint32_t i = 0u; i < NUM_SPOT_LIGHTS; i++)
			{
				if (!m_SpotLightShadowMapTarget[i].Init
				(
					m_pDevice.Get(),
					m_pPool[POOL_TYPE_DSV],
					m_pPool[POOL_TYPE_RES_GPU_VISIBLE], // シャドウマップなのでSRVも作る
					SPOT_LIGHT_SHADOW_MAP_SIZE,
					SPOT_LIGHT_SHADOW_MAP_SIZE,
					DXGI_FORMAT_D16_UNORM, // TODO:ModelViewerを参考にした
					1.0f,
					0,
					L"SpotLightShadowMap"
				))
				{
					ELOG("Error : DepthTarget::Init() Failed.");
					return false;
				}
			}

			{
				m_SpotLightShadowMapViewport.TopLeftX = 0;
				m_SpotLightShadowMapViewport.TopLeftY = 0;
				m_SpotLightShadowMapViewport.Width = static_cast<float>(m_SpotLightShadowMapTarget[0].GetDesc().Width);
				m_SpotLightShadowMapViewport.Height = static_cast<float>(m_SpotLightShadowMapTarget[0].GetDesc().Height);
				m_SpotLightShadowMapViewport.MinDepth = 0.0f;
				m_SpotLightShadowMapViewport.MaxDepth = 1.0f;
			}

			// TODO:ModelViewerだと内部で以下の処理がある
			//// Prevent drawing to the boundary pixels so that we don't have to worry about shadows stretching
			//m_Scissor.left = 1;
			//m_Scissor.top = 1;
			//m_Scissor.right = (LONG)Width - 2;
			//m_Scissor.bottom = (LONG)Height - 2;
			{
				m_SpotLightShadowMapScissor.left = 0;
				m_SpotLightShadowMapScissor.right = (LONG)m_SpotLightShadowMapTarget[0].GetDesc().Width;
				m_SpotLightShadowMapScissor.top = 0;
				m_SpotLightShadowMapScissor.bottom = (LONG)m_SpotLightShadowMapTarget[0].GetDesc().Height;
			}
		}

		// 空の透過率LUT用カラーターゲットの生成
		{
			float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

			if (!m_SkyTransmittanceLUT_Target.InitUnorderedAccessTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				nullptr,
				nullptr, // RTVは作らない。クリアする必要がないので
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				SKY_TRANSMITTANCE_LUT_WIDTH,
				SKY_TRANSMITTANCE_LUT_HEIGHT,
				DXGI_FORMAT_R11G11B10_FLOAT,
				clearColor
			))
			{
				ELOG("Error : ColorTarget::InitUnorderedAccessTarget() Failed.");
				return false;
			}
		}

		// 空の多重散乱LUT用カラーターゲットの生成
		{
			float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

			if (!m_SkyMultiScatteringLUT_Target.InitUnorderedAccessTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				nullptr,
				nullptr, // RTVは作らない。クリアする必要がないので
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				SKY_MULTI_SCATTERING_LUT_WIDTH,
				SKY_MULTI_SCATTERING_LUT_HEIGHT,
				DXGI_FORMAT_R11G11B10_FLOAT,
				clearColor
			))
			{
				ELOG("Error : ColorTarget::InitUnorderedAccessTarget() Failed.");
				return false;
			}
		}

		// 空のLUT用カラーターゲットの生成
		{
			float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

			if (!m_SkyViewLUT_Target.InitUnorderedAccessTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				nullptr,
				nullptr, // RTVは作らない。クリアする必要がないので
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				SKY_VIEW_LUT_WIDTH,
				SKY_VIEW_LUT_HEIGHT,
				DXGI_FORMAT_R11G11B10_FLOAT,
				clearColor
			))
			{
				ELOG("Error : ColorTarget::InitUnorderedAccessTarget() Failed.");
				return false;
			}
		}

		// 雲のレイマーチ用のカラーターゲット3枚の作成
		{
			float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};

			if (!m_CloudTracingTarget.InitUnorderedAccessTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				nullptr,
				nullptr, // RTVは作らない。クリアする必要がないので
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				m_Width / CLOUD_MAIN_DOWN_SAMPLE_FACTOR / CLOUD_TRACE_DOWN_SAMPLE_FACTOR,
				m_Height / CLOUD_MAIN_DOWN_SAMPLE_FACTOR / CLOUD_TRACE_DOWN_SAMPLE_FACTOR,
				DXGI_FORMAT_R16G16B16A16_FLOAT,
				clearColor
			))
			{
				ELOG("Error : ColorTarget::InitUnorderedAccessTarget() Failed.");
				return false;
			}

			if (!m_CloudSecondaryTracingTarget.InitUnorderedAccessTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				nullptr,
				nullptr, // RTVは作らない。クリアする必要がないので
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				m_Width / CLOUD_MAIN_DOWN_SAMPLE_FACTOR / CLOUD_TRACE_DOWN_SAMPLE_FACTOR,
				m_Height / CLOUD_MAIN_DOWN_SAMPLE_FACTOR / CLOUD_TRACE_DOWN_SAMPLE_FACTOR,
				DXGI_FORMAT_R16G16B16A16_FLOAT,
				clearColor
			))
			{
				ELOG("Error : ColorTarget::InitUnorderedAccessTarget() Failed.");
				return false;
			}

			float clearDepth[4] = {HALF_MAX, HALF_MAX, HALF_MAX, HALF_MAX};

			if (!m_CloudTracingDepthTarget.InitUnorderedAccessTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				nullptr,
				nullptr, // RTVは作らない。クリアする必要がないので
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				m_Width / CLOUD_MAIN_DOWN_SAMPLE_FACTOR / CLOUD_TRACE_DOWN_SAMPLE_FACTOR,
				m_Height / CLOUD_MAIN_DOWN_SAMPLE_FACTOR / CLOUD_TRACE_DOWN_SAMPLE_FACTOR,
				DXGI_FORMAT_R16G16B16A16_FLOAT,
				clearDepth
			))
			{
				ELOG("Error : ColorTarget::InitUnorderedAccessTarget() Failed.");
				return false;
			}
		}
	}

	// シーン用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};

		if (!m_SceneColorTarget.InitRenderTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_R10G10B10A2_UNORM,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	// GBuffer用ベースカラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};

		if (!m_GBufferBaseColorTarget.InitUnorderedAccessTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_pPool[POOL_TYPE_RES_CPU_VISIBLE],
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_R10G10B10A2_UNORM,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	// GBuffer用ノーマルターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};

		if (!m_GBufferNormalTarget.InitUnorderedAccessTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_pPool[POOL_TYPE_RES_CPU_VISIBLE],
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_R10G10B10A2_UNORM,
			clearColor
		))
		{
			ELOG("Error : NormalTarget::Init() Failed.");
			return false;
		}
	}

	// GBuffer用メタリックラフネスターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};

		if (!m_GBufferMetallicRoughnessTarget.InitUnorderedAccessTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_pPool[POOL_TYPE_RES_CPU_VISIBLE],
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_R8G8_UNORM,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	// GBuffer用エミッシブターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};

		if (!m_GBufferEmissiveTarget.InitUnorderedAccessTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_pPool[POOL_TYPE_RES_CPU_VISIBLE],
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_R11G11B10_FLOAT,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	// VisibilyBufferの生成
	if (m_useMeshlet)
	{
		// クリアはfloatではR32G32_Uintに対応してないため後で行う
		float clearColor[4] = {0, 0, 0, 0};

		if (!m_VBufferTarget.InitUnorderedAccessTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_pPool[POOL_TYPE_RES_CPU_VISIBLE],
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_R32G32_UINT,
			clearColor,
			1,
			1,
			L"VBuffer"
		))
		{
			ELOG("Error : ColorTarget::InitRenderTarget() Failed.");
			return false;
		}
	}

	// シーン用デプスターゲットの生成
	{
		if (!m_SceneDepthTarget.Init
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_DSV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_D32_FLOAT,
			0.0f, // SceneDepthはReverseZ
			0,
			L"SceneDepth"
		))
		{
			ELOG("Error : DepthTarget::Init() Failed.");
			return false;
		}
	}

	// HCB用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

		// TODO:これらの計算をやっている箇所が複数あり冗長
		uint32_t mip0SizeX = RoundDownToPowerOfTwo(m_Width);
		uint32_t mip0SizeY = RoundDownToPowerOfTwo(m_Height);

		if (!m_HCB_Target.InitUnorderedAccessTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			nullptr,
			nullptr, // RTVは作らない。クリアする必要がないので
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			mip0SizeX,
			mip0SizeY,
			m_SceneColorTarget.GetDesc().Format,
			clearColor,
			HCB_MAX_NUM_OUTPUT_MIP
		))
		{
			ELOG("Error : ColorTarget::InitUnorderedAccessTarget() Failed.");
			return false;
		}
	}

	// HZB用ターゲットの生成と参照用にMipレベルを制限したSRVの例外的生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

		// TODO:これらの計算をやっている箇所が複数あり冗長
		uint32_t mip0SizeX = RoundDownToPowerOfTwo(m_Width);
		uint32_t mip0SizeY = RoundDownToPowerOfTwo(m_Height);
		uint32_t numMips = (uint32_t)log2f((float)DirectX::XMMax(mip0SizeX, mip0SizeY));

		if (!m_HZB_Target.InitUnorderedAccessTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			nullptr,
			nullptr, // RTVは作らない。クリアする必要がないので
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			mip0SizeX,
			mip0SizeY,
			DXGI_FORMAT_R16_FLOAT,
			clearColor,
			numMips
		))
		{
			ELOG("Error : ColorTarget::InitUnorderedAccessTarget() Failed.");
			return false;
		}

		uint32_t numDrawCall = DivideAndRoundUp(numMips, HZB_MAX_NUM_OUTPUT_MIP);

		m_pHZB_ParentMipSRVs.reserve(numDrawCall - 1);
		for (uint32_t i = 1; i < numDrawCall; i++) // 最初のドローコールはSceneDepthを使うので作らない
		{
			uint32_t minMipLevel = i * HZB_MAX_NUM_OUTPUT_MIP;

			// https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_tex2d_srv
			D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc;
			srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			srvDesc.Format = m_HZB_Target.GetDesc().Format;
			srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			// ひとつ小さいMipレベルを参照する
			srvDesc.Texture2D.MostDetailedMip = minMipLevel - 1;
			// Mipレベル一枚だけでSRVを作る
			srvDesc.Texture2D.MipLevels = 1;
			srvDesc.Texture2D.PlaneSlice = 0;
			srvDesc.Texture2D.ResourceMinLODClamp = 0;

			DescriptorHandle* pHandleSRV = m_pPool[POOL_TYPE_RES_GPU_VISIBLE]->AllocHandle();
			if (pHandleSRV == nullptr)
			{
				ELOG("Error : DescriptorPool::AllocHandle() Failed.");
				return false;
			}

			m_pDevice.Get()->CreateShaderResourceView(
				m_HZB_Target.GetResource(),
				&srvDesc,
				pHandleSRV->HandleCPU
			);

			m_pHZB_ParentMipSRVs.push_back(pHandleSRV);
		}
	}

	// ObjectVelocity用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

		if (!m_ObjectVelocityTarget.InitRenderTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_R32G32_FLOAT,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	// CameraVelocity用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

		if (!m_VelocityTarget.InitRenderTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_R32G32_FLOAT,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	// SSAO準備パス用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};

		if (!m_SSAOSetupTarget.InitRenderTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			DivideAndRoundUp(m_Width, 2),
			DivideAndRoundUp(m_Height, 2),
			DXGI_FORMAT_R16G16B16A16_FLOAT,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	// SSAO半解像度用カラーターゲットの生成
	{
		float clearColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};

		uint32_t width = DivideAndRoundUp(m_Width, 2);
		uint32_t height = DivideAndRoundUp(m_Height, 2);

		if (!m_SSAO_HalfResTarget.InitRenderTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			width,
			height,
			DXGI_FORMAT_R8_UNORM,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	// SSAOフル解像度用カラーターゲットの生成
	{
		float clearColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};

		if (!m_SSAO_FullResTarget.InitRenderTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_R8_UNORM,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	// SSAO用ランダム値生成用カラーターゲットの生成
	{
		ID3D12GraphicsCommandList* pCmd = m_CommandList.Reset();

		// サイズはUEのSSAORandomizationテクスチャを参考にした
		const uint32_t SSAO_RANDOMIZATIN_TEXTURE_SIZE = 64;

		const float ANGLE_OFF2 = 198;
		const float ANGLE_OFF3 = 23;
		
		uint8_t baseColors[16][2];
		uint32_t reorder[16] = { 0, 11, 7, 3, 10, 4, 15, 12, 6, 8, 1, 14, 13, 2, 9, 5 };

		for (uint32_t pos = 0; pos < 16; pos++)
		{
			uint32_t w = reorder[pos];
			float ww = w / 16.0f * DirectX::XM_PI;

			float lenm = 1.0f - (sinf(ANGLE_OFF2 * w * 0.01f) * 0.5f + 0.5f) * ANGLE_OFF3 * 0.01f;
			float s = sinf(ww) * lenm;
			float c = cosf(ww) * lenm;

			baseColors[pos][0] = Quantize8SignedByte(c); 
			baseColors[pos][1] = Quantize8SignedByte(s); 
		}

		std::vector<uint16_t> texData(SSAO_RANDOMIZATIN_TEXTURE_SIZE * SSAO_RANDOMIZATIN_TEXTURE_SIZE);
		for (uint32_t y = 0; y < SSAO_RANDOMIZATIN_TEXTURE_SIZE; y++)
		{
			for (uint32_t x = 0; x < SSAO_RANDOMIZATIN_TEXTURE_SIZE; x++)
			{
				uint8_t* dest = (uint8_t*)&texData[x + y * SSAO_RANDOMIZATIN_TEXTURE_SIZE];
				uint32_t index = (x % 4) + (y % 4) * 4;
				dest[0] = baseColors[index][0];
				dest[1] = baseColors[index][1];
			}
		}

		if (!m_SSAO_RandomizationTex.InitFromData
		(
			m_pDevice.Get(),
			pCmd,
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			SSAO_RANDOMIZATIN_TEXTURE_SIZE,
			SSAO_RANDOMIZATIN_TEXTURE_SIZE,
			DXGI_FORMAT_R8G8_UNORM,
			texData.data()
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}

		pCmd->Close();

		ID3D12CommandList* pLists[] = {pCmd};
		m_pQueue->ExecuteCommandLists(1, pLists);

		// Wait command queue finishing.
		m_Fence.Wait(m_pQueue.Get(), INFINITE);
	}

	// SSGI用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

		// 半解像度パスとして扱う
		uint32_t width = DivideAndRoundUp(m_Width, 2);
		uint32_t height = DivideAndRoundUp(m_Height, 2);

		if (!m_SSGI_Target.InitUnorderedAccessTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			nullptr,
			nullptr, // RTVは作らない。クリアする必要がないので
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			width,
			height,
			m_SceneColorTarget.GetDesc().Format,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::InitUnorderedAccessTarget() Failed.");
			return false;
		}
	}

	// SSGIデノイズ用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

		if (!m_SSGI_DenoiseTarget.InitUnorderedAccessTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			nullptr,
			nullptr, // RTVは作らない。クリアする必要がないので
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			(uint32_t)m_SSGI_Target.GetDesc().Width,
			m_SSGI_Target.GetDesc().Height,
			m_SceneColorTarget.GetDesc().Format,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::InitUnorderedAccessTarget() Failed.");
			return false;
		}
	}

	// SSGI Temporal Accumulation用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

		for (uint32_t i = 0u; i < FRAME_COUNT; i++)
		{
			if (!m_SSGI_TemporalAccumulationTarget[i].InitUnorderedAccessTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				nullptr,
				nullptr, // RTVは作らない。クリアする必要がないので
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				(uint32_t)m_SSGI_Target.GetDesc().Width,
				m_SSGI_Target.GetDesc().Height,
				m_SceneColorTarget.GetDesc().Format,
				clearColor
			))
			{
				ELOG("Error : ColorTarget::InitUnorderedAccessTarget() Failed.");
				return false;
			}
		}
	}

	// AmbientLight用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};

		if (!m_AmbientLightTarget.InitRenderTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_R10G10B10A2_UNORM,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	// SSR用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};

		if (!m_SSR_Target.InitRenderTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_R10G10B10A2_UNORM,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	if (m_drawSponza)
	{
		const uint32_t volumetricFogGridSizeX = DivideAndRoundUp(m_Width, VOLUMETRIC_FOG_GRID_PIXEL_SIZE);
		const uint32_t volumetricFogGridSizeY = DivideAndRoundUp(m_Height, VOLUMETRIC_FOG_GRID_PIXEL_SIZE);

		// VolumetricFog Scattering用カラーターゲットの生成
		{
			float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

			for (uint32_t i = 0u; i < FRAME_COUNT; i++)
			{
				if (!m_VolumetricFogScatteringTarget[i].InitUnorderedAccessTarget
				(
					m_pDevice.Get(),
					m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
					nullptr,
					nullptr, // RTVは作らない。クリアする必要がないので
					m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
					volumetricFogGridSizeX,
					volumetricFogGridSizeY,
					DXGI_FORMAT_R16G16B16A16_FLOAT,
					clearColor,
					1,
					VOLUMETRIC_FOG_GRID_SIZE_Z
				))
				{
					ELOG("Error : InitUnorderedAccessTarget::Init() Failed.");
					return false;
				}
			}
		}

		// VolumetricFog Integration用カラーターゲットの生成
		{
			float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

			if (!m_VolumetricFogIntegrationTarget.InitUnorderedAccessTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				nullptr,
				nullptr, // RTVは作らない。クリアする必要がないので
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				volumetricFogGridSizeX,
				volumetricFogGridSizeY,
				DXGI_FORMAT_R16G16B16A16_FLOAT,
				clearColor,
				1,
				VOLUMETRIC_FOG_GRID_SIZE_Z
			))
			{
				ELOG("Error : InitUnorderedAccessTarget::Init() Failed.");
				return false;
			}
		}

		// VolumetricFog Composition用カラーターゲットの生成
		{
			float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};

			if (!m_VolumetricCompositionTarget.InitRenderTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RTV],
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				m_Width,
				m_Height,
				DXGI_FORMAT_R10G10B10A2_UNORM,
				clearColor
			))
			{
				ELOG("Error : ColorTarget::Init() Failed.");
				return false;
			}
		}
	}

	// TemporalAA用ターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

		for (uint32_t i = 0u; i < FRAME_COUNT; i++)
		{
			if (!m_TemporalAA_Target[i].InitUnorderedAccessTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				nullptr,
				nullptr, // RTVは作らない。クリアする必要がないので
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				m_Width,
				m_Height,
				DXGI_FORMAT_R16G16B16A16_FLOAT,
				clearColor
			))
			{
				ELOG("Error : InitUnorderedAccessTarget::Init() Failed.");
				return false;
			}
		}
	}

	// MotionBlur用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

		if (!m_MotionBlurTarget.InitRenderTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			DXGI_FORMAT_R11G11B10_FLOAT, // Aは必要ない
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	// Bloom前工程用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

		uint32_t width = m_Width;
		uint32_t height = m_Height;

		for (uint32_t i = 0; i < BLOOM_NUM_DOWN_SAMPLE; i++)
		{
			width = DivideAndRoundUp(width, 2);
			height = DivideAndRoundUp(height, 2);

			if (!m_BloomSetupTarget[i].InitRenderTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RTV],
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				width,
				height,
				DXGI_FORMAT_R11G11B10_FLOAT, // Aは必要ない
				clearColor
			))
			{
				ELOG("Error : ColorTarget::Init() Failed.");
				return false;
			}
		}
	}

	// Bloom後工程用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

		uint32_t width = m_Width;
		uint32_t height = m_Height;

		for (uint32_t i = 0; i < BLOOM_NUM_DOWN_SAMPLE; i++)
		{
			width = DivideAndRoundUp(width, 2);
			height = DivideAndRoundUp(height, 2);

			if (!m_BloomHorizontalTarget[i].InitRenderTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RTV],
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				width,
				height,
				DXGI_FORMAT_R11G11B10_FLOAT, // Aは必要ない
				clearColor
			))
			{
				ELOG("Error : ColorTarget::Init() Failed.");
				return false;
			}

			if (!m_BloomVerticalTarget[i].InitRenderTarget
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RTV],
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				width,
				height,
				DXGI_FORMAT_R11G11B10_FLOAT, // Aは必要ない
				clearColor
			))
			{
				ELOG("Error : ColorTarget::Init() Failed.");
				return false;
			}
		}
	}

	// トーンマップ用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};

		if (!m_TonemapTarget.InitRenderTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			m_BackBuffer[0].GetRTVDesc().Format,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	// FXAA用カラーターゲットの生成
	{
		float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};

		if (!m_FXAA_Target.InitRenderTarget
		(
			m_pDevice.Get(),
			m_pPool[POOL_TYPE_RTV],
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
			m_Width,
			m_Height,
			m_BackBuffer[0].GetRTVDesc().Format,
			clearColor
		))
		{
			ELOG("Error : ColorTarget::Init() Failed.");
			return false;
		}
	}

	if (m_drawSponza)
	{
		// 空の透過率LUT用ルートシグニチャとパイプラインステートの生成
		{
			std::wstring csPath;

			if (!SearchFilePath(L"SkyTransmittanceLUT_CS.cso", csPath))
			{
				ELOG("Error : Compute Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pCSBlob;

			HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
				return false;
			}

			if (!m_SkyTransmittanceLUT_RootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
			desc.pRootSignature = m_SkyTransmittanceLUT_RootSig.GetPtr();
			desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
			desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
			desc.NodeMask = 0;
			desc.CachedPSO.pCachedBlob = nullptr;
			desc.CachedPSO.CachedBlobSizeInBytes = 0;
			desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

			hr = m_pDevice->CreateComputePipelineState(
				&desc,
				IID_PPV_ARGS(m_pSkyTransmittanceLUT_PSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}

		// 空の多重散乱LUT用ルートシグニチャとパイプラインステートの生成
		{
			std::wstring csPath;

			if (!SearchFilePath(L"SkyMultiScatteringLUT_CS.cso", csPath))
			{
				ELOG("Error : Compute Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pCSBlob;

			HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
				return false;
			}

			if (!m_SkyMultiScatteringLUT_RootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
			desc.pRootSignature = m_SkyMultiScatteringLUT_RootSig.GetPtr();
			desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
			desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
			desc.NodeMask = 0;
			desc.CachedPSO.pCachedBlob = nullptr;
			desc.CachedPSO.CachedBlobSizeInBytes = 0;
			desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

			hr = m_pDevice->CreateComputePipelineState(
				&desc,
				IID_PPV_ARGS(m_pSkyMultiScatteringLUT_PSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}

		// 空のLUT用ルートシグニチャとパイプラインステートの生成
		{
			std::wstring csPath;

			if (!SearchFilePath(L"SkyViewLUT_CS.cso", csPath))
			{
				ELOG("Error : Compute Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pCSBlob;

			HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
				return false;
			}

			if (!m_SkyViewLUT_RootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
			desc.pRootSignature = m_SkyViewLUT_RootSig.GetPtr();
			desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
			desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
			desc.NodeMask = 0;
			desc.CachedPSO.pCachedBlob = nullptr;
			desc.CachedPSO.CachedBlobSizeInBytes = 0;
			desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

			hr = m_pDevice->CreateComputePipelineState(
				&desc,
				IID_PPV_ARGS(m_pSkyViewLUT_PSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}

		// 雲のレイマーチ描画用のルートシグニチャとパイプラインステートの生成
		{
			std::wstring csPath;

			if (!SearchFilePath(L"VolumetricCloudCS.cso", csPath))
			{
				ELOG("Error : Compute Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pCSBlob;

			HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
				return false;
			}

			if (!m_VolumetricCloudRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
			desc.pRootSignature = m_VolumetricCloudRootSig.GetPtr();
			desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
			desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
			desc.NodeMask = 0;
			desc.CachedPSO.pCachedBlob = nullptr;
			desc.CachedPSO.CachedBlobSizeInBytes = 0;
			desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

			hr = m_pDevice->CreateComputePipelineState(
				&desc,
				IID_PPV_ARGS(m_pVolumetricCloudPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}
	}

    // デプスだけの描画用ルートシグニチャとパイプラインステートの生成
	if (m_drawSponza)
	{
		if (m_useMeshlet)
		{
			std::wstring psPath;
			if (!SearchFilePath(L"DepthMeshesMaskPS.cso", psPath))
			{
				ELOG("Error : Pixel Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pDepthMaskPSBlob;
			HRESULT hr = D3DReadFileToBlob(psPath.c_str(), pDepthMaskPSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
				return false;
			}

			// AlphaModeがOpaqueのシャドウマップ描画用
			std::wstring msPath;
			if (!SearchFilePath(L"DepthMeshesMS.cso", msPath))
			{
				ELOG("Error : Mesh Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pMSBlob;
			hr = D3DReadFileToBlob(msPath.c_str(), pMSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", msPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pMSBlob->GetBufferPointer(), pMSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", msPath.c_str());
				return false;
			}

			if (!m_DepthRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			// シャドウマップ描画用のパイプラインステートディスクリプタ
			D3DX12_MESH_SHADER_PIPELINE_STATE_DESC desc = {};
			desc.MS.pShaderBytecode = pMSBlob->GetBufferPointer();
			desc.MS.BytecodeLength = pMSBlob->GetBufferSize();
			// PSは実行しないので設定しない

			desc.pRootSignature = m_DepthRootSig.GetPtr();
			desc.BlendState = DirectX::CommonStates::Opaque;
			desc.DepthStencilState = DirectX::CommonStates::DepthDefault;
			desc.SampleMask = UINT_MAX;
			desc.RasterizerState = DirectX::CommonStates::CullClockwise;
			desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
			desc.NumRenderTargets = 0;
			desc.DSVFormat = m_DirLightShadowMapTarget.GetDSVDesc().Format;
			desc.SampleDesc.Count = 1;
			desc.SampleDesc.Quality = 0;

			// TODO:SponzaRendererの数字を何も考えずに使っている
			desc.RasterizerState.SlopeScaledDepthBias = 1.5f;
			desc.RasterizerState.DepthBias = 100;

			CD3DX12_PIPELINE_MESH_STATE_STREAM psoStream = CD3DX12_PIPELINE_MESH_STATE_STREAM(desc);
			D3D12_PIPELINE_STATE_STREAM_DESC streamDesc = {};
			streamDesc.pPipelineStateSubobjectStream = &psoStream;
			streamDesc.SizeInBytes = sizeof(psoStream);

			hr = m_pDevice->CreatePipelineState(
				&streamDesc,
				IID_PPV_ARGS(m_pDepthPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreatePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}

			desc.PS.pShaderBytecode = pDepthMaskPSBlob->GetBufferPointer();
			desc.PS.BytecodeLength = pDepthMaskPSBlob->GetBufferSize();
			desc.RasterizerState = DirectX::CommonStates::CullNone;

			// TODO: MeshManagerではOpaqueとMaskedを分類して新たなIndirectArgとMeshletListを作るのが面倒なので両方Maskedマテリアルで描画している

			// TODO:SponzaRendererの数字を何も考えずに使っている
			desc.RasterizerState.SlopeScaledDepthBias = 1.5f;
			desc.RasterizerState.DepthBias = 100;

			psoStream = CD3DX12_PIPELINE_MESH_STATE_STREAM(desc);
			streamDesc.pPipelineStateSubobjectStream = &psoStream;

			hr = m_pDevice->CreatePipelineState(
				&streamDesc,
				IID_PPV_ARGS(m_pDepthMaskPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreatePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}
		else // if (m_useMeshlet)
		{
			std::wstring psPath;
			if (!SearchFilePath(L"DepthMaskPS.cso", psPath))
			{
				ELOG("Error : Pixel Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pDepthMaskPSBlob;
			HRESULT hr = D3DReadFileToBlob(psPath.c_str(), pDepthMaskPSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
				return false;
			}

			D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
			desc.InputLayout = MeshVertex::InputLayout;

			// AlphaModeがOpaqueのシャドウマップ描画用
			std::wstring vsPath;
			if (!SearchFilePath(L"DepthVS.cso", vsPath))
			{
				ELOG("Error : Vertex Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pVSBlob;
			hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
				return false;
			}

			desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
			desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
			// PSは実行しないので設定しない

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pVSBlob->GetBufferPointer(), pVSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", vsPath.c_str());
				return false;
			}

			if (!m_DepthRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			desc.pRootSignature = m_DepthRootSig.GetPtr();
			desc.BlendState = DirectX::CommonStates::Opaque;
			desc.DepthStencilState = DirectX::CommonStates::DepthDefault;
			desc.SampleMask = UINT_MAX;
			desc.RasterizerState = DirectX::CommonStates::CullClockwise;
			desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
			desc.NumRenderTargets = 0;
			desc.DSVFormat = m_DirLightShadowMapTarget.GetDSVDesc().Format;
			desc.SampleDesc.Count = 1;
			desc.SampleDesc.Quality = 0;

			// TODO:SponzaRendererの数字を何も考えずに使っている
			desc.RasterizerState.SlopeScaledDepthBias = 1.5f;
			desc.RasterizerState.DepthBias = 100;

			hr = m_pDevice->CreateGraphicsPipelineState(
				&desc,
				IID_PPV_ARGS(m_pDepthPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
				return false;
			}

			desc.PS.pShaderBytecode = pDepthMaskPSBlob->GetBufferPointer();
			desc.PS.BytecodeLength = pDepthMaskPSBlob->GetBufferSize();
			desc.RasterizerState = DirectX::CommonStates::CullNone;

			hr = m_pDevice->CreateGraphicsPipelineState(
				&desc,
				IID_PPV_ARGS(m_pDepthMaskPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}
	}

	// GBuffer描画用ルートシグニチャとパイプラインステートの生成
	if (!m_useMeshlet)
	{
		// AlphaModeがOpaqueのマテリアル用
		std::wstring psPath;
		if (!SearchFilePath(L"GBufferOpaquePS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pOpaquePSBlob;
		HRESULT hr = D3DReadFileToBlob(psPath.c_str(), pOpaquePSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		// AlphaModeがMaskのマテリアル用
		if (!SearchFilePath(L"GBufferMaskPS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pMaskPSBlob;
		hr = D3DReadFileToBlob(psPath.c_str(), pMaskPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
		desc.InputLayout = MeshVertex::InputLayout;

		desc.BlendState = DirectX::CommonStates::Opaque;
		desc.DepthStencilState = DirectX::CommonStates::DepthDefault;
		desc.SampleMask = UINT_MAX;
		desc.RasterizerState = DirectX::CommonStates::CullClockwise;
		desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		desc.SampleDesc.Count = 1;
		desc.SampleDesc.Quality = 0;

		// TODO:SponzaRendererの数字を何も考えずに使っている
		desc.RasterizerState.SlopeScaledDepthBias = 1.5f;
		desc.RasterizerState.DepthBias = 100;

		// AlphaModeがOpaqueのシャドウマップ描画用
		std::wstring vsPath;
		if (!SearchFilePath(L"GBufferVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pVSBlob->GetBufferPointer(), pVSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", vsPath.c_str());
			return false;
		}

		if (!m_GBufferRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		desc.pRootSignature = m_GBufferRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();

		// AlphaModeがOpaqueのマテリアル用
		// GBufferDepthはReverseZ
		desc.DepthStencilState = DirectX::CommonStates::DepthReverseZ;
		desc.RasterizerState = DirectX::CommonStates::CullClockwise;
		desc.NumRenderTargets = 4;
		desc.RTVFormats[0] = m_GBufferBaseColorTarget.GetRTVDesc().Format;
		desc.RTVFormats[1] = m_GBufferNormalTarget.GetRTVDesc().Format;
		desc.RTVFormats[2] = m_GBufferMetallicRoughnessTarget.GetRTVDesc().Format;
		desc.RTVFormats[3] = m_GBufferEmissiveTarget.GetRTVDesc().Format;
		desc.DSVFormat = m_SceneDepthTarget.GetDSVDesc().Format;

		desc.PS.pShaderBytecode = pOpaquePSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pOpaquePSBlob->GetBufferSize();

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pGBufferOpaquePSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}

		// AlphaModeがMaskのマテリアル用
		desc.PS.pShaderBytecode = pMaskPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pMaskPSBlob->GetBufferSize();
		//TODO: MaskマテリアルはDoubleSidedであるという前提にしている
		desc.RasterizerState = DirectX::CommonStates::CullNone;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pGBufferMaskPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

	// Meshletカリング用ルートシグニチャとパイプラインステートの生成
	if (m_useMeshlet)
	{
		std::wstring csPath;
		if (!SearchFilePath(L"MeshletsCulling.cso", csPath))
		{
			ELOG("Error : Mesh Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pCSBlob;

		HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
			return false;
		}

		if (!m_MeshletCullingRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
		desc.pRootSignature = m_MeshletCullingRootSig.GetPtr();
		desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
		desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
		desc.NodeMask = 0;
		desc.CachedPSO.pCachedBlob = nullptr;
		desc.CachedPSO.CachedBlobSizeInBytes = 0;
		desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

		hr = m_pDevice->CreateComputePipelineState(
			&desc,
			IID_PPV_ARGS(m_pMeshletCullingPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

	if (m_useDxrCLAS)
	{
		// DXR CLASビルド用の設定ビルドパス用ルートシグニチャとパイプラインステートの生成
		{
			std::wstring csPath;
			if (!SearchFilePath(L"BuildCLASArgsCS.cso", csPath))
			{
				ELOG("Error : Compute Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pCSBlob;

			HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
				return false;
			}

			if (!m_BuildCLASArgsRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
			desc.pRootSignature = m_BuildCLASArgsRootSig.GetPtr();
			desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
			desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
			desc.NodeMask = 0;
			desc.CachedPSO.pCachedBlob = nullptr;
			desc.CachedPSO.CachedBlobSizeInBytes = 0;
			desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

			hr = m_pDevice->CreateComputePipelineState(
				&desc,
				IID_PPV_ARGS(m_pBuildCLASArgsPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}

		// DXR CLAS ClasAddressCountクリア用ルートシグニチャとパイプラインステートの生成
		{
			std::wstring csPath;
			if (!SearchFilePath(L"ClearClasAddressCountCS.cso", csPath))
			{
				ELOG("Error : Compute Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pCSBlob;

			HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
				return false;
			}

			if (!m_ClearClasAddressCountRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
			desc.pRootSignature = m_ClearClasAddressCountRootSig.GetPtr();
			desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
			desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
			desc.NodeMask = 0;
			desc.CachedPSO.pCachedBlob = nullptr;
			desc.CachedPSO.CachedBlobSizeInBytes = 0;
			desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

			hr = m_pDevice->CreateComputePipelineState(
				&desc,
				IID_PPV_ARGS(m_pClearClasAddressCountPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}

		// DXR CLAS ClasAddressのMeshごとの再配置用ルートシグニチャとパイプラインステートの生成
		{
			std::wstring csPath;
			if (!SearchFilePath(L"ScatterClasAddressesPerMeshCS.cso", csPath))
			{
				ELOG("Error : Mesh Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pCSBlob;

			HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
				return false;
			}

			if (!m_ScatterClasAddressesPerMeshRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
			desc.pRootSignature = m_ScatterClasAddressesPerMeshRootSig.GetPtr();
			desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
			desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
			desc.NodeMask = 0;
			desc.CachedPSO.pCachedBlob = nullptr;
			desc.CachedPSO.CachedBlobSizeInBytes = 0;
			desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

			hr = m_pDevice->CreateComputePipelineState(
				&desc,
				IID_PPV_ARGS(m_pScatterClasAddressesPerMeshPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}
	}

	// Visibilityパス用ルートシグニチャとパイプラインステートの生成
	if (m_useMeshlet)
	{
		if (m_useSWRasterizer)
		{
			std::wstring csPath;
			if (!SearchFilePath(L"VBufferOpaqueCS.cso", csPath))
			{
				ELOG("Error : Mesh Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pCSBlob;

			HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
				return false;
			}

			if (!m_DrawVBufferSWRasRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
			desc.pRootSignature = m_DrawVBufferSWRasRootSig.GetPtr();
			desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
			desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
			desc.NodeMask = 0;
			desc.CachedPSO.pCachedBlob = nullptr;
			desc.CachedPSO.CachedBlobSizeInBytes = 0;
			desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

			hr = m_pDevice->CreateComputePipelineState(
				&desc,
				IID_PPV_ARGS(m_pDrawVBufferSWRasOpaquePSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}

			if (!SearchFilePath(L"VBufferMaskCS.cso", csPath))
			{
				ELOG("Error : Mesh Shader Not Found");
				return false;
			}

			hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
				return false;
			}

			desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
			desc.CS.BytecodeLength = pCSBlob->GetBufferSize();

			hr = m_pDevice->CreateComputePipelineState(
				&desc,
				IID_PPV_ARGS(m_pDrawVBufferSWRasMaskPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}
		else
		{
			std::wstring msPath;
			if (!SearchFilePath(L"VBufferMS.cso", msPath))
			{
				ELOG("Error : Mesh Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pMSBlob;
			HRESULT hr = D3DReadFileToBlob(msPath.c_str(), pMSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", msPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pMSBlob->GetBufferPointer(), pMSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", msPath.c_str());
				return false;
			}

			if (!m_DrawVBufferHWRasRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			std::wstring psPath;
			if (!SearchFilePath(L"VBufferPS.cso", psPath))
			{
				ELOG("Error : Pixel Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pPSBlob;

			hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
				return false;
			}

			D3DX12_MESH_SHADER_PIPELINE_STATE_DESC desc = {};
			desc.MS.pShaderBytecode = pMSBlob->GetBufferPointer();
			desc.MS.BytecodeLength = pMSBlob->GetBufferSize();
			desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
			desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
			desc.pRootSignature = m_DrawVBufferHWRasRootSig.GetPtr();
			desc.BlendState = DirectX::CommonStates::Opaque;
			desc.DepthStencilState = DirectX::CommonStates::DepthReverseZ;
			desc.SampleMask = UINT_MAX;
			desc.RasterizerState = DirectX::CommonStates::CullClockwise;
			desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
			desc.NumRenderTargets = 1;
			desc.RTVFormats[0] = m_VBufferTarget.GetRTVDesc().Format;
			desc.DSVFormat = m_SceneDepthTarget.GetDSVDesc().Format;
			desc.SampleDesc.Count = 1;
			desc.SampleDesc.Quality = 0;

			// TODO:SponzaRendererの数字を何も考えずに使っている
			desc.RasterizerState.SlopeScaledDepthBias = 1.5f;
			desc.RasterizerState.DepthBias = 100;

			CD3DX12_PIPELINE_MESH_STATE_STREAM psoStream = CD3DX12_PIPELINE_MESH_STATE_STREAM(desc);
			D3D12_PIPELINE_STATE_STREAM_DESC streamDesc = {};
			streamDesc.pPipelineStateSubobjectStream = &psoStream;
			streamDesc.SizeInBytes = sizeof(psoStream);

			hr = m_pDevice->CreatePipelineState(
				&streamDesc,
				IID_PPV_ARGS(m_pDrawVBufferHWRasOpaquePSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreatePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}

			//TODO: MaskマテリアルはDoubleSidedであるという前提にしている
			desc.RasterizerState = DirectX::CommonStates::CullNone;

			psoStream = CD3DX12_PIPELINE_MESH_STATE_STREAM(desc);
			streamDesc.pPipelineStateSubobjectStream = &psoStream;
			streamDesc.SizeInBytes = sizeof(psoStream);

			hr = m_pDevice->CreatePipelineState(
				&streamDesc,
				IID_PPV_ARGS(m_pDrawVBufferHWRasMaskPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreatePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}
	}

    // HCB作成パス用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring csPath;

		if (!SearchFilePath(L"HCB_CS.cso", csPath))
		{
			ELOG("Error : Compute Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pCSBlob;

		HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
			return false;
		}

		if (!m_HCB_RootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
		desc.pRootSignature = m_HCB_RootSig.GetPtr();
		desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
		desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
		desc.NodeMask = 0;
		desc.CachedPSO.pCachedBlob = nullptr;
		desc.CachedPSO.CachedBlobSizeInBytes = 0;
		desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

		hr = m_pDevice->CreateComputePipelineState(
			&desc,
			IID_PPV_ARGS(m_pHCB_PSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // HZB作成パス用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring csPath;

		if (!SearchFilePath(L"HZB_CS.cso", csPath))
		{
			ELOG("Error : Compute Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pCSBlob;

		HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
			return false;
		}

		if (!m_HZB_RootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
		desc.pRootSignature = m_HZB_RootSig.GetPtr();
		desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
		desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
		desc.NodeMask = 0;
		desc.CachedPSO.pCachedBlob = nullptr;
		desc.CachedPSO.CachedBlobSizeInBytes = 0;
		desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

		hr = m_pDevice->CreateComputePipelineState(
			&desc,
			IID_PPV_ARGS(m_pHZB_PSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // ObjectVelocity用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring psPath;
		if (!SearchFilePath(L"ObjectVelocityPS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pPSBlob;
		HRESULT hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (m_useMeshlet)
		{
			D3DX12_MESH_SHADER_PIPELINE_STATE_DESC desc = {};

			std::wstring msPath;
			if (!SearchFilePath(L"ObjectVelocityMS.cso", msPath))
			{
				ELOG("Error : Mesh Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pMSBlob;
			hr = D3DReadFileToBlob(msPath.c_str(), pMSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", msPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pMSBlob->GetBufferPointer(), pMSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", msPath.c_str());
				return false;
			}

			if (!m_ObjectVelocityRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			desc.MS.pShaderBytecode = pMSBlob->GetBufferPointer();
			desc.MS.BytecodeLength = pMSBlob->GetBufferSize();

			desc.pRootSignature = m_ObjectVelocityRootSig.GetPtr();
			desc.BlendState = DirectX::CommonStates::Opaque;
			// SceneDepthはReverseZ
			desc.DepthStencilState = DirectX::CommonStates::DepthReadReverseZ;
			desc.SampleMask = UINT_MAX;
			desc.RasterizerState = DirectX::CommonStates::CullClockwise;
			desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
			desc.NumRenderTargets = 1;
			desc.RTVFormats[0] = m_ObjectVelocityTarget.GetRTVDesc().Format;
			desc.DSVFormat = m_SceneDepthTarget.GetDSVDesc().Format;
			desc.SampleDesc.Count = 1;
			desc.SampleDesc.Quality = 0;

			desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
			desc.PS.BytecodeLength = pPSBlob->GetBufferSize();

			CD3DX12_PIPELINE_MESH_STATE_STREAM psoStream = CD3DX12_PIPELINE_MESH_STATE_STREAM(desc);
			D3D12_PIPELINE_STATE_STREAM_DESC streamDesc = {};
			streamDesc.pPipelineStateSubobjectStream = &psoStream;
			streamDesc.SizeInBytes = sizeof(psoStream);

			hr = m_pDevice->CreatePipelineState(
				&streamDesc,
				IID_PPV_ARGS(m_pObjectVelocityPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreatePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}
		else // if (m_useMeshlet)
		{
			D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
			desc.InputLayout = MeshVertex::InputLayout;

			std::wstring vsPath;
			if (!SearchFilePath(L"ObjectVelocityVS.cso", vsPath))
			{
				ELOG("Error : Vertex Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pVSBlob;
			hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pVSBlob->GetBufferPointer(), pVSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", vsPath.c_str());
				return false;
			}

			if (!m_ObjectVelocityRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
			desc.VS.BytecodeLength = pVSBlob->GetBufferSize();

			desc.pRootSignature = m_ObjectVelocityRootSig.GetPtr();
			desc.BlendState = DirectX::CommonStates::Opaque;
			// SceneDepthはReverseZ
			desc.DepthStencilState = DirectX::CommonStates::DepthReadReverseZ;
			desc.SampleMask = UINT_MAX;
			desc.RasterizerState = DirectX::CommonStates::CullClockwise;
			desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
			desc.NumRenderTargets = 1;
			desc.RTVFormats[0] = m_ObjectVelocityTarget.GetRTVDesc().Format;
			desc.DSVFormat = m_SceneDepthTarget.GetDSVDesc().Format;
			desc.SampleDesc.Count = 1;
			desc.SampleDesc.Quality = 0;

			desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
			desc.PS.BytecodeLength = pPSBlob->GetBufferSize();

			hr = m_pDevice->CreateGraphicsPipelineState(
				&desc,
				IID_PPV_ARGS(m_pObjectVelocityPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}
	}

	// スクリーンスペース描画パス用のInputElement。解放されないようにスコープ外で定義。
	D3D12_INPUT_ELEMENT_DESC SSPassInputElements[2];
	SSPassInputElements[0].SemanticName = "POSITION";
	SSPassInputElements[0].SemanticIndex = 0;
	SSPassInputElements[0].Format = DXGI_FORMAT_R32G32_FLOAT;
	SSPassInputElements[0].InputSlot = 0;
	SSPassInputElements[0].AlignedByteOffset = 0;
	SSPassInputElements[0].InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
	SSPassInputElements[0].InstanceDataStepRate = 0;

	SSPassInputElements[1].SemanticName = "TEXCOORD";
	SSPassInputElements[1].SemanticIndex = 0;
	SSPassInputElements[1].Format = DXGI_FORMAT_R32G32_FLOAT;
	SSPassInputElements[1].InputSlot = 0;
	SSPassInputElements[1].AlignedByteOffset = 8;
	SSPassInputElements[1].InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
	SSPassInputElements[1].InstanceDataStepRate = 0;

	// スクリーンスペース描画パス用のD3D12_GRAPHICS_PIPELINE_STATE_DESCの共通項
	D3D12_GRAPHICS_PIPELINE_STATE_DESC SSPassPSODescCommon = {};
	{
		SSPassPSODescCommon.InputLayout.pInputElementDescs = SSPassInputElements;
		SSPassPSODescCommon.InputLayout.NumElements = 2;
		SSPassPSODescCommon.pRootSignature = nullptr; // 上書き必須
		SSPassPSODescCommon.VS.pShaderBytecode = nullptr; // 上書き必須。TODO:使いまわそうとしたらエラーになった。
		SSPassPSODescCommon.VS.BytecodeLength = 0; // 上書き必須。TODO:使いまわそうとしたらエラーになった。
		SSPassPSODescCommon.PS.pShaderBytecode = nullptr; // 上書き必須
		SSPassPSODescCommon.PS.BytecodeLength = 0; // 上書き必須
		SSPassPSODescCommon.RasterizerState = DirectX::CommonStates::CullCounterClockwise;
		SSPassPSODescCommon.BlendState = DirectX::CommonStates::Opaque;
		SSPassPSODescCommon.DepthStencilState = DirectX::CommonStates::DepthNone;
		SSPassPSODescCommon.SampleMask = UINT_MAX;
		SSPassPSODescCommon.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		SSPassPSODescCommon.NumRenderTargets = 1;
		SSPassPSODescCommon.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM; // 上書き必須
		SSPassPSODescCommon.SampleDesc.Count = 1;
		SSPassPSODescCommon.SampleDesc.Quality = 0;
	}

	// VBufferからのDepthBuffer描画パス用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}
		ComPtr<ID3DBlob> pVSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		std::wstring psPath;
		if (!SearchFilePath(L"DepthBufferFromVBufferPS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pPSBlob;
		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_DepthBufferFromVBufferRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_DepthBufferFromVBufferRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.NumRenderTargets = 0;
		desc.RTVFormats[0] = DXGI_FORMAT_UNKNOWN; // 上書き必須
		desc.DSVFormat = m_SceneDepthTarget.GetDSVDesc().Format;
		desc.DepthStencilState = DirectX::CommonStates::DepthDefault;
		desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pDepthBufferFromVBufferPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

	// VBufferからのGBuffer描画パス用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}
		ComPtr<ID3DBlob> pVSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		std::wstring psPath;
		if (!SearchFilePath(L"GBufferFromVBufferPS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pPSBlob;
		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_GBufferFromVBufferRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_GBufferFromVBufferRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.NumRenderTargets = 4;
		desc.RTVFormats[0] = m_GBufferBaseColorTarget.GetRTVDesc().Format;
		desc.RTVFormats[1] = m_GBufferNormalTarget.GetRTVDesc().Format;
		desc.RTVFormats[2] = m_GBufferMetallicRoughnessTarget.GetRTVDesc().Format;
		desc.RTVFormats[3] = m_GBufferEmissiveTarget.GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pGBufferFromVBufferPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

	// ディファードシェーディングパス用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}
		ComPtr<ID3DBlob> pVSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		std::wstring psPath;
		if (!SearchFilePath(L"DeferredLightingPS.hlsl", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		std::vector<const wchar_t*> compileArgs =
		{
			L"-T ps_6_7",
			L"-I", L"../res",
#if defined(DEBUG) || defined(_DEBUG)
			L"-Zi",
			L"-Qembed_debug",
			L"-Od"
#endif
		};
		if (m_drawSponza)
		{
			compileArgs.push_back(L"-D DRAW_SPONZA");
		}

		ComPtr<IDxcBlob> pPSBlob;
		if (!m_ShaderCompiler.Compile(psPath.c_str(), compileArgs, pPSBlob))
		{
			ELOG("Error : ShaderCompiler::Compile() Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_DeferredShadingRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_DeferredShadingRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.NumRenderTargets = 1;
		desc.RTVFormats[0] = m_SceneColorTarget.GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pDeferredShadingPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // CameraVelocity用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"CameraVelocityPS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_CameraVelocityRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_CameraVelocityRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_VelocityTarget.GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pCameraVelocityPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // SSAO準備パス用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"SSAOSetup_PS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_SSAOSetupRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_SSAOSetupRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_SSAOSetupTarget.GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pSSAOSetupPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // SSAO用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"SSAO_PS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_SSAO_RootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_SSAO_RootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_SSAO_FullResTarget.GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pSSAO_PSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // SSGI用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring csPath;

		if (!SearchFilePath(L"SSGI_CS.cso", csPath))
		{
			ELOG("Error : Compute Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pCSBlob;

		HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
			return false;
		}

		if (!m_SSGI_RootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
		desc.pRootSignature = m_SSGI_RootSig.GetPtr();
		desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
		desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
		desc.NodeMask = 0;
		desc.CachedPSO.pCachedBlob = nullptr;
		desc.CachedPSO.CachedBlobSizeInBytes = 0;
		desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

		hr = m_pDevice->CreateComputePipelineState(
			&desc,
			IID_PPV_ARGS(m_pSSGI_PSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // SSGIデノイズパス用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring csPath;

		if (!SearchFilePath(L"SSGI_DenoiseCS.cso", csPath))
		{
			ELOG("Error : Compute Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pCSBlob;

		HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
			return false;
		}

		if (!m_SSGI_DenoiseRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
		desc.pRootSignature = m_SSGI_DenoiseRootSig.GetPtr();
		desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
		desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
		desc.NodeMask = 0;
		desc.CachedPSO.pCachedBlob = nullptr;
		desc.CachedPSO.CachedBlobSizeInBytes = 0;
		desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

		hr = m_pDevice->CreateComputePipelineState(
			&desc,
			IID_PPV_ARGS(m_pSSGI_DenoisePSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // SSGI Temporal Acclumulationパス用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring csPath;

		if (!SearchFilePath(L"SSGI_TemporalAccumulationCS.cso", csPath))
		{
			ELOG("Error : Compute Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pCSBlob;

		HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
			return false;
		}

		if (!m_SSGI_TemporalAccumulationRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
		desc.pRootSignature = m_SSGI_TemporalAccumulationRootSig.GetPtr();
		desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
		desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
		desc.NodeMask = 0;
		desc.CachedPSO.pCachedBlob = nullptr;
		desc.CachedPSO.CachedBlobSizeInBytes = 0;
		desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

		hr = m_pDevice->CreateComputePipelineState(
			&desc,
			IID_PPV_ARGS(m_pSSGI_TemporalAccumulationPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // AmbientLight用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"AmbientLightPS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_AmbientLightRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_AmbientLightRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_AmbientLightTarget.GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pAmbientLightPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // SSR用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"SSR_PS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_SSR_RootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_SSR_RootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_SSR_Target.GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pSSR_PSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

	if (m_drawSponza)
	{
		// VolumetricFog Scattering用ルートシグニチャとパイプラインステートの生成
		{
			std::wstring csPath;

			if (!SearchFilePath(L"VolumetricFogScatteringCS.cso", csPath))
			{
				ELOG("Error : Compute Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pCSBlob;

			HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
				return false;
			}

			if (!m_VolumetricFogScatteringRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
			desc.pRootSignature = m_VolumetricFogScatteringRootSig.GetPtr();
			desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
			desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
			desc.NodeMask = 0;
			desc.CachedPSO.pCachedBlob = nullptr;
			desc.CachedPSO.CachedBlobSizeInBytes = 0;
			desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

			hr = m_pDevice->CreateComputePipelineState(
				&desc,
				IID_PPV_ARGS(m_pVolumetricFogScatteringPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}

		// VolumetricFog Integration用ルートシグニチャとパイプラインステートの生成
		{
			std::wstring csPath;

			if (!SearchFilePath(L"VolumetricFogIntegrationCS.cso", csPath))
			{
				ELOG("Error : Compute Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pCSBlob;

			HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
				return false;
			}

			if (!m_VolumetricFogIntegrationRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
			desc.pRootSignature = m_VolumetricFogIntegrationRootSig.GetPtr();
			desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
			desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
			desc.NodeMask = 0;
			desc.CachedPSO.pCachedBlob = nullptr;
			desc.CachedPSO.CachedBlobSizeInBytes = 0;
			desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

			hr = m_pDevice->CreateComputePipelineState(
				&desc,
				IID_PPV_ARGS(m_pVolumetricFogIntegrationPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}

		// VolumetricFog Composition用パイプラインステートの生成
		{
			std::wstring vsPath;
			std::wstring psPath;

			if (!SearchFilePath(L"QuadVS.cso", vsPath))
			{
				ELOG("Error : Vertex Shader Not Found");
				return false;
			}

			if (!SearchFilePath(L"VolumetricFogCompositionPS.cso", psPath))
			{
				ELOG("Error : Pixel Shader Not Found");
				return false;
			}

			ComPtr<ID3DBlob> pVSBlob;
			ComPtr<ID3DBlob> pPSBlob;

			HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
				return false;
			}

			hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
			if (FAILED(hr))
			{
				ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
				return false;
			}

			ComPtr<ID3DBlob> pRSBlob;
			hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
			if (FAILED(hr))
			{
				ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
				return false;
			}

			if (!m_VolumetricFogCompositionRootSig.Init(m_pDevice.Get(), pRSBlob))
			{
				ELOG("Error : RootSignature::Init() Failed.");
				return false;
			}

			D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
			desc.pRootSignature = m_VolumetricFogCompositionRootSig.GetPtr();
			desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
			desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
			desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
			desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
			desc.RTVFormats[0] = m_VolumetricCompositionTarget.GetRTVDesc().Format;

			hr = m_pDevice->CreateGraphicsPipelineState(
				&desc,
				IID_PPV_ARGS(m_pVolumetricFogCompositionPSO.GetAddressOf())
			);
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
				return false;
			}
		}
	}

    // TemporalAA用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring csPath;

		if (!SearchFilePath(L"TemporalAA_CS.cso", csPath))
		{
			ELOG("Error : Compute Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pCSBlob;

		HRESULT hr = D3DReadFileToBlob(csPath.c_str(), pCSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", csPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pCSBlob->GetBufferPointer(), pCSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", csPath.c_str());
			return false;
		}

		if (!m_TemporalAA_RootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
		desc.pRootSignature = m_TemporalAA_RootSig.GetPtr();
		desc.CS.pShaderBytecode = pCSBlob->GetBufferPointer();
		desc.CS.BytecodeLength = pCSBlob->GetBufferSize();
		desc.NodeMask = 0;
		desc.CachedPSO.pCachedBlob = nullptr;
		desc.CachedPSO.CachedBlobSizeInBytes = 0;
		desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

		hr = m_pDevice->CreateComputePipelineState(
			&desc,
			IID_PPV_ARGS(m_pTemporalAA_PSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateComputePipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // MotionBlur用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"MotionBlurPS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_MotionBlurRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_MotionBlurRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_MotionBlurTarget.GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pMotionBlurPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // Bloom前工程用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"BloomSetupPS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_BloomSetupRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_BloomSetupRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_BloomSetupTarget[0].GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pBloomSetupPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // トーンマップ用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"TonemapPS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_TonemapRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_TonemapRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_TonemapTarget.GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pTonemapPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // FXAA用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"FXAA_PS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_FXAA_RootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_FXAA_RootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_FXAA_Target.GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pFXAA_PSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

	// VBuffer関連デバッグ描画用ルートシグニチャとパイプラインステートの生成
	if (m_useMeshlet)
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"DebugVBufferPS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_DebugVBufferRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_DebugVBufferRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_FXAA_Target.GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pDebugVBuffer_PSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

	// Meshlet AABB表示用ルートシグニチャとパイプラインステートの生成
	if (m_useMeshlet)
	{
		std::wstring msPath;
		if (!SearchFilePath(L"AABBs_MS.cso", msPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pMSBlob;
		HRESULT hr = D3DReadFileToBlob(msPath.c_str(), pMSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", msPath.c_str());
			return false;
		}

		std::wstring psPath;
		if (!SearchFilePath(L"PaintInstanceIDColorPS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pPSBlob;
		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", msPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pMSBlob->GetBufferPointer(), pMSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", msPath.c_str());
			return false;
		}

		if (!m_MeshletAABBRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3DX12_MESH_SHADER_PIPELINE_STATE_DESC desc = {};
		desc.BlendState = DirectX::CommonStates::Opaque;
		desc.DepthStencilState = DirectX::CommonStates::DepthReverseZ;
		desc.SampleMask = UINT_MAX;
		desc.RasterizerState = DirectX::CommonStates::Wireframe;
		desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		desc.NumRenderTargets = 1;
		desc.RTVFormats[0] = m_FXAA_Target.GetRTVDesc().Format;
		desc.DSVFormat = m_SceneDepthTarget.GetDSVDesc().Format;
		desc.SampleDesc.Count = 1;
		desc.SampleDesc.Quality = 0;

		// TODO:SponzaRendererの数字を何も考えずに使っている
		desc.RasterizerState.SlopeScaledDepthBias = 1.5f;
		desc.RasterizerState.DepthBias = 100;

		desc.MS.pShaderBytecode = pMSBlob->GetBufferPointer();
		desc.MS.BytecodeLength = pMSBlob->GetBufferSize();
		desc.pRootSignature = m_MeshletAABBRootSig.GetPtr();

		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();

		CD3DX12_PIPELINE_MESH_STATE_STREAM psoStream = CD3DX12_PIPELINE_MESH_STATE_STREAM(desc);
		D3D12_PIPELINE_STATE_STREAM_DESC streamDesc = {};
		streamDesc.pPipelineStateSubobjectStream = &psoStream;
		streamDesc.SizeInBytes = sizeof(psoStream);

		hr = m_pDevice->CreatePipelineState(
			&streamDesc,
			IID_PPV_ARGS(m_pMeshletAABB_PSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreatePipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // 汎用ダウンサンプルパス用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"DownsamplePS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_DownsampleRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_DownsampleRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_BloomSetupTarget[0].GetRTVDesc().Format; // TODO:フォーマットの指定は必要なのでとりあえず

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pDownsamplePSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // 汎用フィルタ用ルートシグニチャとパイプラインステートの生成
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"FilterPS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_FilterRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_FilterRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_BloomHorizontalTarget[0].GetRTVDesc().Format; // TODO:フォーマットの指定は必要なのでとりあえず

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pFilterPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

    // バックバッファ描画用ルートシグニチャとパイプラインステートの生成
	// DXGIフォーマットを指定する必要があるので一般のテクスチャコピー用にはできなかった
	{
		std::wstring vsPath;
		std::wstring psPath;

		if (!SearchFilePath(L"QuadVS.cso", vsPath))
		{
			ELOG("Error : Vertex Shader Not Found");
			return false;
		}

		if (!SearchFilePath(L"SampleTexturePS.cso", psPath))
		{
			ELOG("Error : Pixel Shader Not Found");
			return false;
		}

		ComPtr<ID3DBlob> pVSBlob;
		ComPtr<ID3DBlob> pPSBlob;

		HRESULT hr = D3DReadFileToBlob(vsPath.c_str(), pVSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", vsPath.c_str());
			return false;
		}

		hr = D3DReadFileToBlob(psPath.c_str(), pPSBlob.GetAddressOf());
		if (FAILED(hr))
		{
			ELOG("Error : D3DReadFileToBlob Failed. path = %ls", psPath.c_str());
			return false;
		}

		ComPtr<ID3DBlob> pRSBlob;
		hr = D3DGetBlobPart(pPSBlob->GetBufferPointer(), pPSBlob->GetBufferSize(), D3D_BLOB_ROOT_SIGNATURE, 0, &pRSBlob);
		if (FAILED(hr))
		{
			ELOG("Error : D3DGetBlobPart Failed. path = %ls", psPath.c_str());
			return false;
		}

		if (!m_BackBufferRootSig.Init(m_pDevice.Get(), pRSBlob))
		{
			ELOG("Error : RootSignature::Init() Failed.");
			return false;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = SSPassPSODescCommon;
		desc.pRootSignature = m_BackBufferRootSig.GetPtr();
		desc.VS.pShaderBytecode = pVSBlob->GetBufferPointer();
		desc.VS.BytecodeLength = pVSBlob->GetBufferSize();
		desc.PS.pShaderBytecode = pPSBlob->GetBufferPointer();
		desc.PS.BytecodeLength = pPSBlob->GetBufferSize();
		desc.RTVFormats[0] = m_BackBuffer[0].GetRTVDesc().Format;

		hr = m_pDevice->CreateGraphicsPipelineState(
			&desc,
			IID_PPV_ARGS(m_pBackBufferPSO.GetAddressOf())
		);
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateGraphicsPipelineState Failed. retcode = 0x%x", hr);
			return false;
		}
	}

	// スクリーンスペースパス用頂点バッファの生成
	{
		struct Vertex
		{
			float px;
			float py;
			float tx;
			float ty;
		};

		if (!m_QuadVB.Init<Vertex>(m_pDevice.Get(), 3 * sizeof(Vertex)))
		{
			ELOG("Error : VertexBuffer::Init Failed.");
			return false;
		}

		Vertex* ptr = m_QuadVB.Map<Vertex>();
		assert(ptr != nullptr);
		ptr[0].px = -1.0f; ptr[0].py = 1.0f; ptr[0].tx = 0.0f; ptr[0].ty = 0.0f;
		ptr[1].px = 3.0f; ptr[1].py = 1.0f; ptr[1].tx = 2.0f; ptr[1].ty = 0.0f;
		ptr[2].px = -1.0f; ptr[2].py = -3.0f; ptr[2].tx = 0.0f; ptr[2].ty = 2.0f;
		m_QuadVB.Unmap();
	}

	// HCB作成パス用定数バッファの作成
	{
		if (!m_HCB_CB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbHZB))) // HZBと同じ構造体
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		uint32_t mip0SizeX = (uint32_t)m_HCB_Target.GetDesc().Width;
		uint32_t mip0SizeY = (uint32_t)m_HCB_Target.GetDesc().Height;

		CbHZB* ptr = m_HCB_CB.GetPtr<CbHZB>();
		ptr->DstMip0Width = mip0SizeX;
		ptr->DstMip0Height = mip0SizeY;
		ptr->HeightScale = (float)m_Width / m_Height;
		ptr->NumOutputMip = HCB_MAX_NUM_OUTPUT_MIP; // 使わない
	}

	// HZB作成パス用定数バッファの作成
	{
		uint32_t mip0SizeX = (uint32_t)m_HZB_Target.GetDesc().Width;
		uint32_t mip0SizeY = (uint32_t)m_HZB_Target.GetDesc().Height;
		uint32_t numMips = (uint32_t)log2f((float)DirectX::XMMax(mip0SizeX, mip0SizeY));
		uint32_t numDrawCall = DivideAndRoundUp(numMips, HZB_MAX_NUM_OUTPUT_MIP);
		m_pHZB_CBs.reserve(numDrawCall);

		for (uint32_t i = 0; i < numDrawCall; i++)
		{
			ConstantBuffer* cb = new (std::nothrow) ConstantBuffer();
			if (cb == nullptr)
			{
				ELOG("Error : Out of memory.");
				return false;
			}

			if (!cb->Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbHZB)))
			{
				ELOG("Error : ConstantBuffer::Init() Failed.");
				return false;
			}

			CbHZB* ptr = cb->GetPtr<CbHZB>();
			if (i == 0)
			{
				ptr->DstMip0Width = mip0SizeX;
				ptr->DstMip0Height = mip0SizeY;
				// 幅方向にフィットさせるルールとする
				ptr->HeightScale = (float)m_Width / m_Height;
				ptr->NumOutputMip = DirectX::XMMin(numMips, HZB_MAX_NUM_OUTPUT_MIP);
			}
			else
			{
				ptr->DstMip0Width = mip0SizeX >> (HZB_MAX_NUM_OUTPUT_MIP * i);
				ptr->DstMip0Height = mip0SizeY >> (HZB_MAX_NUM_OUTPUT_MIP * i);
				// 2回目のドローコールからはSceneDepthでなく1回目の出力MipのMipレベル最大のものをサンプルする
				ptr->HeightScale = 1;
				ptr->NumOutputMip = DirectX::XMMin(numMips - HZB_MAX_NUM_OUTPUT_MIP * i, HZB_MAX_NUM_OUTPUT_MIP);
			}

			m_pHZB_CBs.push_back(cb);
		}
	}

	// ObjectVelocity用定数バッファの作成
	for (uint32_t i = 0; i < FRAME_COUNT; i++)
	{
		if (!m_ObjectVelocityCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbObjectVelocity)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbObjectVelocity* ptr = m_ObjectVelocityCB[i].GetPtr<CbObjectVelocity>();
		ptr->CurWVPWithJitter = Matrix::Identity;
		ptr->CurWVPNoJitter = Matrix::Identity;
		ptr->PrevWVPNoJitter = Matrix::Identity;
	}

	// CameraVelocity用定数バッファの作成
	for (uint32_t i = 0; i < FRAME_COUNT; i++)
	{
		if (!m_CameraVelocityCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbCameraVelocity)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbCameraVelocity* ptr = m_CameraVelocityCB[i].GetPtr<CbCameraVelocity>();
		ptr->ClipToPrevClip = Matrix::Identity;
	}

	// SSAO準備パス用定数バッファの作成
	{
		if (!m_SSAOSetupCB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbSSAOSetup)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbSSAOSetup* ptr = m_SSAOSetupCB.GetPtr<CbSSAOSetup>();
		ptr->Width = m_Width;
		ptr->Height = m_Height;
		ptr->Near = CAMERA_NEAR;
	}

	// SSAO半解像度用定数バッファの作成
	for (uint32_t i = 0; i < FRAME_COUNT; i++)
	{
		if (!m_SSAO_HalfResCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbSSAO)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbSSAO* ptr = m_SSAO_HalfResCB[i].GetPtr<CbSSAO>();
		ptr->ViewMatrix = Matrix::Identity;
		ptr->InvProjMatrix = Matrix::Identity;
		ptr->Width = (int)m_SSAO_HalfResTarget.GetDesc().Width;
		ptr->Height = (int)m_SSAO_HalfResTarget.GetDesc().Height;
		ptr->RandomationSize = Vector2((float)m_SSAO_RandomizationTex.GetDesc().Width, (float)m_SSAO_RandomizationTex.GetDesc().Height);
		// UE5は%8しているが0-10までループするのでそのままで扱っている。またUE5はRandomationSize.Widthだけで割ってるがy側はHeightで割るのが自然なのでそうしている
		ptr->TemporalOffset = (float)m_TemporalAASampleIndex * Vector2(2.48f, 7.52f) / ptr->RandomationSize;
		ptr->Near = CAMERA_NEAR;
		ptr->InvTanHalfFov = 1.0f / tanf(DirectX::XMConvertToRadians(CAMERA_FOV_Y_DEGREE));
		ptr->Contrast = m_SSAO_Contrast;
		ptr->Intensity = m_SSAO_Intensity;
	}

	// SSAOフル解像度用定数バッファの作成 // TODO: 上の半解像度と設定処理が冗長
	for (uint32_t i = 0; i < FRAME_COUNT; i++)
	{
		if (!m_SSAO_FullResCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbSSAO)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbSSAO* ptr = m_SSAO_FullResCB[i].GetPtr<CbSSAO>();
		ptr->ViewMatrix = Matrix::Identity;
		ptr->InvProjMatrix = Matrix::Identity;
		ptr->Width = m_Width;
		ptr->Height = m_Height;
		ptr->RandomationSize = Vector2((float)m_SSAO_RandomizationTex.GetDesc().Width, (float)m_SSAO_RandomizationTex.GetDesc().Height);
		// UE5は%8しているが0-10までループするのでそのままで扱っている。またUE5はRandomationSize.Widthだけで割ってるがy側はHeightで割るのが自然なのでそうしている
		ptr->TemporalOffset = (float)m_TemporalAASampleIndex * Vector2(2.48f, 7.52f) / ptr->RandomationSize;
		ptr->Near = CAMERA_NEAR;
		ptr->InvTanHalfFov = 1.0f / tanf(DirectX::XMConvertToRadians(CAMERA_FOV_Y_DEGREE));
		ptr->Contrast = m_SSAO_Contrast;
		ptr->Intensity = m_SSAO_Intensity;
	}

	// SSGIパス用定数バッファの作成
	{
		if (!m_SSGI_CB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbSSGI)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbSSGI* ptr = m_SSGI_CB.GetPtr<CbSSGI>();
		ptr->ProjMatrix = Matrix::Identity;
		ptr->VRotPMatrix = Matrix::Identity;
		ptr->InvVRotPMatrix = Matrix::Identity;
		ptr->Near = CAMERA_NEAR;
		ptr->Width = (int)m_SSGI_Target.GetDesc().Width;
		ptr->Height = m_SSGI_Target.GetDesc().Height;
		ptr->FrameSampleIndex = m_TemporalAASampleIndex;
		ptr->Intensity = m_SSGI_Intensity;
	}

	// SSGI_Denoiseパス用定数バッファの作成
	{
		if (!m_SSGI_DenoiseCB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbSSGI)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbSSGI_Denoise* ptr = m_SSGI_DenoiseCB.GetPtr<CbSSGI_Denoise>();
		ptr->Width = (int)m_SSGI_DenoiseTarget.GetDesc().Width;
		ptr->Height = m_SSGI_DenoiseTarget.GetDesc().Height;
	}

	// SSR用定数バッファの作成
	{
		if (!m_SSR_CB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbSSR)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbSSR* ptr = m_SSR_CB.GetPtr<CbSSR>();
		ptr->ProjMatrix = Matrix::Identity;
		ptr->VRotPMatrix = Matrix::Identity;
		ptr->InvVRotPMatrix = Matrix::Identity;
		ptr->Near = CAMERA_NEAR;
		ptr->Width = m_Width;
		ptr->Height = m_Height;
		ptr->FrameSampleIndex = m_TemporalAASampleIndex;
		ptr->Intensity = m_SSR_Intensity;
		ptr->bDebugViewSSR = m_debugViewSSR ? 1 : 0;
	}

	// VolumetricFog用定数バッファの作成
	if (m_drawSponza)
	{
		if (!m_VolumetricFogCB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbVolumetricFog)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbVolumetricFog* ptr = m_VolumetricFogCB.GetPtr<CbVolumetricFog>();
		ptr->InvVRotPMatrix = Matrix::Identity;
		ptr->ClipToPrevClip = Matrix::Identity;
		ptr->GridSizeX = (int)m_VolumetricFogScatteringTarget[m_FrameIndex].GetDesc().Width;
		ptr->GridSizeY = m_VolumetricFogScatteringTarget[m_FrameIndex].GetDesc().Height;
		ptr->GridSizeZ = m_VolumetricFogScatteringTarget[m_FrameIndex].GetDesc().DepthOrArraySize;
		ptr->Near = VOLUMETRIC_FOG_FROXEL_NEAR;
		ptr->Far = VOLUMETRIC_FOG_FROXEL_FAR;
		ptr->FrameJitterOffsetValue = VolumetricFogTemporalRandom(m_FrameNumber);
		ptr->DirectionalLightScatteringIntensity = m_directionalLightVolumetricFogScatteringIntensity;
		ptr->SpotLightScatteringIntensity = m_spotLightVolumetricFogScatteringIntensity;
	}

	// TemporalAA用定数バッファの作成
	for (uint32_t i = 0; i < FRAME_COUNT; i++)
	{
		if (!m_TemporalAA_CB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbTemporalAA)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbTemporalAA* ptr = m_TemporalAA_CB[i].GetPtr<CbTemporalAA>();
		ptr->Width = m_Width;
		ptr->Height = m_Height;
		ptr->bEnableTemporalAA = (IsEnableTemporalAA() ? 1 : 0);

		// Referenced UE.
		float temporalJitetrPixelsX;
		float temporalJitetrPixelsY;
		CalculateTemporalJitterPixels(m_TemporalAASampleIndex, temporalJitetrPixelsX, temporalJitetrPixelsY);

		float totalWeight = 0;
		for (uint32_t sample = 0; sample < TEMPORAL_AA_NUM_PLUS_SAMPLE; sample++)
		{
			float pixelOffsetX = TEMPORAL_AA_NEIGHBORHOOD_SAMPLE_OFFSETS[sample][0] - temporalJitetrPixelsX;
			float pixelOffsetY = TEMPORAL_AA_NEIGHBORHOOD_SAMPLE_OFFSETS[sample][1] - temporalJitetrPixelsY;
			// Gaussian fit to Blackman-Haris filter. Sigma = 0.47
			float currWeight = expf(-2.29f * (pixelOffsetX * pixelOffsetX + pixelOffsetY * pixelOffsetY));

			//TODO: Vector4に[]演算子が無いので分岐で書くしかない
			if (sample % 4 == 0)
			{
				ptr->PlusWeights[sample / 4].x = currWeight;
			}
			else if (sample % 4 == 1)
			{
				ptr->PlusWeights[sample / 4].y = currWeight;
			}
			else if (sample % 4 == 2)
			{
				ptr->PlusWeights[sample / 4].z = currWeight;
			}
			else // sample % 4 == 3
			{
				ptr->PlusWeights[sample / 4].w = currWeight;
			}

			totalWeight += currWeight;
		}

		for (uint32_t j = 0; j < TEMPORAL_AA_NUM_PLUS_VECTOR4; j++)
		{
			ptr->PlusWeights[j] /= totalWeight;
		}
	}

	// MotionBlur用定数バッファの作成
	{
		if (!m_MotionBlurCB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbMotionBlur)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbMotionBlur* ptr = m_MotionBlurCB.GetPtr<CbMotionBlur>();
		ptr->Width = m_Width;
		ptr->Height = m_Height;
		ptr->Scale = m_motionBlurScale;
	}

	// Bloom後工程用定数バッファの作成

	// UEのデフォルト値を参考にした
	static constexpr float BLOOM_INTENSITY = 0.675f;
	static constexpr uint32_t BLOOM_GAUSSIAN_KERNEL_RADIUS[BLOOM_NUM_DOWN_SAMPLE] = {256, 120, 40, 8, 4, 2};
	static constexpr float BLOOM_TINTS[BLOOM_NUM_DOWN_SAMPLE] = {0.3465f, 0.138f, 0.1176f, 0.066f, 0.066f, 0.061f};

	for (uint32_t i = 0; i < BLOOM_NUM_DOWN_SAMPLE; i++) // ドローコールの数だけ用意する
	{
		float uvOffsets[GAUSSIAN_FILTER_SAMPLES] = {0};
		float weights[GAUSSIAN_FILTER_SAMPLES] = {0};
		uint32_t numSample = Compute1DGaussianFilterKernel(BLOOM_GAUSSIAN_KERNEL_RADIUS[i], uvOffsets, weights);

		// 定数バッファは低解像度からやっていくドローコール順でなく、m_BloomSetupTarget[]の順に
		// 高解像度から定義している

		{
			if (!m_BloomHorizontalCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbFilter)))
			{
				ELOG("Error : ConstantBuffer::Init() Failed.");
				return false;
			}

			CbFilter* ptr = m_BloomHorizontalCB[i].GetPtr<CbFilter>();
			for (uint32_t j = 0; j < GAUSSIAN_FILTER_SAMPLES / 2; j++)
			{
				ptr->SampleOffsets[j] = Vector4(uvOffsets[2 * j] / m_BloomSetupTarget[i].GetDesc().Width, 0.0f, uvOffsets[2 * j + 1] / m_BloomSetupTarget[i].GetDesc().Width, 0.0f);
			}

			for (uint32_t j = 0; j < GAUSSIAN_FILTER_SAMPLES; j++)
			{
				ptr->SampleWeights[j] = Vector4(weights[j]); // RGBAすべてウェイトは同じ
			}

			ptr->NumSample = numSample;
			ptr->bEnableAdditveTexture = false;
		}

		{
			if (!m_BloomVerticalCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbFilter)))
			{
				ELOG("Error : ConstantBuffer::Init() Failed.");
				return false;
			}

			CbFilter* ptr = m_BloomVerticalCB[i].GetPtr<CbFilter>();
			for (uint32_t j = 0; j < GAUSSIAN_FILTER_SAMPLES / 2; j++)
			{
				ptr->SampleOffsets[j] = Vector4(0.0f, uvOffsets[2 * j] / m_BloomSetupTarget[i].GetDesc().Height, 0.0f, uvOffsets[2 * j + 1] / m_BloomSetupTarget[i].GetDesc().Height);
			}

			for (uint32_t j = 0; j < GAUSSIAN_FILTER_SAMPLES; j++)
			{
				ptr->SampleWeights[j] = Vector4(weights[j]) * BLOOM_INTENSITY * BLOOM_TINTS[i] / BLOOM_NUM_DOWN_SAMPLE; // RGBAすべてウェイトは同じ
			}

			ptr->NumSample = numSample;
			ptr->bEnableAdditveTexture = (i < BLOOM_NUM_DOWN_SAMPLE - 1);
		}
	}

	// トーンマップ用定数バッファの作成
	for (uint32_t i = 0; i < FRAME_COUNT; i++)
	{
		if (!m_TonemapCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbTonemap)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbTonemap* ptr = m_TonemapCB[i].GetPtr<CbTonemap>();
		ptr->BloomIntensity = m_BloomIntensity;
	}

	// FXAA用定数バッファの作成
	{
		if (!m_FXAA_CB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbFXAA)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbFXAA* ptr = m_FXAA_CB.GetPtr<CbFXAA>();
		ptr->Width = m_Width;
		ptr->Height = m_Height;
		ptr->bEnableFXAA = (m_enableFXAA ? 1 : 0);
		ptr->bEnableFXAAHighQuality = (m_enableFXAA_HighQuality ? 1 : 0);
	}

	// 汎用ダウンサンプルパス用定数バッファの作成
	for (uint32_t i = 0; i < BLOOM_NUM_DOWN_SAMPLE - 1; i++) // ドローコールの数だけ用意する
	{
		if (!m_DownsampleCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbDownsample)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbDownsample* ptr = m_DownsampleCB[i].GetPtr<CbDownsample>();
		ptr->SrcWidth = (int)m_BloomSetupTarget[i].GetDesc().Width;
		ptr->SrcHeight = (int)m_BloomSetupTarget[i].GetDesc().Height;
	}

	// バックバッファ描画用の定数バッファの作成
	{
		if (!m_BackBufferCB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbSampleTexture)))
		{
			ELOG("Error : ConstantBuffer::Init() Failed.");
			return false;
		}

		CbSampleTexture* ptr = m_BackBufferCB.GetPtr<CbSampleTexture>();
		ptr->bOnlyRedChannel = 1;
		ptr->Contrast = 1.0f;
		ptr->Scale = 1.0f;
		ptr->Bias = 0.0f;
	}

	// シャドウマップとシーンの変換行列用の定数バッファの作成
	{
		// モデルのサイズから目分量で決めている
		float zNear = 0.0f;
		float zFar = 40.0f;
		float widthHeight = 40.0f;

		//const Matrix& matrix = Matrix::CreateRotationY(m_RotateAngle);
		const Matrix& matrix = Matrix::Identity;
		Vector3 dirLightForward = Vector3::TransformNormal(Vector3(-1.0f, -10.0f, -1.0f), matrix);
		dirLightForward.Normalize();

		const Matrix& dirLightShadowView = Matrix::CreateLookAt(Vector3::Zero - dirLightForward * (zFar - zNear) * 0.5f, Vector3::Zero, Vector3::UnitY);
		const Matrix& dirLightShadowProj = Matrix::CreateOrthographic(widthHeight, widthHeight, zNear, zFar);
		const Matrix& dirLightShadowViewProj = dirLightShadowView * dirLightShadowProj; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()

		for (uint32_t i = 0u; i < FRAME_COUNT; i++)
		{
			if (!m_DirLightCameraCB[i].Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbCamera)))
			{
				ELOG("Error : ConstantBuffer::Init() Failed.");
				return false;
			}

			CbCamera* ptr = m_DirLightCameraCB[m_FrameIndex].GetPtr<CbCamera>();
			ptr->ViewProj = dirLightShadowViewProj;
		}

		{
			if (!m_ShadowTransformCB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbShadowTransform), L"CbShadowTransform"))
			{
				ELOG("Error : ConstantBuffer::Init() Failed.");
				return false;
			}

			CbShadowTransform* ptr = m_ShadowTransformCB.GetPtr<CbShadowTransform>();

			// プロジェクション座標の[-1,-1]*[-1,1]*[0,1]をシャドウマップ用座標[0,1]*[1,0]*[0,1]に変換する
			const Matrix& toShadowMap = Matrix::CreateScale(0.5f, -0.5f, 1.0f) * Matrix::CreateTranslation(0.5f, 0.5f, 0.0f);
			// World行列はMatrix::Identityとする
			ptr->WorldToDirLightShadowMap = dirLightShadowViewProj * toShadowMap; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()

			if (m_drawSponza)
			{
				ptr->WorldToSpotLight1ShadowMap = m_SpotLightCameraCB[0].GetPtr<CbCamera>()->ViewProj * toShadowMap; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
				ptr->WorldToSpotLight2ShadowMap = m_SpotLightCameraCB[1].GetPtr<CbCamera>()->ViewProj * toShadowMap; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
				ptr->WorldToSpotLight3ShadowMap = m_SpotLightCameraCB[2].GetPtr<CbCamera>()->ViewProj * toShadowMap; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
			}
		}
	}

	if (m_drawSponza)
	{
		// スポットライトのシャドウマップの作成
		{
			ID3D12GraphicsCommandList* pCmd = m_CommandList.Reset();

			ID3D12DescriptorHeap* const pHeaps[] = {
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE]->GetHeap()
			};

			pCmd->SetDescriptorHeaps(1, pHeaps);
			
			pCmd->RSSetViewports(1, &m_SpotLightShadowMapViewport);
			pCmd->RSSetScissorRects(1, &m_SpotLightShadowMapScissor);

			for (uint32_t i = 0u; i < NUM_SPOT_LIGHTS; i++)
			{
				DirectX::TransitionResource(pCmd, m_SpotLightShadowMapTarget[i].GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);

				const DescriptorHandle* handleDSV = m_SpotLightShadowMapTarget[i].GetHandleDSV();

				pCmd->OMSetRenderTargets(0, nullptr, FALSE, &handleDSV->HandleCPU);

				m_SpotLightShadowMapTarget[i].ClearView(pCmd);

				// TODO:PSOがOpaqueとMaskで切り替わっているのでライトごとでなくまとめるべきかも
				DrawSpotLightShadowMap(pCmd, i);

				DirectX::TransitionResource(pCmd, m_SpotLightShadowMapTarget[i].GetResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
			}

			pCmd->Close();

			ID3D12CommandList* pLists[] = {pCmd};
			m_pQueue->ExecuteCommandLists(1, pLists);

			// Wait command queue finishing.
			m_Fence.Wait(m_pQueue.Get(), INFINITE);
		}

		// スカイボックス初期化
		{
			if (!m_SkyBox.InitSkyAtmosphere
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				m_SceneColorTarget.GetRTVDesc().Format,
				m_GBufferNormalTarget.GetRTVDesc().Format,
				m_GBufferMetallicRoughnessTarget.GetRTVDesc().Format,
				m_SceneDepthTarget.GetDSVDesc().Format,
				SKY_VIEW_LUT_WIDTH,
				SKY_VIEW_LUT_HEIGHT,
				PLANET_BOTTOM_RADIUS_KM,
				PLANET_TOP_RADIUS_KM
			))
			{
				ELOG("Error : SkyBox::Init() Failed.");
				return false;
			}
		}
	}
	else
	{
		// スフィアマップロード
		{
			DirectX::ResourceUploadBatch batch(m_pDevice.Get());

			batch.Begin();

			{
				std::wstring sphereMapPath;
				if (!SearchFilePathW(L"../res/Environments/Cannon_Exterior.dds", sphereMapPath))
				{
					ELOG("Error : File Not Found.");
					return false;
				}

				if (!m_SphereMap.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sphereMapPath.c_str(), false, batch))
				{
					ELOG("Error : Texture::Init() Failed.");
					return false;
				}
			}

			std::future<void> future = batch.End(m_pQueue.Get());
			future.wait();
		}

		// スフィアマップコンバータ初期化
		{
			if (!m_SphereMapConverter.Init
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RTV],
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				m_SphereMap.GetResource()->GetDesc()
			))
			{
				ELOG("Error : SphereMapConverter::Init() Failed.");
				return false;
			}
		}

		// IBLベイカーの生成
		{
			if (!m_IBLBaker.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], m_pPool[POOL_TYPE_RTV]))
			{
				ELOG("Error : IBLBaker::Init() Failed.");
				return false;
			}
		}

		// IBLキューブマップベイク
		{
			ID3D12GraphicsCommandList* pCmd = m_CommandList.Reset();

			ID3D12DescriptorHeap* const pHeaps[] = {
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE]->GetHeap()
			};

			pCmd->SetDescriptorHeaps(1, pHeaps);

			m_SphereMapConverter.DrawToCube(pCmd, m_SphereMap.GetHandleSRVPtr()->HandleGPU);

			const D3D12_RESOURCE_DESC& desc = m_SphereMapConverter.GetCubeMapDesc();
			const D3D12_GPU_DESCRIPTOR_HANDLE& handle = m_SphereMapConverter.GetHandleGPU();

			m_IBLBaker.IntegrateDFG(pCmd);

			m_IBLBaker.IntegrateLD(pCmd, uint32_t(desc.Width), desc.MipLevels, handle);

			pCmd->Close();

			ID3D12CommandList* pLists[] = {pCmd};
			m_pQueue->ExecuteCommandLists(1, pLists);

			// Wait command queue finishing.
			m_Fence.Wait(m_pQueue.Get(), INFINITE);
		}

		// IBLバッファの設定
		{
			if (!m_IBL_CB.Init(m_pDevice.Get(), m_pPool[POOL_TYPE_RES_GPU_VISIBLE], sizeof(CbIBL), L"CbIBL"))
			{
				ELOG("Error : ConstantBuffer::Init() Failed.");
				return false;
			}

			CbIBL* ptr = m_IBL_CB.GetPtr<CbIBL>();
			ptr->TextureSize = m_IBLBaker.LDTextureSize; // TODO:DFGTextureSizeはLDTextureSizeの2倍あるのにいいのか？
			ptr->MipCount = m_IBLBaker.MipCount;
			ptr->LightIntensity = 1.0f;
		}

		// スカイボックス初期化
		{
			if (!m_SkyBox.InitEnvironmentCubeMap
			(
				m_pDevice.Get(),
				m_pPool[POOL_TYPE_RES_GPU_VISIBLE],
				m_SceneColorTarget.GetRTVDesc().Format,
				m_GBufferNormalTarget.GetRTVDesc().Format,
				m_GBufferMetallicRoughnessTarget.GetRTVDesc().Format,
				m_SceneDepthTarget.GetDSVDesc().Format
			))
			{
				ELOG("Error : SkyBox::Init() Failed.");
				return false;
			}
		}
	}

	if (m_usePathTracing)
	{
		ID3D12GraphicsCommandList4* pCmd = m_CommandList.Reset();

		static const WCHAR* HIT_GROUP_NAME = L"HitGroup";
		static const WCHAR* RAY_GEN_SHADER_ENTRY_NAME = L"rayGeneration";
		static const WCHAR* MISS_SHADER_ENTRY_NAME = L"miss";
		static const WCHAR* ANY_HIT_SHADER_ENTRY_NAME = L"anyHit";
		static const WCHAR* CLOSEST_HIT_SHADER_ENTRY_NAME = L"closestHit";

		std::vector<D3D12_STATE_SUBOBJECT> subObjects;
		// back()を参照で保持するコードがあるのでreallocateが起きないように十分な量をreserveしておく
		// これをやりたくなけばreallocateが起きないように固定サイズ配列にするしかない
		subObjects.reserve(20);

		// DXIL LibraryのSubObjectを作成
		D3D12_DXIL_LIBRARY_DESC dxilLibDesc;
		ComPtr<IDxcBlob> pLSBlob;
		{
			D3D12_EXPORT_DESC exportDescs[4];
			exportDescs[0].Name = RAY_GEN_SHADER_ENTRY_NAME;
			exportDescs[0].ExportToRename = nullptr;
			exportDescs[0].Flags = D3D12_EXPORT_FLAG_NONE;
			exportDescs[1].Name = MISS_SHADER_ENTRY_NAME;
			exportDescs[1].ExportToRename = nullptr;
			exportDescs[1].Flags = D3D12_EXPORT_FLAG_NONE;
			exportDescs[2].Name = ANY_HIT_SHADER_ENTRY_NAME;
			exportDescs[2].ExportToRename = nullptr;
			exportDescs[2].Flags = D3D12_EXPORT_FLAG_NONE;
			exportDescs[3].Name = CLOSEST_HIT_SHADER_ENTRY_NAME;
			exportDescs[3].ExportToRename = nullptr;
			exportDescs[3].Flags = D3D12_EXPORT_FLAG_NONE;

			std::wstring lsPath;
			if (!SearchFilePath(L"PathTracing.hlsl", lsPath))
			{
				ELOG("Error : Library Shader Not Found");
				return false;
			}

			std::vector<const wchar_t*> compileArgs =
			{
				L"-T lib_6_10", // CLAS対応のためここだけSM6.10にする
				L"-I", L"../res",
	#if defined(DEBUG) || defined(_DEBUG)
				L"-Zi",
				L"-Qembed_debug",
				L"-Od"
	#endif
			};
			if (m_useNvCLAS)
			{
				compileArgs.push_back(L"-D USE_CLAS");
			}

			if (!m_ShaderCompiler.Compile(lsPath.c_str(), compileArgs, pLSBlob))
			{
				ELOG("Error : ShaderCompiler::Compile() Failed. path = %ls", lsPath.c_str());
				return false;
			}

			D3D12_STATE_SUBOBJECT subObj;
			dxilLibDesc.DXILLibrary.pShaderBytecode = pLSBlob->GetBufferPointer();
			dxilLibDesc.DXILLibrary.BytecodeLength = pLSBlob->GetBufferSize();
			dxilLibDesc.NumExports = 4;
			dxilLibDesc.pExports = exportDescs;

			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
			subObj.pDesc = &dxilLibDesc;
			subObjects.emplace_back(subObj);
		}

		// HitGroupのSubObjectを作成
		D3D12_HIT_GROUP_DESC hitGroupDesc;
		{
			hitGroupDesc.HitGroupExport = HIT_GROUP_NAME;
			hitGroupDesc.Type = D3D12_HIT_GROUP_TYPE_TRIANGLES;
			hitGroupDesc.AnyHitShaderImport = ANY_HIT_SHADER_ENTRY_NAME;
			hitGroupDesc.ClosestHitShaderImport = CLOSEST_HIT_SHADER_ENTRY_NAME;
			hitGroupDesc.IntersectionShaderImport = nullptr;

			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP;
			subObj.pDesc = &hitGroupDesc;
			subObjects.emplace_back(subObj);
		}

		// RayGenシェーダのLocal Root SignatureのSubObjectを作成
		RootSignature rayGenRootSig;
		ID3D12RootSignature* pRayGenRootSig = nullptr;
		{
			RootSignature::Desc desc;
			desc.Begin()
				.AddUAV(ShaderStage::ALL, 0)
				.AddUAV(ShaderStage::ALL, 1)
				.AddUAV(ShaderStage::ALL, 2)
				.AddUAV(ShaderStage::ALL, 3)
				.AddUAV(ShaderStage::ALL, 4)
				.SetLocalRootSignature()
				.End();

			if (!rayGenRootSig.Init(m_pDevice.Get(), desc.GetDesc()))
			{
				ELOG("Error : RootSignature::Init() Failed");
				return false;
			}

			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
			// なぜかID3D12RootSignature*の変数を保持せねばならない
			pRayGenRootSig = rayGenRootSig.GetPtr();
			subObj.pDesc = &pRayGenRootSig;
			subObjects.emplace_back(subObj);
		}

		// RayGenシェーダのExport AssociationのSubObjectを作成
		D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION rayGenExpAssociation;
		{
			rayGenExpAssociation.pSubobjectToAssociate = &subObjects.back();
			rayGenExpAssociation.NumExports = 1;
			rayGenExpAssociation.pExports = &RAY_GEN_SHADER_ENTRY_NAME;

			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
			subObj.pDesc = &rayGenExpAssociation;
			subObjects.emplace_back(subObj);
		}

		// MissシェーダのLocal Root SignatureのSubObjectを作成
		RootSignature missRootSig;
		ID3D12RootSignature* pMissRootSig = nullptr;
		{
			RootSignature::Desc desc;
			desc.Begin()
				.SetLocalRootSignature()
				.End();

			if (!missRootSig.Init(m_pDevice.Get(), desc.GetDesc()))
			{
				ELOG("Error : RootSignature::Init() Failed");
				return false;
			}

			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
			pMissRootSig = missRootSig.GetPtr();
			subObj.pDesc = &pMissRootSig;
			subObjects.emplace_back(subObj);
		}

		// MissシェーダのExport AssociationのSubObjectを作成
		D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION missExpAssociation;
		{
			missExpAssociation.pSubobjectToAssociate = &subObjects.back();
			missExpAssociation.NumExports = 1;
			missExpAssociation.pExports = &MISS_SHADER_ENTRY_NAME;

			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
			subObj.pDesc = &missExpAssociation;
			subObjects.emplace_back(subObj);
		}

		// Any HitシェーダのLocal Root SignatureのSubObjectを作成
		RootSignature anyHitRootSig;
		ID3D12RootSignature* pAnyHitRootSig = nullptr;
		{
			RootSignature::Desc desc;
			desc.Begin()
				.AddStaticSampler(ShaderStage::ALL, 0, SamplerState::LinearWrap, 0)
				.SetLocalRootSignature()
				.End();

			if (!anyHitRootSig.Init(m_pDevice.Get(), desc.GetDesc()))
			{
				ELOG("Error : RootSignature::Init() Failed");
				return false;
			}

			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
			pAnyHitRootSig = anyHitRootSig.GetPtr();
			subObj.pDesc = &pAnyHitRootSig;
			subObjects.emplace_back(subObj);
		}

		// Any HitシェーダのExport AssociationのSubObjectを作成
		D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION anyHitExpAssociation;
		{
			anyHitExpAssociation.pSubobjectToAssociate = &subObjects.back();
			anyHitExpAssociation.NumExports = 1;
			anyHitExpAssociation.pExports = &ANY_HIT_SHADER_ENTRY_NAME;
			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
			subObj.pDesc = &anyHitExpAssociation;
			subObjects.emplace_back(subObj);
		}

		// Closest HitシェーダのLocal Root SignatureのSubObjectを作成
		RootSignature closestHitRootSig;
		ID3D12RootSignature* pClosestHitRootSig = nullptr;
		{
			RootSignature::Desc desc;
			desc.Begin()
				.AddStaticSampler(ShaderStage::ALL, 0, SamplerState::LinearWrap, 0)
				.SetLocalRootSignature()
				.End();

			if (!closestHitRootSig.Init(m_pDevice.Get(), desc.GetDesc()))
			{
				ELOG("Error : RootSignature::Init() Failed");
				return false;
			}

			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
			pClosestHitRootSig = closestHitRootSig.GetPtr();
			subObj.pDesc = &pClosestHitRootSig;
			subObjects.emplace_back(subObj);
		}

		// ClosestHitシェーダのExport AssociationのSubObjectを作成
		D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION closestHitExpAssociation;
		{
			closestHitExpAssociation.pSubobjectToAssociate = &subObjects.back();
			closestHitExpAssociation.NumExports = 1;
			closestHitExpAssociation.pExports = &CLOSEST_HIT_SHADER_ENTRY_NAME;

			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
			subObj.pDesc = &closestHitExpAssociation;
			subObjects.emplace_back(subObj);
		}

		// Shader Config（シェーダ間で受け渡すデータの上限サイズ情報）のSubObjectを作成
		D3D12_RAYTRACING_SHADER_CONFIG shaderConfig;
		{
			//struct Payload
			//{
			//		float3 color;
			//		float3 normal;
			//		float2 metallicRoughness;
			//		float3 emissive;
			//		float deviceZ;
			//};
			shaderConfig.MaxPayloadSizeInBytes = sizeof(float) * 12;

			// struct BuiltInTriangleIntersectionAttributes
			// {
			//		float2 barycentrics;
			// };
			shaderConfig.MaxAttributeSizeInBytes = sizeof(float) * 2;

			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
			subObj.pDesc = &shaderConfig;
			subObjects.emplace_back(subObj);
		}

		// ShaderConfigのExportAssociationのSubObjectを作成
		D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION shaderConfigExpAssociation;
		const WCHAR* shaderConfigExportNames[] = {
			RAY_GEN_SHADER_ENTRY_NAME,
			MISS_SHADER_ENTRY_NAME,
			ANY_HIT_SHADER_ENTRY_NAME,
			CLOSEST_HIT_SHADER_ENTRY_NAME,
		};
		{
			shaderConfigExpAssociation.pSubobjectToAssociate = &subObjects.back();
			shaderConfigExpAssociation.NumExports = 4;
			shaderConfigExpAssociation.pExports = shaderConfigExportNames;

			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
			subObj.pDesc = &shaderConfigExpAssociation;
			subObjects.emplace_back(subObj);
		}

		// Pipeline ConfigのSubObjectを作成
		D3D12_RAYTRACING_PIPELINE_CONFIG pipelineConfig;
		{
			// primary rayのみ 
			pipelineConfig.MaxTraceRecursionDepth = 1;

			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
			subObj.pDesc = &pipelineConfig;
			subObjects.emplace_back(subObj);
		}

		// Global Root SignatureのSubObjectを作成
		ID3D12RootSignature* pGlobalRootSig = nullptr;
		{
			RootSignature::Desc desc;
			desc.Begin()
				.AddCBV(ShaderStage::ALL, 0)
				.AddCBV(ShaderStage::ALL, 1)
				.AddCBV(ShaderStage::ALL, 2)
				.AddSRV(ShaderStage::ALL, 0);
			if (m_useNvCLAS)
			{
				desc.AddSRV(ShaderStage::ALL, 1)
					.AddUAV(ShaderStage::ALL, 10);
			}
			desc.HeapDirectlyIndexed()
				.End();

			if (!m_GlobalRootSig.Init(m_pDevice.Get(), desc.GetDesc()))
			{
				ELOG("Error : RootSignature::Init() Failed");
				return false;
			}

			D3D12_STATE_SUBOBJECT subObj;
			subObj.Type = D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
			pGlobalRootSig = m_GlobalRootSig.GetPtr();
			subObj.pDesc = &pGlobalRootSig;
			subObjects.emplace_back(subObj);
		}

		if (m_useNvCLAS)
		{
			assert(ShouldUseNvAPI());

            NVAPI_D3D12_SET_CREATE_PIPELINE_STATE_OPTIONS_PARAMS params = {};
            params.version = NVAPI_D3D12_SET_CREATE_PIPELINE_STATE_OPTIONS_PARAMS_VER;
            params.flags = NVAPI_D3D12_PIPELINE_CREATION_STATE_FLAGS_ENABLE_CLUSTER_SUPPORT;
            NvAPI_Status status = NvAPI_D3D12_SetCreatePipelineStateOptions(m_pDevice.Get(), &params);
			if (status != NVAPI_OK)
			{
				NvAPI_ShortString szError = {0};
				NvAPI_GetErrorMessage(status, szError);
				ELOG("Error : NvAPI_Initialize() Failed. status = %d, error message = %s", status, szError);
				return false;
			}
		}

		// RTPipelineのState Object作成
		{
			D3D12_STATE_OBJECT_DESC desc;
			desc.NumSubobjects = static_cast<UINT>(subObjects.size());
			desc.pSubobjects = subObjects.data();
			desc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
			HRESULT hr = m_pDevice->CreateStateObject(&desc, IID_PPV_ARGS(m_pStateObject.GetAddressOf()));
			if (FAILED(hr))
			{
				ELOG("Error : CreateStateObject() Failed");
				return false;
			}
		}

		// Shader Tableの作成
		{
			ComPtr<ID3D12StateObjectProperties> pStateObjProps;
			HRESULT hr = m_pStateObject->QueryInterface(IID_PPV_ARGS(pStateObjProps.GetAddressOf()));
			if (FAILED(hr))
			{
				ELOG("Error : ID3D12StateObjectProperties::QueryInterface() Failed");
				return false;
			}

			// RayGenシェーダのShader Tableを作成
			{
				// Local Root SignatureではSetComputeRootDescriptorTable()などでなくShaderTableにD3D12_GPU_DESCRIPTOR_HANDLEを書き込む方式となる
				std::vector<D3D12_GPU_DESCRIPTOR_HANDLE> handles;
				handles.reserve(5);
				handles.emplace_back(m_GBufferBaseColorTarget.GetHandleUAVs()[0]->HandleGPU);
				handles.emplace_back(m_GBufferNormalTarget.GetHandleUAVs()[0]->HandleGPU);
				handles.emplace_back(m_GBufferMetallicRoughnessTarget.GetHandleUAVs()[0]->HandleGPU);
				handles.emplace_back(m_GBufferEmissiveTarget.GetHandleUAVs()[0]->HandleGPU);
				handles.emplace_back(m_VBufferTarget.GetHandleUAVs()[0]->HandleGPU);

				size_t shaderTableSize = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES + handles.size() * sizeof(D3D12_GPU_DESCRIPTOR_HANDLE);
				shaderTableSize = AlignTo(shaderTableSize, D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT);

				// Map/Unmap()は現在のByteAddressBufferのD3D12_HEAP_TYPE_DEFAULTを使った実装では
				// 実行時エラーになるので別途アップロードバッファを使う書き込み方にする
				std::vector<uint8_t> shaderTblData(shaderTableSize);
				memcpy(shaderTblData.data(), pStateObjProps->GetShaderIdentifier(RAY_GEN_SHADER_ENTRY_NAME), D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
				memcpy(shaderTblData.data() + D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES, handles.data(), handles.size() * sizeof(D3D12_GPU_DESCRIPTOR_HANDLE));

				if (!m_RayGenShaderTableBB.InitAsByteAddressBuffer
				(
					m_pDevice.Get(),
					shaderTblData.size(),
					D3D12_RESOURCE_FLAG_NONE,
					nullptr,
					nullptr,
					nullptr
				))
				{
					ELOG("Error : Resource::InitAsByteAddressBuffer() Failed");
					return false;
				}

				if (!m_RayGenShaderTableBB.UploadBufferData(m_pDevice.Get(), pCmd, shaderTblData.size(), shaderTblData.data()))
				{
					ELOG("Error : Resource::UploadBufferTypeData() Failed.");
					return false;
				}
			}

			// MissシェーダのShader Tableを作成
			{
				size_t shaderTableSize = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
				shaderTableSize = AlignTo(shaderTableSize, D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT);

				// Map/Unmap()は現在のByteAddressBufferのD3D12_HEAP_TYPE_DEFAULTを使った実装では
				// 実行時エラーになるので別途アップロードバッファを使う書き込み方にする
				std::vector<uint8_t> shaderTblData(shaderTableSize);

				memcpy(shaderTblData.data(), pStateObjProps->GetShaderIdentifier(MISS_SHADER_ENTRY_NAME), D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);

				if (!m_MissShaderTableBB.InitAsByteAddressBuffer
				(
					m_pDevice.Get(),
					shaderTblData.size(),
					D3D12_RESOURCE_FLAG_NONE,
					nullptr,
					nullptr,
					nullptr
				))
				{
					ELOG("Error : Resource::InitAsByteAddressBuffer() Failed");
					return false;
				}

				if (!m_MissShaderTableBB.UploadBufferData(m_pDevice.Get(), pCmd, shaderTblData.size(), shaderTblData.data()))
				{
					ELOG("Error : Resource::UploadBufferTypeData() Failed.");
					return false;
				}
			}

			// HitGroupのShader Tableを作成
			{
				uint32_t shaderRecordCount = 0;
				if (m_useNvCLAS)
				{
					shaderRecordCount = static_cast<uint32_t>(m_MeshManager.GetMeshletCount());
				}
				else
				{
					shaderRecordCount = static_cast<uint32_t>(m_MeshManager.GetMeshCount());
				}

				m_HitGroupShaderRecordSize = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
				m_HitGroupShaderRecordSize = AlignTo(m_HitGroupShaderRecordSize, D3D12_RAYTRACING_SHADER_RECORD_BYTE_ALIGNMENT);

				size_t shaderTableSize = m_HitGroupShaderRecordSize * shaderRecordCount;
				shaderTableSize = AlignTo(shaderTableSize, D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT);

				std::vector<uint8_t> shaderTblData(shaderTableSize);
				memset(shaderTblData.data(), 0, shaderTableSize);

				void* pShaderId = pStateObjProps->GetShaderIdentifier(HIT_GROUP_NAME);

				for (uint32_t recordIdx = 0; recordIdx < shaderRecordCount; recordIdx++)
				{
					uint8_t* pDest = shaderTblData.data() + recordIdx * m_HitGroupShaderRecordSize;

					size_t copySize = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
					memcpy(pDest, pShaderId, copySize);
					pDest += copySize;
				}

				if (!m_HitGroupShaderTableBB.InitAsByteAddressBuffer
				(
					m_pDevice.Get(),
					shaderTblData.size(),
					D3D12_RESOURCE_FLAG_NONE,
					nullptr,
					nullptr,
					nullptr
				))
				{
					ELOG("Error : Resource::InitAsByteAddressBuffer() Failed");
					return false;
				}

				// Map/Unmap()は現在のByteAddressBufferのD3D12_HEAP_TYPE_DEFAULTを使った実装では
				// 実行時エラーになるので別途アップロードバッファを使う書き込み方にする
				if (!m_HitGroupShaderTableBB.UploadBufferData(m_pDevice.Get(), pCmd, shaderTblData.size(), shaderTblData.data()))
				{
					ELOG("Error : Resource::UploadBufferTypeData() Failed.");
					return false;
				}
			}
		}

		pCmd->Close();
		ID3D12CommandList* pLists[] = {pCmd};
		m_pQueue->ExecuteCommandLists(1, pLists);
		// Wait command queue finishing.
		m_Fence.Wait(m_pQueue.Get(), INFINITE);

		if (ShouldUseNvAPI())
		{
			NvAPI_D3D12_FlushRaytracingValidationMessages(m_pDevice.Get());
		}
	}

	return true;
}

void SampleApp::OnTerm()
{
	m_ShaderCompiler.Term();

	// imgui終了処理
	if (ImGui::GetCurrentContext() != nullptr)
	{
		// https://github.com/ocornut/imgui/wiki/Getting-Started#example-if-you-are-using-raw-win32-api--directx12を参考にしている
		ImGui_ImplDX12_Shutdown();
		ImGui_ImplWin32_Shutdown();
		ImGui::DestroyContext();
	}

	m_DummyTexture.Term();

	m_QuadVB.Term();

	for (uint32_t i = 0; i < FRAME_COUNT; i++)
	{
		m_DirectionalLightCB[i].Term();
		m_CameraCB[i].Term();
		m_DirLightCameraCB[i].Term();
		m_ObjectVelocityCB[i].Term();
		m_CameraVelocityCB[i].Term();
		m_SSAO_HalfResCB[i].Term();
		m_SSAO_FullResCB[i].Term();
		m_TemporalAA_CB[i].Term();
		m_TonemapCB[i].Term();
		m_SkyAtmosphereCB[i].Term();
	}

	m_VolumetricCloudCB.Term();
	m_ShadowTransformCB.Term();

	for (uint32_t i = 0u; i < NUM_POINT_LIGHTS; i++)
	{
		m_PointLightCB[i].Term();
	}

	for (uint32_t i = 0u; i < NUM_SPOT_LIGHTS; i++)
	{
		m_SpotLightCB[i].Term();
		m_SpotLightCameraCB[i].Term();
	}

	for (ConstantBuffer* cb : m_pHZB_CBs)
	{
		if (cb != nullptr)
		{
			cb->Term();
		}
	}
	m_pHZB_CBs.clear();

	m_SSAOSetupCB.Term();

	m_SSGI_CB.Term();

	m_SSGI_DenoiseCB.Term();

	m_SSR_CB.Term();

	m_VolumetricFogCB.Term();

	for (uint32_t i = 0; i < BLOOM_NUM_DOWN_SAMPLE - 1; i++)
	{
		m_DownsampleCB[i].Term();
	}

	for (uint32_t i = 0; i < BLOOM_NUM_DOWN_SAMPLE; i++)
	{
		m_BloomHorizontalCB[i].Term();
		m_BloomVerticalCB[i].Term();
	}

	m_MotionBlurCB.Term();

	m_BackBufferCB.Term();

	m_IBL_CB.Term();

	for (Model* model : m_pModels)
	{
		if (model != nullptr)
		{
			model->Term();
		}
	}
	m_pModels.clear();

	for (DescriptorHandle* handle : m_pHZB_ParentMipSRVs)
	{
		if (handle != nullptr && m_pPool[POOL_TYPE_RES_GPU_VISIBLE] != nullptr)
		{
			m_pPool[POOL_TYPE_RES_GPU_VISIBLE]->FreeHandle(handle);
		}
	}
	m_pHZB_ParentMipSRVs.clear();

	m_DirLightShadowMapTarget.Term();

	for (uint32_t i = 0u; i < NUM_SPOT_LIGHTS; i++)
	{
		m_SpotLightShadowMapTarget[i].Term();
	}

	m_SkyTransmittanceLUT_Target.Term();
	m_SkyMultiScatteringLUT_Target.Term();
	m_SkyViewLUT_Target.Term();

	m_CloudTracingTarget.Term();
	m_CloudSecondaryTracingTarget.Term();
	m_CloudTracingDepthTarget.Term();

	m_SceneColorTarget.Term();
	m_GBufferBaseColorTarget.Term();
	m_GBufferNormalTarget.Term();
	m_GBufferMetallicRoughnessTarget.Term();
	m_GBufferEmissiveTarget.Term();
	m_VBufferTarget.Term();
	m_SceneDepthTarget.Term();

	m_HCB_Target.Term();
	m_HZB_Target.Term();

	m_ObjectVelocityTarget.Term();

	m_VelocityTarget.Term();

	m_SSAOSetupTarget.Term();

	m_SSAO_HalfResTarget.Term();
	m_SSAO_FullResTarget.Term();
	m_SSAO_RandomizationTex.Term();

	m_SSGI_Target.Term();
	m_SSGI_DenoiseTarget.Term();
	for (uint32_t i = 0; i < FRAME_COUNT; i++)
	{
		m_SSGI_TemporalAccumulationTarget[i].Term();
	}

	m_AmbientLightTarget.Term();

	m_SSR_Target.Term();

	for (uint32_t i = 0; i < FRAME_COUNT; i++)
	{
		m_VolumetricFogScatteringTarget[i].Term();
	}
	m_VolumetricFogIntegrationTarget.Term();
	m_VolumetricCompositionTarget.Term();

	for (uint32_t i = 0; i < FRAME_COUNT; i++)
	{
		m_TemporalAA_Target[i].Term();
	}

	m_MotionBlurTarget.Term();

	for (uint32_t i = 0; i < BLOOM_NUM_DOWN_SAMPLE; i++)
	{
		m_BloomSetupTarget[i].Term();
	}

	for (uint32_t i = 0; i < BLOOM_NUM_DOWN_SAMPLE; i++)
	{
		m_BloomHorizontalTarget[i].Term();
		m_BloomVerticalTarget[i].Term();
	}

	m_TonemapTarget.Term();

	m_FXAA_Target.Term();

	m_pSkyTransmittanceLUT_PSO.Reset();
	m_SkyTransmittanceLUT_RootSig.Term();
	m_pSkyMultiScatteringLUT_PSO.Reset();
	m_SkyMultiScatteringLUT_RootSig.Term();
	m_pSkyViewLUT_PSO.Reset();
	m_SkyViewLUT_RootSig.Term();
	m_pVolumetricCloudPSO.Reset();
	m_VolumetricCloudRootSig.Term();

	m_pDepthPSO.Reset();
	m_pDepthMaskPSO.Reset();
	m_DepthRootSig.Term();

	m_pGBufferOpaquePSO.Reset();
	m_pGBufferMaskPSO.Reset();
	m_GBufferRootSig.Term();

	m_pMeshletCullingPSO.Reset();
	m_MeshletCullingRootSig.Term();

	m_pBuildCLASArgsPSO.Reset();
	m_BuildCLASArgsRootSig.Term();

	m_pClearClasAddressCountPSO.Reset();
	m_ClearClasAddressCountRootSig.Term();

	m_pScatterClasAddressesPerMeshPSO.Reset();
	m_ScatterClasAddressesPerMeshRootSig.Term();

	m_pDrawVBufferHWRasOpaquePSO.Reset();
	m_pDrawVBufferHWRasMaskPSO.Reset();
	m_DrawVBufferHWRasRootSig.Term();

	m_pGBufferFromVBufferPSO.Reset();
	m_GBufferFromVBufferRootSig.Term();

	m_pDeferredShadingPSO.Reset();
	m_DeferredShadingRootSig.Term();

	m_pHCB_PSO.Reset();
	m_HCB_RootSig.Term();

	m_pHZB_PSO.Reset();
	m_HZB_RootSig.Term();

	m_pObjectVelocityPSO.Reset();
	m_ObjectVelocityRootSig.Term();

	m_pCameraVelocityPSO.Reset();
	m_CameraVelocityRootSig.Term();

	m_pSSAOSetupPSO.Reset();
	m_SSAOSetupRootSig.Term();

	m_pSSAO_PSO.Reset();
	m_SSAO_RootSig.Term();

	m_pSSGI_PSO.Reset();
	m_SSGI_RootSig.Term();

	m_pSSGI_DenoisePSO.Reset();
	m_SSGI_DenoiseRootSig.Term();

	m_pSSGI_TemporalAccumulationPSO.Reset();
	m_SSGI_TemporalAccumulationRootSig.Term();

	m_pAmbientLightPSO.Reset();
	m_AmbientLightRootSig.Term();

	m_pSSR_PSO.Reset();
	m_SSR_RootSig.Term();

	m_pVolumetricFogScatteringPSO.Reset();
	m_VolumetricFogScatteringRootSig.Term();

	m_pVolumetricFogIntegrationPSO.Reset();
	m_VolumetricFogIntegrationRootSig.Term();

	m_pVolumetricFogCompositionPSO.Reset();
	m_VolumetricFogCompositionRootSig.Term();

	m_pTemporalAA_PSO.Reset();
	m_TemporalAA_RootSig.Term();

	m_pMotionBlurPSO.Reset();
	m_MotionBlurRootSig.Term();

	m_pBloomSetupPSO.Reset();
	m_BloomSetupRootSig.Term();

	m_pTonemapPSO.Reset();
	m_TonemapRootSig.Term();

	m_pFXAA_PSO.Reset();
	m_FXAA_RootSig.Term();

	m_pDebugVBuffer_PSO.Reset();
	m_DebugVBufferRootSig.Term();
	m_pMeshletAABB_PSO.Reset();
	m_MeshletAABBRootSig.Term();

	m_pDownsamplePSO.Reset();
	m_DownsampleRootSig.Term();

	m_pFilterPSO.Reset();
	m_FilterRootSig.Term();

	m_pBackBufferPSO.Reset();
	m_BackBufferRootSig.Term();

	m_IBLBaker.Term();
	m_SphereMapConverter.Term();
	m_SphereMap.Term();
	m_SkyBox.Term();

	m_GlobalRootSig.Term();
	m_pStateObject.Reset();
	m_RayGenShaderTableBB.Term();
	m_MissShaderTableBB.Term();
	m_HitGroupShaderTableBB.Term();

	if (ShouldUseNvAPI())
	{
		NvAPI_D3D12_FlushRaytracingValidationMessages(m_pDevice.Get());
		NvAPI_Unload();
	}
}

void SampleApp::OnRender()
{
	// 共通変数の更新
	float temporalJitetrPixelsX;
	float temporalJitetrPixelsY;
	CalculateTemporalJitterPixels(m_TemporalAASampleIndex, temporalJitetrPixelsX, temporalJitetrPixelsY);

	constexpr float fovY = DirectX::XMConvertToRadians(CAMERA_FOV_Y_DEGREE);
	float aspect = static_cast<float>(m_Width) / static_cast<float>(m_Height);

	const Matrix& view = m_CameraManipulator.GetView();
	Matrix viewRot = view;
	viewRot.m[3][0] = viewRot.m[3][1] = viewRot.m[3][2] = 0;

	Matrix viewProjNoJitter;
	Matrix viewProjWithJitter;
	Matrix viewRotProjNoJitter;
	Matrix viewRotProjWithJitter;
	Matrix projNoJitter;
	Matrix projWithJitter;

	{
		if (m_moveFlowerVase)
		{
			m_RotateAngle += 0.2f;
		}

		m_FrameNumber++;

		m_TemporalAASampleIndex++;
		if (m_TemporalAASampleIndex >= TEMPORAL_AA_SAMPLES)
		{
			m_TemporalAASampleIndex = 0;
		}

		projNoJitter = CreatePerspectiveFieldOfViewInfinityFarReverseZ(fovY, aspect, CAMERA_NEAR);
		viewProjNoJitter = view * projNoJitter; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
		viewRotProjNoJitter = viewRot * projNoJitter;

		// UEのTAAのジッタを参考にしている
		projWithJitter = projNoJitter;
		projWithJitter.m[2][0] += temporalJitetrPixelsX * 2.0f / m_Width;
		projWithJitter.m[2][1] += temporalJitetrPixelsY * -2.0f / m_Height;

		viewProjWithJitter = view * projWithJitter; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
		viewRotProjWithJitter = viewRot * projWithJitter;
	}

	// カメラ定数バッファの更新
	{
		CbCamera* ptr = m_CameraCB[m_FrameIndex].GetPtr<CbCamera>();
		if (IsEnableTemporalAA())
		{
			ptr->ViewProj = viewProjWithJitter;
		}
		else
		{
			ptr->ViewProj = viewProjNoJitter;
		}
		ptr->CameraPosition = m_CameraManipulator.GetPosition();
		ptr->DebugViewType = std::max(0, (static_cast<int>(m_debugViewMode) - static_cast<int>(DEBUG_VIEW_MODE::DEBUG_VIEW_TYPE_NONE)));
		ptr->ViewMatrix = view;
		Matrix proj;
		if (IsEnableTemporalAA())
		{
			proj = projWithJitter;
		}
		else
		{
			proj = projNoJitter;
		}
		ptr->InvProjMatrix = proj.Invert();
		ptr->InvViewProjMatrix = ptr->ViewProj.Invert();
		ptr->Width = m_Width;
		ptr->Height = m_Height;
		ptr->Near = CAMERA_NEAR;
		ptr->ProjMatrix = proj;
		ptr->ClipToPrevClip = viewProjNoJitter.Invert() * m_PrevViewProjNoJitter;
	}

	// ディレクショナルライト方向の更新
	Vector3 lightForward = m_DirLightManipulator.GetForward();

	// ライトバッファの更新
	if (m_drawSponza)
	{
		{
			const Vector3& transmittanceTowardSun = GetTransmittanceAtGroundLevel(m_CameraManipulator.GetPosition(), -lightForward);

			CbDirectionalLight* ptr = m_DirectionalLightCB[m_FrameIndex].GetPtr<CbDirectionalLight>();
			ptr->LightColor = transmittanceTowardSun * GetSunLightOuterSpaceIlluminance(m_directionalLightIntensity, Vector3::One); // 白色光源
			ptr->LightForward = lightForward;
			ptr->ShadowMapSize = Vector2((float)DIRECTIONAL_LIGHT_SHADOW_MAP_SIZE, 1.0f / DIRECTIONAL_LIGHT_SHADOW_MAP_SIZE);
		}

		for (uint32_t i = 0u; i < NUM_POINT_LIGHTS; i++)
		{
			CbPointLight* ptr = m_PointLightCB[i].GetPtr<CbPointLight>();
			ptr->LightIntensity = m_pointLightIntensity;
		}

		for (uint32_t i = 0u; i < NUM_SPOT_LIGHTS; i++)
		{
			CbSpotLight* ptr = m_SpotLightCB[i].GetPtr<CbSpotLight>();
			ptr->LightIntensity = m_spotLightIntensity;
		}
	}

	// シャドウ定数バッファの更新
	if (m_drawSponza)
	{
		CbShadowTransform* ptr = m_ShadowTransformCB.GetPtr<CbShadowTransform>();
		// ViewProjはDrawVBuffer()で更新済み

		float zNear = 0.0f;
		float zFar = 40.0f;
		float widthHeight = 40.0f;

		const Matrix& shadowView = Matrix::CreateLookAt(Vector3::Zero - lightForward * (zFar - zNear) * 0.5f, Vector3::Zero, Vector3::UnitY);
		const Matrix& shadowProj = Matrix::CreateOrthographic(widthHeight, widthHeight, zNear, zFar);
		const Matrix& shadowViewProj = shadowView * shadowProj; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()

		// プロジェクション座標の[-0.5,0.5]*[-0.5,0.5]*[0,1]をシャドウマップ用座標[-1,1]*[-1,1]*[0,1]に変換する
		const Matrix& toShadowMap = Matrix::CreateScale(0.5f, -0.5f, 1.0f) * Matrix::CreateTranslation(0.5f, 0.5f, 0.0f);
		// World行列はMatrix::Identityとする
		ptr->WorldToDirLightShadowMap = shadowViewProj * toShadowMap; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()

		ptr->WorldToSpotLight1ShadowMap = m_SpotLightCameraCB[0].GetPtr<CbCamera>()->ViewProj * toShadowMap; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
		ptr->WorldToSpotLight2ShadowMap = m_SpotLightCameraCB[1].GetPtr<CbCamera>()->ViewProj * toShadowMap; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
		ptr->WorldToSpotLight3ShadowMap = m_SpotLightCameraCB[2].GetPtr<CbCamera>()->ViewProj * toShadowMap; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
	}

	// 空描画のLUTの座標系への変換行列
	Matrix skyViewLutReferential;
	{
		// 水平な方向が常に惑星の接平面と平行になる近似を入れてy方向が常に惑星の上方向とする
		Vector3 yAxis = Vector3::UnitY;
		Vector3 zAxis = m_CameraManipulator.GetView().Backward();
		Vector3 xAxis;

		if (fabsf(yAxis.Dot(zAxis)) > 0.999f)
		{
			// [ Duff et al. 2017, "Building an Orthonormal Basis, Revisited" ]
			// Duffの論文ではN、t、bで考えられているが、それをyAxis、zAxis、xAxisに
			// 読み替えて実装している
			const float sign = yAxis.y >= 0.0 ? 1.0f : -1.0f;
			const float a = -1.0f / (sign + yAxis.y);
			const float b = yAxis.z * yAxis.x * a;
			zAxis = Vector3(sign * b, -sign * yAxis.z, 1 + sign * a * yAxis.z * yAxis.z);
			xAxis = Vector3(sign + a * yAxis.x * yAxis.x, -zAxis.x, b);
		}
		else
		{
			xAxis = yAxis.Cross(zAxis);
			xAxis.Normalize();

			zAxis = xAxis.Cross(yAxis);
		}

		skyViewLutReferential.Right(xAxis);
		skyViewLutReferential.Up(yAxis);
		skyViewLutReferential.Backward(zAxis);
		// 逆行列を計算
		skyViewLutReferential = skyViewLutReferential.Transpose();
	}

	ID3D12GraphicsCommandList* pCmd = m_CommandList.Reset();
	ID3D12CommandListRaytracing2* pRTCmd = m_CommandList.GetRTCommandList();

	// MovableなメッシュをVelocityのテストのためサインカーブで動かす
	const Matrix& worldForMovable = Matrix::CreateTranslation(0, 0, sinf(m_RotateAngle));

	if (m_useMeshlet)
	{
		if (m_drawSponza)
		{
			// 戻り値はチェックしない
			m_MeshManager.SetMovableWorldMatrix(m_pDevice.Get(), pCmd, worldForMovable);
		}
	}
	else
	{
		for (const Model* model : m_pModels)
		{
			for (size_t meshIdx = 0; meshIdx < model->GetMeshCount(); meshIdx++)
			{
				const Mesh* pMesh = model->GetMesh(meshIdx);
				if (pMesh->GetMobility() == Mobility::Movable)
				{
					CbMesh* ptr = pMesh->MapConstantBuffer<CbMesh>(m_FrameIndex);
					ptr->World = worldForMovable;
					pMesh->UnmapConstantBuffer(m_FrameIndex);
				}
			}
		}
	}

	ID3D12DescriptorHeap* const pHeaps[] = {
		m_pPool[POOL_TYPE_RES_GPU_VISIBLE]->GetHeap()
	};

	pCmd->SetDescriptorHeaps(1, pHeaps);
	
	if (m_drawSponza)
	{
		DrawDirectionalLightShadowMap(pCmd, lightForward);

		DrawSkyTransmittanceLUT(pCmd);
		DrawSkyMultiScatteringLUT(pCmd);
		DrawSkyViewLUT(pCmd, skyViewLutReferential, lightForward);

		DrawVolumetricCloud(pCmd);
	}

	if (m_usePathTracing)
	{
		if (m_useDxrCLAS)
		{
			DoMeshletCulling(pCmd);
			BuildCLASArgs(pCmd);
			BuildCLAS(pCmd, pRTCmd);
			ScatterClasAddressesPerMesh(pCmd);
			BuildBLAS(pCmd, pRTCmd);
		}

		DoPathTracing(static_cast<ID3D12GraphicsCommandList4*>(pCmd));

		// DepthはVBufferに書くのでそこからコピーする
		DrawDepthBufferFromVBuffer(pCmd);

		DoDeferredShading(pCmd, lightForward);
	}
	else
	{
		if (m_useMeshlet)
		{
			DoMeshletCulling(pCmd);
		}

		if (m_useMeshlet)
		{
			DrawVBuffer(pCmd);

			if (m_useSWRasterizer)
			{
				DrawDepthBufferFromVBuffer(pCmd);
			}

			DrawGBufferFromVBuffer(pCmd);
			DoDeferredShading(pCmd, lightForward);
		}
		else
		{
			DrawGBuffer(pCmd);
			DoDeferredShading(pCmd, lightForward);
		}
	}

	DrawSkyBox(pCmd, lightForward, viewRotProjWithJitter, view, projWithJitter, skyViewLutReferential);

	DrawHCB(pCmd);

	DrawHZB(pCmd);

	if (m_enableVelocity)
	{
		if (IsEnableTemporalAA())
		{
			DrawObjectVelocity(pCmd, worldForMovable, m_PrevWorldForMovable, viewProjWithJitter, viewProjNoJitter, m_PrevViewProjNoJitter);
		}
		else
		{
			DrawObjectVelocity(pCmd, worldForMovable, m_PrevWorldForMovable, viewProjNoJitter, viewProjNoJitter, m_PrevViewProjNoJitter);
		}

		DrawCameraVelocity(pCmd, viewProjNoJitter);
	}

	DrawSSAOSetup(pCmd);

	if (IsEnableTemporalAA())
	{
		DrawSSAO(pCmd, projWithJitter);
	}
	else
	{
		DrawSSAO(pCmd, projNoJitter);
	}

	if (IsEnableTemporalAA())
	{
		DrawSSGI(pCmd, projWithJitter, viewProjWithJitter);
	}
	else
	{
		DrawSSGI(pCmd, projNoJitter, viewProjNoJitter);
	}

	DrawSSGI_Denoise(pCmd);

	const ColorTarget& SSGI_PrevTarget = m_SSGI_TemporalAccumulationTarget[m_FrameIndex];
	const ColorTarget& SSGI_CurTarget = m_SSGI_TemporalAccumulationTarget[(m_FrameIndex + 1) % FRAME_COUNT]; // FRAME_COUNT=2前提だとm_FrameIndex ^ 1でも可能

	DrawSSGI_TemporalAccumulation(pCmd, SSGI_PrevTarget, SSGI_CurTarget);

	DrawAmbientLight(pCmd, SSGI_CurTarget);

	if (IsEnableTemporalAA())
	{
		DrawSSR(pCmd, projWithJitter, viewRotProjWithJitter);
	}
	else
	{
		DrawSSR(pCmd, projNoJitter, viewRotProjNoJitter);
	}

	if (m_drawSponza)
	{
		const ColorTarget& volumetricFogScatteringPrevTarget = m_VolumetricFogScatteringTarget[m_FrameIndex];
		const ColorTarget& volumetricFogScatteringCurTarget = m_VolumetricFogScatteringTarget[(m_FrameIndex + 1) % FRAME_COUNT]; // FRAME_COUNT=2前提だとm_FrameIndex ^ 1でも可能

		Matrix projNoJitterForVolumetricFog = Matrix::CreatePerspectiveFieldOfView(fovY, aspect, VOLUMETRIC_FOG_FROXEL_NEAR, VOLUMETRIC_FOG_FROXEL_FAR);
		Matrix viewProjNoJitterForVolumetricFog = view * projNoJitterForVolumetricFog; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
		Matrix viewRotProjNoJitterForVolumetricFog = viewRot * projNoJitterForVolumetricFog;

		DrawVolumetricFogScattering
		(
			pCmd,
			viewRotProjNoJitterForVolumetricFog,
			viewProjNoJitterForVolumetricFog,
			m_PrevViewProjNoJitterForVolumetricFog,
			volumetricFogScatteringPrevTarget,
			volumetricFogScatteringCurTarget
		);
		DrawVolumetricFogIntegration(pCmd, volumetricFogScatteringCurTarget);
		DrawVolumetricFogComposition(pCmd);

		m_PrevViewProjNoJitterForVolumetricFog = viewProjNoJitterForVolumetricFog;
	}

	const ColorTarget& temporalAA_PrevTarget = m_TemporalAA_Target[m_FrameIndex];
	const ColorTarget& temporalAA_CurTarget = m_TemporalAA_Target[(m_FrameIndex + 1) % FRAME_COUNT]; // FRAME_COUNT=2前提だとm_FrameIndex ^ 1でも可能

	DrawTemporalAA(pCmd, temporalJitetrPixelsX, temporalJitetrPixelsY, temporalAA_PrevTarget, temporalAA_CurTarget);

	DrawMotionBlur(pCmd, temporalAA_CurTarget);

	DrawBloomSetup(pCmd);

	{
		::PIXScopedEvent(pCmd, 0, L"Downsample");

		for (uint32_t i = 0; i < BLOOM_NUM_DOWN_SAMPLE - 1; i++)
		{
			DrawDownsample(pCmd, m_BloomSetupTarget[i], m_BloomSetupTarget[i + 1], i);
		}
	}

	{
		::PIXScopedEvent(pCmd, 0, L"BloomGaussianFilter");

		for (int32_t i = BLOOM_NUM_DOWN_SAMPLE - 1; i >= 0; i--) // 解像度の小さい方から重ねていくので降順
		{
			if (i == (BLOOM_NUM_DOWN_SAMPLE - 1))
			{
				// m_SceneColorTargetをDownerResultColorとして使っているのはダミー
				DrawFilter(pCmd, m_BloomSetupTarget[i], m_BloomHorizontalTarget[i], m_BloomVerticalTarget[i], m_SceneColorTarget, m_BloomHorizontalCB[i], m_BloomVerticalCB[i]);
			}
			else
			{
				DrawFilter(pCmd, m_BloomSetupTarget[i], m_BloomHorizontalTarget[i], m_BloomVerticalTarget[i], m_BloomVerticalTarget[i + 1], m_BloomHorizontalCB[i], m_BloomVerticalCB[i]);
			}
		}
	}

	DrawTonemap(pCmd);

	DrawFXAA(pCmd);

	if (m_useMeshlet)
	{
		switch (m_debugViewMode)
		{
			using enum DEBUG_VIEW_MODE;
			case TRIANGLE_INDEX:
			case MESHLET_INDEX:
				if (!m_useNvCLAS)
				{
					DrawDebugVBuffer(pCmd);
				}
				break;
			case MESHLET_AABB:
				// AABBのときはMeshletIdxも同時に表示する
				if (!m_useNvCLAS)
				{
					DrawDebugVBuffer(pCmd);
					DrawMeshletAABB(pCmd);
				}
				break;
			case NONE:
			case DEPTH:
			case BASECOLOR:
			case NORMAL:
			case METALLIC_ROUGHNESS:
			case EMISSIVE:
			case SSAO_FULL_RES:
			case SSAO_HALF_RES:
			case SSGI:
			case VELOCITY:
			case TEXCOORD:
				// 何もしない
				break;
			default:
				assert(false);
				break;
		}
	}

	DrawBackBuffer(pCmd);

	DrawImGui(pCmd);

	pCmd->Close();

	ID3D12CommandList* pLists[] = {pCmd};
	m_pQueue->ExecuteCommandLists(1, pLists);

	Present(1);

	m_PrevWorldForMovable = worldForMovable;
	m_PrevViewProjNoJitter = viewProjNoJitter;
}

void SampleApp::DrawDirectionalLightShadowMap(ID3D12GraphicsCommandList* pCmdList, const Vector3& lightForward)
{
	assert(m_drawSponza);

	::PIXScopedEvent(pCmdList, 0, L"DirectionalLightShadowMap");

	// 変換行列用の定数バッファの更新
	{
		float width = static_cast<float>(m_DirLightShadowMapTarget.GetDesc().Width);
		float height = static_cast<float>(m_DirLightShadowMapTarget.GetDesc().Height);
		// モデルのサイズから目分量で決めている
		float zNear = 0.0f;
		float zFar = 40.0f;
		float widthHeight = 40.0f;

		CbCamera* ptr = m_DirLightCameraCB[m_FrameIndex].GetPtr<CbCamera>();

		const Matrix& view = Matrix::CreateLookAt(Vector3::Zero - lightForward * (zFar - zNear) * 0.5f, Vector3::Zero, Vector3::UnitY);
		const Matrix& proj = Matrix::CreateOrthographic(widthHeight, widthHeight, zNear, zFar);
		ptr->ViewProj = view * proj; // 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
	}

	DirectX::TransitionResource(pCmdList, m_DirLightShadowMapTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);

	const DescriptorHandle* handleDSV = m_DirLightShadowMapTarget.GetHandleDSV();

	pCmdList->OMSetRenderTargets(0, nullptr, FALSE, &handleDSV->HandleCPU);

	m_DirLightShadowMapTarget.ClearView(pCmdList);

	pCmdList->RSSetViewports(1, &m_DirLightShadowMapViewport);
	pCmdList->RSSetScissorRects(1, &m_DirLightShadowMapScissor);
	pCmdList->SetGraphicsRootSignature(m_DepthRootSig.GetPtr());

	pCmdList->SetGraphicsRootDescriptorTable(0, m_DirLightCameraCB[m_FrameIndex].GetHandle()->HandleGPU);

	if (!m_useMeshlet)
	{
		pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	}

	// Opaqueマテリアルのメッシュの描画
	// TODO: MeshManagerではOpaqueとMaskedを分類して新たなIndirectArgとMeshletListを作るのが面倒なので両方Maskedマテリアルで描画している
	if (!m_useMeshlet)
	{
		pCmdList->SetPipelineState(m_pDepthPSO.Get());
		DrawDepthBuffer(pCmdList, ALPHA_MODE::ALPHA_MODE_OPAQUE);
	}

	// Mask, DoubleSidedマテリアルのメッシュの描画
	pCmdList->SetPipelineState(m_pDepthMaskPSO.Get());
	DrawDepthBuffer(pCmdList, ALPHA_MODE::ALPHA_MODE_MASK);

	DirectX::TransitionResource(pCmdList, m_DirLightShadowMapTarget.GetResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawSpotLightShadowMap(ID3D12GraphicsCommandList* pCmdList, uint32_t spotLightIdx)
{
	assert(m_drawSponza);

	::PIXScopedEvent(pCmdList, 0, L"SpotLightShadowMap%d", spotLightIdx);

	pCmdList->SetGraphicsRootSignature(m_DepthRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_SpotLightCameraCB[spotLightIdx].GetHandle()->HandleGPU);

	if (!m_useMeshlet)
	{
		pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	}

	// Opaqueマテリアルのメッシュの描画
	// TODO: MeshManagerではOpaqueとMaskedを分類して新たなIndirectArgとMeshletListを作るのが面倒なので両方Maskedマテリアルで描画している
	if (!m_useMeshlet)
	{
		pCmdList->SetPipelineState(m_pDepthPSO.Get());
		DrawDepthBuffer(pCmdList, ALPHA_MODE::ALPHA_MODE_OPAQUE);
	}

	// Mask, DoubleSidedマテリアルのメッシュの描画
	pCmdList->SetPipelineState(m_pDepthMaskPSO.Get());
	DrawDepthBuffer(pCmdList, ALPHA_MODE::ALPHA_MODE_MASK);
}

void SampleApp::DrawSkyTransmittanceLUT(ID3D12GraphicsCommandList* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"SkyTransmittanceLUT");

	DirectX::TransitionResource(pCmdList, m_SkyTransmittanceLUT_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	pCmdList->SetComputeRootSignature(m_SkyTransmittanceLUT_RootSig.GetPtr());
	pCmdList->SetPipelineState(m_pSkyTransmittanceLUT_PSO.Get());
	pCmdList->SetComputeRootDescriptorTable(0, m_SkyAtmosphereCB[m_FrameIndex].GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(1, m_SkyTransmittanceLUT_Target.GetHandleUAVs()[0]->HandleGPU);

	// シェーダ側と合わせている
	const size_t GROUP_SIZE_X = 8;
	const size_t GROUP_SIZE_Y = 8;

	// グループ数は切り上げ
	UINT NumGroupX = DivideAndRoundUp((uint32_t)m_SkyTransmittanceLUT_Target.GetDesc().Width, GROUP_SIZE_X);
	UINT NumGroupY = DivideAndRoundUp(m_SkyTransmittanceLUT_Target.GetDesc().Height, GROUP_SIZE_Y);
	UINT NumGroupZ = 1;
	pCmdList->Dispatch(NumGroupX, NumGroupY, NumGroupZ);

	m_SkyTransmittanceLUT_Target.BarrierUAV(pCmdList);

	DirectX::TransitionResource(pCmdList, m_SkyTransmittanceLUT_Target.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawSkyMultiScatteringLUT(ID3D12GraphicsCommandList* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"SkyMultiScatteringLUT");

	DirectX::TransitionResource(pCmdList, m_SkyTransmittanceLUT_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SkyMultiScatteringLUT_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	pCmdList->SetComputeRootSignature(m_SkyMultiScatteringLUT_RootSig.GetPtr());
	pCmdList->SetPipelineState(m_pSkyMultiScatteringLUT_PSO.Get());
	pCmdList->SetComputeRootDescriptorTable(0, m_SkyAtmosphereCB[m_FrameIndex].GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(1, m_SkyTransmittanceLUT_Target.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(2, m_SkyMultiScatteringLUT_Target.GetHandleUAVs()[0]->HandleGPU);

	// シェーダ側と合わせている
	const size_t GROUP_SIZE_X = 8;
	const size_t GROUP_SIZE_Y = 8;

	// グループ数は切り上げ
	UINT NumGroupX = DivideAndRoundUp((uint32_t)m_SkyMultiScatteringLUT_Target.GetDesc().Width, GROUP_SIZE_X);
	UINT NumGroupY = DivideAndRoundUp(m_SkyMultiScatteringLUT_Target.GetDesc().Height, GROUP_SIZE_Y);
	UINT NumGroupZ = 1;
	pCmdList->Dispatch(NumGroupX, NumGroupY, NumGroupZ);

	m_SkyMultiScatteringLUT_Target.BarrierUAV(pCmdList);

	DirectX::TransitionResource(pCmdList, m_SkyTransmittanceLUT_Target.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SkyMultiScatteringLUT_Target.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawSkyViewLUT(ID3D12GraphicsCommandList* pCmdList, const Matrix& skyViewLutReferential, const Vector3& dirLightDir)
{
	::PIXScopedEvent(pCmdList, 0, L"SkyViewLUT");

	CbSkyAtmosphere* ptr = m_SkyAtmosphereCB[m_FrameIndex].GetPtr<CbSkyAtmosphere>();
	ptr->SkyViewLutReferential = skyViewLutReferential;
	ptr->AtmosphereLightDirection = -dirLightDir;

	DirectX::TransitionResource(pCmdList, m_SkyTransmittanceLUT_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SkyMultiScatteringLUT_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SkyViewLUT_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	pCmdList->SetComputeRootSignature(m_SkyViewLUT_RootSig.GetPtr());
	pCmdList->SetPipelineState(m_pSkyViewLUT_PSO.Get());
	pCmdList->SetComputeRootDescriptorTable(0, m_SkyAtmosphereCB[m_FrameIndex].GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(1, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(2, m_SkyTransmittanceLUT_Target.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(3, m_SkyMultiScatteringLUT_Target.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(4, m_SkyViewLUT_Target.GetHandleUAVs()[0]->HandleGPU);

	// シェーダ側と合わせている
	const size_t GROUP_SIZE_X = 8;
	const size_t GROUP_SIZE_Y = 8;

	// グループ数は切り上げ
	UINT NumGroupX = DivideAndRoundUp((uint32_t)m_SkyViewLUT_Target.GetDesc().Width, GROUP_SIZE_X);
	UINT NumGroupY = DivideAndRoundUp(m_SkyViewLUT_Target.GetDesc().Height, GROUP_SIZE_Y);
	UINT NumGroupZ = 1;
	pCmdList->Dispatch(NumGroupX, NumGroupY, NumGroupZ);

	m_SkyViewLUT_Target.BarrierUAV(pCmdList);

	DirectX::TransitionResource(pCmdList, m_SkyTransmittanceLUT_Target.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SkyMultiScatteringLUT_Target.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SkyViewLUT_Target.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawVolumetricCloud(ID3D12GraphicsCommandList* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"VolumetricCloud");

	DirectX::TransitionResource(pCmdList, m_CloudTracingTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	DirectX::TransitionResource(pCmdList, m_CloudSecondaryTracingTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	DirectX::TransitionResource(pCmdList, m_CloudTracingDepthTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	pCmdList->SetComputeRootSignature(m_VolumetricCloudRootSig.GetPtr());
	pCmdList->SetPipelineState(m_pVolumetricCloudPSO.Get());
	pCmdList->SetComputeRootDescriptorTable(0, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(1, m_VolumetricCloudCB.GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(2, m_CloudTracingTarget.GetHandleUAVs()[0]->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(3, m_CloudSecondaryTracingTarget.GetHandleUAVs()[0]->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(4, m_CloudTracingDepthTarget.GetHandleUAVs()[0]->HandleGPU);

	// シェーダ側と合わせている
	const size_t GROUP_SIZE_X = 8;
	const size_t GROUP_SIZE_Y = 8;

	assert(m_CloudTracingTarget.GetDesc().Width == m_CloudSecondaryTracingTarget.GetDesc().Width);
	assert(m_CloudTracingTarget.GetDesc().Height == m_CloudSecondaryTracingTarget.GetDesc().Height);
	assert(m_CloudTracingTarget.GetDesc().Width == m_CloudTracingDepthTarget.GetDesc().Width);
	assert(m_CloudTracingTarget.GetDesc().Height == m_CloudTracingDepthTarget.GetDesc().Height);

	// グループ数は切り上げ
	UINT NumGroupX = DivideAndRoundUp((uint32_t)m_CloudTracingTarget.GetDesc().Width, GROUP_SIZE_X);
	UINT NumGroupY = DivideAndRoundUp(m_CloudTracingTarget.GetDesc().Height, GROUP_SIZE_Y);
	UINT NumGroupZ = 1;
	pCmdList->Dispatch(NumGroupX, NumGroupY, NumGroupZ);

	m_CloudTracingTarget.BarrierUAV(pCmdList);
	m_CloudSecondaryTracingTarget.BarrierUAV(pCmdList);
	m_CloudTracingDepthTarget.BarrierUAV(pCmdList);

	DirectX::TransitionResource(pCmdList, m_CloudTracingTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_CloudSecondaryTracingTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_CloudTracingDepthTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DoMeshletCulling(ID3D12GraphicsCommandList* pCmdList)
{
	assert(m_useMeshlet);

	if (m_freezeCulling)
	{
		return;
	}

	::PIXScopedEvent(pCmdList, 0, L"MeshletCulling");

	// 定数バッファの更新
	{
		CbCulling* ptrCulling = m_CullingCB.GetPtr<CbCulling>();
		ptrCulling->bEnableFrustumCulling = m_enableFrustumCulling ? 1 : 0;
		ptrCulling->bEnableOcclusionCulling = m_enableOcclusionCulling ? 1 : 0;
		ptrCulling->bEnableBackFaceCulling = m_enableBackFaceCulling ? 1 : 0;
	}

	DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	// DispatchIndirectArg、VisibleMeshletListクリア
	{
		uint32_t clearValue[4] = {0, 0, 0, 0};
		// 本来はX=0、Y=1、Z=1にしたいが、ClearUavWithUintValue()とByteAddressBufferではそれができないようだ。[0]の値ですべてクリアされてしまう。よってY=1、Z=1はシェーダで入れる。
		m_MeshManager.GetDrawMeshletIndirectArgBB().ClearUavWithUintValue(pCmdList, clearValue);
		m_MeshManager.GetDrawMeshletIndicesBB().ClearUavWithUintValue(pCmdList, clearValue);

		m_MeshManager.GetDrawMeshletIndirectArgBB().BarrierUAV(pCmdList);
		m_MeshManager.GetDrawMeshletIndicesBB().BarrierUAV(pCmdList);

		m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().ClearUavWithUintValue(pCmdList, clearValue);
		m_MeshManager.GetDrawOpaqueMeshletIndicesBB().ClearUavWithUintValue(pCmdList, clearValue);

		m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().BarrierUAV(pCmdList);
		m_MeshManager.GetDrawOpaqueMeshletIndicesBB().BarrierUAV(pCmdList);

		m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().ClearUavWithUintValue(pCmdList, clearValue);
		m_MeshManager.GetDrawMaskedMeshletIndicesBB().ClearUavWithUintValue(pCmdList, clearValue);

		m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().BarrierUAV(pCmdList);
		m_MeshManager.GetDrawMaskedMeshletIndicesBB().BarrierUAV(pCmdList);

		m_MeshManager.GetDrawMovableMeshletIndirectArgBB().ClearUavWithUintValue(pCmdList, clearValue);
		m_MeshManager.GetDrawMovableMeshletIndicesBB().ClearUavWithUintValue(pCmdList, clearValue);

		m_MeshManager.GetDrawMovableMeshletIndirectArgBB().BarrierUAV(pCmdList);
		m_MeshManager.GetDrawMovableMeshletIndicesBB().BarrierUAV(pCmdList);
	}

	pCmdList->SetComputeRootSignature(m_MeshletCullingRootSig.GetPtr());
	pCmdList->SetPipelineState(m_pMeshletCullingPSO.Get());

	pCmdList->SetComputeRoot32BitConstant(0, static_cast<UINT>(m_MeshManager.GetMeshletCount()), 0);
	pCmdList->SetComputeRootDescriptorTable(1, m_MeshManager.GetMeshesDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(2, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(3, m_CullingCB.GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(4, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(5, m_MeshManager.GetDrawMeshletIndirectArgBB().GetHandleUAV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(6, m_MeshManager.GetDrawMeshletIndicesBB().GetHandleUAV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(7, m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().GetHandleUAV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(8, m_MeshManager.GetDrawOpaqueMeshletIndicesBB().GetHandleUAV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(9, m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().GetHandleUAV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(10, m_MeshManager.GetDrawMaskedMeshletIndicesBB().GetHandleUAV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(11, m_MeshManager.GetDrawMovableMeshletIndirectArgBB().GetHandleUAV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(12, m_MeshManager.GetDrawMovableMeshletIndicesBB().GetHandleUAV()->HandleGPU);

	// シェーダ側と合わせている
	constexpr size_t GROUP_SIZE_X = 64;
	// グループ数は切り上げ
	UINT NumGroupX = static_cast<UINT>((m_MeshManager.GetMeshletCount() + GROUP_SIZE_X - 1) / GROUP_SIZE_X);
	pCmdList->Dispatch(NumGroupX, 1, 1);

	m_MeshManager.GetDrawMeshletIndirectArgBB().BarrierUAV(pCmdList);
	m_MeshManager.GetDrawMeshletIndicesBB().BarrierUAV(pCmdList);
	m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().BarrierUAV(pCmdList);
	m_MeshManager.GetDrawOpaqueMeshletIndicesBB().BarrierUAV(pCmdList);
	m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().BarrierUAV(pCmdList);
	m_MeshManager.GetDrawMaskedMeshletIndicesBB().BarrierUAV(pCmdList);
	m_MeshManager.GetDrawMovableMeshletIndirectArgBB().BarrierUAV(pCmdList);
	m_MeshManager.GetDrawMovableMeshletIndicesBB().BarrierUAV(pCmdList);

	DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

void SampleApp::BuildCLASArgs(ID3D12GraphicsCommandList* pCmdList)
{
	assert(m_useMeshlet && m_usePathTracing && m_useDxrCLAS);

	::PIXScopedEvent(pCmdList, 0, L"BuildCLASArgs");

	DirectX::TransitionResource(pCmdList, m_MeshManager.GetBuildDxrClasArgsBB().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	pCmdList->SetComputeRootSignature(m_BuildCLASArgsRootSig.GetPtr());
	pCmdList->SetPipelineState(m_pBuildCLASArgsPSO.Get());

	pCmdList->SetComputeRootDescriptorTable(0, m_MeshManager.GetDxrClasMeshDatasSB().GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(1, m_MeshManager.GetDxrClasInputDatasSB().GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(2, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(3, m_MeshManager.GetDrawMeshletIndirectArgBB().GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(4, m_MeshManager.GetDrawMeshletIndicesBB().GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(5, m_MeshManager.GetBuildDxrClasArgsBB().GetHandleUAV()->HandleGPU);

	// シェーダ側と合わせている
	constexpr size_t GROUP_SIZE = 64;
	// グループ数は切り上げ
	UINT groupCount = static_cast<UINT>((m_MeshManager.GetMeshletCount() + GROUP_SIZE - 1) / GROUP_SIZE);
	pCmdList->Dispatch(groupCount, 1, 1);

	m_MeshManager.GetBuildDxrClasArgsBB().BarrierUAV(pCmdList);

	DirectX::TransitionResource(pCmdList, m_MeshManager.GetBuildDxrClasArgsBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

void SampleApp::ScatterClasAddressesPerMesh(ID3D12GraphicsCommandList* pCmdList)
{
	assert(m_useMeshlet && m_usePathTracing && m_useDxrCLAS);

	{
		::PIXScopedEvent(pCmdList, 0, L"ClearClasAddressCount");

		DirectX::TransitionResource(pCmdList, m_MeshManager.GetClusterBlasArgsBB		().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDxrClasAddressesPerMeshBB().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		pCmdList->SetComputeRootSignature(m_ClearClasAddressCountRootSig.GetPtr());
		pCmdList->SetPipelineState(m_pClearClasAddressCountPSO.Get());

		pCmdList->SetComputeRoot32BitConstant(0, static_cast<UINT>(m_MeshManager.GetMeshCount()), 0);
		pCmdList->SetComputeRootDescriptorTable(1, m_MeshManager.GetClusterBlasArgsBB		().GetHandleUAV()->HandleGPU);

		// シェーダ側と合わせている
		constexpr size_t GROUP_SIZE = 64;
		// グループ数は切り上げ
		UINT groupCount = static_cast<UINT>((m_MeshManager.GetMeshCount() + GROUP_SIZE - 1) / GROUP_SIZE);
		pCmdList->Dispatch(groupCount, 1, 1);

		m_MeshManager.GetClusterBlasArgsBB().BarrierUAV(pCmdList);
	}

	{
		::PIXScopedEvent(pCmdList, 0, L"ScatterClasAddressesPerMesh");

		DirectX::TransitionResource(pCmdList, m_MeshManager.GetCLASDestAddressBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

		pCmdList->SetComputeRootSignature(m_ScatterClasAddressesPerMeshRootSig.GetPtr());
		pCmdList->SetPipelineState(m_pScatterClasAddressesPerMeshPSO.Get());

		pCmdList->SetComputeRootDescriptorTable(0, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);
		pCmdList->SetComputeRootDescriptorTable(1, m_MeshManager.GetDrawMeshletIndirectArgBB().GetHandleSRV()->HandleGPU);
		pCmdList->SetComputeRootDescriptorTable(2, m_MeshManager.GetDrawMeshletIndicesBB().GetHandleSRV()->HandleGPU);
		pCmdList->SetComputeRootDescriptorTable(3, m_MeshManager.GetCLASDestAddressBB().GetHandleSRV()->HandleGPU);
		pCmdList->SetComputeRootDescriptorTable(4, m_MeshManager.GetClusterBlasArgsBB().GetHandleUAV()->HandleGPU);
		pCmdList->SetComputeRootDescriptorTable(5, m_MeshManager.GetDxrClasAddressesPerMeshBB().GetHandleUAV()->HandleGPU);

		// シェーダ側と合わせている
		constexpr size_t GROUP_SIZE = 64;
		// グループ数は切り上げ
		UINT groupCount = static_cast<UINT>((m_MeshManager.GetMeshletCount() + GROUP_SIZE - 1) / GROUP_SIZE);
		pCmdList->Dispatch(groupCount, 1, 1);

		m_MeshManager.GetClusterBlasArgsBB().BarrierUAV(pCmdList);
		m_MeshManager.GetDxrClasAddressesPerMeshBB().BarrierUAV(pCmdList);

		DirectX::TransitionResource(pCmdList, m_MeshManager.GetClusterBlasArgsBB		().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDxrClasAddressesPerMeshBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		DirectX::TransitionResource(pCmdList, m_MeshManager.GetCLASDestAddressBB().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	}
}

void SampleApp::BuildCLAS(ID3D12GraphicsCommandList* pCmdList, ID3D12CommandListRaytracing2* pRTCmdList)
{
	assert(m_useMeshlet && m_usePathTracing && m_useDxrCLAS);

	::PIXScopedEvent(pCmdList, 0, L"BuildCLAS");

	D3D12_RTAS_CLUSTER_TRIANGLES_INPUTS_DESC clasTrianglesInputsDesc = {};
	D3D12_RTAS_OPERATION_INPUTS clasBuildOpInputs = {};

	m_MeshManager.CreateBuildCLASOperationInputs(clasTrianglesInputsDesc, clasBuildOpInputs);
	
	D3D12_RTAS_BATCHED_OPERATION_DATA batchOpData = {};
	batchOpData.AddressResolutionFlags = D3D12_RTAS_OPERATION_ADDRESS_RESOLUTION_FLAG_NONE;
	batchOpData.BatchResultData = m_MeshManager.GetCLASResultBB().GetResource()->GetGPUVirtualAddress();
	batchOpData.BatchScratchData = m_MeshManager.GetCLASScratchBB().GetResource()->GetGPUVirtualAddress();
	batchOpData.ResultAddressArray.StartAddress = m_MeshManager.GetCLASDestAddressBB().GetResource()->GetGPUVirtualAddress();
	batchOpData.ResultAddressArray.StrideInBytes = sizeof(D3D12_GPU_VIRTUAL_ADDRESS);
	// IMPLICITモードを使いサイズ書き戻しはしないので不要
	batchOpData.ResultSizeArray.StartAddress = 0;
	batchOpData.ResultSizeArray.StrideInBytes = 0;
	batchOpData.IndirectArgumentArray.StartAddress = m_MeshManager.GetBuildDxrClasArgsBB().GetResource()->GetGPUVirtualAddress();
	batchOpData.IndirectArgumentArray.StrideInBytes = sizeof(D3D12_RTAS_OPERATION_BUILD_CLAS_FROM_TRIANGLES_ARGS);
	batchOpData.IndirectArgumentArraySize = m_MeshManager.GetDrawMeshletIndirectArgBB().GetResource()->GetGPUVirtualAddress();

	D3D12_RTAS_OPERATION_DESC opDesc = {};
	opDesc.Inputs = clasBuildOpInputs;
	opDesc.pBatchedOperationData = &batchOpData;

	pRTCmdList->ExecuteIndirectRTASOperations(1, &opDesc, D3D12_EXECUTE_INDIRECT_RTAS_OPERATIONS_FLAG_NONE);

	m_MeshManager.GetCLASScratchBB().BarrierUAV(pCmdList);
	m_MeshManager.GetCLASResultBB().BarrierUAV(pCmdList);
	m_MeshManager.GetCLASDestAddressBB().BarrierUAV(pCmdList);
	m_MeshManager.GetBuildDxrClasArgsBB().BarrierUAV(pCmdList);
}

void SampleApp::BuildBLAS(ID3D12GraphicsCommandList* pCmdList, ID3D12CommandListRaytracing2* pRTCmdList)
{
	assert(m_useMeshlet && m_usePathTracing && m_useDxrCLAS);

	::PIXScopedEvent(pCmdList, 0, L"BuildBLAS");

}


void SampleApp::DrawVBuffer(ID3D12GraphicsCommandList* pCmdList)
{
	assert(m_useMeshlet);

	::PIXScopedEvent(pCmdList, 0, L"DrawVBuffer");

	// VBufferクリア
	{
		DirectX::TransitionResource(pCmdList, m_VBufferTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		// シェーダ側の定義と値の一致が必要
		const uint32_t INVALID_VISIBILITY = UINT32_MAX;
		// ジオメトリ情報ののxチャンネルは0xffffffffで埋める。depthのyチャンネルは無限遠の0。
		uint32_t clearValue[4] = {INVALID_VISIBILITY, 0, INVALID_VISIBILITY, INVALID_VISIBILITY};
		m_VBufferTarget.ClearUavWithUintValue(pCmdList, clearValue);

		D3D12_RESOURCE_BARRIER b = {};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
		b.UAV.pResource = m_VBufferTarget.GetResource();
		pCmdList->ResourceBarrier(1, &b);
	}

	//TODO: if-elseでもう少し共通の処理をブロックの外に出せそう
	if (m_useSWRasterizer)
	{
		pCmdList->SetComputeRootSignature(m_DrawVBufferSWRasRootSig.GetPtr());

		// Opaqueマテリアルのメッシュの描画
		{
			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawOpaqueMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

			pCmdList->SetComputeRootDescriptorTable(0, m_MeshManager.GetMeshesDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
			pCmdList->SetComputeRootDescriptorTable(1, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);
			pCmdList->SetComputeRootDescriptorTable(2, m_MeshManager.GetDrawOpaqueMeshletIndicesBB().GetHandleSRV()->HandleGPU);
			pCmdList->SetComputeRootDescriptorTable(3, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);
			pCmdList->SetComputeRootDescriptorTable(4, m_MeshManager.GetMaterialsDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
			pCmdList->SetComputeRootDescriptorTable(5, m_VBufferTarget.GetHandleUAVs()[0]->HandleGPU);

			pCmdList->SetPipelineState(m_pDrawVBufferSWRasOpaquePSO.Get());
			pCmdList->ExecuteIndirect
			(
				m_MeshManager.GetSWRasCmdSig().Get(),
				1,
				m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().GetResource(),
				0,
				nullptr,
				0
			);

			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawOpaqueMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		}

		// AlphaMask, DoubleSidedマテリアルのメッシュの描画
		{
			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMaskedMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

			pCmdList->SetComputeRootDescriptorTable(2, m_MeshManager.GetDrawMaskedMeshletIndicesBB().GetHandleSRV()->HandleGPU);

			pCmdList->SetPipelineState(m_pDrawVBufferSWRasMaskPSO.Get());
			pCmdList->ExecuteIndirect
			(
				m_MeshManager.GetSWRasCmdSig().Get(),
				1,
				m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().GetResource(),
				0,
				nullptr,
				0
			);

			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMaskedMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		}

		DirectX::TransitionResource(pCmdList, m_VBufferTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	}
	else
	{
		DirectX::TransitionResource(pCmdList, m_VBufferTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RENDER_TARGET);
		DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);

		D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_VBufferTarget.GetHandleRTV()->HandleCPU;
		const DescriptorHandle* handleDSV = m_SceneDepthTarget.GetHandleDSV();
		pCmdList->OMSetRenderTargets(1, &rtv, FALSE, &handleDSV->HandleCPU);

		m_SceneDepthTarget.ClearView(pCmdList);

		pCmdList->RSSetViewports(1, &m_Viewport);
		pCmdList->RSSetScissorRects(1, &m_Scissor);

		pCmdList->SetGraphicsRootSignature(m_DrawVBufferHWRasRootSig.GetPtr());

		// Opaqueマテリアルのメッシュの描画
		{
			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawOpaqueMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

			pCmdList->SetGraphicsRootDescriptorTable(0, m_MeshManager.GetMeshesDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
			pCmdList->SetGraphicsRootDescriptorTable(1, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);
			pCmdList->SetGraphicsRootDescriptorTable(2, m_MeshManager.GetDrawOpaqueMeshletIndicesBB().GetHandleSRV()->HandleGPU);
			pCmdList->SetGraphicsRootDescriptorTable(3, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);
			pCmdList->SetGraphicsRootDescriptorTable(4, m_MeshManager.GetMaterialsDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
			pCmdList->SetGraphicsRootDescriptorTable(5, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);

			pCmdList->SetPipelineState(m_pDrawVBufferHWRasOpaquePSO.Get());
			pCmdList->ExecuteIndirect
			(
				m_MeshManager.GetHWRasCmdSig().Get(),
				1,
				m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().GetResource(),
				0,
				nullptr,
				0
			);

			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawOpaqueMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		}

		// AlphaMask, DoubleSidedマテリアルのメッシュの描画
		{
			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMaskedMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

			pCmdList->SetGraphicsRootDescriptorTable(2, m_MeshManager.GetDrawMaskedMeshletIndicesBB().GetHandleSRV()->HandleGPU);

			pCmdList->SetPipelineState(m_pDrawVBufferHWRasMaskPSO.Get());
			pCmdList->ExecuteIndirect
			(
				m_MeshManager.GetHWRasCmdSig().Get(),
				1,
				m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().GetResource(),
				0,
				nullptr,
				0
			);

			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
			DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMaskedMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		}

		DirectX::TransitionResource(pCmdList, m_VBufferTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
		DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	}
}

void SampleApp::DrawGBuffer(ID3D12GraphicsCommandList* pCmdList)
{
	assert(!m_useMeshlet);
	::PIXScopedEvent(pCmdList, 0, L"DrawGBuffer");

	DirectX::TransitionResource(pCmdList, m_GBufferBaseColorTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	DirectX::TransitionResource(pCmdList, m_GBufferNormalTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	DirectX::TransitionResource(pCmdList, m_GBufferMetallicRoughnessTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	DirectX::TransitionResource(pCmdList, m_GBufferEmissiveTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);

	D3D12_CPU_DESCRIPTOR_HANDLE rtvs[4] = {
		m_GBufferBaseColorTarget.GetHandleRTV()->HandleCPU,
		m_GBufferNormalTarget.GetHandleRTV()->HandleCPU, 
		m_GBufferMetallicRoughnessTarget.GetHandleRTV()->HandleCPU,
		m_GBufferEmissiveTarget.GetHandleRTV()->HandleCPU 
	};
	const DescriptorHandle* handleDSV = m_SceneDepthTarget.GetHandleDSV();

	pCmdList->OMSetRenderTargets(4, rtvs, FALSE, &handleDSV->HandleCPU);

	m_GBufferBaseColorTarget.ClearView(pCmdList);
	m_GBufferNormalTarget.ClearView(pCmdList);
	m_GBufferMetallicRoughnessTarget.ClearView(pCmdList);
	m_GBufferEmissiveTarget.ClearView(pCmdList);
	m_SceneDepthTarget.ClearView(pCmdList);

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);

	pCmdList->SetGraphicsRootSignature(m_GBufferRootSig.GetPtr());

	// VS、PSの両方で使用しているため両方にセット
	pCmdList->SetGraphicsRootDescriptorTable(1, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(2, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);

	if (!m_useMeshlet)
	{
		pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	}

	// Opaqueマテリアルのメッシュの描画
	pCmdList->SetPipelineState(m_pGBufferOpaquePSO.Get());
	DrawMeshToGBuffer(pCmdList, ALPHA_MODE::ALPHA_MODE_OPAQUE);

	// Mask, DoubleSidedマテリアルのメッシュの描画
	pCmdList->SetPipelineState(m_pGBufferMaskPSO.Get());
	DrawMeshToGBuffer(pCmdList, ALPHA_MODE::ALPHA_MODE_MASK);

	DirectX::TransitionResource(pCmdList, m_GBufferBaseColorTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferNormalTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferMetallicRoughnessTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferEmissiveTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawGBufferFromVBuffer(ID3D12GraphicsCommandList* pCmdList)
{
	assert(m_useMeshlet);
	::PIXScopedEvent(pCmdList, 0, L"DrawGBufferFromVBuffer");


	DirectX::TransitionResource(pCmdList, m_GBufferBaseColorTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	DirectX::TransitionResource(pCmdList, m_GBufferNormalTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	DirectX::TransitionResource(pCmdList, m_GBufferMetallicRoughnessTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	DirectX::TransitionResource(pCmdList, m_GBufferEmissiveTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	
	D3D12_CPU_DESCRIPTOR_HANDLE rtvs[4] = {
		m_GBufferBaseColorTarget.GetHandleRTV()->HandleCPU,
		m_GBufferNormalTarget.GetHandleRTV()->HandleCPU, 
		m_GBufferMetallicRoughnessTarget.GetHandleRTV()->HandleCPU,
		m_GBufferEmissiveTarget.GetHandleRTV()->HandleCPU
	};

	pCmdList->OMSetRenderTargets(4, rtvs, FALSE, nullptr);

	m_GBufferBaseColorTarget.ClearView(pCmdList);
	m_GBufferNormalTarget.ClearView(pCmdList);
	m_GBufferMetallicRoughnessTarget.ClearView(pCmdList);
	m_GBufferEmissiveTarget.ClearView(pCmdList);

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);

	pCmdList->SetGraphicsRootSignature(m_GBufferFromVBufferRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_MeshManager.GetMeshesDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(1, m_MeshManager.GetMaterialsDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(2, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(3, m_VBufferTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(4, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);

	pCmdList->SetPipelineState(m_pGBufferFromVBufferPSO.Get());
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_GBufferBaseColorTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferNormalTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferMetallicRoughnessTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferEmissiveTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DoDeferredShading(ID3D12GraphicsCommandList* pCmdList, const DirectX::SimpleMath::Vector3& lightForward)
{
	::PIXScopedEvent(pCmdList, 0, L"DeferredShading");

	DirectX::TransitionResource(pCmdList, m_SceneColorTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = m_SceneColorTarget.GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	m_SceneColorTarget.ClearView(pCmdList);

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);

	pCmdList->SetGraphicsRootSignature(m_DeferredShadingRootSig.GetPtr());

	pCmdList->SetGraphicsRootDescriptorTable(0, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);

	if (m_drawSponza)
	{
		pCmdList->SetGraphicsRootDescriptorTable(1, m_ShadowTransformCB.GetHandle()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(2, m_DirectionalLightCB[m_FrameIndex].GetHandle()->HandleGPU);

		for (uint32_t i = 0u; i < NUM_POINT_LIGHTS; i++)
		{
			pCmdList->SetGraphicsRootDescriptorTable(3 + i, m_PointLightCB[i].GetHandle()->HandleGPU);
		}

		for (uint32_t i = 0u; i < NUM_SPOT_LIGHTS; i++)
		{
			pCmdList->SetGraphicsRootDescriptorTable(3 + NUM_POINT_LIGHTS + i, m_SpotLightCB[i].GetHandle()->HandleGPU);
		}

		pCmdList->SetGraphicsRootDescriptorTable(3 + NUM_POINT_LIGHTS + NUM_SPOT_LIGHTS, m_SceneDepthTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(4 + NUM_POINT_LIGHTS + NUM_SPOT_LIGHTS, m_GBufferBaseColorTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(5 + NUM_POINT_LIGHTS + NUM_SPOT_LIGHTS, m_GBufferNormalTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(6 + NUM_POINT_LIGHTS + NUM_SPOT_LIGHTS, m_GBufferMetallicRoughnessTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(7 + NUM_POINT_LIGHTS + NUM_SPOT_LIGHTS, m_GBufferEmissiveTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(8 + NUM_POINT_LIGHTS + NUM_SPOT_LIGHTS, m_DirLightShadowMapTarget.GetHandleSRV()->HandleGPU);

		for (uint32_t i = 0u; i < NUM_SPOT_LIGHTS; i++)
		{
			pCmdList->SetGraphicsRootDescriptorTable(9 + NUM_POINT_LIGHTS + NUM_SPOT_LIGHTS + i, m_SpotLightShadowMapTarget[i].GetHandleSRV()->HandleGPU);
		}
	}
	else
	{
		pCmdList->SetGraphicsRootDescriptorTable(1, m_IBL_CB.GetHandle()->HandleGPU);

		pCmdList->SetGraphicsRootDescriptorTable(2, m_SceneDepthTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(3, m_GBufferBaseColorTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(4, m_GBufferNormalTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(5, m_GBufferMetallicRoughnessTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(6, m_GBufferEmissiveTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(7, m_IBLBaker.GetHandleSRV_DFG()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(8, m_IBLBaker.GetHandleSRV_DiffuseLD()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(9, m_IBLBaker.GetHandleSRV_SpecularLD()->HandleGPU);
	}

	pCmdList->SetPipelineState(m_pDeferredShadingPSO.Get());
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_SceneColorTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawSkyBox(ID3D12GraphicsCommandList* pCmdList, const Vector3& lightForward, const Matrix& viewRotProj, const Matrix& view, const Matrix& proj, const Matrix& skyViewLutReferential)
{
	::PIXScopedEvent(pCmdList, 0, L"DrawSkyBox");

	DirectX::TransitionResource(pCmdList, m_SceneColorTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	DirectX::TransitionResource(pCmdList, m_GBufferNormalTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	DirectX::TransitionResource(pCmdList, m_GBufferMetallicRoughnessTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);

	D3D12_CPU_DESCRIPTOR_HANDLE rtvs[3] = {
		m_SceneColorTarget.GetHandleRTV()->HandleCPU,
		m_GBufferNormalTarget.GetHandleRTV()->HandleCPU, 
		m_GBufferMetallicRoughnessTarget.GetHandleRTV()->HandleCPU 
	};
	const DescriptorHandle* handleDSV = m_SceneDepthTarget.GetHandleDSV();

	pCmdList->OMSetRenderTargets(3, rtvs, FALSE, &handleDSV->HandleCPU);
	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);

	if (m_drawSponza)
	{
		// UEのDirectionalLightComponent::GetOuterSpaceLuminance()を参考にしている
		const Vector3& discLuminance = GetSunLightDiscLuminance(m_directionalLightIntensity, Vector3::One);
		m_SkyBox.DrawSkyAtmosphere(
			pCmdList,
			m_SkyViewLUT_Target,
			m_SkyTransmittanceLUT_Target,
			view,
			proj,
			viewRotProj,
			SKY_BOX_HALF_EXTENT,
			skyViewLutReferential,
			PLANET_BOTTOM_RADIUS_KM,
			-lightForward, // これはDirectionalLightの方向でなく、カメラから見た太陽の方向なので符号を逆にする
			discLuminance
		);
	}
	else
	{
		m_SkyBox.DrawEnvironmentCubeMap(pCmdList, m_SphereMapConverter.GetHandleGPU(), view, proj, SKY_BOX_HALF_EXTENT);
	}

	DirectX::TransitionResource(pCmdList, m_SceneColorTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferNormalTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferMetallicRoughnessTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawDepthBuffer(ID3D12GraphicsCommandList* pCmdList, ALPHA_MODE AlphaMode)
{
	if (m_useMeshlet)
	{
		pCmdList->SetGraphicsRootDescriptorTable(1, m_MeshManager.GetMeshesDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(2, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(3, m_MeshManager.GetMaterialsDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(4, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);

		static_cast<ID3D12GraphicsCommandList6*>(pCmdList)->DispatchMesh(static_cast<UINT>(m_MeshManager.GetMeshletCount()), 1, 1);
	}
	else
	{
		for (const Model* model : m_pModels)
		{
			for (size_t i = 0; i < model->GetMeshCount(); i++)
			{
				const Mesh* pMesh = model->GetMesh(i);

				// TODO:Materialはとりあえず最初は一種類しか作らない。テクスチャの差し替えで使いまわす
				const Material* pMaterial = model->GetMaterial(pMesh->GetMaterialIdx());

				if (AlphaMode == ALPHA_MODE::ALPHA_MODE_OPAQUE && pMaterial->GetDoubleSided())
				{
					continue;
				}
				else if (AlphaMode == ALPHA_MODE::ALPHA_MODE_MASK && !pMaterial->GetDoubleSided())
				{
					continue;
				}

				pCmdList->SetGraphicsRootDescriptorTable(1, pMesh->GetConstantBufferHandle(m_FrameIndex).HandleGPU);

				pCmdList->SetGraphicsRootDescriptorTable(2, pMaterial->GetCBHandle().HandleGPU);
				pCmdList->SetGraphicsRootDescriptorTable(3, pMaterial->GetTextureSrvHandle(Material::TEXTURE_USAGE_BASE_COLOR).HandleGPU);

				// 現状ではDepthのみ描画するケースでカリングを有効にするケースがない
				pMesh->Draw(static_cast<ID3D12GraphicsCommandList6*>(pCmdList));
			}
		}
	}
}

void SampleApp::DrawMeshToGBuffer(ID3D12GraphicsCommandList* pCmdList, ALPHA_MODE AlphaMode)
{
	assert(!m_useMeshlet);

	for (const Model* model : m_pModels)
	{
		for (size_t i = 0; i < model->GetMeshCount(); i++)
		{
			const Mesh* pMesh = model->GetMesh(i);

			// TODO:Materialはとりあえず最初は一種類しか作らない。テクスチャの差し替えで使いまわす
			const Material* pMaterial = model->GetMaterial(pMesh->GetMaterialIdx());

			if (AlphaMode == ALPHA_MODE::ALPHA_MODE_OPAQUE && pMaterial->GetDoubleSided())
			{
				continue;
			}
			else if (AlphaMode == ALPHA_MODE::ALPHA_MODE_MASK && !pMaterial->GetDoubleSided())
			{
				continue;
			}

			pCmdList->SetGraphicsRootDescriptorTable(0, pMesh->GetConstantBufferHandle(m_FrameIndex).HandleGPU);
			pCmdList->SetGraphicsRootDescriptorTable(3, pMaterial->GetCBHandle().HandleGPU);
			pCmdList->SetGraphicsRootDescriptorTable(4, pMaterial->GetTextureSrvHandle(Material::TEXTURE_USAGE_BASE_COLOR).HandleGPU);
			pCmdList->SetGraphicsRootDescriptorTable(5, pMaterial->GetTextureSrvHandle(Material::TEXTURE_USAGE_METALLIC_ROUGHNESS).HandleGPU);
			pCmdList->SetGraphicsRootDescriptorTable(6, pMaterial->GetTextureSrvHandle(Material::TEXTURE_USAGE_NORMAL).HandleGPU);
			pCmdList->SetGraphicsRootDescriptorTable(7, pMaterial->GetTextureSrvHandle(Material::TEXTURE_USAGE_EMISSIVE).HandleGPU);

			pMesh->Draw(static_cast<ID3D12GraphicsCommandList6*>(pCmdList));
		}
	}
}

void SampleApp::DrawDepthBufferFromVBuffer(ID3D12GraphicsCommandList* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"DrawDepthBufferFromVBuffer");

	DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);

	const DescriptorHandle* handleDSV = m_SceneDepthTarget.GetHandleDSV();
	pCmdList->OMSetRenderTargets(0, nullptr, FALSE, &handleDSV->HandleCPU);

	m_SceneDepthTarget.ClearView(pCmdList);

	pCmdList->SetGraphicsRootSignature(m_DepthBufferFromVBufferRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_VBufferTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetPipelineState(m_pDepthBufferFromVBufferPSO.Get());

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawHCB(ID3D12GraphicsCommandList* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"BuildHCB");

	// シェーダ側と合わせている
	const size_t GROUP_SIZE_X = 1 << (HCB_MAX_NUM_OUTPUT_MIP - 1);
	const size_t GROUP_SIZE_Y = 1 << (HCB_MAX_NUM_OUTPUT_MIP - 1);

	uint32_t mip0SizeX = (uint32_t)m_HCB_Target.GetDesc().Width;
	uint32_t mip0SizeY = (uint32_t)m_HCB_Target.GetDesc().Height;

	D3D12_RESOURCE_BARRIER templateBarrier = {};
	templateBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	templateBarrier.Transition.pResource = m_HCB_Target.GetResource();

	std::vector<D3D12_RESOURCE_BARRIER> mipBarriers;

	// バリアの設定。HZBの場合はサブリソースごとにSRVかUAVかで指定を変える
	DirectX::TransitionResource(pCmdList, m_SceneColorTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

	for (uint32_t mip = 0; mip < HCB_MAX_NUM_OUTPUT_MIP; mip++)
	{
		D3D12_RESOURCE_BARRIER mipBarrier = templateBarrier;
		mipBarrier.Transition.Subresource = mip;
		mipBarrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
		mipBarrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

		mipBarriers.push_back(mipBarrier);
	}

	// DirectX::TransitionResource()ではサブリソースごとの指定はできないのでScopedBarrierを使う
	DirectX::ScopedBarrier mipTransitions(pCmdList, mipBarriers.data(), mipBarriers.size());

	pCmdList->SetComputeRootSignature(m_HCB_RootSig.GetPtr());
	pCmdList->SetPipelineState(m_pHCB_PSO.Get());
	pCmdList->SetComputeRootDescriptorTable(0, m_HCB_CB.GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(1, m_SceneColorTarget.GetHandleSRV()->HandleGPU);

	for (uint32_t mip = 0; mip < HCB_MAX_NUM_OUTPUT_MIP; mip++)
	{
		pCmdList->SetComputeRootDescriptorTable(2 + mip, m_HCB_Target.GetHandleUAVs()[mip]->HandleGPU);
	}

	// グループ数は切り上げ
	UINT NumGroupX = DivideAndRoundUp(mip0SizeX, GROUP_SIZE_X);
	UINT NumGroupY = DivideAndRoundUp(mip0SizeY, GROUP_SIZE_Y);
	UINT NumGroupZ = 1;
	pCmdList->Dispatch(NumGroupX, NumGroupY, NumGroupZ);

	m_HCB_Target.BarrierUAV(pCmdList);

	DirectX::TransitionResource(pCmdList, m_SceneColorTarget.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawHZB(ID3D12GraphicsCommandList* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"BuildHZB");

	// シェーダ側と合わせている
	const size_t GROUP_SIZE_X = 1 << (HZB_MAX_NUM_OUTPUT_MIP - 1);
	const size_t GROUP_SIZE_Y = 1 << (HZB_MAX_NUM_OUTPUT_MIP - 1);

	uint32_t mip0SizeX = (uint32_t)m_HZB_Target.GetDesc().Width;
	uint32_t mip0SizeY = (uint32_t)m_HZB_Target.GetDesc().Height;
	uint32_t numMips = m_HZB_Target.GetDesc().MipLevels;
	uint32_t numDrawCall = (uint32_t)m_pHZB_CBs.size();
	assert(numDrawCall > 0);

	D3D12_RESOURCE_BARRIER templateBarrier = {};
	templateBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	templateBarrier.Transition.pResource = m_HZB_Target.GetResource();

	for (uint32_t i = 0; i < numDrawCall; i++)
	{
		uint32_t numOutputMip = 0;
		if (i == 0)
		{
			numOutputMip = DirectX::XMMin(numMips, HZB_MAX_NUM_OUTPUT_MIP);
		}
		else
		{
			numOutputMip = DirectX::XMMin(numMips - HZB_MAX_NUM_OUTPUT_MIP * i, HZB_MAX_NUM_OUTPUT_MIP);
		}
		assert(numOutputMip > 0);

		std::vector<D3D12_RESOURCE_BARRIER> mipBarriers;

		// バリアの設定。HZBの場合はサブリソースごとにSRVかUAVかで指定を変える
		if (i == 0)
		{
			DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		}
		else
		{
			D3D12_RESOURCE_BARRIER parentMipBarrier = templateBarrier;
			parentMipBarrier.Transition.Subresource = HZB_MAX_NUM_OUTPUT_MIP * i - 1;
			parentMipBarrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
			parentMipBarrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

			mipBarriers.push_back(parentMipBarrier);
		}

		for (uint32_t mip = 0; mip < numOutputMip; mip++)
		{
			D3D12_RESOURCE_BARRIER mipBarrier = templateBarrier;
			mipBarrier.Transition.Subresource = HZB_MAX_NUM_OUTPUT_MIP * i + mip;
			mipBarrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
			mipBarrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

			mipBarriers.push_back(mipBarrier);
		}

		// DirectX::TransitionResource()ではサブリソースごとの指定はできないのでScopedBarrierを使う
		DirectX::ScopedBarrier mipTransitions(pCmdList, mipBarriers.data(), mipBarriers.size());

		pCmdList->SetComputeRootSignature(m_HZB_RootSig.GetPtr());
		pCmdList->SetPipelineState(m_pHZB_PSO.Get());
		pCmdList->SetComputeRootDescriptorTable(0, m_pHZB_CBs[i]->GetHandle()->HandleGPU);
		if (i == 0)
		{
			pCmdList->SetComputeRootDescriptorTable(1, m_SceneDepthTarget.GetHandleSRV()->HandleGPU);
		}
		else
		{
			pCmdList->SetComputeRootDescriptorTable(1, m_pHZB_ParentMipSRVs[i - 1]->HandleGPU);
		}

		for (uint32_t mip = 0; mip < numOutputMip; mip++)
		{
			pCmdList->SetComputeRootDescriptorTable(2 + mip, m_HZB_Target.GetHandleUAVs()[HZB_MAX_NUM_OUTPUT_MIP * i + mip]->HandleGPU);
		}

		// グループ数は切り上げ
		uint32_t minMipSizeX = (mip0SizeX >> HZB_MAX_NUM_OUTPUT_MIP * i);
		uint32_t minMipSizeY = (mip0SizeY >> HZB_MAX_NUM_OUTPUT_MIP * i);
		UINT NumGroupX = DivideAndRoundUp(minMipSizeX, GROUP_SIZE_X);
		UINT NumGroupY = DivideAndRoundUp(minMipSizeY, GROUP_SIZE_Y);
		UINT NumGroupZ = 1;
		pCmdList->Dispatch(NumGroupX, NumGroupY, NumGroupZ);

		if (i == 0)
		{
			DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
		}
	}
	
	m_HZB_Target.BarrierUAV(pCmdList);
}

void SampleApp::DrawObjectVelocity(ID3D12GraphicsCommandList* pCmdList, const DirectX::SimpleMath::Matrix& world, const DirectX::SimpleMath::Matrix& prevWorld, const DirectX::SimpleMath::Matrix& viewProjWithJitter, const DirectX::SimpleMath::Matrix& viewProjNoJitter, const DirectX::SimpleMath::Matrix& prevViewProjNoJitter)
{
	::PIXScopedEvent(pCmdList, 0, L"ObjectVelocity");

	// 変換行列用の定数バッファの更新
	{
		CbObjectVelocity* ptr = m_ObjectVelocityCB[m_FrameIndex].GetPtr<CbObjectVelocity>();
		// 行ベクトル形式の順序で乗算するのがXMMatrixMultiply()
		ptr->CurWVPWithJitter = world * viewProjWithJitter;
		ptr->CurWVPNoJitter = world * viewProjNoJitter;
		ptr->PrevWVPNoJitter = prevWorld * prevViewProjNoJitter;
	}

	DirectX::TransitionResource(pCmdList, m_ObjectVelocityTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);

	const DescriptorHandle* handleRTV = m_ObjectVelocityTarget.GetHandleRTV();
	const DescriptorHandle* handleDSV = m_SceneDepthTarget.GetHandleDSV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, &handleDSV->HandleCPU);

	m_ObjectVelocityTarget.ClearView(pCmdList);

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);

	//TODO:DrawDirectionalLightShadowMapと重複してるがとりあえず
	pCmdList->SetGraphicsRootSignature(m_ObjectVelocityRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_ObjectVelocityCB[m_FrameIndex].GetHandle()->HandleGPU);
	if (!m_useMeshlet)
	{
		pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	}
	pCmdList->SetPipelineState(m_pObjectVelocityPSO.Get());

	// Movableなものだけ描画
	if (m_useMeshlet)
	{
		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMovableMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMovableMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

		pCmdList->SetGraphicsRootDescriptorTable(1, m_MeshManager.GetMeshesDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(2, m_MeshManager.GetDrawMovableMeshletIndicesBB().GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(3, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);

#if 0 // TODO: 現在これをやるとPixキャプチャでエラーが出るので一旦コメントアウトしている。原因は不明。velocityも描画されない。
		pCmdList->ExecuteIndirect
		(
			m_MeshManager.GetHWRasCmdSig().Get(),
			1,
			m_MeshManager.GetDrawMovableMeshletIndirectArgBB().GetResource(),
			0,
			nullptr,
			0
		);
#endif

		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMovableMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMovableMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	}
	else
	{
		for (const Model* model : m_pModels)
		{
			for (size_t meshIdx = 0; meshIdx < model->GetMeshCount(); meshIdx++)
			{
				const Mesh* pMesh = model->GetMesh(meshIdx);
				if (pMesh->GetMobility() != Mobility::Movable)
				{
					continue;
				}

				pMesh->Draw(static_cast<ID3D12GraphicsCommandList6*>(pCmdList));
			}
		}
	}

	DirectX::TransitionResource(pCmdList, m_ObjectVelocityTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawCameraVelocity(ID3D12GraphicsCommandList* pCmdList, const DirectX::SimpleMath::Matrix& viewProjNoJitter)
{
	::PIXScopedEvent(pCmdList, 0, L"CameraVelocity");

	{
		CbCameraVelocity* ptr = m_CameraVelocityCB[m_FrameIndex].GetPtr<CbCameraVelocity>();
		// これはfloat精度の誤差が入る。前フレームとVPが変わらなくても誤差で単位行列にはならない
		ptr->ClipToPrevClip = viewProjNoJitter.Invert() * m_PrevViewProjNoJitter;
	}

	DirectX::TransitionResource(pCmdList, m_VelocityTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = m_VelocityTarget.GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	m_VelocityTarget.ClearView(pCmdList);

	pCmdList->SetGraphicsRootSignature(m_CameraVelocityRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_CameraVelocityCB[m_FrameIndex].GetHandle()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(1, m_SceneDepthTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(2, m_ObjectVelocityTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetPipelineState(m_pCameraVelocityPSO.Get());

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_VelocityTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawSSAOSetup(ID3D12GraphicsCommandList* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"SSAOSetup");

	DirectX::TransitionResource(pCmdList, m_SSAOSetupTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = m_SSAOSetupTarget.GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	m_SSAOSetupTarget.ClearView(pCmdList);

	pCmdList->SetGraphicsRootSignature(m_SSAOSetupRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_SSAOSetupCB.GetHandle()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(1, m_SceneDepthTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(2, m_GBufferNormalTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetPipelineState(m_pSSAOSetupPSO.Get());

	D3D12_VIEWPORT halfResViewport = m_Viewport;
	halfResViewport.Width = (FLOAT)m_SSAOSetupTarget.GetDesc().Width;
	halfResViewport.Height = (FLOAT)m_SSAOSetupTarget.GetDesc().Height;
	pCmdList->RSSetViewports(1, &halfResViewport);

	D3D12_RECT halfResScissor = m_Scissor;
	halfResScissor.right = (LONG)m_SSAOSetupTarget.GetDesc().Width;
	halfResScissor.bottom = (LONG)m_SSAOSetupTarget.GetDesc().Height;
	pCmdList->RSSetScissorRects(1, &halfResScissor);
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_SSAOSetupTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

//TODO:SSパスは処理を共通化したい
void SampleApp::DrawSSAO(ID3D12GraphicsCommandList* pCmdList, const DirectX::SimpleMath::Matrix& proj)
{
	// 半解像度パス // TODO:フル解像度パスと処理が冗長
	{
		::PIXScopedEvent(pCmdList, 0, L"SSAOHalfRes");

		{
			CbSSAO* ptr = m_SSAO_HalfResCB[m_FrameIndex].GetPtr<CbSSAO>();
			// UE5はRandomationSize.Widthだけで割ってるがy側はHeightで割るのが自然なのでそうしている
			ptr->TemporalOffset = (float)m_TemporalAASampleIndex * Vector2(2.48f, 7.52f) / ptr->RandomationSize;
			ptr->ViewMatrix = m_CameraManipulator.GetView();
			ptr->InvProjMatrix = proj.Invert();
			ptr->bHalfRes = 1;
			ptr->Contrast = m_SSAO_Contrast;
			ptr->Intensity = m_SSAO_Intensity;
		}

		DirectX::TransitionResource(pCmdList, m_SSAO_HalfResTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

		const DescriptorHandle* handleRTV = m_SSAO_HalfResTarget.GetHandleRTV();
		pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

		m_SSAO_HalfResTarget.ClearView(pCmdList);

		pCmdList->SetGraphicsRootSignature(m_SSAO_RootSig.GetPtr());
		pCmdList->SetGraphicsRootDescriptorTable(0, m_SSAO_HalfResCB[m_FrameIndex].GetHandle()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(1, m_SceneDepthTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(2, m_SSAOSetupTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(3, m_SSAO_RandomizationTex.GetHandleSRVPtr()->HandleGPU);
		pCmdList->SetPipelineState(m_pSSAO_PSO.Get());

		D3D12_VIEWPORT halfResViewport = m_Viewport;
		halfResViewport.Width = (FLOAT)m_SSAO_HalfResTarget.GetDesc().Width;
		halfResViewport.Height = (FLOAT)m_SSAO_HalfResTarget.GetDesc().Height;
		pCmdList->RSSetViewports(1, &halfResViewport);

		D3D12_RECT halfResScissor = m_Scissor;
		halfResScissor.right = (LONG)m_SSAO_HalfResTarget.GetDesc().Width;
		halfResScissor.bottom = (LONG)m_SSAO_HalfResTarget.GetDesc().Height;
		pCmdList->RSSetScissorRects(1, &halfResScissor);
		
		pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
		pCmdList->IASetVertexBuffers(0, 1, &VBV);

		pCmdList->DrawInstanced(3, 1, 0, 0);

		DirectX::TransitionResource(pCmdList, m_SSAO_HalfResTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	}

	// フル解像度パス
	{
		::PIXScopedEvent(pCmdList, 0, L"SSAOFullRes");

		{
			CbSSAO* ptr = m_SSAO_FullResCB[m_FrameIndex].GetPtr<CbSSAO>();
			// UE5は%8しているが0-10までループするのでそのままで扱っている。またUE5はRandomationSize.Widthだけで割ってるがy側はHeightで割るのが自然なのでそうしている
			ptr->TemporalOffset = (float)m_TemporalAASampleIndex * Vector2(2.48f, 7.52f) / ptr->RandomationSize;
			ptr->ViewMatrix = m_CameraManipulator.GetView();
			ptr->InvProjMatrix = proj.Invert();
			ptr->bHalfRes = 0;
			ptr->Contrast = m_SSAO_Contrast;
			ptr->Intensity = m_SSAO_Intensity;
		}

		DirectX::TransitionResource(pCmdList, m_SSAO_FullResTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

		const DescriptorHandle* handleRTV = m_SSAO_FullResTarget.GetHandleRTV();
		pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

		m_SSAO_FullResTarget.ClearView(pCmdList);

		pCmdList->SetGraphicsRootSignature(m_SSAO_RootSig.GetPtr());
		pCmdList->SetGraphicsRootDescriptorTable(0, m_SSAO_FullResCB[m_FrameIndex].GetHandle()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(1, m_SceneDepthTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(2, m_SSAOSetupTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(3, m_SSAO_RandomizationTex.GetHandleSRVPtr()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(4, m_SSAO_HalfResTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(5, m_GBufferNormalTarget.GetHandleSRV()->HandleGPU);
		pCmdList->SetPipelineState(m_pSSAO_PSO.Get());

		pCmdList->RSSetViewports(1, &m_Viewport);
		pCmdList->RSSetScissorRects(1, &m_Scissor);
		
		pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
		pCmdList->IASetVertexBuffers(0, 1, &VBV);

		pCmdList->DrawInstanced(3, 1, 0, 0);

		DirectX::TransitionResource(pCmdList, m_SSAO_FullResTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	}
}

void SampleApp::DrawSSGI(ID3D12GraphicsCommandList* pCmdList, const DirectX::SimpleMath::Matrix& proj, const DirectX::SimpleMath::Matrix& viewRotProj)
{
	::PIXScopedEvent(pCmdList, 0, L"SSGI");

	{
		CbSSGI* ptr = m_SSGI_CB.GetPtr<CbSSGI>();
		ptr->ProjMatrix = proj;
		ptr->VRotPMatrix = viewRotProj;
		ptr->InvVRotPMatrix = viewRotProj.Invert();
		ptr->FrameSampleIndex = m_TemporalAASampleIndex;
		ptr->Intensity = m_SSGI_Intensity;
	}

	DirectX::TransitionResource(pCmdList, m_HCB_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_HZB_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferNormalTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SSGI_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	pCmdList->SetComputeRootSignature(m_SSGI_RootSig.GetPtr());
	pCmdList->SetPipelineState(m_pSSGI_PSO.Get());
	pCmdList->SetComputeRootDescriptorTable(0, m_SSGI_CB.GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(1, m_HCB_Target.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(2, m_HZB_Target.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(3, m_GBufferNormalTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(4, m_SSGI_Target.GetHandleUAVs()[0]->HandleGPU);

	// シェーダ側と合わせている
	const size_t GROUP_SIZE_X = 4;
	const size_t GROUP_SIZE_Y = 4;

	// グループ数は切り上げ
	UINT NumGroupX = DivideAndRoundUp((uint32_t)m_SSGI_Target.GetDesc().Width, GROUP_SIZE_X);
	UINT NumGroupY = DivideAndRoundUp(m_SSGI_Target.GetDesc().Height, GROUP_SIZE_Y);
	UINT NumGroupZ = 1;
	pCmdList->Dispatch(NumGroupX, NumGroupY, NumGroupZ);

	m_SSGI_Target.BarrierUAV(pCmdList);

	DirectX::TransitionResource(pCmdList, m_HCB_Target.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_HZB_Target.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferNormalTarget.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SSGI_Target.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawSSGI_Denoise(ID3D12GraphicsCommandList* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"SSGI Denoise");

	DirectX::TransitionResource(pCmdList, m_SSGI_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SSGI_DenoiseTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	pCmdList->SetComputeRootSignature(m_SSGI_DenoiseRootSig.GetPtr());
	pCmdList->SetPipelineState(m_pSSGI_DenoisePSO.Get());
	pCmdList->SetComputeRootDescriptorTable(0, m_SSGI_DenoiseCB.GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(1, m_SSGI_Target.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(2, m_SSGI_DenoiseTarget.GetHandleUAVs()[0]->HandleGPU);

	// シェーダ側と合わせている
	const size_t GROUP_SIZE_X = 8;
	const size_t GROUP_SIZE_Y = 8;

	// グループ数は切り上げ
	UINT NumGroupX = DivideAndRoundUp((uint32_t)m_SSGI_DenoiseTarget.GetDesc().Width, GROUP_SIZE_X);
	UINT NumGroupY = DivideAndRoundUp(m_SSGI_DenoiseTarget.GetDesc().Height, GROUP_SIZE_Y);
	UINT NumGroupZ = 1;
	pCmdList->Dispatch(NumGroupX, NumGroupY, NumGroupZ);

	m_SSGI_DenoiseTarget.BarrierUAV(pCmdList);

	DirectX::TransitionResource(pCmdList, m_SSGI_Target.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SSGI_DenoiseTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

// TODO: SSGIのTemporalAccumulationはUEの実装が汎用的すぎて参考にするのが難しいので一旦開発を止めている
void SampleApp::DrawSSGI_TemporalAccumulation(ID3D12GraphicsCommandList* pCmdList, const ColorTarget& prevTarget, const ColorTarget& curTarget)
{
	::PIXScopedEvent(pCmdList, 0, L"SSGI TemporalAccumulation");

	DirectX::TransitionResource(pCmdList, m_SSGI_DenoiseTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, prevTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_VelocityTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, curTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	pCmdList->SetComputeRootSignature(m_SSGI_TemporalAccumulationRootSig.GetPtr());
	pCmdList->SetPipelineState(m_pSSGI_TemporalAccumulationPSO.Get());
	pCmdList->SetComputeRootDescriptorTable(0, m_SSGI_DenoiseCB.GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(1, m_SSGI_DenoiseTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(2, prevTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(3, m_VelocityTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(4, curTarget.GetHandleUAVs()[0]->HandleGPU);

	// シェーダ側と合わせている
	const size_t GROUP_SIZE_X = 8;
	const size_t GROUP_SIZE_Y = 8;

	// グループ数は切り上げ
	UINT NumGroupX = DivideAndRoundUp((uint32_t)curTarget.GetDesc().Width, GROUP_SIZE_X);
	UINT NumGroupY = DivideAndRoundUp(curTarget.GetDesc().Height, GROUP_SIZE_Y);
	UINT NumGroupZ = 1;
	pCmdList->Dispatch(NumGroupX, NumGroupY, NumGroupZ);

	curTarget.BarrierUAV(pCmdList);

	DirectX::TransitionResource(pCmdList, m_SSGI_DenoiseTarget.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, prevTarget.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_VelocityTarget.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, curTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawAmbientLight(ID3D12GraphicsCommandList* pCmdList, const ColorTarget& SSGI_CurTarget)
{
	::PIXScopedEvent(pCmdList, 0, L"AmbientLight");

	DirectX::TransitionResource(pCmdList, m_AmbientLightTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = m_AmbientLightTarget.GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	m_AmbientLightTarget.ClearView(pCmdList);

	pCmdList->SetGraphicsRootSignature(m_AmbientLightRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_SceneColorTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(1, m_SSAO_FullResTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(2, SSGI_CurTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetPipelineState(m_pAmbientLightPSO.Get());

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_AmbientLightTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawSSR(ID3D12GraphicsCommandList* pCmdList, const DirectX::SimpleMath::Matrix& proj, const DirectX::SimpleMath::Matrix& viewRotProj)
{
	::PIXScopedEvent(pCmdList, 0, L"SSR");

	{
		CbSSR* ptr = m_SSR_CB.GetPtr<CbSSR>();
		ptr->ProjMatrix = proj;
		ptr->VRotPMatrix = viewRotProj;
		ptr->InvVRotPMatrix = viewRotProj.Invert();
		ptr->FrameSampleIndex = m_TemporalAASampleIndex;
		ptr->Intensity = m_SSR_Intensity;
		ptr->bDebugViewSSR = m_debugViewSSR ? 1 : 0;
	}

	DirectX::TransitionResource(pCmdList, m_SSR_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = m_SSR_Target.GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	m_SSR_Target.ClearView(pCmdList);

	pCmdList->SetGraphicsRootSignature(m_SSR_RootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_SSR_CB.GetHandle()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(1, m_AmbientLightTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(2, m_SceneDepthTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(3, m_GBufferNormalTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(4, m_GBufferMetallicRoughnessTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(5, m_HZB_Target.GetHandleSRV()->HandleGPU);
	pCmdList->SetPipelineState(m_pSSR_PSO.Get());

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_SSR_Target.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawVolumetricFogScattering(ID3D12GraphicsCommandList* pCmdList, const DirectX::SimpleMath::Matrix& viewRotProjNoJitter, const DirectX::SimpleMath::Matrix& viewProjNoJitter, const DirectX::SimpleMath::Matrix& prevViewProjNoJitter, const ColorTarget& prevTarget, const ColorTarget& curTarget)
{
	assert(m_drawSponza);

	::PIXScopedEvent(pCmdList, 0, L"VolumetricFogScattering");

	{
		CbVolumetricFog* ptr = m_VolumetricFogCB.GetPtr<CbVolumetricFog>();
		ptr->InvVRotPMatrix = viewRotProjNoJitter.Invert();
		// これはfloat精度の誤差が入る。前フレームとVPが変わらなくても誤差で単位行列にはならない
		ptr->ClipToPrevClip = viewProjNoJitter.Invert() * prevViewProjNoJitter;
		ptr->FrameJitterOffsetValue = VolumetricFogTemporalRandom(m_FrameNumber);
		ptr->DirectionalLightScatteringIntensity = m_directionalLightVolumetricFogScatteringIntensity;
		ptr->SpotLightScatteringIntensity = m_spotLightVolumetricFogScatteringIntensity;
	}

	DirectX::TransitionResource(pCmdList, prevTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_DirLightShadowMapTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	for (uint32_t i = 0u; i < NUM_SPOT_LIGHTS; i++)
	{
		DirectX::TransitionResource(pCmdList, m_SpotLightShadowMapTarget[i].GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	}
	DirectX::TransitionResource(pCmdList, curTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	pCmdList->SetComputeRootSignature(m_VolumetricFogScatteringRootSig.GetPtr());
	pCmdList->SetPipelineState(m_pVolumetricFogScatteringPSO.Get());
	pCmdList->SetComputeRootDescriptorTable(0, m_VolumetricFogCB.GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(1, m_DirectionalLightCB[m_FrameIndex].GetHandle()->HandleGPU);
	for (uint32_t i = 0u; i < NUM_SPOT_LIGHTS; i++)
	{
		pCmdList->SetComputeRootDescriptorTable(2 + i, m_SpotLightCB[i].GetHandle()->HandleGPU);
	}
	pCmdList->SetComputeRootDescriptorTable(2 + NUM_SPOT_LIGHTS, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(3 + NUM_SPOT_LIGHTS, m_ShadowTransformCB.GetHandle()->HandleGPU);

	pCmdList->SetComputeRootDescriptorTable(4 + NUM_SPOT_LIGHTS, prevTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(5 + NUM_SPOT_LIGHTS, m_DirLightShadowMapTarget.GetHandleSRV()->HandleGPU);
	for (uint32_t i = 0u; i < NUM_SPOT_LIGHTS; i++)
	{
		pCmdList->SetComputeRootDescriptorTable(6 + NUM_SPOT_LIGHTS + i, m_SpotLightShadowMapTarget[i].GetHandleSRV()->HandleGPU);
	}

	pCmdList->SetComputeRootDescriptorTable(6 + NUM_SPOT_LIGHTS * 2, curTarget.GetHandleUAVs()[0]->HandleGPU);

	// シェーダ側と合わせている
	const size_t GROUP_SIZE_XYZ = 4;

	UINT NumGroupX = DivideAndRoundUp((uint32_t)curTarget.GetDesc().Width, GROUP_SIZE_XYZ);
	UINT NumGroupY = DivideAndRoundUp(curTarget.GetDesc().Height, GROUP_SIZE_XYZ);
	UINT NumGroupZ = DivideAndRoundUp(curTarget.GetDesc().DepthOrArraySize, GROUP_SIZE_XYZ);
	pCmdList->Dispatch(NumGroupX, NumGroupY, NumGroupZ);

	curTarget.BarrierUAV(pCmdList);

	DirectX::TransitionResource(pCmdList, prevTarget.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_DirLightShadowMapTarget.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	for (uint32_t i = 0u; i < NUM_SPOT_LIGHTS; i++)
	{
		DirectX::TransitionResource(pCmdList, m_SpotLightShadowMapTarget[i].GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	}
	DirectX::TransitionResource(pCmdList, curTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawVolumetricFogIntegration(ID3D12GraphicsCommandList* pCmdList, const ColorTarget& curTarget)
{
	assert(m_drawSponza);

	::PIXScopedEvent(pCmdList, 0, L"VolumetricFogIntegration");

	DirectX::TransitionResource(pCmdList, curTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_VolumetricFogIntegrationTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	pCmdList->SetComputeRootSignature(m_VolumetricFogIntegrationRootSig.GetPtr());
	pCmdList->SetPipelineState(m_pVolumetricFogIntegrationPSO.Get());
	pCmdList->SetComputeRootDescriptorTable(0, m_VolumetricFogCB.GetHandle()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(1, curTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(2, m_VolumetricFogIntegrationTarget.GetHandleUAVs()[0]->HandleGPU);

	// シェーダ側と合わせている
	const size_t GROUP_SIZE_XY = 8;

	UINT NumGroupX = DivideAndRoundUp((uint32_t)m_VolumetricFogIntegrationTarget.GetDesc().Width, GROUP_SIZE_XY);
	UINT NumGroupY = DivideAndRoundUp(m_VolumetricFogIntegrationTarget.GetDesc().Height, GROUP_SIZE_XY);
	UINT NumGroupZ = 1;
	pCmdList->Dispatch(NumGroupX, NumGroupY, NumGroupZ);

	m_VolumetricFogIntegrationTarget.BarrierUAV(pCmdList);

	DirectX::TransitionResource(pCmdList, curTarget.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_VolumetricFogIntegrationTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawVolumetricFogComposition(ID3D12GraphicsCommandList* pCmdList)
{
	assert(m_drawSponza);

	::PIXScopedEvent(pCmdList, 0, L"VolumetricFogComposition");

	DirectX::TransitionResource(pCmdList, m_VolumetricCompositionTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = m_VolumetricCompositionTarget.GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	m_VolumetricCompositionTarget.ClearView(pCmdList);

	pCmdList->SetGraphicsRootSignature(m_VolumetricFogCompositionRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_VolumetricFogCB.GetHandle()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(1, m_SSR_Target.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(2, m_SceneDepthTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(3, m_VolumetricFogIntegrationTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetPipelineState(m_pVolumetricFogCompositionPSO.Get());

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_VolumetricCompositionTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawTemporalAA(ID3D12GraphicsCommandList* pCmdList, float temporalJitetrPixelsX, float temporalJitetrPixelsY, const ColorTarget& prevTarget, const ColorTarget& curTarget)
{
	::PIXScopedEvent(pCmdList, 0, L"TemporalAA");

	{
		CbTemporalAA* ptr = m_TemporalAA_CB[m_FrameIndex].GetPtr<CbTemporalAA>();
		ptr->bEnableTemporalAA = (IsEnableTemporalAA() ? 1 : 0);

		// Referenced UE.
		float totalWeight = 0;
		for (int32_t sample = 0; sample < TEMPORAL_AA_NUM_PLUS_SAMPLE; sample++)
		{
			float pixelOffsetX = TEMPORAL_AA_NEIGHBORHOOD_SAMPLE_OFFSETS[sample][0] - temporalJitetrPixelsX;
			float pixelOffsetY = TEMPORAL_AA_NEIGHBORHOOD_SAMPLE_OFFSETS[sample][1] - temporalJitetrPixelsY;
			// Gaussian fit to Blackman-Haris filter. Sigma = 0.47
			float currWeight = expf(-2.29f * (pixelOffsetX * pixelOffsetX + pixelOffsetY * pixelOffsetY));

			//TODO: Vector4に[]演算子が無いので分岐で書くしかない
			if (sample % 4 == 0)
			{
				ptr->PlusWeights[sample / 4].x = currWeight;
			}
			else if (sample % 4 == 1)
			{
				ptr->PlusWeights[sample / 4].y = currWeight;
			}
			else if (sample % 4 == 2)
			{
				ptr->PlusWeights[sample / 4].z = currWeight;
			}
			else // sample % 4 == 3
			{
				ptr->PlusWeights[sample / 4].w = currWeight;
			}

			totalWeight += currWeight;
		}

		for (uint32_t j = 0; j < TEMPORAL_AA_NUM_PLUS_VECTOR4; j++)
		{
			ptr->PlusWeights[j] /= totalWeight;
		}
	}

	if (m_drawSponza)
	{
		DirectX::TransitionResource(pCmdList, m_VolumetricCompositionTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	}
	else
	{
		DirectX::TransitionResource(pCmdList, m_SSR_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	}
	DirectX::TransitionResource(pCmdList, prevTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_VelocityTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, curTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	pCmdList->SetComputeRootSignature(m_TemporalAA_RootSig.GetPtr());
	pCmdList->SetPipelineState(m_pTemporalAA_PSO.Get());
	pCmdList->SetComputeRootDescriptorTable(0, m_TemporalAA_CB[m_FrameIndex].GetHandle()->HandleGPU);
	if (m_drawSponza)
	{
		pCmdList->SetComputeRootDescriptorTable(1, m_VolumetricCompositionTarget.GetHandleSRV()->HandleGPU);
	}
	else
	{
		pCmdList->SetComputeRootDescriptorTable(1, m_SSR_Target.GetHandleSRV()->HandleGPU);
	}
	pCmdList->SetComputeRootDescriptorTable(2, prevTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(3, m_VelocityTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetComputeRootDescriptorTable(4, curTarget.GetHandleUAVs()[0]->HandleGPU);

	// シェーダ側と合わせている
	const size_t GROUP_SIZE_X = 8;
	const size_t GROUP_SIZE_Y = 8;

	// グループ数は切り上げ
	UINT NumGroupX = DivideAndRoundUp(m_Width, GROUP_SIZE_X);
	UINT NumGroupY = DivideAndRoundUp(m_Height, GROUP_SIZE_Y);
	UINT NumGroupZ = 1;
	pCmdList->Dispatch(NumGroupX, NumGroupY, NumGroupZ);

	curTarget.BarrierUAV(pCmdList);

	if (m_drawSponza)
	{
		DirectX::TransitionResource(pCmdList, m_VolumetricCompositionTarget.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	}
	else
	{
		DirectX::TransitionResource(pCmdList, m_SSR_Target.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	}
	DirectX::TransitionResource(pCmdList, prevTarget.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_VelocityTarget.GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, curTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawMotionBlur(ID3D12GraphicsCommandList* pCmdList, const ColorTarget& InputColor)
{
	::PIXScopedEvent(pCmdList, 0, L"MotionBlur");

	{
		CbMotionBlur* ptr = m_MotionBlurCB.GetPtr<CbMotionBlur>();
		ptr->Scale = m_motionBlurScale;
	}

	DirectX::TransitionResource(pCmdList, m_MotionBlurTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = m_MotionBlurTarget.GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	m_MotionBlurTarget.ClearView(pCmdList);

	pCmdList->SetGraphicsRootSignature(m_MotionBlurRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_MotionBlurCB.GetHandle()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(1, InputColor.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(2, m_VelocityTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetPipelineState(m_pMotionBlurPSO.Get());

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_MotionBlurTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawBloomSetup(ID3D12GraphicsCommandList* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"BloomSetup");

	DirectX::TransitionResource(pCmdList, m_BloomSetupTarget[0].GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = m_BloomSetupTarget[0].GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	pCmdList->SetGraphicsRootSignature(m_BloomSetupRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_MotionBlurTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetPipelineState(m_pBloomSetupPSO.Get());

	D3D12_VIEWPORT halfResViewport = m_Viewport;
	halfResViewport.Width = (FLOAT)m_BloomSetupTarget[0].GetDesc().Width;
	halfResViewport.Height = (FLOAT)m_BloomSetupTarget[0].GetDesc().Height;
	pCmdList->RSSetViewports(1, &halfResViewport);

	D3D12_RECT halfResScissor = m_Scissor;
	halfResScissor.right = (LONG)m_BloomSetupTarget[0].GetDesc().Width;
	halfResScissor.bottom = (LONG)m_BloomSetupTarget[0].GetDesc().Height;
	pCmdList->RSSetScissorRects(1, &halfResScissor);
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_BloomSetupTarget[0].GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawTonemap(ID3D12GraphicsCommandList* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"Tonemap");

	{
		CbTonemap* ptr = m_TonemapCB[m_FrameIndex].GetPtr<CbTonemap>();
		ptr->Type = static_cast<int>(m_ToneMapType);
		ptr->ColorSpace = static_cast<int>(m_ColorSpace);
		ptr->BaseLuminance = m_BaseLuminance;
		ptr->MaxLuminance = m_MaxLuminance;
		ptr->BloomIntensity = m_BloomIntensity;
	}

	DirectX::TransitionResource(pCmdList, m_TonemapTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = m_TonemapTarget.GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	m_TonemapTarget.ClearView(pCmdList);

	pCmdList->SetGraphicsRootSignature(m_TonemapRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_TonemapCB[m_FrameIndex].GetHandle()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(1, m_MotionBlurTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(2, m_BloomVerticalTarget[0].GetHandleSRV()->HandleGPU);
	pCmdList->SetPipelineState(m_pTonemapPSO.Get());

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_TonemapTarget.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawFXAA(ID3D12GraphicsCommandList* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"FXAA");

	{
		CbFXAA* ptr = m_FXAA_CB.GetPtr<CbFXAA>();
		ptr->bEnableFXAA = (m_enableFXAA ? 1 : 0);
		ptr->bEnableFXAAHighQuality = (m_enableFXAA_HighQuality ? 1 : 0);
	}

	DirectX::TransitionResource(pCmdList, m_FXAA_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = m_FXAA_Target.GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	m_FXAA_Target.ClearView(pCmdList);

	pCmdList->SetGraphicsRootSignature(m_FXAA_RootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_FXAA_CB.GetHandle()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(1, m_TonemapTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetPipelineState(m_pFXAA_PSO.Get());

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_FXAA_Target.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawDebugVBuffer(ID3D12GraphicsCommandList* pCmdList)
{
	assert(m_useMeshlet && !m_useNvCLAS);
	assert(
		(m_debugViewMode == DEBUG_VIEW_MODE::TRIANGLE_INDEX)
		|| (m_debugViewMode == DEBUG_VIEW_MODE::MESHLET_INDEX)
		|| (m_debugViewMode == DEBUG_VIEW_MODE::MESHLET_AABB)
	);

	::PIXScopedEvent(pCmdList, 0, L"Debug VBuffer");

	DirectX::TransitionResource(pCmdList, m_FXAA_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

	D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_FXAA_Target.GetHandleRTV()->HandleCPU;
	pCmdList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);

	pCmdList->SetGraphicsRootSignature(m_DebugVBufferRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(1, m_VBufferTarget.GetHandleSRV()->HandleGPU);
	pCmdList->SetPipelineState(m_pDebugVBuffer_PSO.Get());
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_FXAA_Target.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawMeshletAABB(ID3D12GraphicsCommandList* pCmdList)
{
	assert(m_useMeshlet && (m_debugViewMode == DEBUG_VIEW_MODE::MESHLET_AABB));

	::PIXScopedEvent(pCmdList, 0, L"Meshlet AABB");

	DirectX::TransitionResource(pCmdList, m_FXAA_Target.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);

	D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_FXAA_Target.GetHandleRTV()->HandleCPU;
	const DescriptorHandle* handleDSV = m_SceneDepthTarget.GetHandleDSV();
	pCmdList->OMSetRenderTargets(1, &rtv, FALSE, &handleDSV->HandleCPU);

	pCmdList->RSSetViewports(1, &m_Viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);

	pCmdList->SetGraphicsRootSignature(m_MeshletAABBRootSig.GetPtr());
	pCmdList->SetPipelineState(m_pMeshletAABB_PSO.Get());

	// Opaqueマテリアルのメッシュの描画
	{
		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawOpaqueMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

		pCmdList->SetGraphicsRootDescriptorTable(0, m_MeshManager.GetMeshesDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(1, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(2, m_MeshManager.GetDrawOpaqueMeshletIndicesBB().GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(3, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(4, m_MeshManager.GetUnitCubeVB().GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(5, m_MeshManager.GetUnitCubeIB().GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(6, m_MeshManager.GetMaterialsDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(7, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);

		pCmdList->ExecuteIndirect
		(
			m_MeshManager.GetHWRasCmdSig().Get(),
			1,
			m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().GetResource(),
			0,
			nullptr,
			0
		);

		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawOpaqueMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawOpaqueMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	}

	// AlphaMask, DoubleSidedマテリアルのメッシュの描画
	{
		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMaskedMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

		pCmdList->SetGraphicsRootDescriptorTable(2, m_MeshManager.GetDrawMaskedMeshletIndicesBB().GetHandleSRV()->HandleGPU);

		pCmdList->ExecuteIndirect
		(
			m_MeshManager.GetHWRasCmdSig().Get(),
			1,
			m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().GetResource(),
			0,
			nullptr,
			0
		);

		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMaskedMeshletIndirectArgBB().GetResource(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		DirectX::TransitionResource(pCmdList, m_MeshManager.GetDrawMaskedMeshletIndicesBB().GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	}

	DirectX::TransitionResource(pCmdList, m_FXAA_Target.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_SceneDepthTarget.GetResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawDownsample(ID3D12GraphicsCommandList* pCmdList, const ColorTarget& SrcColor, const ColorTarget& DstColor, uint32_t CBIdx)
{
	::PIXScopedEvent(pCmdList, 0, L"Downsample %d x %d", DstColor.GetDesc().Width, DstColor.GetDesc().Height);

	DirectX::TransitionResource(pCmdList, DstColor.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = DstColor.GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	pCmdList->SetGraphicsRootSignature(m_DownsampleRootSig.GetPtr());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_DownsampleCB[CBIdx].GetHandle()->HandleGPU);
	pCmdList->SetGraphicsRootDescriptorTable(1, SrcColor.GetHandleSRV()->HandleGPU);
	pCmdList->SetPipelineState(m_pDownsamplePSO.Get());

	
	D3D12_VIEWPORT viewport = m_Viewport;
	viewport.Width = (FLOAT)DstColor.GetDesc().Width;
	viewport.Height = (FLOAT)DstColor.GetDesc().Height;
	pCmdList->RSSetViewports(1, &viewport);

	D3D12_RECT scissor = m_Scissor;
	scissor.right = (LONG)DstColor.GetDesc().Width;
	scissor.bottom = (LONG)DstColor.GetDesc().Height;
	pCmdList->RSSetScissorRects(1, &scissor);
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, DstColor.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawFilter(ID3D12GraphicsCommandList* pCmdList, const ColorTarget& SrcColor, const ColorTarget& IntermediateColor, const ColorTarget& DstColor, const ColorTarget& DownerResultColor, const ConstantBuffer& HorizontalConstantBuffer, const ConstantBuffer& VerticalConstantBuffer)
{
	// Horizontal Gaussian Filter
	{
		::PIXScopedEvent(pCmdList, 0, L"FilterHorizontal %dx%d", IntermediateColor.GetDesc().Width, IntermediateColor.GetDesc().Height);

		DirectX::TransitionResource(pCmdList, IntermediateColor.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

		const DescriptorHandle* handleRTV = IntermediateColor.GetHandleRTV();
		pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

		pCmdList->SetGraphicsRootSignature(m_FilterRootSig.GetPtr());
		pCmdList->SetGraphicsRootDescriptorTable(0, HorizontalConstantBuffer.GetHandle()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(1, SrcColor.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(2, DownerResultColor.GetHandleSRV()->HandleGPU);
		pCmdList->SetPipelineState(m_pFilterPSO.Get());

		D3D12_VIEWPORT viewport = m_Viewport;
		viewport.Width = (FLOAT)IntermediateColor.GetDesc().Width;
		viewport.Height = (FLOAT)IntermediateColor.GetDesc().Height;
		pCmdList->RSSetViewports(1, &viewport);

		D3D12_RECT scissor = m_Scissor;
		scissor.right = (LONG)IntermediateColor.GetDesc().Width;
		scissor.bottom = (LONG)IntermediateColor.GetDesc().Height;
		pCmdList->RSSetScissorRects(1, &scissor);
		
		pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
		pCmdList->IASetVertexBuffers(0, 1, &VBV);

		pCmdList->DrawInstanced(3, 1, 0, 0);

		DirectX::TransitionResource(pCmdList, IntermediateColor.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	}

	// Vertical Gaussian Filter
	{
		::PIXScopedEvent(pCmdList, 0, L"FilterVertical %dx%d", DstColor.GetDesc().Width, DstColor.GetDesc().Height);

		DirectX::TransitionResource(pCmdList, DstColor.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

		const DescriptorHandle* handleRTV = DstColor.GetHandleRTV();
		pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

		pCmdList->SetGraphicsRootSignature(m_FilterRootSig.GetPtr());
		pCmdList->SetGraphicsRootDescriptorTable(0, VerticalConstantBuffer.GetHandle()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(1, IntermediateColor.GetHandleSRV()->HandleGPU);
		pCmdList->SetGraphicsRootDescriptorTable(2, DownerResultColor.GetHandleSRV()->HandleGPU);
		pCmdList->SetPipelineState(m_pFilterPSO.Get());
		
		D3D12_VIEWPORT viewport = m_Viewport;
		viewport.Width = (FLOAT)DstColor.GetDesc().Width;
		viewport.Height = (FLOAT)DstColor.GetDesc().Height;
		pCmdList->RSSetViewports(1, &viewport);

		D3D12_RECT scissor = m_Scissor;
		scissor.right = (LONG)DstColor.GetDesc().Width;
		scissor.bottom = (LONG)DstColor.GetDesc().Height;
		pCmdList->RSSetScissorRects(1, &scissor);
		
		pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
		pCmdList->IASetVertexBuffers(0, 1, &VBV);

		pCmdList->DrawInstanced(3, 1, 0, 0);

		DirectX::TransitionResource(pCmdList, DstColor.GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	}
}

void SampleApp::DoPathTracing(ID3D12GraphicsCommandList4* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"PathTracing");

	DirectX::TransitionResource(pCmdList, m_GBufferBaseColorTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	DirectX::TransitionResource(pCmdList, m_GBufferNormalTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	DirectX::TransitionResource(pCmdList, m_GBufferMetallicRoughnessTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	DirectX::TransitionResource(pCmdList, m_GBufferEmissiveTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	DirectX::TransitionResource(pCmdList, m_VBufferTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	D3D12_DISPATCH_RAYS_DESC dispatchDesc;
	dispatchDesc.Width = m_Width;
	dispatchDesc.Height = m_Height;
	dispatchDesc.Depth = 1;

	dispatchDesc.RayGenerationShaderRecord.StartAddress = m_RayGenShaderTableBB.GetResource()->GetGPUVirtualAddress();
	dispatchDesc.RayGenerationShaderRecord.SizeInBytes = m_RayGenShaderTableBB.GetSize();

	dispatchDesc.MissShaderTable.StartAddress = m_MissShaderTableBB.GetResource()->GetGPUVirtualAddress();
	dispatchDesc.MissShaderTable.StrideInBytes = m_MissShaderTableBB.GetSize();
	dispatchDesc.MissShaderTable.SizeInBytes = m_MissShaderTableBB.GetSize();

	dispatchDesc.HitGroupTable.StartAddress = m_HitGroupShaderTableBB.GetResource()->GetGPUVirtualAddress();
	dispatchDesc.HitGroupTable.StrideInBytes = m_HitGroupShaderRecordSize;
	dispatchDesc.HitGroupTable.SizeInBytes = m_HitGroupShaderTableBB.GetSize();

	dispatchDesc.CallableShaderTable.StartAddress = 0;
	dispatchDesc.CallableShaderTable.StrideInBytes = 0;
	dispatchDesc.CallableShaderTable.SizeInBytes = 0;

	pCmdList->SetComputeRootSignature(m_GlobalRootSig.GetPtr());
	pCmdList->SetPipelineState1(m_pStateObject.Get());
	pCmdList->SetComputeRootDescriptorTable(0, m_CameraCB[m_FrameIndex].GetHandle()->HandleGPU);
	if (m_useNvCLAS)
	{
		pCmdList->SetComputeRootDescriptorTable(1, m_MeshManager.GetMeshesDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
	}
	else
	{
		pCmdList->SetComputeRootDescriptorTable(1, m_MeshManager.GetMeshesDescHeapIndicesForPathTracingCB().GetHandleCBV()->HandleGPU);
	}
	pCmdList->SetComputeRootDescriptorTable(2, m_MeshManager.GetMaterialsDescHeapIndicesCB().GetHandleCBV()->HandleGPU);
	if (m_useNvCLAS)
	{
		pCmdList->SetComputeRootDescriptorTable(3, m_MeshManager.GetClusterAccelerationStructure().GetHandleSRV()->HandleGPU);
		pCmdList->SetComputeRootDescriptorTable(4, m_MeshManager.GetMeshletMeshMaterialTableSB().GetHandleSRV()->HandleGPU);
		pCmdList->SetComputeRootDescriptorTable(5, m_MeshManager.GetNvShaderExtnSB().GetHandleUAV()->HandleGPU);
	}
	else
	{
		pCmdList->SetComputeRootDescriptorTable(3, m_MeshManager.GetAccelerationStructure().GetHandleSRV()->HandleGPU);
	}

	pCmdList->DispatchRays(&dispatchDesc);

	DirectX::TransitionResource(pCmdList, m_GBufferBaseColorTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferNormalTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferMetallicRoughnessTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_GBufferEmissiveTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	DirectX::TransitionResource(pCmdList, m_VBufferTarget.GetResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void SampleApp::DrawBackBuffer(ID3D12GraphicsCommandList* pCmdList)
{
	std::wstring renderTargetName;
	switch (m_debugViewMode)
	{
		using enum DEBUG_VIEW_MODE;
		case NONE:
		case MESHLET_INDEX:
			if (m_useMeshlet)
			{
				renderTargetName = L"Final Result";
			}
			else
			{
				renderTargetName = L"GBufferBaseColor";
			}
			break;
		case MESHLET_AABB:
			renderTargetName = L"Final Result";
			break;
		case DEPTH:
			renderTargetName = L"SceneDepth";
			break;
		case BASECOLOR:
		case TEXCOORD:
			renderTargetName = L"GBufferBaseColor";
			break;
		case NORMAL:
			renderTargetName = L"GBufferNormal";
			break;
		case METALLIC_ROUGHNESS:
			renderTargetName = L"GBufferMetallicRoughness";
			break;
		case EMISSIVE:
			renderTargetName = L"GBufferEmissive";
			break;
		case SSAO_FULL_RES:
			renderTargetName = L"SSAO Full Res";
			break;
		case SSAO_HALF_RES:
			renderTargetName = L"SSAO Half Res";
			break;
		case SSGI:
			renderTargetName = L"SSGI";
			break;
		case VELOCITY:
			renderTargetName = L"Velocity";
			break;
		case TRIANGLE_INDEX:
			if (m_useMeshlet)
			{
				renderTargetName = L"Final Result";
			}
			else
			{
				renderTargetName = L"GBufferBaseColor";
			}
			break;
		default:
			assert(false);
			break;
	}

	::PIXScopedEvent(pCmdList, 0, L"Draw %s to BackBuffer", renderTargetName.c_str());

	{
		CbSampleTexture* ptr = m_BackBufferCB.GetPtr<CbSampleTexture>();
		ptr->Contrast = m_debugViewContrast;

		switch (m_debugViewMode)
		{
			using enum DEBUG_VIEW_MODE;
			case NONE:
			case BASECOLOR:
			case METALLIC_ROUGHNESS:
			case EMISSIVE:
			case SSGI:
			case TRIANGLE_INDEX:
			case MESHLET_INDEX:
			case MESHLET_AABB:
			case TEXCOORD:
				ptr->bOnlyRedChannel = 0;
				ptr->Scale = 1.0f;
				ptr->Bias = 0.0f;
				break;
			case DEPTH:
			case SSAO_FULL_RES:
			case SSAO_HALF_RES:
				ptr->bOnlyRedChannel = 1;
				ptr->Scale = 1.0f;
				ptr->Bias = 0.0f;
				break;
			case NORMAL:
			case VELOCITY:
				ptr->bOnlyRedChannel = 0;
				ptr->Scale = 0.5f;
				ptr->Bias = 0.5f;
				break;
			default:
				assert(false);
				break;
		}
	}

	// R8_UNORMとR10G10B10A2_UNORMではCopyResourceでは非対応でエラーが出るのでシェーダでコピーする

	//DirectX::TransitionResource(pCmd, m_SSAO_FullResTarget.GetResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
	//DirectX::TransitionResource(pCmd, m_BackBuffer[m_FrameIndex].GetResource(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
	//pCmd->CopyResource(m_BackBuffer[m_FrameIndex].GetResource(), m_SSAO_FullResTarget.GetResource());
	//DirectX::TransitionResource(pCmd, m_SSAO_FullResTarget.GetResource(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	//DirectX::TransitionResource(pCmd, m_BackBuffer[m_FrameIndex].GetResource(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);

	DirectX::TransitionResource(pCmdList, m_BackBuffer[m_FrameIndex].GetResource(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = m_BackBuffer[m_FrameIndex].GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	m_BackBuffer[m_FrameIndex].ClearView(pCmdList);

	pCmdList->SetGraphicsRootSignature(m_BackBufferRootSig.GetPtr());
	pCmdList->SetPipelineState(m_pBackBufferPSO.Get());
	pCmdList->SetGraphicsRootDescriptorTable(0, m_BackBufferCB.GetHandle()->HandleGPU);
	switch (m_debugViewMode)
	{
		using enum DEBUG_VIEW_MODE;
		case NONE:
		case MESHLET_AABB:
			pCmdList->SetGraphicsRootDescriptorTable(1, m_FXAA_Target.GetHandleSRV()->HandleGPU);
			break;
		case DEPTH:
			pCmdList->SetGraphicsRootDescriptorTable(1, m_SceneDepthTarget.GetHandleSRV()->HandleGPU);
			break;
		case BASECOLOR:
		case TEXCOORD:
			pCmdList->SetGraphicsRootDescriptorTable(1, m_GBufferBaseColorTarget.GetHandleSRV()->HandleGPU);
			break;
		case NORMAL:
			pCmdList->SetGraphicsRootDescriptorTable(1, m_GBufferNormalTarget.GetHandleSRV()->HandleGPU);
			break;
		case METALLIC_ROUGHNESS:
			pCmdList->SetGraphicsRootDescriptorTable(1, m_GBufferMetallicRoughnessTarget.GetHandleSRV()->HandleGPU);
			break;
		case EMISSIVE:
			pCmdList->SetGraphicsRootDescriptorTable(1, m_GBufferEmissiveTarget.GetHandleSRV()->HandleGPU);
			break;
		case SSAO_FULL_RES:
			pCmdList->SetGraphicsRootDescriptorTable(1, m_SSAO_FullResTarget.GetHandleSRV()->HandleGPU);
			break;
		case SSAO_HALF_RES:
			pCmdList->SetGraphicsRootDescriptorTable(1, m_SSAO_HalfResTarget.GetHandleSRV()->HandleGPU);
			break;
		case SSGI:
			pCmdList->SetGraphicsRootDescriptorTable(1, m_SSGI_DenoiseTarget.GetHandleSRV()->HandleGPU);
			break;
		case VELOCITY:
			pCmdList->SetGraphicsRootDescriptorTable(1, m_VelocityTarget.GetHandleSRV()->HandleGPU);
			break;
		case TRIANGLE_INDEX:
			if (m_useMeshlet && !m_useNvCLAS)
			{
				pCmdList->SetGraphicsRootDescriptorTable(1, m_FXAA_Target.GetHandleSRV()->HandleGPU);
			}
			else
			{
				pCmdList->SetGraphicsRootDescriptorTable(1, m_GBufferBaseColorTarget.GetHandleSRV()->HandleGPU);
			}
			break;
		case MESHLET_INDEX:
			if (m_useNvCLAS)
			{
				pCmdList->SetGraphicsRootDescriptorTable(1, m_GBufferBaseColorTarget.GetHandleSRV()->HandleGPU);
			}
			else
			{
				pCmdList->SetGraphicsRootDescriptorTable(1, m_FXAA_Target.GetHandleSRV()->HandleGPU);
			}
			break;
		default:
			assert(false);
			break;
	}

	// BackBufferのサイズはウィンドウサイズになっているのでアスペクト比を維持する
	DXGI_SWAP_CHAIN_DESC desc;
	m_pSwapChain->GetDesc(&desc);

	D3D12_VIEWPORT viewport = m_Viewport;
	if ((float)desc.BufferDesc.Width / desc.BufferDesc.Height < (float)m_Width / m_Height)
	{
		viewport.Width = (float)desc.BufferDesc.Width;
		viewport.Height = desc.BufferDesc.Width * ((float)m_Height / m_Width);
		viewport.TopLeftX = 0.0f;
		viewport.TopLeftY = desc.BufferDesc.Height * 0.5f - viewport.Height * 0.5f;
	}
	else
	{
		viewport.Height = (float)desc.BufferDesc.Height;
		viewport.Width = desc.BufferDesc.Height * ((float)m_Width / m_Height);
		viewport.TopLeftX = desc.BufferDesc.Width * 0.5f - viewport.Width * 0.5f;
		viewport.TopLeftY = 0.0f;
	}

	pCmdList->RSSetViewports(1, &viewport);
	pCmdList->RSSetScissorRects(1, &m_Scissor);
	
	pCmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3D12_VERTEX_BUFFER_VIEW& VBV = m_QuadVB.GetView();
	pCmdList->IASetVertexBuffers(0, 1, &VBV);

	pCmdList->DrawInstanced(3, 1, 0, 0);

	DirectX::TransitionResource(pCmdList, m_BackBuffer[m_FrameIndex].GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
}

void SampleApp::DrawImGui(ID3D12GraphicsCommandList* pCmdList)
{
	::PIXScopedEvent(pCmdList, 0, L"ImGui");

	// TODO: Transitionが直前のパスと重複している
	DirectX::TransitionResource(pCmdList, m_BackBuffer[m_FrameIndex].GetResource(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorHandle* handleRTV = m_BackBuffer[m_FrameIndex].GetHandleRTV();
	pCmdList->OMSetRenderTargets(1, &handleRTV->HandleCPU, FALSE, nullptr);

	// https://github.com/ocornut/imgui/wiki/Getting-Started#example-if-you-are-using-raw-win32-api--directx12を参考にしている
	ImGui_ImplDX12_NewFrame();
	ImGui_ImplWin32_NewFrame();
	ImGui::NewFrame();

	ImGui::Begin("Render Settings");

	ImGui::Text("Pix Gpu Capture : Ins");

	// imgui_demo.cppを参考にしている。右列のラベル部分のサイズを固定する
    ImGui::PushItemWidth(ImGui::GetFontSize() * -12);

	if (ImGui::CollapsingHeader("Debug View", ImGuiTreeNodeFlags_DefaultOpen))
	{
		using enum DEBUG_VIEW_MODE;
		// TODO:ラジオボタンだと面積を大きく撮るのでドロップダウンリストにしたい
		ImGui::RadioButton("No Debug View", reinterpret_cast<int*>(& m_debugViewMode), static_cast<int>(NONE));
		ImGui::RadioButton("Depth", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(DEPTH));
		ImGui::RadioButton("BaseColor", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(BASECOLOR));
		ImGui::RadioButton("Normal", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(NORMAL));
		ImGui::RadioButton("TexCoord", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(TEXCOORD));
		ImGui::RadioButton("MetallicRoughness", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(METALLIC_ROUGHNESS));
		ImGui::RadioButton("Emissive", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(EMISSIVE));
		ImGui::RadioButton("Velocity", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(VELOCITY));
		ImGui::RadioButton("SSAO FullRes", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(SSAO_FULL_RES));
		ImGui::RadioButton("SSAO HalfRes", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(SSAO_HALF_RES));
		ImGui::RadioButton("SSGI", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(SSGI));
		ImGui::RadioButton("Triangle Index", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(TRIANGLE_INDEX));
		if (m_useMeshlet)
		{
			ImGui::RadioButton("Meshlet Index", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(MESHLET_INDEX));
			if (!m_useNvCLAS)
			{
				ImGui::RadioButton("Meshlet AABB", reinterpret_cast<int*>(&m_debugViewMode), static_cast<int>(MESHLET_AABB));
			}
		}
		ImGui::SliderFloat("Debug View Contrast", &m_debugViewContrast, 0.01f, 100.0f, "%f", ImGuiSliderFlags_Logarithmic);
	}

	if (ImGui::CollapsingHeader("Culling", ImGuiTreeNodeFlags_DefaultOpen))
	{
		ImGui::Checkbox("Frustum Culling", &m_enableFrustumCulling);
		ImGui::Checkbox("Occlusion Culling", &m_enableOcclusionCulling);
		ImGui::Checkbox("Back Face Culling", &m_enableBackFaceCulling);
		ImGui::Checkbox("Freeze Culling", &m_freezeCulling);
	}

	if (ImGui::CollapsingHeader("Light Intensity"))
	{
		ImGui::SliderFloat("Dir Light Intensity", &m_directionalLightIntensity, 0.0f, 100.0f);
		ImGui::SliderFloat("Point Light Intensity", &m_pointLightIntensity, 0.0f, 1000.0f);
		ImGui::SliderFloat("Spot Light Intensity", &m_spotLightIntensity, 0.0f, 10000.0f);
	}

	if (ImGui::CollapsingHeader("Velocity and Motion Blur"))
	{
		ImGui::Checkbox("Move Flower Base", &m_moveFlowerVase);
		ImGui::Checkbox("Generate Velocity", &m_enableVelocity);
		ImGui::SliderFloat("Motion Blur Scale", &m_motionBlurScale, 0.0f, 10.0f);
	}

	if (ImGui::CollapsingHeader("SSAO"))
	{
		ImGui::SliderFloat("SSAO Contrast", &m_SSAO_Contrast, 0.01f, 10.0f, "%f", ImGuiSliderFlags_Logarithmic);
		ImGui::SliderFloat("SSAO Intensity", &m_SSAO_Intensity, 0.0f, 1.0f);
	}

	if (ImGui::CollapsingHeader("SSGI(WIP)"))
	{
		ImGui::SliderFloat("SSGI Intensity", &m_SSGI_Intensity, 0.0f, 1.0f);
	}

	if (ImGui::CollapsingHeader("Volumetric Fog Intensity"))
	{
		ImGui::SliderFloat("Dir Light Scattering", &m_directionalLightVolumetricFogScatteringIntensity, 0.0f, 10000.0f);
		ImGui::SliderFloat("Spot Light Scattering", &m_spotLightVolumetricFogScatteringIntensity, 0.0f, 100000.0f);
	}

	if (ImGui::CollapsingHeader("AA"))
	{
		ImGui::Checkbox("Temporal AA", &m_enableTemporalAA);
		ImGui::Checkbox("FXAA", &m_enableFXAA);
		ImGui::Checkbox("FXAA High Quality", &m_enableFXAA_HighQuality);
	}

	if (ImGui::CollapsingHeader("Tonemap"))
	{
		using enum TONE_MAP;
		// TODO:ラジオボタンだと面積を大きく撮るのでドロップダウンリストにしたい
		ImGui::RadioButton("No Tonemap", reinterpret_cast<int*>(&m_ToneMapType), static_cast<int>(NONE));
		ImGui::RadioButton("Reinhard", reinterpret_cast<int*>(&m_ToneMapType), static_cast<int>(REINHARD));
		ImGui::RadioButton("Gran Turismo", reinterpret_cast<int*>(&m_ToneMapType), static_cast<int>(GRAN_TURISMO));
		ImGui::RadioButton("Khronos PBR Neutral", reinterpret_cast<int*>(&m_ToneMapType), static_cast<int>(KHRONOS_PBR_NEUTRAL));
	}

	if (ImGui::CollapsingHeader("Other Postprocess"))
	{
		ImGui::SliderFloat("SSR Intensity", &m_SSR_Intensity, 0.0f, 10.0f);
	#if 0 // TODO: SSRだけでなくVolumetricFogも表示されるので、一旦機能をカット。将来的に他のパスについてもDebugViewを一通り揃えるなら改めてSSRについても正しいものを追加する
		ImGui::Checkbox("Debug View SSR", &m_debugViewSSR);
	#endif
		ImGui::SliderFloat("Bloom Intensity", &m_BloomIntensity, 0.0f, 10.0f);
	}

	ImGui::End();

	ImGui::Render();
	ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), pCmdList);

	DirectX::TransitionResource(pCmdList, m_BackBuffer[m_FrameIndex].GetResource(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
}

void SampleApp::ChangeDisplayMode(bool hdr)
{
	if (hdr)
	{
		if (!IsSupportHDR())
		{
			MessageBox
			(
				nullptr,
				TEXT("HDRがサポートされていないディスプレイです。"),
				TEXT("HDR非サポート"),
				MB_OK | MB_ICONINFORMATION
			);
			ELOG("Error : Display not support HDR.");
			return;
		}

		HRESULT hr = m_pSwapChain->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
		if (FAILED(hr))
		{
			MessageBox
			(
				nullptr,
				TEXT("ITU-R BT.2100 PQ Systemの色域設定に失敗しました。"),
				TEXT("色域設定失敗"),
				MB_OK | MB_ICONERROR
			);
			ELOG("Error : IDXGISwapChain::SetColorSpace1() Failed.");
			return;
		}

		DXGI_HDR_METADATA_HDR10 metaData = {};

		metaData.RedPrimary[0] = GetChromaticityCoord(0.708);
		metaData.RedPrimary[1] = GetChromaticityCoord(0.292);
		metaData.BluePrimary[0] = GetChromaticityCoord(0.170);
		metaData.BluePrimary[1] = GetChromaticityCoord(0.797);
		metaData.GreenPrimary[0] = GetChromaticityCoord(0.131);
		metaData.GreenPrimary[1] = GetChromaticityCoord(0.046);
		metaData.WhitePoint[0] = GetChromaticityCoord(0.3127);
		metaData.WhitePoint[1] = GetChromaticityCoord(0.3290);

		metaData.MaxMasteringLuminance = UINT(GetMaxLuminance() * 10000);
		metaData.MinMasteringLuminance = UINT(GetMinLuminance() * 0.001);

		metaData.MaxContentLightLevel = 2000;

		hr = m_pSwapChain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(DXGI_HDR_METADATA_HDR10), &metaData);
		if (FAILED(hr))
		{
			ELOG("Error : IDXGISwapChain::SetHDRMetaData() Failed.");
		}

		m_BaseLuminance = 100.0f;
		m_MaxLuminance = GetMaxLuminance();

		std::string message;
		message += "HDRディスプレイ用に設定を変更しました\n\n";
		message += "色空間：ITU-R BT.2100 PQ\n";
		message += "最大輝度値：";
		message += std::to_string(GetMaxLuminance());
		message += " [nit]\n";
		message += "最小輝度値：";
		message += std::to_string(GetMinLuminance());
		message += " [nit]\n";

		MessageBoxA
		(
			nullptr,
			message.c_str(),
			"HDR設定成功",
			MB_OK | MB_ICONINFORMATION
		);
	}
	else
	{
		HRESULT hr = m_pSwapChain->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
		if (FAILED(hr))
		{
			MessageBox
			(
				nullptr,
				TEXT("ITU-R BT.709の色域設定に失敗しました。"),
				TEXT("色域設定失敗"),
				MB_OK | MB_ICONERROR
			);
			ELOG("Error : IDXGISwapChain::SetColorSpace1() Failed.");
			return;
		}

		DXGI_HDR_METADATA_HDR10 metaData = {};

		metaData.RedPrimary[0] = GetChromaticityCoord(0.640);
		metaData.RedPrimary[1] = GetChromaticityCoord(0.330);
		metaData.BluePrimary[0] = GetChromaticityCoord(0.300);
		metaData.BluePrimary[1] = GetChromaticityCoord(0.600);
		metaData.GreenPrimary[0] = GetChromaticityCoord(0.150);
		metaData.GreenPrimary[1] = GetChromaticityCoord(0.060);
		metaData.WhitePoint[0] = GetChromaticityCoord(0.3127);
		metaData.WhitePoint[1] = GetChromaticityCoord(0.3290);

		metaData.MaxMasteringLuminance = UINT(GetMaxLuminance() * 10000);
		metaData.MinMasteringLuminance = UINT(GetMinLuminance() * 0.001);

		metaData.MaxContentLightLevel = 100;

		hr = m_pSwapChain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(DXGI_HDR_METADATA_HDR10), &metaData);
		if (FAILED(hr))
		{
			ELOG("Error : IDXGISwapChain::SetHDRMetaData() Failed.");
		}

		m_BaseLuminance = 100.0f;
		m_MaxLuminance = 100.0f;

		std::string message;
		message += "SDRディスプレイ用に設定を変更しました\n\n";
		message += "色空間：ITU-R BT.709\n";
		message += "最大輝度値：";
		message += std::to_string(GetMaxLuminance());
		message += " [nit]\n";
		message += "最小輝度値：";
		message += std::to_string(GetMinLuminance());
		message += " [nit]\n";

		MessageBoxA
		(
			nullptr,
			message.c_str(),
			"SDR設定成功",
			MB_OK | MB_ICONINFORMATION
		);
	}
}

bool SampleApp::OnMsgProc(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp)
{
	if (ImGui::GetCurrentContext() != nullptr)
	{
		// https://github.com/ocornut/imgui/wiki/Getting-Started#example-if-you-are-using-raw-win32-api--directx12を参考にしている
		extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
		if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wp, lp))
		{
			return false;
		}
	}

	// imguiウィンドウ内でマウスイベントを扱っているときは他のウィンドウでマウスイベントは扱わない
	if (ImGui::GetIO().WantCaptureMouse)
	{
		return false;
	}

	if (
		(msg == WM_KEYDOWN)
		|| (msg == WM_SYSKEYDOWN)
		|| (msg == WM_KEYUP)
		|| (msg == WM_SYSKEYUP)
	)
	{
		DWORD mask = (1 << 29);

		bool isKeyDown = ((msg == WM_KEYDOWN) || (msg == WM_SYSKEYDOWN));
		bool isKeyUp = ((msg == WM_KEYUP) || (msg == WM_SYSKEYUP));
		//bool isAltDown = ((lp & mask) != 0);
		uint32_t keyCode = uint32_t(wp);

		if (isKeyDown)
		{
			switch (keyCode)
			{
				case VK_ESCAPE:
					PostQuitMessage(0);
					break;
			#if defined(DEBUG) || defined(_DEBUG)
				case VK_INSERT:
					// 次の1フレームをPresentToPresentでGPUキャプチャする
					PIXGpuCaptureNextFrames(L"temp.wpix", 1);
					break;
			#endif
				case 'H':
					ChangeDisplayMode(true);
					break;
				case 'S':
					ChangeDisplayMode(false);
					break;
				case 'C':
					m_CameraManipulator.Reset(CAMERA_START_POSITION, CAMERA_START_TARGET);
					m_DirLightManipulator.Reset(DIRECTIONAL_LIGHT_START_POSITION, DIRECTIONAL_LIGHT_START_TARGET);
					break;
				case 'L':
					m_isLightManipulateMode = true;
					break;
				default:
					break;
			}
		}

		if (isKeyUp)
		{
			switch (keyCode)
			{
				case 'L':
					m_isLightManipulateMode = false;
					break;
				default:
					break;
			}
		}
	}

	const UINT OLD_WM_MOUSEWHEEL = 0x020A;

	if (
		(msg == WM_LBUTTONDOWN)
		|| (msg == WM_LBUTTONUP)
		|| (msg == WM_LBUTTONDBLCLK)
		|| (msg == WM_MBUTTONDOWN)
		|| (msg == WM_MBUTTONUP)
		|| (msg == WM_MBUTTONDBLCLK)
		|| (msg == WM_RBUTTONDOWN)
		|| (msg == WM_RBUTTONUP)
		|| (msg == WM_RBUTTONDBLCLK)
		|| (msg == WM_XBUTTONDOWN)
		|| (msg == WM_XBUTTONUP)
		|| (msg == WM_XBUTTONDBLCLK)
		|| (msg == WM_MOUSEHWHEEL)
		|| (msg == WM_MOUSEMOVE)
		|| (msg == OLD_WM_MOUSEWHEEL)
	)
	{
		int x = int(LOWORD(lp));
		int y = int(HIWORD(lp));

		int delta = 0;
		if (msg == WM_MOUSEHWHEEL || msg == OLD_WM_MOUSEWHEEL)
		{
			POINT pt;
			pt.x = x;
			pt.y = y;

			ScreenToClient(hWnd, &pt);
			x = pt.x;
			y = pt.y;
		}

		int state = int(LOWORD(wp));
		bool left = ((state & MK_LBUTTON) != 0);
		bool right = ((state & MK_RBUTTON) != 0);
		bool middle = ((state & MK_MBUTTON) != 0);

		TransformManipulator::Event args = {};

		if (left)
		{
			args.Type = TransformManipulator::EventRotate;
			args.RotateH = DirectX::XMConvertToRadians(-0.5f * (x - m_PrevCursorX));
			args.RotateV = DirectX::XMConvertToRadians(0.5f * (y - m_PrevCursorY));
			if (m_isLightManipulateMode)
			{
				m_DirLightManipulator.UpdateByEvent(args);
			}
			else
			{
				m_CameraManipulator.UpdateByEvent(args);
			}
		}
		else if (right && !m_isLightManipulateMode)
		{
			args.Type = TransformManipulator::EventDolly;
			args.Dolly = DirectX::XMConvertToRadians(0.5f * (y - m_PrevCursorY));
			m_CameraManipulator.UpdateByEvent(args);
		}
		else if (middle && !m_isLightManipulateMode)
		{
			args.Type = TransformManipulator::EventMove;
			if (GetAsyncKeyState(VK_MENU) != 0)
			{
				args.MoveX = DirectX::XMConvertToRadians(0.5f * (x - m_PrevCursorX));
				args.MoveZ = DirectX::XMConvertToRadians(0.5f * (y - m_PrevCursorY));
			}
			else
			{
				args.MoveX = DirectX::XMConvertToRadians(0.5f * (x - m_PrevCursorX));
				args.MoveY = DirectX::XMConvertToRadians(0.5f * (y - m_PrevCursorY));
			}
			m_CameraManipulator.UpdateByEvent(args);
		}

		m_PrevCursorX = x;
		m_PrevCursorY = y;
	}

	return true;
}

bool SampleApp::IsEnableTemporalAA() const
{
	return m_enableTemporalAA && !m_usePathTracing && !m_useNvCLAS && !m_useDxrCLAS;
}

bool SampleApp::ShouldUseNvAPI() const
{
#if defined(DEBUG) || defined(_DEBUG)
	return (m_usePathTracing || m_useNvCLAS);
#else
	return m_useNvCLAS;
#endif
}

