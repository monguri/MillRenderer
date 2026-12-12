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
" | CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED"\
")"\
", RootConstants(num32BitConstants=1, b0, visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(CBV(b1), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(CBV(b2), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(CBV(b3), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(SRV(t0), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(UAV(u0), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(UAV(u1), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(UAV(u2), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(UAV(u3), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(UAV(u4), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(UAV(u5), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(UAV(u6), visibility = SHADER_VISIBILITY_ALL)"\
", DescriptorTable(UAV(u7), visibility = SHADER_VISIBILITY_ALL)"\

//TODO: GBufferFromVBufferPS.hlslと共通化できる定数は共通ヘッダに移す
// C++側の定義と値の一致が必要
static const uint MAX_MESH_COUNT = 256;

static const uint EACH_MESH_DESCRIPTOR_COUNT = 6;

static const uint SbMeshletAABBInfosBufferBaseIdx = (EACH_MESH_DESCRIPTOR_COUNT - 1)* MAX_MESH_COUNT;

struct MeshesDescHeapIndices
{
	//uint CbMesh[MAX_MESH_COUNT];
	//uint SbVertexBuffer[MAX_MESH_COUNT];
	//uint SbMeshletBuffer[MAX_MESH_COUNT];
	//uint SbMeshletVerticesBuffer[MAX_MESH_COUNT];
	//uint SbMeshletTrianglesBuffer[MAX_MESH_COUNT];
	//uint SbMeshletAABBInfosBuffer[MAX_MESH_COUNT];

	//TODO: 配列変数が複数あるとメインメモリとのメモリマッピングがうまくいかないので
	// ひとつのuint[]にまとめてインデックスは別途ゲッターを用意する
	uint4 Indices[MAX_MESH_COUNT * EACH_MESH_DESCRIPTOR_COUNT / 4];
};

struct RootConstants
{
	uint MeshletCount;
};

struct Mesh
{
	float4x4 World;
	uint MaterialIdx;
	uint bMovable;
};

struct Camera
{
	float4x4 ViewProj;
};

struct Culling
{
	uint bEnableFrustumCulling;
	uint bEnableOcclusionCulling;
	uint bEnableBackFaceCulling;
};

struct AABB
{
	float3 Center;
	float3 HalfExtent;
};

struct MeshletMeshMaterial
{
	uint MeshIdx;
	uint MaterialIdx;
	uint LocalMeshletIdx;
	uint bMasked;
};

ConstantBuffer<RootConstants> CbRootConst : register(b0);
ConstantBuffer<MeshesDescHeapIndices> CbMeshesDescHeapIndices : register(b1);
ConstantBuffer<Camera> CbCamera : register(b2);
ConstantBuffer<Culling> CbCulling : register(b3);
StructuredBuffer<MeshletMeshMaterial> SbMeshletMeshMaterialTable : register(t0);
RWByteAddressBuffer DrawMeshletIndirectArgBB : register(u0);
RWByteAddressBuffer DrawMeshletIndicesBB : register(u1);
RWByteAddressBuffer DrawOpaqueMeshletIndirectArgBB : register(u2);
RWByteAddressBuffer DrawOpaqueMeshletIndicesBB : register(u3);
RWByteAddressBuffer DrawMaskedMeshletIndirectArgBB : register(u4);
RWByteAddressBuffer DrawMaskedMeshletIndicesBB : register(u5);
RWByteAddressBuffer DrawMovableMeshletIndirectArgBB : register(u6);
RWByteAddressBuffer DrawMovableMeshletIndicesBB : register(u7);

uint GetCbMeshDescHeapIndex(uint meshIdx)
{
	// [idx / 4][idx % 4]にあたる
	// CBなので4つ分のインデックスをuint4で1セットにしているため
	uint ret = CbMeshesDescHeapIndices.Indices[meshIdx >> 2][meshIdx & 0b11];
	//uint ret = CbMeshesDescHeapIndices.Indices[meshIdx / 4][meshIdx % 4];
	return ret;
}

uint GetSbMeshletAABBInfoDescHeapIndex(uint meshIdx)
{
	uint idx = SbMeshletAABBInfosBufferBaseIdx + meshIdx;

	// [idx / 4][idx % 4]にあたる
	// CBなので4つ分のインデックスをuint4で1セットにしているため
	uint ret = CbMeshesDescHeapIndices.Indices[idx >> 2][idx & 0b11];
	//uint ret = CbMeshesDescHeapIndices.Indices[idx / 4][idx % 4];
	return ret;
}

