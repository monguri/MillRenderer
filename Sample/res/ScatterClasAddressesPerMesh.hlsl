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
", DescriptorTable(SRV(t4), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(UAV(u0), visibility = SHADER_VISIBILITY_ALL)"\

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
}
