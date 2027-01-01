/*
 * MVKCmdGeometry.h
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

#pragma once

#include "MVKCmdDraw.h"
#include "MVKCmdQueries.h"
#include "MVKCommandBuffer.h"

#if MVK_USE_EXTENDED_FEATURES

class MVKCommandEncoder;


#pragma mark -
#pragma mark Geometry draws

/** Describes any type of draw command. */
struct MVKGeometryDraw {
	bool isIndexed = false;

	// Direct draws
	uint32_t count = 0;						/**< Number of vertices, or indexes. */
	uint32_t instanceCount = 0;
	uint32_t first = 0;						/**< First vertex, or index. */
	int32_t vertexOffset = 0;
	uint32_t firstInstance = 0;
	uint32_t drawIndex = 0;

	// Indirect draws
	id<MTLBuffer> indirectBuffer = nil;		/**< If not nil, this is an indirect draw, and the direct draw values are ignored. */
	VkDeviceSize indirectBufferOffset = 0;
	uint32_t indirectBufferStride = 0;
	uint32_t drawCount = 1;
	id<MTLBuffer> countBuffer = nil;
	VkDeviceSize countBufferOffset = 0;
};

/**
 * If the current graphics pipeline has a geometry shader, encodes the draw, and returns true.
 *
 * Otherwise, captures the output of the vertex shader if transform feedback is active, and
 * returns false, to indicate that the caller should continue to encode the draw normally.
 *
 * Must be called within a render pass.
 */
bool mvkEncodeGeometryDraw(MVKCommandEncoder* cmdEncoder, const MVKGeometryDraw& draw);


#pragma mark -
#pragma mark MVKCmdBindTransformFeedbackBuffers

class MVKCmdBindTransformFeedbackBuffers : public MVKCommand {

public:
	VkResult setContent(MVKCommandBuffer* cmdBuff,
						uint32_t firstBinding,
						uint32_t bindingCount,
						const VkBuffer* pBuffers,
						const VkDeviceSize* pOffsets,
						const VkDeviceSize* pSizes);

	void encode(MVKCommandEncoder* cmdEncoder) override;

protected:
	MVKCommandTypePool<MVKCommand>* getTypePool(MVKCommandPool* cmdPool) override;

	uint32_t _firstBinding;
	uint32_t _bindingCount;
	MVKTransformFeedbackBufferBinding _bindings[kMVKMaxTransformFeedbackBufferCount];
};


#pragma mark -
#pragma mark MVKCmdBeginTransformFeedback

class MVKCmdBeginTransformFeedback : public MVKCommand {

public:
	VkResult setContent(MVKCommandBuffer* cmdBuff,
						uint32_t firstCounterBuffer,
						uint32_t counterBufferCount,
						const VkBuffer* pCounterBuffers,
						const VkDeviceSize* pCounterBufferOffsets);

	void encode(MVKCommandEncoder* cmdEncoder) override;

protected:
	MVKCommandTypePool<MVKCommand>* getTypePool(MVKCommandPool* cmdPool) override;
	bool hasCounterBuffer();

	MVKTransformFeedbackBufferBinding _counters[kMVKMaxTransformFeedbackBufferCount];
};


#pragma mark -
#pragma mark MVKCmdEndTransformFeedback

class MVKCmdEndTransformFeedback : public MVKCmdBeginTransformFeedback {

public:
	void encode(MVKCommandEncoder* cmdEncoder) override;

protected:
	MVKCommandTypePool<MVKCommand>* getTypePool(MVKCommandPool* cmdPool) override;
};


#pragma mark -
#pragma mark MVKCmdBeginQueryIndexed

class MVKCmdBeginQueryIndexed : public MVKCmdBeginQuery {

public:
	VkResult setContent(MVKCommandBuffer* cmdBuff,
						VkQueryPool queryPool,
						uint32_t query,
						VkQueryControlFlags flags,
						uint32_t index);

	void encode(MVKCommandEncoder* cmdEncoder) override;

protected:
	MVKCommandTypePool<MVKCommand>* getTypePool(MVKCommandPool* cmdPool) override;

	uint32_t _index;
};


#pragma mark -
#pragma mark MVKCmdDrawIndirectByteCount

/** Draws the vertices that were written to a transform feedback buffer. */
class MVKCmdDrawIndirectByteCount : public MVKCmdDrawIndirect {

public:
	VkResult setContent(MVKCommandBuffer* cmdBuff,
						uint32_t instanceCount,
						uint32_t firstInstance,
						VkBuffer counterBuffer,
						VkDeviceSize counterBufferOffset,
						uint32_t counterOffset,
						uint32_t vertexStride);

	void encode(MVKCommandEncoder* cmdEncoder) override;

protected:
	MVKCommandTypePool<MVKCommand>* getTypePool(MVKCommandPool* cmdPool) override;

	id<MTLBuffer> _mtlCounterBuffer;
	VkDeviceSize _mtlCounterBufferOffset;
	uint32_t _drawInfo[4];		// Passed to the xfbMakeDrawArgs kernel
};

#endif	// MVK_USE_EXTENDED_FEATURES