// InverseZ、InfinitePlane
bool frustumCull(float4 aabbClipPos[8])
{
	// 8頂点がすべてフラスタム外にあってもAABBがフラスタムを交差している場合は表示する必要がある
	// よって8頂点が同じ平面の外側にあるかどうかを判定する

	bool outsideLeft = true;
	bool outsideRight = true;
	bool outsideBottom = true;
	bool outsideTop = true;
	bool outsideNear = true;
	bool outsideFar = true;

	for (uint i = 0; i < 8; i++)
	{
		float4 p = aabbClipPos[i];

		// クリップスペースまでの返還で誤差が入っているので境界付近で誤判定しないように少し余裕を持たせる
		float eps = 1e-6f * max(1, abs(p.w));

		outsideLeft = outsideLeft && (p.x < -p.w - eps);
		outsideRight = outsideRight && (p.x > p.w + eps);
		outsideBottom = outsideBottom && (p.y < -p.w - eps);
		outsideTop = outsideTop && (p.y > p.w + eps);
		outsideNear = outsideNear && (p.z < 0.0f - eps);
		outsideFar = outsideFar && (p.z > p.w + eps);
	}

	return !(outsideLeft || outsideRight || outsideBottom || outsideTop || outsideNear || outsideFar);
}

[RootSignature(ROOT_SIGNATURE)]
[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	uint meshletIdx = dtid.x;
	if (meshletIdx == 0)
	{
		// Y=1,Z=1の引数初期化。cppでClearUavWithUintValue()でやりにくいためここで。
		DrawMeshletIndirectArgBB.Store(4, 1);
		DrawMeshletIndirectArgBB.Store(8, 1);
		DrawOpaqueMeshletIndirectArgBB.Store(4, 1);
		DrawOpaqueMeshletIndirectArgBB.Store(8, 1);
		DrawMaskedMeshletIndirectArgBB.Store(4, 1);
		DrawMaskedMeshletIndirectArgBB.Store(8, 1);
		DrawMovableMeshletIndirectArgBB.Store(4, 1);
		DrawMovableMeshletIndirectArgBB.Store(8, 1);
	}

	if (meshletIdx >= CbRootConst.MeshletCount)
	{
		return;
	}

	MeshletMeshMaterial meshMaterial = SbMeshletMeshMaterialTable[meshletIdx];
	StructuredBuffer<AABB> meshletsAABBInfo = ResourceDescriptorHeap[GetSbMeshletAABBInfoDescHeapIndex(meshMaterial.MeshIdx)];
	AABB aabb = meshletsAABBInfo[meshMaterial.LocalMeshletIdx];

	float3 aabbPos[8] =
	{
		aabb.Center + float3(-aabb.HalfExtent.x, -aabb.HalfExtent.y, -aabb.HalfExtent.z),
		aabb.Center + float3(-aabb.HalfExtent.x, -aabb.HalfExtent.y,  aabb.HalfExtent.z),
		aabb.Center + float3(-aabb.HalfExtent.x,  aabb.HalfExtent.y, -aabb.HalfExtent.z),
		aabb.Center + float3(-aabb.HalfExtent.x,  aabb.HalfExtent.y,  aabb.HalfExtent.z),
		aabb.Center + float3( aabb.HalfExtent.x, -aabb.HalfExtent.y, -aabb.HalfExtent.z),
		aabb.Center + float3( aabb.HalfExtent.x, -aabb.HalfExtent.y,  aabb.HalfExtent.z),
		aabb.Center + float3( aabb.HalfExtent.x,  aabb.HalfExtent.y, -aabb.HalfExtent.z),
		aabb.Center + float3( aabb.HalfExtent.x,  aabb.HalfExtent.y,  aabb.HalfExtent.z),
	};

	ConstantBuffer<Mesh> CbMesh = ResourceDescriptorHeap[GetCbMeshDescHeapIndex(meshMaterial.MeshIdx)];

	// モデル座標からクリップ座標への変換
	float4 aabbClipPos[8];
	for (uint i = 0; i < 8; i++)
	{
		aabbClipPos[i] = mul(CbCamera.ViewProj, mul(CbMesh.World, float4(aabbPos[i], 1.0f)));
	}

	bool visible = true;
	if (CbCulling.bEnableFrustumCulling == 1)
	{
		 visible = visible && frustumCull(aabbClipPos);
	}

	if (visible)
	{
		{
			uint drawMeshletIdx;
			DrawMeshletIndirectArgBB.InterlockedAdd(0, 1, drawMeshletIdx);
			DrawMeshletIndicesBB.Store(drawMeshletIdx * 4, meshletIdx);
		}

		if (meshMaterial.bMasked == 0)
		{
			uint drawMeshletIdx;
			DrawOpaqueMeshletIndirectArgBB.InterlockedAdd(0, 1, drawMeshletIdx);
			DrawOpaqueMeshletIndicesBB.Store(drawMeshletIdx * 4, meshletIdx);
		}
		else
		{
			uint drawMeshletIdx;
			DrawMaskedMeshletIndirectArgBB.InterlockedAdd(0, 1, drawMeshletIdx);
			DrawMaskedMeshletIndicesBB.Store(drawMeshletIdx * 4, meshletIdx);
		}

		if (CbMesh.bMovable == 1)
		{
			uint drawMeshletIdx;
			DrawMovableMeshletIndirectArgBB.InterlockedAdd(0, 1, drawMeshletIdx);
			DrawMovableMeshletIndicesBB.Store(drawMeshletIdx * 4, meshletIdx);
		}
	}
}