#include "MeshManager.h"
#include "DescriptorPool.h"
#include "Logger.h"
#include "App.h"
#include "FileUtil.h"

#include <DirectXHelpers.h>
#include <cstddef>

using namespace DirectX::SimpleMath;

// DXRでCLASが未対応なのでそれまではNvAPIを使う
#include "nvapi.h"

namespace
{
	// Sponzaのときに花瓶を決め打ちで動かすためのインデックス
	static constexpr uint32_t MOVABLE_MESH_INDEX = 2;

	struct alignas(256) CbMesh
	{
		Matrix World;
		uint32_t MaterialIdx;
		unsigned int bMovable;
		float Padding[3];
	};

	// シェーダ側の定義と値の一致が必要
	static constexpr uint32_t MAX_MESH_COUNT = 256;

	struct alignas(256) CbMeshesDescHeapIndices
	{
		uint32_t CbMesh[MAX_MESH_COUNT];
		uint32_t SbVertexBuffer[MAX_MESH_COUNT];
		uint32_t SbMeshletBuffer[MAX_MESH_COUNT];
		uint32_t SbMeshletVerticesBuffer[MAX_MESH_COUNT];
		uint32_t SbMeshletTrianglesBuffer[MAX_MESH_COUNT];
		uint32_t SbMeshletAABBInfosBuffer[MAX_MESH_COUNT];
	};

	struct alignas(256) CbMeshesDescHeapIndicesForPathTracing
	{
		uint32_t CbMesh[MAX_MESH_COUNT];
		uint32_t SbVertexBuffer[MAX_MESH_COUNT];
		uint32_t SbIndexBuffer[MAX_MESH_COUNT];
	};

	// シェーダ側の定義と値の一致が必要
	static constexpr uint32_t MAX_MATERIAL_COUNT = 256;

	struct alignas(256) CbMaterialsDescHeapIndices
	{
		uint32_t CbMaterial[MAX_MATERIAL_COUNT];
		uint32_t BaseColorMap[MAX_MATERIAL_COUNT];
		uint32_t MetallicRoughnessMap[MAX_MATERIAL_COUNT];
		uint32_t NormalMap[MAX_MATERIAL_COUNT];
		uint32_t EmissiveMap[MAX_MATERIAL_COUNT];
		uint32_t AOMap[MAX_MATERIAL_COUNT];
	};

	// nvHLSLExtnsInternal.hのNvShaderExtnStructと対応させている
	struct NvShaderExtnStruct
	{
		uint32_t   opcode;                  // opcode
		uint32_t   rid;                     // resource ID
		uint32_t   sid;                     // sampler ID
				
		uint32_t  dst1u[4];                   // destination operand 1 (for instructions that need extra destination operands)
		uint32_t  src3u[4];                   // source operand 3
		uint32_t  src4u[4];                   // source operand 4
		uint32_t  src5u[4];                   // source operand 5
				
		uint32_t  src0u[4];                   // uint source operand  0
		uint32_t  src1u[4];                   // uint source operand  0
		uint32_t  src2u[4];                   // uint source operand  0
		uint32_t  dst0u[4];                   // uint destination operand
				
		uint32_t   markUavRef;              // the next store to UAV is fake and is used only to identify the uav slot
		uint32_t   numOutputsForIncCounter; // Used for output to IncrementCounter 
		float  padding1[27];            // struct size: 256 bytes
	};

	// DirectXTK12、Geometry.cpp/hのDirectX::ComputeBoxを参考にしている
	void CreateUnitCubeMesh(std::vector<struct Vector3>& outVertices, std::vector<uint32_t>& outIndices)
	{
		using namespace DirectX;

		outVertices.clear();
		outIndices.clear();

		// A box has six faces, each one pointing in a different direction.
		constexpr uint32_t FACE_COUNT = 6;

		static const XMVECTORF32 FACE_NORMALS[FACE_COUNT] =
		{
			{ { {  0,  0,  1, 0 } } },
			{ { {  0,  0, -1, 0 } } },
			{ { {  1,  0,  0, 0 } } },
			{ { { -1,  0,  0, 0 } } },
			{ { {  0,  1,  0, 0 } } },
			{ { {  0, -1,  0, 0 } } },
		};

		outVertices.reserve(FACE_COUNT * 4);
		outIndices.reserve(FACE_COUNT * 6);

		// Create each face in turn.
		for (uint32_t i = 0; i < FACE_COUNT; i++)
		{
			const XMVECTOR normal = FACE_NORMALS[i];

			// Get two vectors perpendicular both to the face normal and to each other.
			const XMVECTORF32 basis = (i >= 4) ? XMVECTORF32{{{0.0f, 0.0f, 1.0f, 0.0f}}} : XMVECTORF32{{{0.0f, 1.0f, 0.0f, 0.0f}}};

			const XMVECTOR side1 = XMVector3Cross(normal, basis);
			const XMVECTOR side2 = XMVector3Cross(normal, side1);

			// Six indices (two triangles) per face.
			const uint32_t vbase = static_cast<uint32_t>(outVertices.size());
			outIndices.emplace_back(vbase + 0);
			outIndices.emplace_back(vbase + 1);
			outIndices.emplace_back(vbase + 2);

			outIndices.emplace_back(vbase + 0);
			outIndices.emplace_back(vbase + 2);
			outIndices.emplace_back(vbase + 3);

			// Four vertices per face.
			// (normal - side1 - side2)
			const XMVECTOR& v0 = XMVectorSubtract(XMVectorSubtract(normal, side1), side2);
			outVertices.emplace_back(XMVectorGetX(v0), XMVectorGetY(v0), XMVectorGetZ(v0));

			// (normal - side1 + side2)
			const XMVECTOR& v1 = XMVectorAdd(XMVectorSubtract(normal, side1), side2);
			outVertices.emplace_back(XMVectorGetX(v1), XMVectorGetY(v1), XMVectorGetZ(v1));

			// (normal + side1 + side2)
			const XMVECTOR& v2 = XMVectorAdd(XMVectorAdd(normal, side1), side2);
			outVertices.emplace_back(XMVectorGetX(v2), XMVectorGetY(v2), XMVectorGetZ(v2));

			// (normal + side1 - side2)
			const XMVECTOR& v3 = XMVectorSubtract(XMVectorAdd(normal, side1), side2);
			outVertices.emplace_back(XMVectorGetX(v3), XMVectorGetY(v3), XMVectorGetZ(v3));
		}
	}

	std::wstring ConvertToValidFilePath(const std::wstring& filePath)
	{
		std::wstring result;
		if (!SearchFilePathW(filePath.c_str(), result))
		{
			return std::wstring();
		}

		if (PathIsDirectoryW(result.c_str()) != FALSE)
		{
			return  std::wstring();
		}

		return result;
	}

	// シェーダはOpaqueでかつTwoSideでないもの用と、MaskedでTwoSideなもの用の2種類しか用意しないのでその他があれば弾く
	bool IsMaterialValid(const ResMaterial& resMat)
	{
		switch (resMat.AlphaMode)
		{
			case ALPHA_MODE_OPAQUE:
				return !resMat.DoubleSided;
			case ALPHA_MODE_MASK:
				return resMat.DoubleSided;
			case ALPHA_MODE_BLEND:
				return false;
			default:
				assert(false);
				return false;
		}
	}

	size_t AlignTo(size_t value, size_t alignment)
	{
		// (value + (alignment - 1)) / alignment * alignment;
		return (value + (alignment - 1)) & ~(alignment - 1);
	}

	// CLASではローカルなVBとIBを使うのでVB用の配列を作る
	void BuildClasPositionArray(const ResMesh& resMesh, std::vector<Vector3>& positions)
	{
		positions.clear();

		size_t totalCount = 0;
		for (const meshopt_Meshlet& meshlet : resMesh.Meshlets)
		{
			totalCount += meshlet.vertex_count;
		}

		positions.reserve(totalCount);

		for (const meshopt_Meshlet& meshlet : resMesh.Meshlets)
		{
			for (unsigned int i = 0; i < meshlet.vertex_count; i++)
			{
				positions.emplace_back(resMesh.Vertices[resMesh.MeshletsVertices[meshlet.vertex_offset + i]].Position);
			}
		}
	}

	NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGS
	CreateClasTriangleArgs
	(
		const meshopt_Meshlet& meshlet,
		D3D12_GPU_VIRTUAL_ADDRESS vertexBuffer,
		D3D12_GPU_VIRTUAL_ADDRESS indexBuffer,
		uint32_t clusterId
	)
	{
		NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGS args = {};
		args.clusterId = clusterId;
		args.clusterFlags = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_CLUSTER_FLAG_NONE;
		args.triangleCount = meshlet.triangle_count;
		args.vertexCount = meshlet.vertex_count;
		args.positionTruncateBitCount = 0;
		args.indexFormat = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INDEX_FORMAT_32BIT;
		args.opacityMicromapIndexFormat = 0;
		args.baseGeometryIndexAndFlags = 0;
		args.indexBufferStride = sizeof(uint32_t);
		args.vertexBufferStride = sizeof(Vector3);
		args.geometryIndexAndFlagsBufferStride = 0;
		args.opacityMicromapIndexBufferStride = 0;
		args.indexBuffer = indexBuffer + meshlet.triangle_offset * sizeof(uint32_t);
		args.vertexBuffer = vertexBuffer + meshlet.vertex_offset * sizeof(Vector3);
		args.geometryIndexAndFlagsBuffer = 0;
		args.opacityMicromapArray = 0;
		args.opacityMicromapIndexBuffer = 0;
		return args;
	}

	bool QueryClusterOperationRequirements(ID3D12Device5* pDevice, NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INPUTS const& inputs, NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO& requirements)
	{
		requirements = {};
		
		NVAPI_GET_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO_PARAMS params = {};
		params.version = NVAPI_GET_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO_PARAMS_VER;
		params.pInput = &inputs;
		params.pInfo = &requirements;

		NvAPI_Status status = NvAPI_D3D12_GetRaytracingMultiIndirectClusterOperationRequirementsInfo(pDevice, &params);
		if (status != NVAPI_OK)
		{
			NvAPI_ShortString szError = {0};
			NvAPI_GetErrorMessage(status, szError);
			ELOG("Error : NvAPI_D3D12_GetRaytracingMultiIndirectClusterOperationRequirementsInfo Failed. status = %d, error message = %s", status, szError);
			return false;
		}

		return true;
	}

	UINT64 GetBLASSize(ID3D12DeviceRaytracing2* pRTDevice, UINT CLASCount, std::unordered_map<UINT, UINT64>& clasCountBLASSizeMapCache)
	{
		// 起動時から(CLASCount, BLASSize)のマップをキャッシュしていきキャッシュにあればそれを返す
		auto it = clasCountBLASSizeMapCache.find(CLASCount);
		if (it != clasCountBLASSizeMapCache.end())
		{
			return it->second;
		}

		D3D12_RTAS_CLAS_INPUTS_DESC clasInputsDesc = {};
		clasInputsDesc.Flags = D3D12_RTAS_OPERATION_FLAG_FAST_TRACE;
		clasInputsDesc.MaxArgCount = 1;
		clasInputsDesc.Mode = D3D12_RTAS_OPERATION_MODE_EXPLICIT_DESTINATIONS;
		clasInputsDesc.MaxTotalClasCount = CLASCount;
		clasInputsDesc.MaxClasCountPerArg = CLASCount;

		D3D12_RTAS_OPERATION_INPUTS opInputs = {};
		opInputs.Type = D3D12_RTAS_OPERATION_TYPE_BUILD_BLAS_FROM_CLAS;
		opInputs.pClasDesc = &clasInputsDesc;

		D3D12_RTAS_OPERATION_PREBUILD_INFO prebuildInfo = {};
		pRTDevice->GetRTASOperationPrebuildInfo(&opInputs, &prebuildInfo);

		clasCountBLASSizeMapCache[CLASCount] = prebuildInfo.ResultDataMaxSizeInBytes;
		return prebuildInfo.ResultDataMaxSizeInBytes;
	}
}

MeshManager::~MeshManager()
{
	Term();
}

