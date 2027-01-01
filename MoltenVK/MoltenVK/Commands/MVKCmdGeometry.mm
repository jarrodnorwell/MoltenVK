/*
 * MVKCmdGeometry.mm
 *
 * Copyright (c) 2015-2026 The Brenwill Workshop Ltd. (http://www.brenwill.com)
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * 
 *     http://www.apache.org/licenses/LICENSE-2.0
 * 
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "MVKCmdGeometry.h"
#include "MVKCommandBuffer.h"
#include "MVKCommandPool.h"
#include "MVKBuffer.h"
#include "MVKPipeline.h"
#include "MVKFoundation.h"
#include "mvk_datatypes.hpp"

#if MVK_USE_EXTENDED_FEATURES

using namespace std;
using namespace mvk;


#pragma mark -
#pragma mark Kernel structures

// These structures, and the buffer indexes used below, match those declared in MVKGeometryShaderSource.h.

typedef struct MVKGeoDrawInfo {
	uint32_t topology;
	uint32_t cornerCount;
	uint32_t invocations;
	uint32_t rasterVertexCount;
	uint32_t indexSize;
	uint32_t usesRestart;
	uint32_t isIndirect;
	uint32_t isStripped;
	uint32_t maxVertexCount;
	uint32_t maxInvocationCount;
	uint32_t maxCornerCount;
	uint32_t vertexThreadgroupSize;
	uint32_t geometryThreadgroupSize;
	uint32_t indexThreadgroupSize;
	uint32_t captureThreadgroupSize;
	uint32_t usesCount;
	uint32_t drawIndex;
} MVKGeoDrawInfo;

typedef struct MVKGeoIndirectArgs {
	MTLStageInRegionIndirectArguments stageIn;
	MTLDispatchThreadgroupsIndirectArguments vertexGroups;
	MTLDispatchThreadgroupsIndirectArguments indexCopyGroups;
	MTLDispatchThreadgroupsIndirectArguments cornerGroups;
	MTLDispatchThreadgroupsIndirectArguments geometryGroups;
	MTLDispatchThreadgroupsIndirectArguments captureGroups;
	MTLDrawPrimitivesIndirectArguments draw;
} MVKGeoIndirectArgs;
static_assert(sizeof(MVKGeoIndirectArgs) == 25 * sizeof(uint32_t), "MVKGeoIndirectArgs must match GeoIndirectArgs in MVKGeometryShaderSource.h");

typedef struct MVKXfbInfo {
	uint32_t recordWords;
	uint32_t vertexWords;
	uint32_t primitivesWord;
	uint32_t verticesWord;
	uint32_t maxPrimitives;
	uint32_t cornerCount;
	uint32_t streamCount;
	uint32_t captureCount;
	uint32_t strides[kMVKMaxTransformFeedbackBufferCount];
	uint32_t sizes[kMVKMaxTransformFeedbackBufferCount];
	uint32_t streams[kMVKMaxTransformFeedbackBufferCount];
} MVKXfbInfo;

typedef struct MVKXfbCapture {
	uint32_t stream;
	uint32_t buffer;
	uint32_t offset;
	uint32_t word;
	uint32_t format;
} MVKXfbCapture;

static constexpr uint32_t kMVKXfbStateSize = 4 * sizeof(uint32_t);
static constexpr uint32_t kMVKXfbPlanSize = 12 * sizeof(uint32_t);
static constexpr uint32_t kMVKXfbBlockSize = 4 * sizeof(uint32_t);
static constexpr uint32_t kMVKGeoRecordsPerCaptureThread = 64;

// The size of an indirect draw is unknown while encoding, so its buffers must be given a fixed size.
// These are generous for the kinds of draw that use geometry shaders, without exhausting memory on iOS.
static constexpr uint64_t kMVKMaxIndirectGeometryVertexCount = 1024 * KIBI;
static constexpr uint64_t kMVKMaxIndirectGeometryVertexBytes = 64 * MEBI;
static constexpr uint64_t kMVKMaxIndirectGeometryOutputBytes = 128 * MEBI;

// Draws of many instances that need more memory than this are encoded in batches.
static constexpr uint64_t kMVKMaxGeometryBatchBytes = 256 * MEBI;

static constexpr MVKCommandUse kMVKGeometryCommandUse = kMVKCommandUseTessellationVertexTessCtl;


#pragma mark -
#pragma mark Geometry draws

static bool isListTopology(VkPrimitiveTopology topology) {
	switch (topology) {
		case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:
		case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP:
		case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN:
		case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY:
		case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY:
			return false;
		default:
			return true;
	}
}

// Returns the number of primitives in a draw that does not contain primitive restarts.
static uint32_t getPrimitiveCount(VkPrimitiveTopology topology, uint32_t n) {
	switch (topology) {
		case VK_PRIMITIVE_TOPOLOGY_POINT_LIST:                    return n;
		case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:                     return n / 2;
		case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:                    return n >= 2 ? n - 1 : 0;
		case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:                 return n / 3;
		case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP:
		case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN:                  return n >= 3 ? n - 2 : 0;
		case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY:      return n / 4;
		case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY:     return n >= 4 ? n - 3 : 0;
		case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY:  return n / 6;
		case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY: return n >= 6 ? (n - 4) / 2 : 0;
		default:                                                  return 0;
	}
}

// Encodes the compute and render stages of geometry draws.
class MVKGeometryDrawEncoder {

public:
	void encode(const MVKGeometryDraw& draw);

	MVKGeometryDrawEncoder(MVKCommandEncoder* cmdEncoder, MVKGraphicsPipeline* pipeline);

protected:
	void encodeDirect(const MVKGeometryDraw& draw);
	void encodeIndirect(const MVKGeometryDraw& draw, uint32_t drawIndex);
	void encodeStages(const MVKGeometryDraw& draw);
	void encodeSetup(const MVKGeometryDraw& draw);
	void encodeVertexStage(const MVKGeometryDraw& draw);
	void encodeGeometryStage();
	void encodeTransformFeedback();
	void encodeRasterization();
	void copyZeroDivisorVertexBuffers(const MVKGeometryDraw& draw);

	id<MTLComputePipelineState> getKernel(MVKGeometryKernel kernel) { return _cmdEncoder->getCommandEncodingPool()->getGeometryKernelMTLComputePipelineState(kernel); }
	void bindKernel(MVKGeometryKernel kernel) { compute().bindPipeline(computeEncoder(), getKernel(kernel)); }
	void bind(const MVKMTLBufferAllocation* alloc, NSUInteger index) { compute().bindBuffer(computeEncoder(), alloc->_mtlBuffer, alloc->_offset, index); }
	void bind(id<MTLBuffer> buffer, VkDeviceSize offset, NSUInteger index) { compute().bindBuffer(computeEncoder(), buffer, offset, index); }
	void dispatch(NSUInteger threads, NSUInteger groupSize) {
		[computeEncoder() dispatchThreadgroups: MTLSizeMake(mvkCeilingDivide(threads, groupSize), 1, 1)
						 threadsPerThreadgroup: MTLSizeMake(groupSize, 1, 1)];
	}
	void dispatchIndirect(size_t argsOffset, NSUInteger groupSize) {
		[computeEncoder() dispatchThreadgroupsWithIndirectBuffer: _args->_mtlBuffer
											indirectBufferOffset: _args->_offset + argsOffset
										   threadsPerThreadgroup: MTLSizeMake(groupSize, 1, 1)];
	}
	id<MTLComputeCommandEncoder> computeEncoder() { return _cmdEncoder->getMTLComputeEncoder(kMVKGeometryCommandUse); }
	MVKMetalComputeCommandEncoderState& compute() { return _cmdEncoder->getMtlCompute(); }
	const MVKMTLBufferAllocation* getBuffer(MVKGeometryScratchBuffer scratch, uint64_t length);

	MVKCommandEncoder* _cmdEncoder;
	MVKGraphicsPipeline* _pipeline;
	const SPIRVVertexLayout& _vertexLayout;
	const SPIRVGeometryLayout& _layout;
	VkPrimitiveTopology _topology;
	bool _isCapturing;
	bool _isRasterizing;

	// State of the current draw
	MVKGeoDrawInfo _info;
	uint32_t _instanceCount;				// Zero if an indirect draw
	uint32_t _invocationCount;				// The maximum number if _isGPUSized
	bool _isGPUSized;						// Whether the number of primitives is only known by the GPU
	bool _isCopyingIndexes;
	MVKIndexMTLBufferBinding _indexBuffer;
	const MVKMTLBufferAllocation* _params;
	const MVKMTLBufferAllocation* _args;
	const MVKMTLBufferAllocation* _vertices;
	const MVKMTLBufferAllocation* _indexes;
	const MVKMTLBufferAllocation* _corners;
	const MVKMTLBufferAllocation* _output;
	id<MTLComputePipelineState> _vertexState;
	id<MTLComputePipelineState> _geometryState;
	struct ZeroDivisorBuffer { uint32_t mtlIndex; const MVKMTLBufferAllocation* alloc; };
	MVKSmallVector<ZeroDivisorBuffer, 4> _zeroDivisorBuffers;
};

MVKGeometryDrawEncoder::MVKGeometryDrawEncoder(MVKCommandEncoder* cmdEncoder, MVKGraphicsPipeline* pipeline) :
	_cmdEncoder(cmdEncoder),
	_pipeline(pipeline),
	_vertexLayout(pipeline->getVertexLayout()),
	_layout(pipeline->getGeometryLayout()) {

	_topology = (pipeline->hasDynamicInputTopology()
				 ? cmdEncoder->getVkGraphics()._renderState.vkPrimitiveTopology
				 : pipeline->getVkPrimitiveTopology());
	_isCapturing = cmdEncoder->_transformFeedback.isActive && _layout.isCaptured();
	_isRasterizing = !pipeline->isRasterizationDisabled();
	_geometryState = pipeline->getTessControlStageState();
}

// Indirect draws need large buffers because their size is unknown, so those are reused for all indirect draws.
const MVKMTLBufferAllocation* MVKGeometryDrawEncoder::getBuffer(MVKGeometryScratchBuffer scratch, uint64_t length) {
	length = max<uint64_t>(length, 16);		// Ensure there is always something to bind
	if ( !_info.isIndirect ) { return _cmdEncoder->getTempMTLBuffer((NSUInteger)length, true); }

	auto& alloc = _cmdEncoder->_geometryScratchBuffers[scratch];
	if ( !alloc || alloc->_length < length ) { alloc = _cmdEncoder->getTempMTLBuffer((NSUInteger)length, true); }
	return alloc;
}

void MVKGeometryDrawEncoder::encode(const MVKGeometryDraw& draw) {
	if ( !_pipeline->hasValidMTLPipelineStates() || _layout.maxPrimitives == 0 ) { return; }

	_info = {};
	_info.topology = _topology;
	_info.cornerCount = _layout.inputVertexCount;
	_info.invocations = _layout.invocations;
	_info.rasterVertexCount = _layout.maxPrimitives * _layout.outputVertexCount;
	_info.isStripped = !isListTopology(_topology);
	_info.isIndirect = draw.indirectBuffer != nil;
	_info.usesCount = draw.countBuffer != nil;
	_info.geometryThreadgroupSize = (uint32_t)_geometryState.threadExecutionWidth;
	_info.indexThreadgroupSize = (uint32_t)min(getKernel(kMVKGeometryKernelCopyIndexes).threadExecutionWidth,
											   getKernel(kMVKGeometryKernelMakeCorners).threadExecutionWidth);
	_info.captureThreadgroupSize = (uint32_t)min(getKernel(kMVKGeometryKernelXfbCount).threadExecutionWidth,
												 getKernel(kMVKGeometryKernelXfbWrite).threadExecutionWidth);

	_isCopyingIndexes = false;
	_vertexState = _pipeline->getTessVertexStageState();
	if (draw.isIndexed) {
		_indexBuffer = _cmdEncoder->getVkGraphics()._indexBuffer;
		switch (_indexBuffer.vkIndexType) {
			case VK_INDEX_TYPE_UINT8:  _info.indexSize = 1; break;
			case VK_INDEX_TYPE_UINT16: _info.indexSize = 2; break;
			default:                   _info.indexSize = 4; break;
		}
		_info.usesRestart = _info.isStripped && _cmdEncoder->getVkGraphics().isPrimitiveRestartEnabled();
		_isCopyingIndexes = _info.isIndirect || _info.usesRestart || _info.indexSize == 1;
		_vertexState = (_isCopyingIndexes || _info.indexSize == 4) ? _pipeline->getTessVertexStageIndex32State() : _pipeline->getTessVertexStageIndex16State();
	}
	_info.vertexThreadgroupSize = (uint32_t)_vertexState.threadExecutionWidth;
	_isGPUSized = _info.isIndirect || _info.usesRestart;

	if (_info.isIndirect) {
		for (uint32_t drawIdx = 0; drawIdx < draw.drawCount; drawIdx++) { encodeIndirect(draw, drawIdx); }
	} else {
		encodeDirect(draw);
	}

	// The compute stages ended the render pass, so it has to be restarted if rasterization has not already done so.
	if ( !_cmdEncoder->_mtlRenderEncoder ) { _cmdEncoder->beginMetalRenderPass(kMVKCommandUseRestartSubpass); }
}

void MVKGeometryDrawEncoder::encodeDirect(const MVKGeometryDraw& draw) {
	uint64_t maxBufferBytes = _cmdEncoder->getMetalFeatures().maxMTLBufferSize;
	uint64_t vertexBytes = (uint64_t)_vertexLayout.vertexWords * sizeof(uint32_t);
	uint64_t recordBytes = (uint64_t)_layout.recordWords() * sizeof(uint32_t);
	uint32_t vertexCount = draw.count;
	uint32_t primCount = getPrimitiveCount(_topology, vertexCount);
	if (primCount == 0 || draw.instanceCount == 0) { return; }

	// If a single instance does not fit into the largest buffer, there is no choice but to drop some of it.
	uint64_t maxPrimCount = min(maxBufferBytes / recordBytes, (uint64_t)numeric_limits<uint32_t>::max() / _info.rasterVertexCount) / _layout.invocations;
	uint64_t maxVertexCount = maxBufferBytes / max<uint64_t>(vertexBytes, 1);
	if (primCount > maxPrimCount || vertexCount > maxVertexCount) {
		_cmdEncoder->reportError(VK_ERROR_OUT_OF_DEVICE_MEMORY, "Draw of %u primitives exceeds the size of the largest buffer available to hold the output of a geometry shader. Some primitives will not be drawn.", primCount);
		// Each list primitive adds cornerCount vertices. For strips, this is an underestimate.
		vertexCount = (uint32_t)min<uint64_t>({ vertexCount, maxVertexCount, maxPrimCount * (_info.isStripped ? 1 : _info.cornerCount) });
		primCount = getPrimitiveCount(_topology, vertexCount);
		if (primCount == 0) { return; }
	}

	// Limit the amount of memory used by drawing large numbers of instances in batches.
	uint64_t batchBytes = min(maxBufferBytes, kMVKMaxGeometryBatchBytes);
	uint64_t invocationsPerInstance = (uint64_t)primCount * _layout.invocations;
	uint64_t batchSize = min({ batchBytes / (invocationsPerInstance * recordBytes),
							   batchBytes / max<uint64_t>(vertexCount * vertexBytes, 1),
							   (uint64_t)numeric_limits<uint32_t>::max() / (invocationsPerInstance * _info.rasterVertexCount) });
	batchSize = clamp<uint64_t>(batchSize, 1, draw.instanceCount);

	for (uint64_t inst = 0; inst < draw.instanceCount; inst += batchSize) {
		MVKGeometryDraw batch = draw;
		batch.count = vertexCount;
		batch.instanceCount = (uint32_t)min<uint64_t>(batchSize, draw.instanceCount - inst);
		batch.firstInstance = draw.firstInstance + (uint32_t)inst;
		_instanceCount = batch.instanceCount;
		_invocationCount = (uint32_t)(invocationsPerInstance * batch.instanceCount);

		_info.maxVertexCount = vertexCount * batch.instanceCount;
		_info.maxInvocationCount = _invocationCount;
		_info.maxCornerCount = (_info.isStripped) ? primCount * _info.cornerCount : 0;

		_params = _cmdEncoder->getTempMTLBuffer(sizeof(SPIRVGeometryDrawParams));
		auto* pParams = (SPIRVGeometryDrawParams*)_params->getContents();
		pParams->vertexCount = vertexCount;
		pParams->instanceCount = batch.instanceCount;
		pParams->primitiveCount = primCount;
		pParams->invocationCount = _invocationCount;
		pParams->usesIndices = _info.isStripped;
		pParams->vertexThreadgroupSize = _info.vertexThreadgroupSize;

		encodeStages(batch);
	}
}

void MVKGeometryDrawEncoder::encodeIndirect(const MVKGeometryDraw& draw, uint32_t drawIndex) {
	uint64_t maxBufferBytes = _cmdEncoder->getMetalFeatures().maxMTLBufferSize;
	uint64_t vertexBytes = max<uint64_t>(_vertexLayout.vertexWords * sizeof(uint32_t), 1);
	uint64_t recordBytes = (uint64_t)_layout.recordWords() * sizeof(uint32_t);

	_info.drawIndex = drawIndex;
	_info.maxVertexCount = (uint32_t)min(kMVKMaxIndirectGeometryVertexCount, min(kMVKMaxIndirectGeometryVertexBytes, maxBufferBytes) / vertexBytes);
	_info.maxInvocationCount = (uint32_t)min({ kMVKMaxIndirectGeometryVertexCount * _layout.invocations,
											   min(kMVKMaxIndirectGeometryOutputBytes, maxBufferBytes) / recordBytes,
											   (uint64_t)numeric_limits<uint32_t>::max() / _info.rasterVertexCount });
	_info.maxCornerCount = _info.isStripped ? min(_info.maxVertexCount, _info.maxInvocationCount) * _info.cornerCount : 0;
	_instanceCount = 0;
	_invocationCount = _info.maxInvocationCount;

	_params = _cmdEncoder->getTempMTLBuffer(sizeof(SPIRVGeometryDrawParams));
	auto* pParams = (SPIRVGeometryDrawParams*)_params->getContents();
	*pParams = {};
	pParams->vertexThreadgroupSize = _info.vertexThreadgroupSize;

	MVKGeometryDraw indirectDraw = draw;
	indirectDraw.indirectBufferOffset += (VkDeviceSize)drawIndex * draw.indirectBufferStride;
	indirectDraw.drawIndex = drawIndex;
	encodeStages(indirectDraw);
}

void MVKGeometryDrawEncoder::encodeStages(const MVKGeometryDraw& draw) {
	_cmdEncoder->encodeStoreActions(true);		// Must happen before switching encoders.

	_cmdEncoder->_isIndexedDraw = draw.isIndexed;
	_args = _isGPUSized ? _cmdEncoder->getTempMTLBuffer(sizeof(MVKGeoIndirectArgs), true) : nullptr;
	_vertices = getBuffer(kMVKGeometryScratchVertices, (uint64_t)_info.maxVertexCount * _vertexLayout.vertexWords * sizeof(uint32_t));
	_output = getBuffer(kMVKGeometryScratchOutput, (uint64_t)_invocationCount * _layout.recordWords() * sizeof(uint32_t));
	_corners = _info.isStripped ? getBuffer(kMVKGeometryScratchCorners, (uint64_t)_info.maxCornerCount * sizeof(uint32_t)) : _params;
	_indexes = _isCopyingIndexes ? getBuffer(kMVKGeometryScratchIndexes, (uint64_t)(_info.isIndirect ? _info.maxVertexCount : draw.count) * sizeof(uint32_t)) : nullptr;
	_zeroDivisorBuffers.clear();

	encodeSetup(draw);
	encodeVertexStage(draw);
	encodeGeometryStage();
	if (_isCapturing) { encodeTransformFeedback(); }
	compute().reset();		// Anything bound by the kernels must be rebound for the next use of the compute encoder.
	if (_isRasterizing) { encodeRasterization(); }
}

// Determines the size of the draw, and the vertices in each primitive.
void MVKGeometryDrawEncoder::encodeSetup(const MVKGeometryDraw& draw) {
	compute().reset();

	VkDeviceSize indexOffset = draw.isIndexed ? _indexBuffer.offset : 0;
	if (draw.isIndexed && !_info.isIndirect) { indexOffset += (VkDeviceSize)draw.first * _info.indexSize; }

	// These buffers are only accessed by the kernels when they are populated, but something must be bound.
	auto bindSource = [&] {
		compute().bindStructBytes(computeEncoder(), &_info, 0);
		if (_info.isIndirect) { bind(draw.indirectBuffer, draw.indirectBufferOffset, 1); } else { bind(_params, 1); }
		if (draw.isIndexed) { bind(_indexBuffer.mtlBuffer, indexOffset, 2); } else { bind(_params, 2); }
	};

	if (_isGPUSized) {
		bindKernel(kMVKGeometryKernelSetup);
		bindSource();
		bind(_params, 3);
		bind(_args, 4);
		bind(_corners, 5);
		if (_info.usesCount) { bind(draw.countBuffer, draw.countBufferOffset, 6); } else { bind(_params, 6); }
		dispatch(1, 1);
	}
	if (_isCopyingIndexes) {
		bindKernel(kMVKGeometryKernelCopyIndexes);
		bindSource();
		bind(_params, 3);
		bind(_indexes, 4);
		if (_isGPUSized) {
			dispatchIndirect(offsetof(MVKGeoIndirectArgs, indexCopyGroups), _info.indexThreadgroupSize);
		} else {
			dispatch(draw.count, _info.indexThreadgroupSize);
		}
	}
	if (_info.isStripped && !_info.usesRestart) {
		bindKernel(kMVKGeometryKernelMakeCorners);
		compute().bindStructBytes(computeEncoder(), &_info, 0);
		bind(_params, 1);
		bind(_corners, 2);
		if (_isGPUSized) {
			dispatchIndirect(offsetof(MVKGeoIndirectArgs, cornerGroups), _info.indexThreadgroupSize);
		} else {
			dispatch(getPrimitiveCount(_topology, draw.count), _info.indexThreadgroupSize);
		}
	}
	if (_info.isIndirect) { copyZeroDivisorVertexBuffers(draw); }
}

// Vertex bindings with a zero divisor must be offset by the first instance, but for an
// indirect draw that is only known by the GPU, so copy the only element that is used.
void MVKGeometryDrawEncoder::copyZeroDivisorVertexBuffers(const MVKGeometryDraw& draw) {
	const uint32_t drawCount = 1;
	const uint32_t baseInstanceOffset = draw.isIndexed ? 16 : 12;
	for (const auto& binding : _pipeline->getZeroDivisorVertexBindings()) {
		uint32_t srcBinding = binding.first;
		VkDeviceSize srcOffset = 0;
		for (const auto& xltdBinding : _pipeline->getTranslatedVertexBindings()) {
			if (xltdBinding.translationBinding == binding.first) {
				srcBinding = xltdBinding.binding;
				srcOffset = xltdBinding.translationOffset;
				break;
			}
		}
		const auto& srcBuffer = _cmdEncoder->getVkGraphics()._vertexBuffers[srcBinding];
		uint32_t stride = _pipeline->getDynamicStateFlags().has(MVKRenderStateFlag::VertexStride) ? srcBuffer.stride : binding.second;
		if (stride == 0 || srcBuffer.mtlBuffer == nil) { continue; }

		auto* dstBuffer = _cmdEncoder->getTempMTLBuffer(stride, true);
		id<MTLComputePipelineState> copyState = _cmdEncoder->getCommandEncodingPool()->getCmdDrawIndirectCopyZeroDivisorVertexBuffersMTLComputePipelineState();
		compute().bindPipeline(computeEncoder(), copyState);
		bind(draw.indirectBuffer, draw.indirectBufferOffset, 0);
		bind(srcBuffer.mtlBuffer, srcBuffer.offset + srcOffset, 1);
		bind(dstBuffer, 2);
		compute().bindStructBytes(computeEncoder(), &draw.indirectBufferStride, 3);
		compute().bindStructBytes(computeEncoder(), &drawCount, 4);
		compute().bindStructBytes(computeEncoder(), &stride, 5);
		compute().bindStructBytes(computeEncoder(), &baseInstanceOffset, 6);
		dispatch(stride, 1);
		_zeroDivisorBuffers.push_back({ _pipeline->getMetalBufferIndexForVertexAttributeBinding(binding.first), dstBuffer });
	}
}

void MVKGeometryDrawEncoder::encodeVertexStage(const MVKGeometryDraw& draw) {
	compute().reset();
	_cmdEncoder->finalizeDrawState(kMVKGraphicsStageVertex);
	compute().bindPipeline(computeEncoder(), _vertexState);		// Might use a different index type than the bound index buffer

	auto& buffers = _pipeline->getImplicitBuffers(kMVKShaderStageVertex);
	bind(_params, buffers.ids[MVKImplicitBuffer::IndirectParams]);
	bind(_vertices, buffers.ids[MVKImplicitBuffer::Output]);
	if (_indexes) {
		bind(_indexes, buffers.ids[MVKImplicitBuffer::Index]);
	} else if (draw.isIndexed) {
		bind(_indexBuffer.mtlBuffer, _indexBuffer.offset + (VkDeviceSize)draw.first * _info.indexSize, buffers.ids[MVKImplicitBuffer::Index]);
	}
	if (_pipeline->needsDrawIdBuffer()) {
		compute().bindStructBytes(computeEncoder(), &draw.drawIndex, buffers.ids[MVKImplicitBuffer::DrawId]);
	}

	id<MTLComputeCommandEncoder> mtlEncoder = computeEncoder();
	MTLSize groupSize = MTLSizeMake(_info.vertexThreadgroupSize, 1, 1);
	if (_info.isIndirect) {
		for (auto& zdb : _zeroDivisorBuffers) { bind(zdb.alloc, zdb.mtlIndex); }
		[mtlEncoder setStageInRegion: MTLRegionMake2D(0, 0, _info.maxVertexCount, _info.maxVertexCount)];
		[mtlEncoder setStageInRegionWithIndirectBuffer: _args->_mtlBuffer
								  indirectBufferOffset: _args->_offset + offsetof(MVKGeoIndirectArgs, stageIn)];
		dispatchIndirect(offsetof(MVKGeoIndirectArgs, vertexGroups), _info.vertexThreadgroupSize);
	} else {
		[mtlEncoder setStageInRegion: MTLRegionMake2D(draw.isIndexed ? draw.vertexOffset : draw.first, draw.firstInstance, draw.count, draw.instanceCount)];
		_cmdEncoder->getState().offsetZeroDivisorVertexBuffers(*_cmdEncoder, kMVKGraphicsStageVertex, _pipeline, draw.firstInstance);
		if (_cmdEncoder->getMetalFeatures().nonUniformThreadgroups) {
			[mtlEncoder dispatchThreads: MTLSizeMake(draw.count, draw.instanceCount, 1) threadsPerThreadgroup: groupSize];
		} else {
			[mtlEncoder dispatchThreadgroups: MTLSizeMake(mvkCeilingDivide(draw.count, _info.vertexThreadgroupSize), draw.instanceCount, 1)
					   threadsPerThreadgroup: groupSize];
		}
	}
}

void MVKGeometryDrawEncoder::encodeGeometryStage() {
	compute().reset();
	_cmdEncoder->finalizeDrawState(kMVKGraphicsStageTessControl);

	auto& buffers = _pipeline->getImplicitBuffers(kMVKShaderStageTessCtl);
	bind(_params, buffers.ids[MVKImplicitBuffer::IndirectParams]);
	bind(_vertices, _cmdEncoder->getDevice()->getMetalBufferIndexForVertexAttributeBinding(kMVKTessCtlInputBufferBinding));
	bind(_output, buffers.ids[MVKImplicitBuffer::Output]);
	bind(_corners, buffers.ids[MVKImplicitBuffer::PatchOutput]);
	if (_isGPUSized) {
		dispatchIndirect(offsetof(MVKGeoIndirectArgs, geometryGroups), _info.geometryThreadgroupSize);
	} else {
		dispatch(_invocationCount, _info.geometryThreadgroupSize);
	}
}

// Copies the primitives emitted by the geometry shader to the transform feedback buffers, in order.
void MVKGeometryDrawEncoder::encodeTransformFeedback() {
	auto& xfb = _cmdEncoder->_transformFeedback;
	uint32_t blockCount = mvkCeilingDivide(_invocationCount, kMVKGeoRecordsPerCaptureThread);
	auto* blocks = getBuffer(kMVKGeometryScratchBlocks, (uint64_t)blockCount * kMVKXfbBlockSize);
	auto* plan = _cmdEncoder->getTempMTLBuffer(kMVKXfbPlanSize, true);

	MVKXfbInfo info = {};
	info.recordWords = _layout.recordWords();
	info.vertexWords = _layout.vertexWords;
	info.primitivesWord = _layout.primitivesWord();
	info.verticesWord = _layout.verticesWord();
	info.maxPrimitives = _layout.maxPrimitives;
	info.cornerCount = _layout.outputVertexCount;
	info.streamCount = _layout.streamCount;
	for (uint32_t i = 0; i < kMVKMaxTransformFeedbackBufferCount; i++) {
		info.strides[i] = _layout.xfbStrides[i];
		info.sizes[i] = (uint32_t)min<VkDeviceSize>(xfb.buffers[i].size, numeric_limits<uint32_t>::max());
	}

	MVKSmallVector<MVKXfbCapture, 32> captures;
	for (auto& leaf : _layout.leaves) {
		if ( !leaf.isCaptured ) { continue; }
		info.streams[leaf.xfbBuffer] = leaf.stream;
		uint32_t format = 0;
		if (leaf.width == 16) { format = leaf.type == kSPIRVInterfaceTypeFloat ? 1 : 2; }
		if (leaf.width == 8) { format = 3; }
		for (uint32_t c = 0; c < leaf.vecSize; c++) {
			captures.push_back({ leaf.stream, leaf.xfbBuffer, leaf.xfbOffset + c * (leaf.width / 8), leaf.word + c, format });
		}
	}
	info.captureCount = (uint32_t)captures.size();
	auto* captureBuffer = _cmdEncoder->copyToTempMTLBufferAllocation(captures.data(), captures.size() * sizeof(MVKXfbCapture));

	auto dispatchBlocks = [&] {
		if (_isGPUSized) {
			dispatchIndirect(offsetof(MVKGeoIndirectArgs, captureGroups), _info.captureThreadgroupSize);
		} else {
			dispatch(blockCount, _info.captureThreadgroupSize);
		}
	};

	compute().reset();
	bindKernel(kMVKGeometryKernelXfbCount);
	compute().bindStructBytes(computeEncoder(), &info, 0);
	bind(_params, 1);
	bind(_output, 2);
	bind(blocks, 3);
	dispatchBlocks();

	bindKernel(kMVKGeometryKernelXfbPlan);
	bind(blocks, 2);
	bind(xfb.state, 3);
	bind(plan, 4);
	dispatch(1, 1);

	bindKernel(kMVKGeometryKernelXfbWrite);
	bind(_output, 2);
	bind(blocks, 3);
	bind(captureBuffer, 4);
	bind(plan, 5);
	for (uint32_t i = 0; i < kMVKMaxTransformFeedbackBufferCount; i++) {
		auto& dst = xfb.buffers[i];
		if (dst.mtlBuffer) { bind(dst.mtlBuffer, dst.offset, 6 + i); } else { bind(xfb.state, 6 + i); }
	}
	dispatchBlocks();

	for (auto& query : xfb.queries) {
		if (query.stream >= info.streamCount) { continue; }
		bindKernel(kMVKGeometryKernelXfbUpdateQuery);
		bind(plan, 0);
		compute().bindStructBytes(computeEncoder(), &query.stream, 1);
		bind(query.queryPool->getResultMTLBuffer(), query.queryPool->getResultOffset(query.query), 2);
		dispatch(1, 1);
	}
}

void MVKGeometryDrawEncoder::encodeRasterization() {
	_cmdEncoder->_isIndexedDraw = false;
	_cmdEncoder->beginMetalRenderPass(kMVKCommandUseRestartSubpass);
	_cmdEncoder->finalizeDrawState(kMVKGraphicsStageRasterization);

	id<MTLRenderCommandEncoder> mtlEncoder = _cmdEncoder->_mtlRenderEncoder;
	auto& graphics = _cmdEncoder->getMtlGraphics();
	graphics.bindVertexBuffer(mtlEncoder, _output->_mtlBuffer, _output->_offset,
							  _cmdEncoder->getDevice()->getMetalBufferIndexForVertexAttributeBinding(kMVKTessEvalInputBufferBinding));
	if (_isGPUSized) {
		[mtlEncoder drawPrimitives: graphics.getPrimitiveType()
					indirectBuffer: _args->_mtlBuffer
			  indirectBufferOffset: _args->_offset + offsetof(MVKGeoIndirectArgs, draw)];
	} else {
		[mtlEncoder drawPrimitives: graphics.getPrimitiveType()
					   vertexStart: 0
					   vertexCount: (NSUInteger)_invocationCount * _info.rasterVertexCount];
	}
}

bool mvkEncodeGeometryDraw(MVKCommandEncoder* cmdEncoder, const MVKGeometryDraw& draw) {
	auto* pipeline = cmdEncoder->getGraphicsPipeline();
	if (pipeline->isGeometryPipeline()) {
		MVKGeometryDrawEncoder(cmdEncoder, pipeline).encode(draw);
		return true;
	}

	if (cmdEncoder->_transformFeedback.isActive) {
		if (auto* xfbPipeline = pipeline->getTransformFeedbackPipeline()) {
			cmdEncoder->getState().bindGraphicsPipeline(xfbPipeline);
			MVKGeometryDrawEncoder(cmdEncoder, xfbPipeline).encode(draw);
			cmdEncoder->getState().bindGraphicsPipeline(pipeline);
		}
	}
	return false;
}


#pragma mark -
#pragma mark MVKCmdBindTransformFeedbackBuffers

VkResult MVKCmdBindTransformFeedbackBuffers::setContent(MVKCommandBuffer* cmdBuff,
														uint32_t firstBinding,
														uint32_t bindingCount,
														const VkBuffer* pBuffers,
														const VkDeviceSize* pOffsets,
														const VkDeviceSize* pSizes) {
	_firstBinding = min(firstBinding, kMVKMaxTransformFeedbackBufferCount);
	_bindingCount = min(bindingCount, kMVKMaxTransformFeedbackBufferCount - _firstBinding);
	for (uint32_t i = 0; i < _bindingCount; i++) {
		auto* mvkBuffer = (MVKBuffer*)pBuffers[i];
		_bindings[i].mtlBuffer = mvkBuffer->getMTLBuffer();
		_bindings[i].offset = mvkBuffer->getMTLBufferOffset() + pOffsets[i];
		_bindings[i].size = (pSizes && pSizes[i] != VK_WHOLE_SIZE) ? pSizes[i] : mvkBuffer->getByteCount() - pOffsets[i];
	}
	return VK_SUCCESS;
}

void MVKCmdBindTransformFeedbackBuffers::encode(MVKCommandEncoder* cmdEncoder) {
	for (uint32_t i = 0; i < _bindingCount; i++) {
		cmdEncoder->_transformFeedback.buffers[_firstBinding + i] = _bindings[i];
	}
}


#pragma mark -
#pragma mark MVKCmdBeginTransformFeedback

VkResult MVKCmdBeginTransformFeedback::setContent(MVKCommandBuffer* cmdBuff,
												  uint32_t firstCounterBuffer,
												  uint32_t counterBufferCount,
												  const VkBuffer* pCounterBuffers,
												  const VkDeviceSize* pCounterBufferOffsets) {
	for (auto& counter : _counters) { counter = {}; }
	if ( !pCounterBuffers ) { return VK_SUCCESS; }
	for (uint32_t i = 0; i < counterBufferCount && firstCounterBuffer + i < kMVKMaxTransformFeedbackBufferCount; i++) {
		auto* mvkBuffer = (MVKBuffer*)pCounterBuffers[i];
		if ( !mvkBuffer ) { continue; }
		auto& counter = _counters[firstCounterBuffer + i];
		counter.mtlBuffer = mvkBuffer->getMTLBuffer();
		counter.offset = mvkBuffer->getMTLBufferOffset() + (pCounterBufferOffsets ? pCounterBufferOffsets[i] : 0);
	}
	return VK_SUCCESS;
}

bool MVKCmdBeginTransformFeedback::hasCounterBuffer() {
	for (auto& counter : _counters) { if (counter.mtlBuffer) { return true; } }
	return false;
}

// Loads the offsets in the transform feedback state from the counter buffers, or stores them to the counter buffers.
static void encodeCounterCopies(MVKCommandEncoder* cmdEncoder, const MVKTransformFeedbackBufferBinding* counters, bool isLoading) {
	cmdEncoder->encodeStoreActions(true);
	auto* stateBuffer = cmdEncoder->_transformFeedback.state;
	id<MTLComputeCommandEncoder> mtlEncoder = cmdEncoder->getMTLComputeEncoder(kMVKGeometryCommandUse);
	auto& compute = cmdEncoder->getMtlCompute();
	compute.bindPipeline(mtlEncoder, cmdEncoder->getCommandEncodingPool()->getGeometryKernelMTLComputePipelineState(kMVKGeometryKernelXfbCopyOffset));
	for (uint32_t i = 0; i < kMVKMaxTransformFeedbackBufferCount; i++) {
		uint32_t isZero = counters[i].mtlBuffer == nil;
		if (isZero && !isLoading) { continue; }
		VkDeviceSize stateOffset = stateBuffer->_offset + i * sizeof(uint32_t);
		id<MTLBuffer> counterBuffer = isZero ? stateBuffer->_mtlBuffer : counters[i].mtlBuffer;
		VkDeviceSize counterOffset = isZero ? stateOffset : counters[i].offset;
		compute.bindBuffer(mtlEncoder, counterBuffer, counterOffset, isLoading ? 0 : 1);
		compute.bindBuffer(mtlEncoder, stateBuffer->_mtlBuffer, stateOffset, isLoading ? 1 : 0);
		compute.bindStructBytes(mtlEncoder, &isZero, 2);
		[mtlEncoder dispatchThreadgroups: MTLSizeMake(1, 1, 1) threadsPerThreadgroup: MTLSizeMake(1, 1, 1)];
	}
	cmdEncoder->beginMetalRenderPass(kMVKCommandUseRestartSubpass);
}

void MVKCmdBeginTransformFeedback::encode(MVKCommandEncoder* cmdEncoder) {
	auto& xfb = cmdEncoder->_transformFeedback;
	xfb.isActive = true;
	if (hasCounterBuffer()) {
		xfb.state = cmdEncoder->getTempMTLBuffer(kMVKXfbStateSize, true);
		encodeCounterCopies(cmdEncoder, _counters, true);
	} else {
		// Avoid splitting the render pass when there is nothing to load.
		xfb.state = cmdEncoder->getTempMTLBuffer(kMVKXfbStateSize);
		memset(xfb.state->getContents(), 0, kMVKXfbStateSize);
	}
}


#pragma mark -
#pragma mark MVKCmdEndTransformFeedback

void MVKCmdEndTransformFeedback::encode(MVKCommandEncoder* cmdEncoder) {
	auto& xfb = cmdEncoder->_transformFeedback;
	if (xfb.isActive && hasCounterBuffer()) { encodeCounterCopies(cmdEncoder, _counters, false); }
	xfb.isActive = false;
	xfb.state = nullptr;
}


#pragma mark -
#pragma mark MVKCmdBeginQueryIndexed

VkResult MVKCmdBeginQueryIndexed::setContent(MVKCommandBuffer* cmdBuff,
											 VkQueryPool queryPool,
											 uint32_t query,
											 VkQueryControlFlags flags,
											 uint32_t index) {
	_index = index;
	return MVKCmdBeginQuery::setContent(cmdBuff, queryPool, query, flags);
}

void MVKCmdBeginQueryIndexed::encode(MVKCommandEncoder* cmdEncoder) {
	if (_index > 0) {
		_queryPool->beginIndexedQuery(_query, _flags, _index, cmdEncoder);
	} else {
		MVKCmdBeginQuery::encode(cmdEncoder);
	}
}


#pragma mark -
#pragma mark MVKCmdDrawIndirectByteCount

VkResult MVKCmdDrawIndirectByteCount::setContent(MVKCommandBuffer* cmdBuff,
												 uint32_t instanceCount,
												 uint32_t firstInstance,
												 VkBuffer counterBuffer,
												 VkDeviceSize counterBufferOffset,
												 uint32_t counterOffset,
												 uint32_t vertexStride) {
	auto* mvkBuffer = (MVKBuffer*)counterBuffer;
	_mtlCounterBuffer = mvkBuffer->getMTLBuffer();
	_mtlCounterBufferOffset = mvkBuffer->getMTLBufferOffset() + counterBufferOffset;
	_drawInfo[0] = counterOffset;
	_drawInfo[1] = vertexStride;
	_drawInfo[2] = instanceCount;
	_drawInfo[3] = firstInstance;

	if ( !cmdBuff->getMetalFeatures().indirectDrawing ) {
		return cmdBuff->reportError(VK_ERROR_FEATURE_NOT_PRESENT, "vkCmdDrawIndirectByteCountEXT(): The current device does not support indirect drawing.");
	}
	return VK_SUCCESS;
}

void MVKCmdDrawIndirectByteCount::encode(MVKCommandEncoder* cmdEncoder) {
	if (_drawInfo[2] == 0) { return; }	// Nothing to do.

	cmdEncoder->restartMetalRenderPassIfNeeded();
	cmdEncoder->encodeStoreActions(true);

	auto* args = cmdEncoder->getTempMTLBuffer(sizeof(MTLDrawPrimitivesIndirectArguments), true);
	id<MTLComputeCommandEncoder> mtlEncoder = cmdEncoder->getMTLComputeEncoder(kMVKCommandUseDrawIndirectConvertBuffers);
	auto& compute = cmdEncoder->getMtlCompute();
	compute.bindPipeline(mtlEncoder, cmdEncoder->getCommandEncodingPool()->getGeometryKernelMTLComputePipelineState(kMVKGeometryKernelXfbMakeDrawArgs));
	compute.bindBuffer(mtlEncoder, _mtlCounterBuffer, _mtlCounterBufferOffset, 0);
	compute.bindBytes(mtlEncoder, _drawInfo, sizeof(_drawInfo), 1);
	compute.bindBuffer(mtlEncoder, args->_mtlBuffer, args->_offset, 2);
	[mtlEncoder dispatchThreadgroups: MTLSizeMake(1, 1, 1) threadsPerThreadgroup: MTLSizeMake(1, 1, 1)];
	cmdEncoder->beginMetalRenderPass(kMVKCommandUseRestartSubpass);

	// Encode as an indirect draw. This command might be encoded by several threads, so don't modify it.
	MVKCmdDrawIndirectByteCount drawCmd;
	drawCmd._mtlIndirectBuffer = args->_mtlBuffer;
	drawCmd._mtlIndirectBufferOffset = args->_offset;
	drawCmd._mtlIndirectBufferStride = sizeof(MTLDrawPrimitivesIndirectArguments);
	drawCmd._drawCount = 1;
	drawCmd._mtlCountBuffer = nil;
	drawCmd._mtlCountBufferOffset = 0;
	drawCmd.MVKCmdDrawIndirect::encode(cmdEncoder);
}

#endif	// MVK_USE_EXTENDED_FEATURES
