#define ROOT_SIGNATURE ""\
"RootFlags"\
"("\
"DENY_VERTEX_SHADER_ROOT_ACCESS"\
" | DENY_PIXEL_SHADER_ROOT_ACCESS"\
" | DENY_HULL_SHADER_ROOT_ACCESS"\
" | DENY_DOMAIN_SHADER_ROOT_ACCESS"\
" | DENY_GEOMETRY_SHADER_ROOT_ACCESS"\
" | DENY_AMPLIFICATION_SHADER_ROOT_ACCESS"\
" | DENY_MESH_SHADER_ROOT_ACCESS"\
")"\
", DescriptorTable(SRV(t0), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(SRV(t1), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(SRV(t2), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(SRV(t3), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(UAV(u0), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(UAV(u1), visibility = SHADER_VISIBILITY_ALL)"\

struct MeshletMeshMaterial
{
	uint MeshIdx;
	uint MaterialIdx;
	uint LocalMeshletIdx;
	uint bMasked;
};
StructuredBuffer<MeshletMeshMaterial> MeshletMeshMaterialTableSB : register(t0);

ByteAddressBuffer DrawMeshletIndirectArgBB : register(t1);
ByteAddressBuffer DrawMeshletIndicesBB : register(t2);
ByteAddressBuffer ClasDestAddressesBB : register(t3);

RWByteAddressBuffer RWClusterBlasArgsBB : register(u0);
RWByteAddressBuffer RWDxrClasAddressesPerMeshBB	: register(u1);

[RootSignature(ROOT_SIGNATURE)]
[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint drawMeshletIdx = dtid.x;
	uint drawMeshletCount = DrawMeshletIndirectArgBB.Load(0);
	if (drawMeshletIdx >= drawMeshletCount)
	{
		return;
	}

	uint meshletIdx = DrawMeshletIndicesBB.Load(drawMeshletIdx * 4);
	MeshletMeshMaterial meshMaterial = MeshletMeshMaterialTableSB[meshletIdx];
	uint meshIdx = meshMaterial.MeshIdx;

	uint meshletIdxOffsetOfMesh = meshletIdx - meshMaterial.LocalMeshletIdx;

	//static_assert(sizeof(D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS) == 16);
	//static_assert(offsetof(D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS, ClasAddressCount) == 0);
	uint localSlot;
	RWClusterBlasArgsBB.InterlockedAdd(meshIdx * 16, 1, localSlot);

	// Mesh専用の領域の先頭からカリングを生き残ったCLASを詰める
	uint2 clasAddress = ClasDestAddressesBB.Load2(drawMeshletIdx * 8);
	RWDxrClasAddressesPerMeshBB.Store2((meshletIdxOffsetOfMesh + localSlot) * 8, clasAddress);
}