void MeshManager::Term()
{
	m_resMeshes.clear();
	m_resMaterials.clear();
	m_resMaterialIdxTbl.clear();

	if (m_pPoolGpuVisible != nullptr)
	{
		m_pPoolGpuVisible->Release();
		m_pPoolGpuVisible = nullptr;
	}

	if (m_pPoolCpuVisible != nullptr)
	{
		m_pPoolCpuVisible->Release();
		m_pPoolCpuVisible = nullptr;
	}

	m_MeshesDescHeapIndicesCB.Term();
	m_MeshesDescHeapIndicesForPathTracingCB.Term();
	m_MaterialsDescHeapIndicesCB.Term();

	for (Resource& CB : m_MeshCBs)
	{
		CB.Term();
	}
	m_MeshCBs.clear();

	for (Resource& BB : m_MeshTransposedWorldMatrices)
	{
		BB.Term();
	}
	m_MeshTransposedWorldMatrices.clear();

	for (Resource& VB : m_VBs)
	{
		VB.Term();
	}
	m_VBs.clear();

	for (Resource& SB : m_MeshletsSBs)
	{
		SB.Term();
	}
	m_MeshletsSBs.clear();

	for (Resource& SB : m_MeshletsVerticesSBs)
	{
		SB.Term();
	}
	m_MeshletsVerticesSBs.clear();

	for (Resource& SB : m_MeshletsTrianglesSBs)
	{
		SB.Term();
	}
	m_MeshletsTrianglesSBs.clear();

	for (Resource& SB : m_MeshletsAABBInfosSBs)
	{
		SB.Term();
	}
	m_MeshletsAABBInfosSBs.clear();

	m_MeshletMeshMaterialTableSB.Term();

	m_UnitCubeVB.Term();
	m_UnitCubeIB.Term();

	m_DrawMeshletIndirectArgBB.Term();
	m_DrawMeshletIndicesBB.Term();
	m_DrawOpaqueMeshletIndirectArgBB.Term();
	m_DrawOpaqueMeshletIndicesBB.Term();
	m_DrawMaskedMeshletIndirectArgBB.Term();
	m_DrawMaskedMeshletIndicesBB.Term();
	m_DrawMovableMeshletIndirectArgBB.Term();
	m_DrawMovableMeshletIndicesBB.Term();

	for (Resource& CB : m_MaterialCBs)
	{
		CB.Term();
	}
	m_MaterialCBs.clear();

	for (Texture& tex : m_BaseColorMaps)
	{
		tex.Term();
	}
	m_BaseColorMaps.clear();

	for (Texture& tex : m_MetallicRoughnessMaps)
	{
		tex.Term();
	}
	m_MetallicRoughnessMaps.clear();

	for (Texture& tex : m_NormalMaps)
	{
		tex.Term();
	}
	m_NormalMaps.clear();

	for (Texture& tex : m_EmissiveMaps)
	{
		tex.Term();
	}
	m_EmissiveMaps.clear();

	for (Texture& tex : m_AOMaps)
	{
		tex.Term();
	}
	m_AOMaps.clear();

	for (Resource& VB : m_PositionVBs)
	{
		VB.Term();
	}
	m_PositionVBs.clear();

	for (Resource& IB : m_IBs)
	{
		IB.Term();
	}
	m_IBs.clear();

	m_BlasScratchBB.Term();
	m_BlasResultBB.Term();
	m_TlasScratchBB.Term();
	m_TlasInstanceDescBB.Term();
	m_TlasResultBB.Term();

	for (Resource& VB : m_ClasVBs)
	{
		VB.Term();
	}
	m_ClasVBs.clear();
	m_ClasScratchBB.Term();
	m_ClasResultBB.Term();
	m_ClasDestAddressBB.Term();
	m_ClasResultSizeBB.Term();
	m_ClasTriangleArgsBB.Term();
	m_ClasAddressesBB.Term();
	m_ClusterBlasArgsBB.Term();
	m_ClusterBlasScratchBB.Term();
	m_ClusterBlasResultBB.Term();
	m_ClusterBlasDestAddressesBB.Term();
	m_ClusterBlasResultSizeBB.Term();
	m_ClusterTlasScratchBB.Term();
	m_ClusterTlasInstanceDescBB.Term();
	m_ClusterTlasResultBB.Term();
	m_NvShaderExtnSB.Term();
	m_DxrClasMeshDatasSB.Term();
	m_DxrClasInputDatasSB.Term();
	m_BuildDxrClasArgsBB.Term();
	m_DxrBlasArgsTemplateBB.Term();
	m_DxrClasAddressesPerMeshBB.Term();
}

bool MeshManager::RegisterModel(const std::wstring& filePath, const Matrix& worldMat, bool useMetis)
{
	std::vector<ResMesh> meshes;
	std::vector<ResMaterial> materials;

	if (!LoadMesh(filePath.c_str(), true, useMetis, meshes, materials))
	{
		ELOG("Error : Load Mesh Failed. filepath = %ls", filePath.c_str());
		return false;
	}

	uint32_t materialBaseIdx = static_cast<uint32_t>(m_resMaterials.size());
	for (ResMesh& mesh : meshes)
	{
		mesh.MaterialIdx += materialBaseIdx;
	}

	m_resMeshes.insert(m_resMeshes.end(), meshes.begin(), meshes.end());

	const std::wstring& dirPath = GetDirectoryPath(filePath.c_str());
	for (ResMaterial& material : materials)
	{
		material.DiffuseMap = dirPath + material.DiffuseMap;
		material.SpecularMap = dirPath + material.SpecularMap;
		material.ShininessMap = dirPath + material.ShininessMap;
		material.NormalMap = dirPath + material.NormalMap;
		material.HeightMap = dirPath + material.HeightMap;
		material.BaseColorMap = dirPath + material.BaseColorMap;
		// 以下のテクスチャはパス文字列が空かどうかはテクスチャが存在するかどうかのフラグになるので空の場合は空のままにしておく必要がある
		material.MetallicRoughnessMap = dirPath + material.MetallicRoughnessMap;
		if (!material.EmissiveMap.empty())
		{
			material.EmissiveMap = dirPath + material.EmissiveMap;
		}
		if (!material.AmbientOcclusionMap.empty())
		{
			material.AmbientOcclusionMap = dirPath + material.AmbientOcclusionMap;
		}
	}

	m_resMaterials.insert(m_resMaterials.end(), materials.begin(), materials.end());

	std::vector<Matrix> matrices;
	matrices.resize(meshes.size(), worldMat);
	m_worldMatrices.insert(m_worldMatrices.end(), matrices.begin(), matrices.end());

	return true;
}

