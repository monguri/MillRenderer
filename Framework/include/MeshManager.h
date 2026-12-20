#pragma once

#include <vector>
#include "ResMesh.h"
#include "Resource.h"
#include "Texture.h"

#include <SimpleMath.h>

// Meshletの管理クラス。現時点では非Meshletは管理してない。
class MeshManager
{
public:
	MeshManager() {}
	~MeshManager();

	void Term();

	// 現時点ではシーンからの動的削除がないのでUnregisterは用意していない
	bool RegisterModel(const std::wstring& filePath, const DirectX::SimpleMath::Matrix& worldMat, bool useMetis);

	bool Update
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
	);

	bool SetMovableWorldMatrix(ID3D12Device* pDevice, ID3D12GraphicsCommandList* pCmdList, const DirectX::SimpleMath::Matrix& worldMat);

	const Resource& GetDrawMeshletIndirectArgBB() const;
	const Resource& GetDrawMeshletIndicesBB() const;
	const Resource& GetDrawOpaqueMeshletIndirectArgBB() const;
	const Resource& GetDrawOpaqueMeshletIndicesBB() const;
	const Resource& GetDrawMaskedMeshletIndirectArgBB() const;
	const Resource& GetDrawMaskedMeshletIndicesBB() const;
	const Resource& GetDrawMovableMeshletIndirectArgBB() const;
	const Resource& GetDrawMovableMeshletIndicesBB() const;
	const Resource& GetMeshletMeshMaterialTableSB() const;
	const Resource& GetMeshesDescHeapIndicesCB() const;
	const Resource& GetMeshesDescHeapIndicesForPathTracingCB() const;
	const Resource& GetMaterialsDescHeapIndicesCB() const;
	const Resource& GetUnitCubeVB() const;
	const Resource& GetUnitCubeIB() const;

	const ComPtr<ID3D12CommandSignature>& GetHWRasCmdSig() const;
	const ComPtr<ID3D12CommandSignature>& GetSWRasCmdSig() const;

	const Resource& GetAccelerationStructure() const;
	const Resource& GetNvShaderExtnSB() const;
	const Resource& GetClusterAccelerationStructure() const;
	const Resource& GetCLASScratchBB() const;
	const Resource& GetCLASResultBB() const;
	const Resource& GetCLASDestAddressBB() const;
	const Resource& GetCLASResultSizeBB() const;
	
	const Resource& GetDxrClasMeshDatasSB() const;
	const Resource& GetDxrClasInputDatasSB() const;
	const Resource& GetBuildDxrClasArgsBB() const;
	const Resource& GetDxrBlasArgsTemplateBB() const;
	const Resource& GetDxrClasAddressesPerMeshBB() const;

	void CreateBuildCLASOperationInputs(D3D12_RTAS_CLUSTER_TRIANGLES_INPUTS_DESC& outClasTriInputs, D3D12_RTAS_OPERATION_INPUTS& outClasInputs);

	// 描画対象として有効なResMeshの数
	size_t GetMeshCount() const;
	// 描画対象として有効なResMeshのMeshletの総計
	size_t GetMeshletCount() const;

	uint32_t GetMaterialIdx(uint32_t meshIdx) const;

	const Resource& GetMeshCB(uint32_t meshIdx) const;
	const Resource& GetVB(uint32_t meshIdx) const;
	const Resource& GetMaterailIdxCB(uint32_t meshIdx) const;
	const Resource& GetIB(uint32_t meshIdx) const;
	const Resource& GetMaterialCB(uint32_t meshIdx) const;

