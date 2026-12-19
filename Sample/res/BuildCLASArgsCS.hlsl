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
", RootConstants(num32BitConstants=1, b0, visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(SRV(t0), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(SRV(t1), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(SRV(t2), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(SRV(t3), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(SRV(t4), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(UAV(u0), visibility = SHADER_VISIBILITY_ALL)"\

struct RootConstants
{
	uint MeshletCount;
};
ConstantBuffer<RootConstants> CbRootConst : register(b0);

struct ClasMeshData
{
	uint64_t vertexBufferAddress;
	uint64_t indexBufferAddress;
    uint clusterCount;
    uint vertexBufferStride;
    uint indexBufferStride;
    uint positionTruncateBits;
};
StructuredBuffer<ClasMeshData> ClasMeshDataSB : register(t0);

struct ClasInputData
{
	uint clusterID;
	uint triangleCount;
	uint vertexCount;
	uint vertexBufferOffset;
	uint indexBufferOffset;
    uint meshIdx;
};
StructuredBuffer<ClasInputData> ClasInputDataSB : register(t1);

struct MeshletMeshMaterial
{
	uint MeshIdx;
	uint MaterialIdx;
	uint LocalMeshletIdx;
	uint bMasked;
};
StructuredBuffer<MeshletMeshMaterial> MeshletMeshMaterialTableSB : register(t2);

ByteAddressBuffer DrawMeshletIndirectArgBB : register(t3);
ByteAddressBuffer DrawMeshletIndicesBB : register(t4);


RWByteAddressBuffer RWBuildCLASArgsBB : register(u0);

uint packTwoU16toU32(uint low, uint high)
{
	return (low & 0xFFFF) | ((high & 0xFFFF) << 16);
}

uint2 splitAddress(uint64_t address)
{
	return uint2(address & 0xFFFFFFFFull, address >> 32);
}

[RootSignature(ROOT_SIGNATURE)]
[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint drawMeshletIdx = dtid.x;
	uint drawMeshletCount = DrawMeshletIndirectArgBB.Load(0);

	//TODO: CbRootConst.不要では
	if (drawMeshletIdx >= CbRootConst.MeshletCount || drawMeshletIdx >= drawMeshletCount)
	{
		return;
	}

	uint meshletIdx = DrawMeshletIndicesBB.Load(drawMeshletIdx * 4);
	MeshletMeshMaterial meshMaterial = MeshletMeshMaterialTableSB[meshletIdx];
	uint meshIdx = meshMaterial.MeshIdx;
	uint matIdx = meshMaterial.MaterialIdx;
	uint localMeshletIdx = meshMaterial.LocalMeshletIdx;

    ClasMeshData clasMeshData = ClasMeshDataSB[meshIdx];
	ClasInputData clasInputData = ClasInputDataSB[meshletIdx];

	/*
	struct D3D12_RTAS_OPERATION_BUILD_CLAS_FROM_TRIANGLES_ARGS
	{
		0: uint ClusterID;
		4: uint ClusterFlags;
		8: uint16_t TriangleCount; uint16_t UniqueVertexIndexCount;
		12: uint BaseGeometryIndexAndFlags;
		16: uint OpacityMicromapBaseLocation;
		20: uint16_t VertexBufferStride; uint16_t IndexBufferStride;
		24: uint16_t OpacityMicromapIndexBufferStride; uint16_t GeometryIndexAndFlagsArrayStride;
		28: uint16_t PositionTruncateBitCount; uint16_t ReservedPadding;
		32: uint64_t VertexBuffer;
		40: uint64_t IndexBuffer;
		48: uint64_t GeometryIndexAndFlagsArray;
		56: uint64_t GeometryIndexAndFlagsIndexBuffer;
		64: uint64_t OpacityMicromapArray;
		72: uint64_t OpacityMicromapIndexBuffer;
	};

	static_assert(sizeof(D3D12_RTAS_OPERATION_BUILD_CLAS_FROM_TRIANGLES_ARGS) == 80);
	*/

	uint base = drawMeshletIdx * 80;

	RWBuildCLASArgsBB.Store(base + 0, clasInputData.clusterID);
	RWBuildCLASArgsBB.Store(base + 4, 0);
	RWBuildCLASArgsBB.Store(base + 8, packTwoU16toU32(clasInputData.triangleCount, clasInputData.vertexCount));

	// GeometryIndexは0に統一
	//TODO: maskedはany-hit有効に本来はすべきで0に分岐すべき
	uint baseGeometryIndexAndFlags = (0 << 16) | 0x80000000u;
    RWBuildCLASArgsBB.Store(base + 12, baseGeometryIndexAndFlags);
    RWBuildCLASArgsBB.Store(base + 16, 0);
    RWBuildCLASArgsBB.Store(base + 20, packTwoU16toU32(clasMeshData.vertexBufferStride, clasMeshData.indexBufferStride));
    RWBuildCLASArgsBB.Store(base + 24, 0);
    RWBuildCLASArgsBB.Store(base + 28, packTwoU16toU32(clasMeshData.positionTruncateBits, 0)	);
    RWBuildCLASArgsBB.Store2(base + 32, splitAddress(clasMeshData.vertexBufferAddress + ClasInputDataSB[meshletIdx].vertexBufferOffset).x);
    RWBuildCLASArgsBB.Store2(base + 40, splitAddress(clasMeshData.indexBufferAddress + ClasInputDataSB[meshletIdx].indexBufferOffset).x);
    RWBuildCLASArgsBB.Store2(base + 48, uint2(0, 0));
    RWBuildCLASArgsBB.Store2(base + 56, uint2(0, 0));
    RWBuildCLASArgsBB.Store2(base + 64, uint2(0, 0));
    RWBuildCLASArgsBB.Store2(base + 72, uint2(0, 0));
}