bool MeshManager::Update
(
	ID3D12Device5* pDevice,
	ID3D12DeviceRaytracing2* pRTDevice,
	ID3D12CommandQueue* pQueue,
	ID3D12GraphicsCommandList6* pCmdList,
	ID3D12CommandListRaytracing2* pRTCmdList,
	class DescriptorPool* pPoolGpuVisible,
	class DescriptorPool* pPoolCpuVisible,
	const class Texture& dummyTexture,
	bool createRTAS,
	bool createNvCLAS,
	bool createDxrCLAS
)
{
	assert(pDevice != nullptr);
	assert(pRTDevice != nullptr);
	assert(pQueue != nullptr);
	assert(pCmdList != nullptr);
	assert(pRTCmdList != nullptr);
	assert(pPoolGpuVisible != nullptr);
	assert(pPoolCpuVisible != nullptr);

	size_t meshCount = m_resMeshes.size();
	m_MeshCBs.resize(meshCount);
	m_MeshTransposedWorldMatrices.resize(meshCount);
	m_VBs.resize(meshCount);
	m_MeshletsSBs.resize(meshCount);
	m_MeshletsVerticesSBs.resize(meshCount);
	m_MeshletsTrianglesSBs.resize(meshCount);
	m_MeshletsAABBInfosSBs.resize(meshCount);
	m_PositionVBs.resize(meshCount);
	m_IBs.resize(meshCount);
	m_ClasVBs.resize(meshCount);

	struct MeshletMeshMaterial
	{
		uint32_t MeshIdx;
		uint32_t MaterialIdx;
		uint32_t LocalMeshletIdx;
		uint32_t bMasked;
	};

	std::vector<MeshletMeshMaterial> meshletMeshMaterialTable;

	std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> rtGeomDescs;
	std::vector<NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGS> clasTriangleArgs;

	struct DxrClasMeshData
	{
		uint64_t vertexBufferAddress;
		uint64_t indexBufferAddress;
		uint32_t clusterCount;
		uint32_t vertexBufferStride;
		uint32_t indexBufferStride;
		uint32_t positionTruncateBits;
	};
	std::vector<DxrClasMeshData> dxrClasMeshDatas;
	dxrClasMeshDatas.reserve(meshCount);

	struct DxrClasInputData
	{
		uint32_t triangleCount;
		uint32_t vertexCount;
		uint32_t vertexBufferOffset;
		uint32_t indexBufferOffset;
		uint32_t meshIdx;
	};
	std::vector<DxrClasInputData> dxrClasInputDatas;

	std::vector<size_t> localMeshletCounts;
	localMeshletCounts.reserve(meshCount);

	CbMeshesDescHeapIndices meshesDescHeapIndices = {};
	CbMeshesDescHeapIndicesForPathTracing meshesDescHeapIndicesForPathTracing = {};

	m_MeshCount = 0;
	m_MeshletCount = 0;
	m_MaxLocalMeshletCount = 0;
	m_resMaterialIdxTbl.clear();

	// 描画対象として有効なResMeshのみ残してインデックスをつける
	size_t validMeshIdx = 0;

	for (size_t meshIdx = 0; meshIdx < m_resMeshes.size(); meshIdx++)
	{
		const ResMesh& resMesh = m_resMeshes[meshIdx];

		const ResMaterial& resMat = m_resMaterials[resMesh.MaterialIdx];
		if (!IsMaterialValid(resMat))
		{
			continue;
		}

		m_resMaterialIdxTbl.emplace_back(resMesh.MaterialIdx);

		size_t localMeshletCount = resMesh.Meshlets.size();

		// Worldへのフレーム遅延は発生するが今のところ遅延しても困る使い方はしてないので
		// 多重バッファにはしないでおく
		if (!m_MeshCBs[validMeshIdx].InitAsConstantBuffer<CbMesh>(
			pDevice,
			D3D12_HEAP_TYPE_DEFAULT,
			pPoolGpuVisible,
			L"CbMesh"
		))
		{
			ELOG("Error : Resource::InitAsConstantBuffer() Failed.");
			return false;
		}

		uint32_t bMovable = (validMeshIdx == MOVABLE_MESH_INDEX) ? 1 : 0;
		CbMesh cbMesh = {m_worldMatrices[meshIdx], resMesh.MaterialIdx, bMovable};
		if (!m_MeshCBs[validMeshIdx].UploadBufferTypeData<CbMesh>(
			pDevice,
			pCmdList,
			1,
			&cbMesh
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		meshesDescHeapIndices.CbMesh[validMeshIdx] = m_MeshCBs[validMeshIdx].GetHandleCBV()->GetDescriptorIndex();
		if (createRTAS)
		{
			meshesDescHeapIndicesForPathTracing.CbMesh[validMeshIdx] = m_MeshCBs[validMeshIdx].GetHandleCBV()->GetDescriptorIndex();
		}

		if (!m_MeshTransposedWorldMatrices[validMeshIdx].InitAsByteAddressBuffer(
			pDevice,
			sizeof(Matrix),
			D3D12_RESOURCE_FLAG_NONE,
			nullptr,
			nullptr,
			nullptr,
			L"BbMeshTransposeWorldMatrices"
		))
		{
			ELOG("Error : Resource::InitAsConstantBuffer() Failed.");
			return false;
		}

		// float3x4形式が必要でMatrixはTranslationが4行目にある形なので転置する
		const Matrix& transposedWorldMatrix = m_worldMatrices[meshIdx].Transpose();
		if (!m_MeshTransposedWorldMatrices[validMeshIdx].UploadBufferTypeData<Matrix>(
			pDevice,
			pCmdList,
			1,
			&transposedWorldMatrix 
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		if (!m_VBs[validMeshIdx].InitAsStructuredBuffer<MeshVertex>(
			pDevice,
			resMesh.Vertices.size(),
			D3D12_RESOURCE_FLAG_NONE,
			pPoolGpuVisible,
			nullptr,
			L"SbVertexBuffer"
		))
		{
			ELOG("Error : Resource::InitAsStructuredBuffer() Failed.");
			return false;
		}

		if (!m_VBs[validMeshIdx].UploadBufferTypeData<MeshVertex>(
			pDevice,
			pCmdList,
			resMesh.Vertices.size(),
			resMesh.Vertices.data()
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		meshesDescHeapIndices.SbVertexBuffer[validMeshIdx] = m_VBs[validMeshIdx].GetHandleSRV()->GetDescriptorIndex();
		if (createRTAS)
		{
			meshesDescHeapIndicesForPathTracing.SbVertexBuffer[validMeshIdx] = m_VBs[validMeshIdx].GetHandleSRV()->GetDescriptorIndex();
		}

		if (!m_MeshletsSBs[validMeshIdx].InitAsStructuredBuffer<meshopt_Meshlet>(
			pDevice,
			localMeshletCount,
			D3D12_RESOURCE_FLAG_NONE,
			pPoolGpuVisible,
			nullptr,
			L"MeshletsSB"
		))
		{
			ELOG("Error : Resource::InitAsStructuredBuffer() Failed.");
			return false;
		}

		if (!m_MeshletsSBs[validMeshIdx].UploadBufferTypeData<meshopt_Meshlet>(
			pDevice,
			pCmdList,
			localMeshletCount,
			resMesh.Meshlets.data()
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		meshesDescHeapIndices.SbMeshletBuffer[validMeshIdx] = m_MeshletsSBs[validMeshIdx].GetHandleSRV()->GetDescriptorIndex();

		if (!m_MeshletsVerticesSBs[validMeshIdx].InitAsStructuredBuffer<uint32_t>(
			pDevice,
			resMesh.MeshletsVertices.size(),
			D3D12_RESOURCE_FLAG_NONE,
			pPoolGpuVisible,
			nullptr,
			L"MeshletsVerticesSB"
		))
		{
			ELOG("Error : Resource::InitAsStructuredBuffer() Failed.");
			return false;
		}

		if (!m_MeshletsVerticesSBs[validMeshIdx].UploadBufferTypeData<uint32_t>(
			pDevice,
			pCmdList,
			resMesh.MeshletsVertices.size(),
			resMesh.MeshletsVertices.data()
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		meshesDescHeapIndices.SbMeshletVerticesBuffer[validMeshIdx] = m_MeshletsVerticesSBs[validMeshIdx].GetHandleSRV()->GetDescriptorIndex();

		// TODO: uint8_tの3つをuint32_tに詰め込んでBBで扱いたい。
		// 無駄にVRAMとメモリ帯域を使っている。Pixでの値確認はしやすいが。
		std::vector<uint32_t> meshletsTriangles;
		for (uint8_t index : resMesh.MeshletsTriangles)
		{
			meshletsTriangles.push_back(static_cast<uint32_t>(index));
		}

		if (!m_MeshletsTrianglesSBs[validMeshIdx].InitAsStructuredBuffer<uint32_t>(
			pDevice,
			meshletsTriangles.size(),
			D3D12_RESOURCE_FLAG_NONE,
			pPoolGpuVisible,
			nullptr,
			L"MeshletsTrianglesBB"
		))
		{
			ELOG("Error : Resource::InitAsStructuredBuffer() Failed.");
			return false;
		}

		if (!m_MeshletsTrianglesSBs[validMeshIdx].UploadBufferTypeData<uint32_t>(
			pDevice,
			pCmdList,
			meshletsTriangles.size(),
			meshletsTriangles.data()
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_MeshletsTrianglesSBs[validMeshIdx].GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

		meshesDescHeapIndices.SbMeshletTrianglesBuffer[validMeshIdx] = m_MeshletsTrianglesSBs[validMeshIdx].GetHandleSRV()->GetDescriptorIndex();

		assert(resMesh.AABBs.size() == localMeshletCount);

		if (!m_MeshletsAABBInfosSBs[validMeshIdx].InitAsStructuredBuffer<AABB>(
			pDevice,
			localMeshletCount,
			D3D12_RESOURCE_FLAG_NONE,
			pPoolGpuVisible,
			nullptr,
			L"AABBInfosSB"
		))
		{
			ELOG("Error : Resource::InitAsStructuredBuffer() Failed.");
			return false;
		}

		if (!m_MeshletsAABBInfosSBs[validMeshIdx].UploadBufferTypeData<AABB>(
			pDevice,
			pCmdList,
			resMesh.AABBs.size(),
			resMesh.AABBs.data()
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		meshesDescHeapIndices.SbMeshletAABBInfosBuffer[validMeshIdx] = m_MeshletsAABBInfosSBs[validMeshIdx].GetHandleSRV()->GetDescriptorIndex();

		bool bMasked = (resMat.AlphaMode == ALPHA_MODE_MASK) && resMat.DoubleSided;
		for (size_t localMeshletIdx = 0; localMeshletIdx < localMeshletCount; localMeshletIdx++)
		{
			meshletMeshMaterialTable.emplace_back(static_cast<uint32_t>(validMeshIdx), resMesh.MaterialIdx, static_cast<uint32_t>(localMeshletIdx), bMasked ? 1 : 0);
		}

		if (createRTAS)
		{
			std::vector<Vector3> positions(resMesh.Vertices.size());
			for (size_t i = 0; i < resMesh.Vertices.size(); i++)
			{
				positions[i] = resMesh.Vertices[i].Position;
			}

			if (!m_PositionVBs[validMeshIdx].InitAsVertexBuffer<Vector3>(
				pDevice,
				positions.size(),
				D3D12_RESOURCE_FLAG_NONE,
				D3D12_RESOURCE_STATE_COMMON,
				nullptr,
				L"PositionVB"
			))
			{
				ELOG("Error : Resource::InitAsVertexBuffer() Failed.");
				return false;
			}

			if (!m_PositionVBs[validMeshIdx].UploadBufferTypeData<Vector3>(
				pDevice,
				pCmdList,
				positions.size(),
				positions.data()
			))
			{
				ELOG("Error : Resource::UploadBufferTypeData() Failed.");
				return false;
			}

			if (!m_IBs[validMeshIdx].InitAsStructuredBuffer<uint32_t>(
				pDevice,
				resMesh.Indices.size(),
				D3D12_RESOURCE_FLAG_NONE,
				pPoolGpuVisible,
				nullptr,
				L"MeshIB"
			))
			{
				ELOG("Error : Resource::InitAsIndexBuffer() Failed.");
				return false;
			}

			if (!m_IBs[validMeshIdx].UploadBufferTypeData<uint32_t>(
				pDevice,
				pCmdList,
				resMesh.Indices.size(),
				resMesh.Indices.data()
			))
			{
				ELOG("Error : Resource::UploadBufferTypeData() Failed.");
				return false;
			}

			meshesDescHeapIndicesForPathTracing.SbIndexBuffer[validMeshIdx] = m_IBs[validMeshIdx].GetHandleSRV()->GetDescriptorIndex();

			D3D12_RAYTRACING_GEOMETRY_DESC geomDesc = {};
			geomDesc.Triangles.VertexBuffer.StartAddress = m_PositionVBs[validMeshIdx].GetResource()->GetGPUVirtualAddress();
			geomDesc.Triangles.VertexBuffer.StrideInBytes = sizeof(Vector3);
			geomDesc.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
			geomDesc.Triangles.VertexCount = static_cast<UINT>(resMesh.Vertices.size());
			// Transform3x4、IBの指定はオプション
			geomDesc.Triangles.Transform3x4 = m_MeshTransposedWorldMatrices[validMeshIdx].GetResource()->GetGPUVirtualAddress();
			geomDesc.Triangles.IndexBuffer = m_IBs[validMeshIdx].GetResource()->GetGPUVirtualAddress();;
			geomDesc.Triangles.IndexCount = static_cast<UINT>(resMesh.Indices.size());
			geomDesc.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
			if (bMasked)
			{
				geomDesc.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
			}
			else
			{
				geomDesc.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
			}

			rtGeomDescs.emplace_back(geomDesc);
		}

		if (createNvCLAS || createDxrCLAS)
		{
			std::vector<Vector3> clasPositionArray;
			BuildClasPositionArray(resMesh, clasPositionArray);

			if (!m_ClasVBs[validMeshIdx].InitAsStructuredBuffer<Vector3>(
				pDevice,
				clasPositionArray.size(),
				D3D12_RESOURCE_FLAG_NONE,
				pPoolGpuVisible,
				nullptr,
				L"ClasVB"
			))
			{
				ELOG("Error : Resource::InitAsStructuredBuffer() Failed.");
				return false;
			}

			if (!m_ClasVBs[validMeshIdx].UploadBufferTypeData<Vector3>(
				pDevice,
				pCmdList,
				clasPositionArray.size(),
				clasPositionArray.data()
			))
			{
				ELOG("Error : Resource::UploadBufferTypeData() Failed.");
				return false;
			}

			DirectX::TransitionResource(pCmdList, m_ClasVBs[validMeshIdx].GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		}

		if (createNvCLAS)
		{
			clasTriangleArgs.reserve(clasTriangleArgs.size() + localMeshletCount);
			for (size_t localMeshletIdx = 0; localMeshletIdx < localMeshletCount; localMeshletIdx++)
			{
				const NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGS& args = CreateClasTriangleArgs
				(
					resMesh.Meshlets[localMeshletIdx],
					m_ClasVBs[validMeshIdx].GetResource()->GetGPUVirtualAddress(),
					m_MeshletsTrianglesSBs[validMeshIdx].GetResource()->GetGPUVirtualAddress(),
					static_cast<uint32_t>(m_MeshletCount + localMeshletIdx)
				);

				clasTriangleArgs.emplace_back(args);
			}
		}

		if (createDxrCLAS)
		{
			DxrClasMeshData meshData = {};
			meshData.vertexBufferAddress = m_ClasVBs[validMeshIdx].GetResource()->GetGPUVirtualAddress();
			meshData.indexBufferAddress = m_MeshletsTrianglesSBs[validMeshIdx].GetResource()->GetGPUVirtualAddress();
			meshData.clusterCount = static_cast<uint32_t>(localMeshletCount);
			meshData.vertexBufferStride = sizeof(Vector3);
			meshData.indexBufferStride = sizeof(uint32_t);
			meshData.positionTruncateBits = 0; // floatの32bitをtruncateなしで使用している
			dxrClasMeshDatas.emplace_back(meshData);

			for (size_t localMeshletIdx = 0; localMeshletIdx < localMeshletCount; localMeshletIdx++)
			{
				const meshopt_Meshlet& meshlet = resMesh.Meshlets[localMeshletIdx];

				// NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGSとデータ的には同じ
				DxrClasInputData data = {};
				data.triangleCount = meshlet.triangle_count;
				data.vertexCount = meshlet.vertex_count;
				data.vertexBufferOffset = meshlet.vertex_offset * sizeof(Vector3);
				data.indexBufferOffset = meshlet.triangle_offset * sizeof(uint32_t);
				data.meshIdx = static_cast<uint32_t>(validMeshIdx);

				dxrClasInputDatas.emplace_back(data);
			}

			D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS blasArgs = {};
			//TODO: clasの数ってカリング後の数ではないのか？元の数で大丈夫？
			blasArgs.ClasAddressCount = static_cast<UINT>(localMeshletCount);
			blasArgs.ClasAddressStride = sizeof(D3D12_GPU_VIRTUAL_ADDRESS);
			blasArgs.ClasAddressArray = 0; // CLASのGPUVAはm_ClasAddressesBBに格納するのでここでは0を指定する

			localMeshletCounts.emplace_back(localMeshletCount);
		}

		validMeshIdx++;

		m_MeshletCount += localMeshletCount;
		m_MaxLocalMeshletCount = std::max(m_MaxLocalMeshletCount, localMeshletCount);
	}

	m_MeshCount = validMeshIdx;

	// MeshletとMeshおよびMaterialの対応テーブルの生成
	if (!m_MeshletMeshMaterialTableSB.InitAsStructuredBuffer<MeshletMeshMaterial>
	(
		pDevice,
		m_MeshletCount,
		D3D12_RESOURCE_FLAG_NONE,
		pPoolGpuVisible,
		nullptr,
		L"MeshletMeshMaterialTableSB"
	))
	{
		ELOG("Error : Resource::InitAsStructuredBuffer() Failed.");
		return false;
	}

	if (!m_MeshletMeshMaterialTableSB.UploadBufferTypeData<MeshletMeshMaterial>(
		pDevice,
		pCmdList,
		meshletMeshMaterialTable.size(),
		meshletMeshMaterialTable.data()
	))
	{
		ELOG("Error : Resource::UploadBufferTypeData() Failed.");
		return false;
	}

	std::vector<Vector3> cubeVertices;
	std::vector<uint32_t> cubeIndices;
	CreateUnitCubeMesh(cubeVertices, cubeIndices);

	if (!m_UnitCubeVB.InitAsVertexBuffer<Vector3>(
		pDevice,
		cubeVertices.size(),
		D3D12_RESOURCE_FLAG_NONE,
		D3D12_RESOURCE_STATE_COMMON,
		pPoolGpuVisible,
		L"UnitCubeVB"
	))
	{
		ELOG("Error : Resource::InitAsVertexBuffer() Failed.");
		return false;
	}

	if (!m_UnitCubeIB.InitAsIndexBuffer<uint32_t>(
		pDevice,
		DXGI_FORMAT_R32_UINT,
		cubeIndices.size(),
		D3D12_RESOURCE_FLAG_NONE,
		D3D12_RESOURCE_STATE_COMMON,
		pPoolGpuVisible,
		L"UnitCubeIB"
	))
	{
		ELOG("Error : Resource::InitAsIndexBuffer() Failed.");
		return false;
	}

	if (!m_UnitCubeVB.UploadBufferTypeData<Vector3>(
		pDevice,
		pCmdList,
		cubeVertices.size(),
		cubeVertices.data()
	))
	{
		ELOG("Error : Resource::UploadBufferTypeData() Failed.");
		return false;
	}

	if (!m_UnitCubeIB.UploadBufferTypeData<uint32_t>(
		pDevice,
		pCmdList,
		cubeIndices.size(),
		cubeIndices.data()
	))
	{
		ELOG("Error : Resource::UploadBufferTypeData() Failed.");
		return false;
	}

	// MeshletのHWRasterizer描画用のCommandSignatureの生成
	{
		D3D12_INDIRECT_ARGUMENT_DESC argDesc = {};
		argDesc.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;

		D3D12_COMMAND_SIGNATURE_DESC cmdSigDesc = {};
		cmdSigDesc.ByteStride = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
		cmdSigDesc.NumArgumentDescs = 1;
		cmdSigDesc.pArgumentDescs = &argDesc;

		HRESULT hr = pDevice->CreateCommandSignature(&cmdSigDesc, nullptr, IID_PPV_ARGS(&m_pDrawByHWRasCmdSig));
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateCommandSignature() Failed.");
			return false;
		}
	}

	// MeshletのSWRasterizer描画用のCommandSignatureの生成
	{
		D3D12_INDIRECT_ARGUMENT_DESC argDesc = {};
		argDesc.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;

		D3D12_COMMAND_SIGNATURE_DESC cmdSigDesc = {};
		cmdSigDesc.ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS);
		cmdSigDesc.NumArgumentDescs = 1;
		cmdSigDesc.pArgumentDescs = &argDesc;

		HRESULT hr = pDevice->CreateCommandSignature(&cmdSigDesc, nullptr, IID_PPV_ARGS(&m_pDrawBySWRasCmdSig));
		if (FAILED(hr))
		{
			ELOG("Error : ID3D12Device::CreateCommandSignature() Failed.");
			return false;
		}
	}

	// Meshlet描画用のMeshletカウンターのDispatchIndirectArgの生成
	if (!m_DrawMeshletIndirectArgBB.InitAsByteAddressBuffer
	(
		pDevice,
		3 * sizeof(uint32_t),
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		pPoolGpuVisible,
		pPoolGpuVisible,
		pPoolCpuVisible,
		L"DrawMeshletIndirectArgBB"
	))
	{
		ELOG("Error : Resource::InitAsByteAddressBuffe() Failed.");
		return false;
	}

	DirectX::TransitionResource(pCmdList, m_DrawMeshletIndirectArgBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

	// Meshlet描画用のカリング済みMeshletIdxリストの生成
	if (!m_DrawMeshletIndicesBB.InitAsByteAddressBuffer
	(
		pDevice,
		m_MeshletCount * sizeof(uint32_t),
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		pPoolGpuVisible,
		pPoolGpuVisible,
		pPoolCpuVisible,
		L"DrawMeshletIndicesBB"
	))
	{
		ELOG("Error : Resource::InitAsByteAddressBuffe() Failed.");
		return false;
	}

	DirectX::TransitionResource(pCmdList, m_DrawMeshletIndicesBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

	// OpaqueのMeshlet描画用のMeshletカウンターのDispatchIndirectArgの生成
	if (!m_DrawOpaqueMeshletIndirectArgBB.InitAsByteAddressBuffer
	(
		pDevice,
		3 * sizeof(uint32_t),
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		pPoolGpuVisible,
		pPoolGpuVisible,
		pPoolCpuVisible,
		L"DrawOpaqueMeshletIndirectArgBB"
	))
	{
		ELOG("Error : Resource::InitAsByteAddressBuffe() Failed.");
		return false;
	}

	DirectX::TransitionResource(pCmdList, m_DrawOpaqueMeshletIndirectArgBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	// OpaqueのMeshlet描画用のカリング済みMeshletIdxリストの生成
	if (!m_DrawOpaqueMeshletIndicesBB.InitAsByteAddressBuffer
	(
		pDevice,
		m_MeshletCount * sizeof(uint32_t),
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		pPoolGpuVisible,
		pPoolGpuVisible,
		pPoolCpuVisible,
		L"DrawOpaqueMeshletIndicesBB"
	))
	{
		ELOG("Error : Resource::InitAsByteAddressBuffe() Failed.");
		return false;
	}

	DirectX::TransitionResource(pCmdList, m_DrawOpaqueMeshletIndicesBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	// MaskedのMeshlet描画用のMeshletカウンターのDispatchIndirectArgの生成
	if (!m_DrawMaskedMeshletIndirectArgBB.InitAsByteAddressBuffer
	(
		pDevice,
		3 * sizeof(uint32_t),
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		pPoolGpuVisible,
		pPoolGpuVisible,
		pPoolCpuVisible,
		L"DrawMaskedMeshletIndirectArgBB"
	))
	{
		ELOG("Error : Resource::InitAsByteAddressBuffe() Failed.");
		return false;
	}

	DirectX::TransitionResource(pCmdList, m_DrawMaskedMeshletIndirectArgBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	// MaskedのMeshlet描画用のカリング済みMeshletIdxリストの生成
	if (!m_DrawMaskedMeshletIndicesBB.InitAsByteAddressBuffer
	(
		pDevice,
		m_MeshletCount * sizeof(uint32_t),
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		pPoolGpuVisible,
		pPoolGpuVisible,
		pPoolCpuVisible,
		L"DrawMaskedMeshletIndicesBB"
	))
	{
		ELOG("Error : Resource::InitAsByteAddressBuffe() Failed.");
		return false;
	}

	DirectX::TransitionResource(pCmdList, m_DrawMaskedMeshletIndicesBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	// MovableのMeshlet描画用のMeshletカウンターのDispatchIndirectArgの生成
	if (!m_DrawMovableMeshletIndirectArgBB.InitAsByteAddressBuffer
	(
		pDevice,
		3 * sizeof(uint32_t),
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		pPoolGpuVisible,
		pPoolGpuVisible,
		pPoolCpuVisible,
		L"DrawMovableMeshletIndirectArgBB"
	))
	{
		ELOG("Error : Resource::InitAsByteAddressBuffe() Failed.");
		return false;
	}

	DirectX::TransitionResource(pCmdList, m_DrawMovableMeshletIndirectArgBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	// MovableのMeshlet描画用のカリング済みMeshletIdxリストの生成
	if (!m_DrawMovableMeshletIndicesBB.InitAsByteAddressBuffer
	(
		pDevice,
		m_MeshletCount * sizeof(uint32_t),
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		pPoolGpuVisible,
		pPoolGpuVisible,
		pPoolCpuVisible,
		L"DrawMovableMeshletIndicesBB"
	))
	{
		ELOG("Error : Resource::InitAsByteAddressBuffe() Failed.");
		return false;
	}

	DirectX::TransitionResource(pCmdList, m_DrawMovableMeshletIndicesBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	if (!m_MeshesDescHeapIndicesCB.InitAsConstantBuffer<CbMeshesDescHeapIndices>(
		pDevice,
		D3D12_HEAP_TYPE_DEFAULT,
		pPoolGpuVisible,
		L"MeshesDescHeapIndicesCB"
	))
	{
		ELOG("Error : Resource::InitAsConstantBuffer() Failed.");
		return false;
	}

	if (!m_MeshesDescHeapIndicesCB.UploadBufferTypeData<CbMeshesDescHeapIndices>(
		pDevice,
		pCmdList,
		1,
		&meshesDescHeapIndices
	))
	{
		ELOG("Error : Resource::UploadBufferTypeData() Failed.");
		return false;
	}

	if (createRTAS)
	{
		if (!m_MeshesDescHeapIndicesForPathTracingCB.InitAsConstantBuffer<CbMeshesDescHeapIndicesForPathTracing>(
			pDevice,
			D3D12_HEAP_TYPE_DEFAULT,
			pPoolGpuVisible,
			L"MeshesDescHeapIndicesForPathTracingCB"
		))
		{
			ELOG("Error : Resource::InitAsConstantBuffer() Failed.");
			return false;
		}

		if (!m_MeshesDescHeapIndicesForPathTracingCB.UploadBufferTypeData<CbMeshesDescHeapIndicesForPathTracing>(
			pDevice,
			pCmdList,
			1,
			&meshesDescHeapIndicesForPathTracing
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		// BLASの生成
		{
			D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
			inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
			inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
			inputs.NumDescs = static_cast<UINT>(rtGeomDescs.size());
			inputs.pGeometryDescs = rtGeomDescs.data();
			inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;

			D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO preBuildInfo;
			pDevice->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &preBuildInfo);

			if (!m_BlasScratchBB.InitAsByteAddressBuffer
			(
				pDevice,
				AlignTo(preBuildInfo.ScratchDataSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT),
				D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
				nullptr,
				nullptr,
				nullptr,
				L"BlasScratchBB"
			))
			{
				ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
				return false;
			}

			DirectX::TransitionResource(pCmdList, m_BlasScratchBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

			if (!m_BlasResultBB.InitAsAccelerationStructure
			(
				pDevice,
				AlignTo(preBuildInfo.ResultDataMaxSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT),
				pPoolGpuVisible,
				L"BlasResultBB"
			))
			{
				ELOG("Error : Resource::InitAsAccelerationStructure() Failed.");
				return false;
			}

			D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC asDesc;
			asDesc.Inputs = inputs;
			asDesc.DestAccelerationStructureData = m_BlasResultBB.GetResource()->GetGPUVirtualAddress();
			asDesc.ScratchAccelerationStructureData = m_BlasScratchBB.GetResource()->GetGPUVirtualAddress();
			asDesc.SourceAccelerationStructureData = 0;

			pCmdList->BuildRaytracingAccelerationStructure(&asDesc, 0, nullptr);
			m_BlasResultBB.BarrierUAV(pCmdList);
		}

		// TLASの生成
		{
			D3D12_RAYTRACING_INSTANCE_DESC instanceDesc;
			const Matrix& identityMat = Matrix::Identity;
			memcpy(instanceDesc.Transform, &identityMat, sizeof(instanceDesc.Transform));
			instanceDesc.InstanceID = 0;
			instanceDesc.InstanceMask = 0xFF;
			instanceDesc.InstanceContributionToHitGroupIndex = 0;
			instanceDesc.AccelerationStructure = m_BlasResultBB.GetResource()->GetGPUVirtualAddress();
			instanceDesc.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;

			if (!m_TlasInstanceDescBB.InitAsByteAddressBuffer(
				pDevice,
				sizeof(instanceDesc),
				D3D12_RESOURCE_FLAG_NONE,
				nullptr,
				nullptr,
				nullptr,
				L"TlasInstanceDescBB"
			))
			{
				ELOG("Error : StructuredBuffer::Init() Failed.");
				return false;
			}

			if (!m_TlasInstanceDescBB.UploadBufferData(pDevice, pCmdList, sizeof(instanceDesc), &instanceDesc))
			{
				ELOG("Error : Resource::UploadBufferTypeData() Failed.");
				return false;
			}

			D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs;
			inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
			inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
			inputs.NumDescs = 1;
			inputs.InstanceDescs = m_TlasInstanceDescBB.GetResource()->GetGPUVirtualAddress();
			inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;

			D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO preBuildInfo;
			pDevice->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &preBuildInfo);

			// ByteAddressBufferである必要は無いが必要な処理が揃っていたので
			if (!m_TlasScratchBB.InitAsByteAddressBuffer(
				pDevice,
				AlignTo(preBuildInfo.ScratchDataSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT),
				D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
				nullptr,
				nullptr,
				nullptr,
				L"TlasScratchBB"
			))
			{
				ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
				return false;
			}
			DirectX::TransitionResource(pCmdList, m_TlasScratchBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

			if (!m_TlasResultBB.InitAsAccelerationStructure(
				pDevice,
				AlignTo(preBuildInfo.ResultDataMaxSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT),
				pPoolGpuVisible,
				L"TlasResultBB"
			))
			{
				ELOG("Error : Resource::InitAsAccelerationStructure() Failed.");
				return false;
			}

			D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC asDesc;
			asDesc.Inputs = inputs;
			asDesc.DestAccelerationStructureData = m_TlasResultBB.GetResource()->GetGPUVirtualAddress();
			asDesc.ScratchAccelerationStructureData = m_TlasScratchBB.GetResource()->GetGPUVirtualAddress();
			asDesc.SourceAccelerationStructureData = 0;

			pCmdList->BuildRaytracingAccelerationStructure(&asDesc, 0, nullptr);
			m_TlasResultBB.BarrierUAV(pCmdList);
		}
	}

	if (createNvCLAS)
	{
		NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INPUTS clasInputs = {};
		clasInputs.maxArgCount = static_cast<NvU32>(m_MeshletCount);
		clasInputs.flags = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_FLAG_FAST_TRACE;
		clasInputs.type = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_TYPE_BUILD_CLAS_FROM_TRIANGLES;
		clasInputs.mode = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_MODE_EXPLICIT_DESTINATIONS;
		clasInputs.trianglesDesc.vertexFormat = static_cast<NvU32>(DXGI_FORMAT_R32G32B32_FLOAT);
		clasInputs.trianglesDesc.maxGeometryIndexValue = NVAPI_D3D12_RAYTRACING_MAXIMUM_GEOMETRY_INDEX;
		clasInputs.trianglesDesc.maxUniqueGeometryCountPerArg = 1;
		clasInputs.trianglesDesc.maxTriangleCountPerArg = ResMesh::MAX_MESHLET_TRI_COUNT;
		clasInputs.trianglesDesc.maxVertexCountPerArg = ResMesh::MAX_MESHLET_VERT_COUNT;
		clasInputs.trianglesDesc.maxTotalTriangleCount = ResMesh::MAX_MESHLET_TRI_COUNT * static_cast<NvU32>(m_MeshletCount);
		clasInputs.trianglesDesc.maxTotalVertexCount = ResMesh::MAX_MESHLET_VERT_COUNT * static_cast<NvU32>(m_MeshletCount);
		clasInputs.trianglesDesc.minPositionTruncateBitCount = 0;

		NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO clasReqs = {};
		if (!QueryClusterOperationRequirements(pDevice, clasInputs, clasReqs))
		{
			return false;
		}

		size_t clasSize = AlignTo(clasReqs.resultDataMaxSizeInBytes, NVAPI_D3D12_RAYTRACING_CLAS_BYTE_ALIGNMENT);
		size_t totalClasResultSize = clasSize * m_MeshletCount;

		if (!m_ClasScratchBB.InitAsByteAddressBuffer(
			pDevice,
			clasReqs.scratchDataSizeInBytes,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClasScratchBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClasScratchBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		if (!m_ClasResultBB.InitAsAccelerationStructure(
			pDevice,
			totalClasResultSize,
			pPoolGpuVisible,
			L"ClasResultBB"
		))
		{
			ELOG("Error : Resource::InitAsAccelerationStructure() Failed.");
			return false;
		}

		std::vector<D3D12_GPU_VIRTUAL_ADDRESS> clasDestinations(m_MeshletCount);
		for (size_t meshletIdx = 0; meshletIdx < m_MeshletCount; meshletIdx++)
		{
			clasDestinations[meshletIdx] = m_ClasResultBB.GetResource()->GetGPUVirtualAddress() + clasSize * meshletIdx;
		}

		if (!m_ClasDestAddressBB.InitAsByteAddressBuffer(
			pDevice,
			clasDestinations.size() * sizeof(D3D12_GPU_VIRTUAL_ADDRESS),
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClasDestinationsAddressBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		if (!m_ClasDestAddressBB.UploadBufferData(
			pDevice,
			pCmdList,
			clasDestinations.size() * sizeof(D3D12_GPU_VIRTUAL_ADDRESS),
			clasDestinations.data()
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClasDestAddressBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		if (!m_ClasResultSizeBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(uint32_t) * m_MeshletCount,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClasResultSizeBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClasResultSizeBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		if (!m_ClasTriangleArgsBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGS) * m_MeshletCount,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClasTriangleArgsBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		assert(clasTriangleArgs.size() == m_MeshletCount);
		if (!m_ClasTriangleArgsBB.UploadBufferData(
			pDevice,
			pCmdList,
			sizeof(NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGS) * m_MeshletCount,
			clasTriangleArgs.data()
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClasTriangleArgsBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_DESC opDesc = {};
		opDesc.inputs = clasInputs;
		opDesc.addressResolutionFlags = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_ADDRESS_RESOLUTION_FLAG_NONE;
		opDesc.batchResultData = 0;
		opDesc.batchScratchData = m_ClasScratchBB.GetResource()->GetGPUVirtualAddress();
		opDesc.destinationAddressArray.StartAddress = m_ClasDestAddressBB.GetResource()->GetGPUVirtualAddress();
		opDesc.destinationAddressArray.StrideInBytes = sizeof(D3D12_GPU_VIRTUAL_ADDRESS);
		opDesc.resultSizeArray.StartAddress = m_ClasResultSizeBB.GetResource()->GetGPUVirtualAddress();
		opDesc.resultSizeArray.StrideInBytes = sizeof(uint32_t);
		opDesc.indirectArgArray.StartAddress = m_ClasTriangleArgsBB.GetResource()->GetGPUVirtualAddress();
		opDesc.indirectArgArray.StrideInBytes = sizeof(NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGS);
		opDesc.indirectArgCount = 0; // 0の場合NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INPUTS.maxArgCountが使われる

		NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS opParams = {};
		opParams.version = NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS_VER;
		opParams.pDesc = &opDesc;

		NvAPI_Status status = NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperation(pCmdList, &opParams);
		if (status != NVAPI_OK)
		{
			NvAPI_ShortString szError = {0};
			NvAPI_GetErrorMessage(status, szError);
			ELOG("Error : NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperation Failed. status = %d, error message = %s", status, szError);
			return false;
		}

		m_ClasResultBB.BarrierUAV(pCmdList);

		std::vector<D3D12_GPU_VIRTUAL_ADDRESS> clasAddresses(m_MeshletCount);
		for (size_t meshletIdx = 0; meshletIdx < m_MeshletCount; meshletIdx++)
		{
			clasAddresses[meshletIdx] = m_ClasResultBB.GetResource()->GetGPUVirtualAddress() + clasSize * meshletIdx;
		}

		if (!m_ClasAddressesBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(D3D12_GPU_VIRTUAL_ADDRESS) * m_MeshletCount,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClasAddressesBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		if (!m_ClasAddressesBB.UploadBufferData(
			pDevice,
			pCmdList,
			sizeof(D3D12_GPU_VIRTUAL_ADDRESS) * m_MeshletCount,
			clasAddresses.data()
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClasAddressesBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

		// BLASは全MeshletのCLASをまとめて一個しか作らない。Meshごとではない。
		NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INPUTS blasInputs = {};
		blasInputs.maxArgCount = 1;
		blasInputs.flags = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_FLAG_FAST_TRACE;
		blasInputs.type = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_TYPE_BUILD_BLAS_FROM_CLAS;
		blasInputs.mode = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_MODE_IMPLICIT_DESTINATIONS;
		blasInputs.clasDesc.maxTotalClasCount = static_cast<NvU32>(m_MeshletCount);
		blasInputs.clasDesc.maxClasCountPerArg = static_cast<NvU32>(m_MeshletCount);

		NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO blasReqs = {};
		if (!QueryClusterOperationRequirements(pDevice, blasInputs, blasReqs))
		{
			return false;
		}

		NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_CLUSTER_ARGS blasArgs = {};
		blasArgs.clusterCount = static_cast<NvU32>(m_MeshletCount);
		blasArgs.reserved = 0;
		blasArgs.clusterVAs = m_ClasAddressesBB.GetResource()->GetGPUVirtualAddress();

		if (!m_ClusterBlasArgsBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(blasArgs),
			D3D12_RESOURCE_FLAG_NONE,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterBlasArgsBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		if (!m_ClusterBlasArgsBB.UploadBufferData(
			pDevice,
			pCmdList,
			sizeof(blasArgs),
			&blasArgs
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClusterBlasArgsBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

		size_t blasScratchSize = AlignTo(blasReqs.scratchDataSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT);
		if (!m_ClusterBlasScratchBB.InitAsByteAddressBuffer(
			pDevice,
			blasScratchSize,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterBlasScratchBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClusterBlasScratchBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		size_t blasResultSize = AlignTo(blasReqs.resultDataMaxSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT);
		if (!m_ClusterBlasResultBB.InitAsAccelerationStructure(
			pDevice,
			blasResultSize,
			pPoolGpuVisible,
			L"ClusterBlasResultBB"
		))
		{
			ELOG("Error : Resource::InitAsAccelerationStructure() Failed.");
			return false;
		}

		if (!m_ClusterBlasDestAddressesBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(D3D12_GPU_VIRTUAL_ADDRESS) * 1,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterBlasAddressesBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClusterBlasDestAddressesBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		if (!m_ClusterBlasResultSizeBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(uint32_t) * 1,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterBlasResultSizeBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClusterBlasResultSizeBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_DESC blasOpDesc = {};
		blasOpDesc.inputs = blasInputs;
		blasOpDesc.addressResolutionFlags = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_ADDRESS_RESOLUTION_FLAG_NONE;
		blasOpDesc.batchResultData = m_ClusterBlasResultBB.GetResource()->GetGPUVirtualAddress();
		blasOpDesc.batchScratchData = m_ClusterBlasScratchBB.GetResource()->GetGPUVirtualAddress();
		blasOpDesc.destinationAddressArray.StartAddress = m_ClusterBlasDestAddressesBB.GetResource()->GetGPUVirtualAddress();
		blasOpDesc.destinationAddressArray.StrideInBytes = sizeof(D3D12_GPU_VIRTUAL_ADDRESS);
		blasOpDesc.resultSizeArray.StartAddress = m_ClusterBlasResultSizeBB.GetResource()->GetGPUVirtualAddress();
		blasOpDesc.resultSizeArray.StrideInBytes = sizeof(uint32_t);
		blasOpDesc.indirectArgArray.StartAddress = m_ClusterBlasArgsBB.GetResource()->GetGPUVirtualAddress();
		blasOpDesc.indirectArgArray.StrideInBytes = sizeof(blasArgs);
		blasOpDesc.indirectArgCount = 0;

		NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS blasExeParams = {};
		blasExeParams.version = NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS_VER;
		blasExeParams.pDesc = &blasOpDesc;

		status = NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperation(pCmdList, &blasExeParams);
		if (status != NVAPI_OK)
		{
			NvAPI_ShortString szError = {0};
			NvAPI_GetErrorMessage(status, szError);
			ELOG("Error : NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperation Failed. status = %d, error message = %s", status, szError);
			return false;
		}

		m_ClusterBlasResultBB.BarrierUAV(pCmdList);
		m_ClusterBlasDestAddressesBB.BarrierUAV(pCmdList);
		m_ClusterBlasResultSizeBB.BarrierUAV(pCmdList);

		D3D12_RAYTRACING_INSTANCE_DESC instanceDesc = {};
		const Matrix& identityMat = Matrix::Identity;
		memcpy(instanceDesc.Transform, &identityMat, sizeof(instanceDesc.Transform));
		instanceDesc.InstanceID = 0;
		instanceDesc.InstanceMask = 0xff;
		instanceDesc.InstanceContributionToHitGroupIndex = 0;
		instanceDesc.AccelerationStructure =
			m_ClusterBlasResultBB.GetResource()->GetGPUVirtualAddress();
		instanceDesc.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;

		if (!m_ClusterTlasInstanceDescBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(instanceDesc),
			D3D12_RESOURCE_FLAG_NONE,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterTlasInstanceDescBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		if (!m_ClusterTlasInstanceDescBB.UploadBufferData(
			pDevice,
			pCmdList,
			sizeof(instanceDesc),
			&instanceDesc
		))
		{
			ELOG("Error : Resource::UploadBufferData() Failed.");
			return false;
		}

		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasInputs = {};
		tlasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
		tlasInputs.Flags =
			D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
		tlasInputs.NumDescs = 1;
		tlasInputs.InstanceDescs =
			m_ClusterTlasInstanceDescBB.GetResource()->GetGPUVirtualAddress();
		tlasInputs.Type =
			D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;

		D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO
		tlasPrebuildInfo = {};

		pDevice->GetRaytracingAccelerationStructurePrebuildInfo(
			&tlasInputs,
			&tlasPrebuildInfo
		);

		if (!m_ClusterTlasScratchBB.InitAsByteAddressBuffer(
			pDevice,
			AlignTo(tlasPrebuildInfo.ScratchDataSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT),
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterTlasScratchBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(
			pCmdList,
			m_ClusterTlasScratchBB.GetResource(),
			D3D12_RESOURCE_STATE_COMMON,
			D3D12_RESOURCE_STATE_UNORDERED_ACCESS
		);

		if (!m_ClusterTlasResultBB.InitAsAccelerationStructure(
			pDevice,
			AlignTo(tlasPrebuildInfo.ResultDataMaxSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT),
			pPoolGpuVisible,
			L"ClusterTlasResultBB"
		))
		{
			ELOG("Error : Resource::InitAsAccelerationStructure() Failed.");
			return false;
		}

		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tlasDesc = {};

		tlasDesc.Inputs = tlasInputs;
		tlasDesc.DestAccelerationStructureData =
			m_ClusterTlasResultBB.GetResource()->GetGPUVirtualAddress();
		tlasDesc.ScratchAccelerationStructureData =
			m_ClusterTlasScratchBB.GetResource()->GetGPUVirtualAddress();
		tlasDesc.SourceAccelerationStructureData = 0;

		pCmdList->BuildRaytracingAccelerationStructure(
			&tlasDesc,
			0,
			nullptr
		);

		m_ClusterTlasResultBB.BarrierUAV(pCmdList);

		if (!m_NvShaderExtnSB.InitAsStructuredBuffer<NvShaderExtnStruct>(
			pDevice,
			1,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			pPoolGpuVisible,
			pPoolGpuVisible,
			L"NvShaderExtnSB"
		))
		{
			ELOG("Error : Resource::InitAsStructuredBuffer() Failed.");
			return false;
		}
	}

	if (createDxrCLAS)
	{
		if (!m_DxrClasMeshDatasSB.InitAsStructuredBuffer<DxrClasMeshData>(
			pDevice,
			m_MeshCount,
			D3D12_RESOURCE_FLAG_NONE,
			pPoolGpuVisible,
			nullptr,
			L"DxrClasMeshDataSB"
		))
		{
			ELOG("Error : Resource::InitAsStructuredBuffer() Failed.");
			return false;
		}

		assert(dxrClasMeshDatas.size() == m_MeshCount);
		if (!m_DxrClasMeshDatasSB.UploadBufferTypeData<DxrClasMeshData>(
			pDevice,
			pCmdList,
			m_MeshCount,
			dxrClasMeshDatas.data()
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_DxrClasMeshDatasSB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

		assert(dxrClasInputDatas.size() == m_MeshletCount);
		if (!m_DxrClasInputDatasSB.InitAsStructuredBuffer<DxrClasInputData>(
			pDevice,
			m_MeshletCount,
			D3D12_RESOURCE_FLAG_NONE,
			pPoolGpuVisible,
			nullptr,
			L"DxrClasInputDatasSB"
		))
		{
			ELOG("Error : Resource::InitAsStructuredBuffer() Failed.");
			return false;
		}

		if (!m_DxrClasInputDatasSB.UploadBufferTypeData<DxrClasInputData>(
			pDevice,
			pCmdList,
			m_MeshletCount,
			dxrClasInputDatas.data()
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_DxrClasInputDatasSB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

		// ByteAddressBufferなのでシェーダ側でサイズを指定して扱うのでstatic_assertしておく
		static_assert(sizeof(D3D12_RTAS_OPERATION_BUILD_CLAS_FROM_TRIANGLES_ARGS) == 80);
		static_assert(offsetof(D3D12_RTAS_OPERATION_BUILD_CLAS_FROM_TRIANGLES_ARGS, VertexBuffer) == 32);
		static_assert(offsetof(D3D12_RTAS_OPERATION_BUILD_CLAS_FROM_TRIANGLES_ARGS, IndexBuffer) == 40);

		if (!m_BuildDxrClasArgsBB.InitAsByteAddressBuffer(
			pDevice,
			m_MeshletCount * sizeof(D3D12_RTAS_OPERATION_BUILD_CLAS_FROM_TRIANGLES_ARGS),
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			pPoolGpuVisible,
			nullptr,
			L"BuildDxrClasArgsBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_BuildDxrClasArgsBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

		// NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INPUT_TRIANGLES_DESCにあたる
		D3D12_RTAS_CLUSTER_TRIANGLES_INPUTS_DESC clasTrianglesInputsDesc = {};
		// NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INPUTSにあたる
		D3D12_RTAS_OPERATION_INPUTS clasBuildOpInputs = {};

		CreateBuildCLASOperationInputs(clasTrianglesInputsDesc, clasBuildOpInputs);

		D3D12_RTAS_OPERATION_PREBUILD_INFO prebuildClasInfo = {};
		pRTDevice->GetRTASOperationPrebuildInfo(&clasBuildOpInputs, &prebuildClasInfo);

		if (!m_ClasScratchBB.InitAsByteAddressBuffer(
			pDevice,
			prebuildClasInfo.ScratchDataSizeInBytes,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClasScratchBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClasScratchBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		if (!m_ClasResultBB.InitAsAccelerationStructure(
			pDevice,
			prebuildClasInfo.ResultDataMaxSizeInBytes,
			nullptr,
			L"ClasResultBB"
		))
		{
			ELOG("Error : Resource::InitAsAccelerationStructure() Failed.");
			return false;
		}

		if (!m_ClasDestAddressBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(D3D12_GPU_VIRTUAL_ADDRESS) * m_MeshletCount,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			pPoolGpuVisible,
			nullptr,
			nullptr,
			L"ClasDestinationsAddressBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClasDestAddressBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		if (!m_ClasResultSizeBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(UINT64) * m_MeshletCount,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClasResultSizeBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClasResultSizeBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);


		// MeshごとにCLASアドレスを並べた配列を作るためのバッファ。カリング関係なく最大数を確保しておく
		if (!m_DxrClasAddressesPerMeshBB.InitAsByteAddressBuffer(
			pDevice,
			m_MeshletCount * sizeof(D3D12_GPU_VIRTUAL_ADDRESS),
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			pPoolGpuVisible,
			nullptr,
			L"DxrClasAddressesPerMeshBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_DxrClasAddressesPerMeshBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);


		std::vector<D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS> dxrBlasArgs(localMeshletCounts.size());
		// Meshごとのアドレス開始位置
		size_t perMeshOffset = 0;
		for (size_t validMeshIdx = 0; validMeshIdx < localMeshletCounts.size(); validMeshIdx++)
		{
			D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS& blasArg = dxrBlasArgs[validMeshIdx];
			blasArg.ClasAddressCount = 0;
			blasArg.ClasAddressStride = sizeof(D3D12_GPU_VIRTUAL_ADDRESS);
			blasArg.ClasAddressArray = m_ClasAddressesBB.GetResource()->GetGPUVirtualAddress() + perMeshOffset;

			perMeshOffset += sizeof(D3D12_GPU_VIRTUAL_ADDRESS) * localMeshletCounts[validMeshIdx];
		}

		static_assert(sizeof(D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS) == 16);
		static_assert(offsetof(D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS, ClasAddressCount) == 0);
		static_assert(offsetof(D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS, ClasAddressStride) == 4);
		static_assert(offsetof(D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS, ClasAddressArray) == 8);

		// dxrBlasArgsをシェーダ側で使うためのバッファ
		if (!m_DxrBlasArgsTemplateBB.InitAsByteAddressBuffer(
			pDevice,
			dxrBlasArgs.size() * sizeof(D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS),
			D3D12_RESOURCE_FLAG_NONE,
			nullptr,
			nullptr,
			nullptr,
			L"DxrBlasArgsTemplateBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		if (!m_DxrBlasArgsTemplateBB.UploadBufferData(
			pDevice,
			pCmdList,
			dxrBlasArgs.size() * sizeof(D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS),
			dxrBlasArgs.data()
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		// m_DxrBlasArgsTemplateBBをコピーしてClasAddressCountだけシェーダ側で書き換えるバッファ
		if (!m_ClusterBlasArgsBB.InitAsByteAddressBuffer(
			pDevice,
			dxrBlasArgs.size() * sizeof(D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS),
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterBlasArgsBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClusterBlasArgsBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);


		D3D12_RTAS_CLAS_INPUTS_DESC clasInputsDesc = {};
		clasInputsDesc.Flags = D3D12_RTAS_OPERATION_FLAG_FAST_TRACE;
		clasInputsDesc.MaxArgCount = static_cast<UINT>(m_MeshCount);
		clasInputsDesc.Mode = D3D12_RTAS_OPERATION_MODE_EXPLICIT_DESTINATIONS;
		clasInputsDesc.MaxTotalClasCount = static_cast<UINT>(m_MeshletCount);
		clasInputsDesc.MaxClasCountPerArg = static_cast<UINT>(m_MaxLocalMeshletCount);

		D3D12_RTAS_OPERATION_INPUTS buildBlasOpInputs = {};
		buildBlasOpInputs.Type = D3D12_RTAS_OPERATION_TYPE_BUILD_BLAS_FROM_CLAS;
		buildBlasOpInputs.pClasDesc = &clasInputsDesc;

		D3D12_RTAS_OPERATION_PREBUILD_INFO prebuildBlasInfo = {};
		pRTDevice->GetRTASOperationPrebuildInfo(&buildBlasOpInputs, &prebuildBlasInfo);

		UINT64 blasResultSize = 0;
		std::vector<UINT64> blasAddressOffsets;
		blasAddressOffsets.reserve(m_MeshCount);

		std::unordered_map<UINT, UINT64> clasCountBLASSizeMapCache;
		for (const DxrClasMeshData& clasMeshData : dxrClasMeshDatas)
		{
			UINT64 blasSize = GetBLASSize(pRTDevice, clasMeshData.clusterCount, clasCountBLASSizeMapCache);
			UINT64 alignedBlasSize = AlignTo(blasSize, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT);
			blasAddressOffsets.push_back(blasResultSize);
			blasResultSize += alignedBlasSize;
		}

		if (!m_ClusterBlasScratchBB.InitAsByteAddressBuffer(
			pDevice,
			std::max(prebuildBlasInfo.ScratchDataSizeInBytes, 256ULL),
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterBlasScratchBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		if (!m_ClusterBlasResultBB.InitAsAccelerationStructure(
			pDevice,
			blasResultSize,
			pPoolGpuVisible,
			L"ClusterBlasResultBB"
		))
		{
			ELOG("Error : Resource::InitAsAccelerationStructure() Failed.");
			return false;
		}

		if (!m_ClusterBlasDestAddressesBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(D3D12_GPU_VIRTUAL_ADDRESS) * 1,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterBlasAddressesBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClusterBlasDestAddressesBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		if (!m_ClusterBlasResultSizeBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(uint32_t) * 1,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterBlasResultSizeBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		D3D12_RTAS_BATCHED_OPERATION_DATA blasBatchOpData = {};
		blasBatchOpData.AddressResolutionFlags = D3D12_RTAS_OPERATION_ADDRESS_RESOLUTION_FLAG_NONE;
		blasBatchOpData.BatchResultData = 0;
		blasBatchOpData.BatchScratchData = m_ClusterBlasScratchBB.GetResource()->GetGPUVirtualAddress();
		blasBatchOpData.ResultAddressArray.StartAddress = m_ClusterBlasDestAddressesBB.GetResource()->GetGPUVirtualAddress();
		blasBatchOpData.ResultAddressArray.StrideInBytes = sizeof(D3D12_GPU_VIRTUAL_ADDRESS); 
		blasBatchOpData.ResultSizeArray.StartAddress = 0;
		blasBatchOpData.ResultSizeArray.StrideInBytes = 0;
		blasBatchOpData.IndirectArgumentArray.StartAddress = m_ClusterBlasArgsBB.GetResource()->GetGPUVirtualAddress();
		blasBatchOpData.IndirectArgumentArray.StrideInBytes = sizeof(D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS);
		blasBatchOpData.IndirectArgumentArraySize = 0;

		D3D12_RTAS_OPERATION_DESC blasOpDesc = {};
		blasOpDesc.Inputs = buildBlasOpInputs;
		blasOpDesc.pBatchedOperationData = &blasBatchOpData;

		//TODO: 何もログを出さず長時間ストールする。
		//pRTCmdList->ExecuteIndirectRTASOperations(1, &blasOpDesc, D3D12_EXECUTE_INDIRECT_RTAS_OPERATIONS_FLAG_NONE);

		m_ClusterBlasResultBB.BarrierUAV(pCmdList);
		m_ClusterBlasDestAddressesBB.BarrierUAV(pCmdList);

#if 0 //NVAPIとの実装比較用

		// BLASは全MeshletのCLASをまとめて一個しか作らない。Meshごとではない。
		NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INPUTS blasInputs = {};
		blasInputs.maxArgCount = 1;
		blasInputs.flags = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_FLAG_FAST_TRACE;
		blasInputs.type = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_TYPE_BUILD_BLAS_FROM_CLAS;
		blasInputs.mode = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_MODE_IMPLICIT_DESTINATIONS;
		blasInputs.clasDesc.maxTotalClasCount = static_cast<NvU32>(m_MeshletCount);
		blasInputs.clasDesc.maxClasCountPerArg = static_cast<NvU32>(m_MeshletCount);

		NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO blasReqs = {};
		if (!QueryClusterOperationRequirements(pDevice, blasInputs, blasReqs))
		{
			return false;
		}

		NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_CLUSTER_ARGS blasArgs = {};
		blasArgs.clusterCount = static_cast<NvU32>(m_MeshletCount);
		blasArgs.reserved = 0;
		blasArgs.clusterVAs = m_ClasAddressesBB.GetResource()->GetGPUVirtualAddress();

		if (!m_ClusterBlasArgsBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(blasArgs),
			D3D12_RESOURCE_FLAG_NONE,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterBlasArgsBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		if (!m_ClusterBlasArgsBB.UploadBufferData(
			pDevice,
			pCmdList,
			sizeof(blasArgs),
			&blasArgs
		))
		{
			ELOG("Error : Resource::UploadBufferTypeData() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClusterBlasArgsBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

		size_t blasScratchSize = AlignTo(blasReqs.scratchDataSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT);
		if (!m_ClusterBlasScratchBB.InitAsByteAddressBuffer(
			pDevice,
			blasScratchSize,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterBlasScratchBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClusterBlasScratchBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		size_t blasResultSize = AlignTo(blasReqs.resultDataMaxSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT);
		if (!m_ClusterBlasResultBB.InitAsAccelerationStructure(
			pDevice,
			blasResultSize,
			pPoolGpuVisible,
			L"ClusterBlasResultBB"
		))
		{
			ELOG("Error : Resource::InitAsAccelerationStructure() Failed.");
			return false;
		}

		if (!m_ClusterBlasDestAddressesBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(D3D12_GPU_VIRTUAL_ADDRESS) * 1,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterBlasAddressesBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClusterBlasDestAddressesBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		if (!m_ClusterBlasResultSizeBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(uint32_t) * 1,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterBlasResultSizeBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(pCmdList, m_ClusterBlasResultSizeBB.GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

		NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_DESC blasOpDesc = {};
		blasOpDesc.inputs = blasInputs;
		blasOpDesc.addressResolutionFlags = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_ADDRESS_RESOLUTION_FLAG_NONE;
		blasOpDesc.batchResultData = m_ClusterBlasResultBB.GetResource()->GetGPUVirtualAddress();
		blasOpDesc.batchScratchData = m_ClusterBlasScratchBB.GetResource()->GetGPUVirtualAddress();
		blasOpDesc.destinationAddressArray.StartAddress = m_ClusterBlasDestAddressesBB.GetResource()->GetGPUVirtualAddress();
		blasOpDesc.destinationAddressArray.StrideInBytes = sizeof(D3D12_GPU_VIRTUAL_ADDRESS);
		blasOpDesc.resultSizeArray.StartAddress = m_ClusterBlasResultSizeBB.GetResource()->GetGPUVirtualAddress();
		blasOpDesc.resultSizeArray.StrideInBytes = sizeof(uint32_t);
		blasOpDesc.indirectArgArray.StartAddress = m_ClusterBlasArgsBB.GetResource()->GetGPUVirtualAddress();
		blasOpDesc.indirectArgArray.StrideInBytes = sizeof(blasArgs);
		blasOpDesc.indirectArgCount = 0;

		NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS blasExeParams = {};
		blasExeParams.version = NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS_VER;
		blasExeParams.pDesc = &blasOpDesc;

		status = NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperation(pCmdList, &blasExeParams);
		if (status != NVAPI_OK)
		{
			NvAPI_ShortString szError = {0};
			NvAPI_GetErrorMessage(status, szError);
			ELOG("Error : NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperation Failed. status = %d, error message = %s", status, szError);
			return false;
		}

		m_ClusterBlasResultBB.BarrierUAV(pCmdList);
		m_ClusterBlasDestAddressesBB.BarrierUAV(pCmdList);
		m_ClusterBlasResultSizeBB.BarrierUAV(pCmdList);

		D3D12_RAYTRACING_INSTANCE_DESC instanceDesc = {};
		const Matrix& identityMat = Matrix::Identity;
		memcpy(instanceDesc.Transform, &identityMat, sizeof(instanceDesc.Transform));
		instanceDesc.InstanceID = 0;
		instanceDesc.InstanceMask = 0xff;
		instanceDesc.InstanceContributionToHitGroupIndex = 0;
		instanceDesc.AccelerationStructure =
			m_ClusterBlasResultBB.GetResource()->GetGPUVirtualAddress();
		instanceDesc.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;

		if (!m_ClusterTlasInstanceDescBB.InitAsByteAddressBuffer(
			pDevice,
			sizeof(instanceDesc),
			D3D12_RESOURCE_FLAG_NONE,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterTlasInstanceDescBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		if (!m_ClusterTlasInstanceDescBB.UploadBufferData(
			pDevice,
			pCmdList,
			sizeof(instanceDesc),
			&instanceDesc
		))
		{
			ELOG("Error : Resource::UploadBufferData() Failed.");
			return false;
		}

		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasInputs = {};
		tlasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
		tlasInputs.Flags =
			D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
		tlasInputs.NumDescs = 1;
		tlasInputs.InstanceDescs =
			m_ClusterTlasInstanceDescBB.GetResource()->GetGPUVirtualAddress();
		tlasInputs.Type =
			D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;

		D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO
		tlasPrebuildInfo = {};

		pDevice->GetRaytracingAccelerationStructurePrebuildInfo(
			&tlasInputs,
			&tlasPrebuildInfo
		);

		if (!m_ClusterTlasScratchBB.InitAsByteAddressBuffer(
			pDevice,
			AlignTo(tlasPrebuildInfo.ScratchDataSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT),
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			nullptr,
			nullptr,
			nullptr,
			L"ClusterTlasScratchBB"
		))
		{
			ELOG("Error : Resource::InitAsByteAddressBuffer() Failed.");
			return false;
		}

		DirectX::TransitionResource(
			pCmdList,
			m_ClusterTlasScratchBB.GetResource(),
			D3D12_RESOURCE_STATE_COMMON,
			D3D12_RESOURCE_STATE_UNORDERED_ACCESS
		);

		if (!m_ClusterTlasResultBB.InitAsAccelerationStructure(
			pDevice,
			AlignTo(tlasPrebuildInfo.ResultDataMaxSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT),
			pPoolGpuVisible,
			L"ClusterTlasResultBB"
		))
		{
			ELOG("Error : Resource::InitAsAccelerationStructure() Failed.");
			return false;
		}

		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tlasDesc = {};

		tlasDesc.Inputs = tlasInputs;
		tlasDesc.DestAccelerationStructureData =
			m_ClusterTlasResultBB.GetResource()->GetGPUVirtualAddress();
		tlasDesc.ScratchAccelerationStructureData =
			m_ClusterTlasScratchBB.GetResource()->GetGPUVirtualAddress();
		tlasDesc.SourceAccelerationStructureData = 0;

		pCmdList->BuildRaytracingAccelerationStructure(
			&tlasDesc,
			0,
			nullptr
		);

		m_ClusterTlasResultBB.BarrierUAV(pCmdList);

		if (!m_NvShaderExtnSB.InitAsStructuredBuffer<NvShaderExtnStruct>(
			pDevice,
			1,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			pPoolGpuVisible,
			pPoolGpuVisible,
			L"NvShaderExtnSB"
		))
		{
			ELOG("Error : Resource::InitAsStructuredBuffer() Failed.");
			return false;
		}
#endif
	}


	CbMaterialsDescHeapIndices materialsDescHeapIndices = {};

	size_t materialCount = m_resMaterials.size();
	m_MaterialCBs.resize(materialCount);
	m_BaseColorMaps.resize(materialCount);
	m_MetallicRoughnessMaps.resize(materialCount);
	m_NormalMaps.resize(materialCount);
	m_EmissiveMaps.resize(materialCount);
	m_AOMaps.resize(materialCount);

	{
		DirectX::ResourceUploadBatch batch(pDevice);
		batch.Begin();

		struct alignas(256) CbMaterial
		{
			Vector3 BaseColorFactor;
			float MetallicFactor;
			float RoughnessFactor;
			Vector3 EmissiveFactor;
			unsigned int bAlphaMask;
			float AlphaCutoff;
			unsigned int bExistEmissiveTex;
			unsigned int bExistAOTex;
		};

		for (size_t materialIdx = 0; materialIdx < materialCount; materialIdx++)
		{
			const ResMaterial& resMat = m_resMaterials[materialIdx];
			// マテリアルの情報はResMeshのもつMaterialIdxから引っ張ってくるので
			// IsValidMaterial()によってはじくことはしない

			m_MaterialCBs[materialIdx].InitAsConstantBuffer<CbMaterial>(
				pDevice,
				D3D12_HEAP_TYPE_DEFAULT,
				pPoolGpuVisible,
				L"CbMaterial"
			);

			// 画像ファイルがディレクトリになかった場合はTextureを初期化しない。それを判定に用いてダミーテクスチャを使うようにする。他のテクスチャも同様
			std::wstring baseColorMapPath = ConvertToValidFilePath(resMat.BaseColorMap);
			if (baseColorMapPath.empty())
			{
				baseColorMapPath = ConvertToValidFilePath(resMat.DiffuseMap);
			}

			assert(!baseColorMapPath.empty());
			if (!m_BaseColorMaps[materialIdx].Init(pDevice, pPoolGpuVisible, baseColorMapPath.c_str(), true, batch))
			{
				ELOG("Error : Texture::Init() Failed. path = %ls", baseColorMapPath.c_str());
				return false;
			}

			const std::wstring& metallicRoughnessMapPath = ConvertToValidFilePath(resMat.MetallicRoughnessMap);
			if (!metallicRoughnessMapPath.empty())
			{
				if (!m_MetallicRoughnessMaps[materialIdx].Init(pDevice, pPoolGpuVisible, metallicRoughnessMapPath.c_str(), false, batch))
				{
					ELOG("Error : Texture::Init() Failed. path = %ls", metallicRoughnessMapPath.c_str());
					return false;
				}
			}

			const std::wstring& normalMapPath = ConvertToValidFilePath(resMat.NormalMap);
			if (!normalMapPath.empty())
			{
				if (!m_NormalMaps[materialIdx].Init(pDevice, pPoolGpuVisible, normalMapPath.c_str(), false, batch))
				{
					ELOG("Error : Texture::Init() Failed. path = %ls", normalMapPath.c_str());
					return false;
				}
			}

			const std::wstring& emissiveMapPath = ConvertToValidFilePath(resMat.EmissiveMap);
			if (!emissiveMapPath.empty())
			{
				if (!m_EmissiveMaps[materialIdx].Init(pDevice, pPoolGpuVisible, emissiveMapPath.c_str(), false, batch))
				{
					ELOG("Error : Texture::Init() Failed. path = %ls", emissiveMapPath.c_str());
					return false;
				}
			}

			const std::wstring& aoMapPath = ConvertToValidFilePath(resMat.AmbientOcclusionMap);
			if (!aoMapPath.empty())
			{
				if (!m_AOMaps[materialIdx].Init(pDevice, pPoolGpuVisible, aoMapPath.c_str(), false, batch))
				{
					ELOG("Error : Texture::Init() Failed. path = %ls", aoMapPath.c_str());
					return false;
				}
			}

			CbMaterial cbMat = {};
			cbMat.BaseColorFactor = resMat.BaseColor;
			cbMat.MetallicFactor = resMat.MetallicFactor;
			cbMat.RoughnessFactor = resMat.RoughnessFactor;
			cbMat.EmissiveFactor = resMat.EmissiveFactor;
			cbMat.bAlphaMask = resMat.DoubleSided ? 1 : 0;
			cbMat.AlphaCutoff = resMat.AlphaCutoff;
			cbMat.bExistEmissiveTex = resMat.EmissiveMap.empty() ? 0 : 1;
			cbMat.bExistAOTex = resMat.AmbientOcclusionMap.empty() ? 0 : 1;

			if (!m_MaterialCBs[materialIdx].UploadBufferTypeData<CbMaterial>(
				pDevice,
				pCmdList,
				1,
				&cbMat
			))
			{
				ELOG("Error : Resource::UploadBufferTypeData() Failed.");
				return false;
			}

			//materialsDescHeapIndicesへの代入
			uint32_t dummyTextureIndex = dummyTexture.GetHandleSRVPtr()->GetDescriptorIndex();

			// 画像ファイルがディレクトリになかった場合はTextureを初期化してない。その場合はダミーテクスチャを使う
			materialsDescHeapIndices.CbMaterial[materialIdx] = m_MaterialCBs[materialIdx].GetHandleCBV()->GetDescriptorIndex();
			materialsDescHeapIndices.BaseColorMap[materialIdx] = m_BaseColorMaps[materialIdx].GetHandleSRVPtr() == nullptr ? dummyTextureIndex : m_BaseColorMaps[materialIdx].GetHandleSRVPtr()->GetDescriptorIndex();
			materialsDescHeapIndices.MetallicRoughnessMap[materialIdx] = m_MetallicRoughnessMaps[materialIdx].GetHandleSRVPtr() == nullptr ? dummyTextureIndex : m_MetallicRoughnessMaps[materialIdx].GetHandleSRVPtr()->GetDescriptorIndex();
			materialsDescHeapIndices.NormalMap[materialIdx] = m_NormalMaps[materialIdx].GetHandleSRVPtr() == nullptr ? dummyTextureIndex : m_NormalMaps[materialIdx].GetHandleSRVPtr()->GetDescriptorIndex();
			materialsDescHeapIndices.EmissiveMap[materialIdx] = m_EmissiveMaps[materialIdx].GetHandleSRVPtr() == nullptr ? dummyTextureIndex : m_EmissiveMaps[materialIdx].GetHandleSRVPtr()->GetDescriptorIndex();
			materialsDescHeapIndices.AOMap[materialIdx] = m_AOMaps[materialIdx].GetHandleSRVPtr() == nullptr ? dummyTextureIndex : m_AOMaps[materialIdx].GetHandleSRVPtr()->GetDescriptorIndex();
		}

		std::future<void> future = batch.End(pQueue);
		future.wait();
	}

	if (!m_MaterialsDescHeapIndicesCB.InitAsConstantBuffer<CbMaterialsDescHeapIndices>(
		pDevice,
		D3D12_HEAP_TYPE_DEFAULT,
		pPoolGpuVisible,
		L"MaterialsDescHeapIndicesCB"
	))
	{
		ELOG("Error : Resource::InitAsConstantBuffer() Failed.");
		return false;
	}

	if (!m_MaterialsDescHeapIndicesCB.UploadBufferTypeData<CbMaterialsDescHeapIndices>(
		pDevice,
		pCmdList,
		1,
		&materialsDescHeapIndices
	))
	{
		ELOG("Error : Resource::UploadBufferTypeData() Failed.");
		return false;
	}

	m_pPoolGpuVisible = pPoolGpuVisible;
	m_pPoolGpuVisible->AddRef();

	m_pPoolCpuVisible = pPoolCpuVisible;
	m_pPoolCpuVisible->AddRef();

	return true;
}

bool MeshManager::SetMovableWorldMatrix(ID3D12Device* pDevice, ID3D12GraphicsCommandList* pCmdList, const DirectX::SimpleMath::Matrix& worldMat)
{
	uint32_t bMovable = 1;
	CbMesh cbMesh = {worldMat, m_resMeshes[MOVABLE_MESH_INDEX].MaterialIdx, bMovable};
	if (!m_MeshCBs[MOVABLE_MESH_INDEX].UploadBufferTypeData<CbMesh>(
		pDevice,
		pCmdList,
		1,
		&cbMesh
	))
	{
		ELOG("Error : Resource::UploadBufferTypeData() Failed.");
		return false;
	}

	return true;
}

const Resource& MeshManager::GetDrawMeshletIndirectArgBB() const
{
	return m_DrawMeshletIndirectArgBB;
}

const Resource& MeshManager::GetDrawMeshletIndicesBB() const
{
	return m_DrawMeshletIndicesBB;
}

const Resource& MeshManager::GetDrawOpaqueMeshletIndirectArgBB() const
{
	return m_DrawOpaqueMeshletIndirectArgBB;
}

const Resource& MeshManager::GetDrawOpaqueMeshletIndicesBB() const
{
	return m_DrawOpaqueMeshletIndicesBB;
}

const Resource& MeshManager::GetDrawMaskedMeshletIndirectArgBB() const
{
	return m_DrawMaskedMeshletIndirectArgBB;
}

const Resource& MeshManager::GetDrawMaskedMeshletIndicesBB() const
{
	return m_DrawMaskedMeshletIndicesBB;
}

const Resource& MeshManager::GetDrawMovableMeshletIndirectArgBB() const
{
	return m_DrawMovableMeshletIndirectArgBB;
}

const Resource& MeshManager::GetDrawMovableMeshletIndicesBB() const
{
	return m_DrawMovableMeshletIndicesBB;
}

const Resource& MeshManager::GetMeshletMeshMaterialTableSB() const
{
	return m_MeshletMeshMaterialTableSB;
}

const Resource& MeshManager::GetMeshesDescHeapIndicesCB() const
{
	return m_MeshesDescHeapIndicesCB;
}

const Resource& MeshManager::GetMeshesDescHeapIndicesForPathTracingCB() const
{
	return m_MeshesDescHeapIndicesForPathTracingCB;
}

const Resource& MeshManager::GetMaterialsDescHeapIndicesCB() const
{
	return m_MaterialsDescHeapIndicesCB;
}

const Resource& MeshManager::GetUnitCubeVB() const
{
	return m_UnitCubeVB;
}

const Resource& MeshManager::GetUnitCubeIB() const
{
	return m_UnitCubeIB;
}

const ComPtr<ID3D12CommandSignature>& MeshManager::GetHWRasCmdSig() const
{
	return m_pDrawByHWRasCmdSig;
}

const ComPtr<ID3D12CommandSignature>& MeshManager::GetSWRasCmdSig() const
{
	return m_pDrawBySWRasCmdSig;
}

const Resource& MeshManager::GetAccelerationStructure() const
{
	return m_TlasResultBB;
}

const Resource& MeshManager::GetNvShaderExtnSB() const
{
	return m_NvShaderExtnSB;
}

const Resource& MeshManager::GetClusterAccelerationStructure() const
{
	return m_ClusterTlasResultBB;
}

const Resource& MeshManager::GetCLASScratchBB() const
{
	return m_ClasScratchBB;
}

const Resource& MeshManager::GetCLASResultBB() const
{
	return m_ClasResultBB;
}

const Resource& MeshManager::GetCLASDestAddressBB() const
{
	return m_ClasDestAddressBB;
}

const Resource& MeshManager::GetCLASResultSizeBB() const
{
	return m_ClasResultSizeBB;
}

const Resource& MeshManager::GetDxrClasMeshDatasSB() const
{
	return m_DxrClasMeshDatasSB;
}

const Resource& MeshManager::GetDxrClasInputDatasSB() const
{
	return m_DxrClasInputDatasSB;
}

const Resource& MeshManager::GetBuildDxrClasArgsBB() const
{
	return m_BuildDxrClasArgsBB;
}

const Resource& MeshManager::GetDxrBlasArgsTemplateBB() const
{
	return m_DxrBlasArgsTemplateBB;
}

const Resource& MeshManager::GetDxrClasAddressesPerMeshBB() const
{
	return m_DxrClasAddressesPerMeshBB;
}

void MeshManager::CreateBuildCLASOperationInputs(D3D12_RTAS_CLUSTER_TRIANGLES_INPUTS_DESC& outClasTriInputs, D3D12_RTAS_OPERATION_INPUTS& outClasInputs)
{
	assert(m_MeshletCount > 0);

	// この2つでNVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INPUT_TRIANGLES_DESCにあたる
	D3D12_RTAS_CLUSTER_LIMITS limits = {};
	limits.MaxArgCount = static_cast<UINT>(m_MeshletCount);
	limits.MaxGeometryIndexValue = D3D12_RAYTRACING_MAXIMUM_GEOMETRY_INDEX;
	limits.MaxUniqueGeometryIndexAndFlagsCountPerCluster = 1;
	limits.MaxTriangleCountPerCluster = ResMesh::MAX_MESHLET_TRI_COUNT;
	limits.MaxUniqueVertexIndexCountPerCluster = ResMesh::MAX_MESHLET_VERT_COUNT;
	limits.MaxTotalTriangleCount = ResMesh::MAX_MESHLET_TRI_COUNT * static_cast<UINT>(m_MeshletCount);
	limits.MaxSumOfUniqueVertexIndexCounts = ResMesh::MAX_MESHLET_VERT_COUNT * static_cast<UINT>(m_MeshletCount);
	limits.MaxOpacityMicromapIndicesPerCluster = 0;

	outClasTriInputs = {};
	outClasTriInputs.ClusterLimits = limits;
	outClasTriInputs.Flags = D3D12_RTAS_OPERATION_FLAG_FAST_TRACE;
	outClasTriInputs.Mode = D3D12_RTAS_OPERATION_MODE_IMPLICIT_DESTINATIONS;
	outClasTriInputs.VertexFormat = D3D12_VERTEX_FORMAT_FLOAT32_3;
	// VertexFormat以外のフォーマット指定はNVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INPUTSにはなかった
	outClasTriInputs.IndexFormat = D3D12_INDEX_FORMAT_UINT32;
	outClasTriInputs.GeometryIndexAndFlagsIndexFormat = D3D12_INDEX_FORMAT_NONE;
	outClasTriInputs.OpacityMicromapIndexFormat = D3D12_INDEX_FORMAT_NONE;
	outClasTriInputs.MinPositionTruncateBitCount = 0;

	// NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INPUTSにあたる
	outClasInputs = {};
	outClasInputs.Type = D3D12_RTAS_OPERATION_TYPE_BUILD_CLAS_FROM_TRIANGLES;
	outClasInputs.pClusterTrianglesDesc = &outClasTriInputs;
}

size_t MeshManager::GetMeshCount() const
{
	return m_MeshCount;
}

size_t MeshManager::GetMeshletCount() const
{
	return m_MeshletCount;
}

uint32_t MeshManager::GetMaterialIdx(uint32_t meshIdx) const
{
	assert(m_resMaterialIdxTbl.size() == m_MeshCount);
	assert(meshIdx < m_MeshCount);
	return m_resMaterialIdxTbl[meshIdx];
}

const Resource& MeshManager::GetMeshCB(uint32_t meshIdx) const
{
	return m_MeshCBs[meshIdx];
}

const Resource& MeshManager::GetVB(uint32_t meshIdx) const
{
	return m_VBs[meshIdx];
}

const Resource& MeshManager::GetIB(uint32_t meshIdx) const
{
	return m_IBs[meshIdx];
}

const Resource& MeshManager::GetMaterialCB(uint32_t meshIdx) const
{
	return m_MaterialCBs[meshIdx];
}