private:
	std::vector<ResMesh> m_resMeshes;
	std::vector<ResMaterial> m_resMaterials;
	// 描画対象として有効なResMeshのMaterialIdxを格納するテーブル。GetMeshCount()の戻り値と要素数が同じ
	std::vector<uint32_t> m_resMaterialIdxTbl;

	std::vector<DirectX::SimpleMath::Matrix> m_worldMatrices;

	class DescriptorPool* m_pPoolGpuVisible;
	class DescriptorPool* m_pPoolCpuVisible;

	// 要素数は登録されたMesh数
	std::vector<Resource> m_MeshCBs;
	std::vector<Resource> m_MeshTransposedWorldMatrices;
	std::vector<Resource> m_VBs;
	std::vector<Resource> m_MeshletsSBs;
	std::vector<Resource> m_MeshletsVerticesSBs;
	std::vector<Resource> m_MeshletsTrianglesSBs;
	std::vector<Resource> m_MeshletsAABBInfosSBs;

	Resource m_MeshletMeshMaterialTableSB;

	Resource m_UnitCubeVB;
	Resource m_UnitCubeIB;

	ComPtr<ID3D12CommandSignature> m_pDrawByHWRasCmdSig;
	ComPtr<ID3D12CommandSignature> m_pDrawBySWRasCmdSig;
	Resource m_DrawMeshletIndirectArgBB;
	Resource m_DrawMeshletIndicesBB;
	Resource m_DrawOpaqueMeshletIndirectArgBB;
	Resource m_DrawOpaqueMeshletIndicesBB;
	Resource m_DrawMaskedMeshletIndirectArgBB;
	Resource m_DrawMaskedMeshletIndicesBB;
	Resource m_DrawMovableMeshletIndirectArgBB;
	Resource m_DrawMovableMeshletIndicesBB;

	Resource m_MeshesDescHeapIndicesCB;
	Resource m_MeshesDescHeapIndicesForPathTracingCB;
	Resource m_MaterialsDescHeapIndicesCB;

	size_t m_MeshCount = 0;
	size_t m_MeshletCount = 0;
	size_t m_MaxLocalMeshletCount = 0;
	std::unordered_map<UINT, UINT64> m_CLASCountBLASSizeMap;

	// 要素数は登録されたMaterial数
	std::vector<Resource> m_MaterialCBs;
	std::vector<Texture> m_BaseColorMaps;
	std::vector<Texture> m_MetallicRoughnessMaps;
	std::vector<Texture> m_NormalMaps;
	std::vector<Texture> m_EmissiveMaps;
	std::vector<Texture> m_AOMaps;

	// レイトレ用
	std::vector<Resource> m_PositionVBs;
	std::vector<Resource> m_IBs;
	Resource m_BlasScratchBB;
	Resource m_BlasResultBB;
	Resource m_TlasScratchBB;
	Resource m_TlasInstanceDescBB;
	Resource m_TlasResultBB;

	// CLAS用
	std::vector<Resource> m_ClasVBs;
	Resource m_ClasScratchBB;
	Resource m_ClasResultBB;
	Resource m_ClasDestAddressBB;
	Resource m_ClasResultSizeBB;
	Resource m_ClasTriangleArgsBB;
	Resource m_ClasAddressesBB;
	Resource m_ClusterBlasArgsBB;
	Resource m_ClusterBlasScratchBB;
	Resource m_ClusterBlasResultBB;
	Resource m_ClusterBlasDestAddressesBB;
	Resource m_ClusterBlasResultSizeBB;
	//TODO: TLASはCLAS不使用時と同じバッファを本来は使うが現在はテストのため別にしている
	Resource m_ClusterTlasScratchBB;
	Resource m_ClusterTlasInstanceDescBB;
	Resource m_ClusterTlasResultBB;
	Resource m_NvShaderExtnSB;

	// DXR CLAS用
	Resource m_DxrClasMeshDatasSB;
	Resource m_DxrClasInputDatasSB;
	Resource m_BuildDxrClasArgsBB;
	Resource m_DxrBlasArgsTemplateBB;
	Resource m_DxrClasAddressesPerMeshBB;


	MeshManager(const MeshManager&) = delete;
	void operator=(const MeshManager&) = delete;
};
