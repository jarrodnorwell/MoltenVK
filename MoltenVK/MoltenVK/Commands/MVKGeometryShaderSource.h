/*
 * MVKGeometryShaderSource.h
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

#include "MVKCommonEnvironment.h"

#import <Foundation/Foundation.h>

/**
 * MSL source code for the kernels that support geometry shaders and transform feedback.
 *
 * The layout of the geometry records is described in SPIRVGeometryLowering.h.
 * The structures match those declared in MVKCmdGeometry.mm.
 */
#if MVK_USE_EXTENDED_FEATURES

static NSString* const _MVKGeometryShaderSource = @R"(
#include <metal_stdlib>
using namespace metal;

struct GeoDrawParams {
	uint vertexCount;
	uint instanceCount;
	uint primitiveCount;
	uint invocationCount;
	uint usesIndices;
	uint vertexThreadgroupSize;
};

struct GeoDrawInfo {
	uint topology;					// VkPrimitiveTopology
	uint cornerCount;				// Input vertices per primitive
	uint invocations;				// Geometry shader invocations per primitive
	uint rasterVertexCount;			// Vertices to draw for each geometry shader invocation
	uint indexSize;					// Zero if not indexed
	uint usesRestart;
	uint isIndirect;
	uint isStripped;				// Whether the corners of each primitive need to be generated
	uint maxVertexCount;			// The number of vertices there is space for
	uint maxInvocationCount;		// The number of geometry shader invocations there is space for
	uint maxCornerCount;			// The number of primitive corners there is space for
	uint vertexThreadgroupSize;
	uint geometryThreadgroupSize;
	uint indexThreadgroupSize;
	uint captureThreadgroupSize;
	uint usesCount;					// Whether an indirect draw is limited by a count buffer
	uint drawIndex;					// The index of this draw within an indirect draw
};

struct GeoIndirectArgs {
	uint stageInOrigin[3];
	uint stageInSize[3];
	uint vertexGroups[3];
	uint indexCopyGroups[3];
	uint cornerGroups[3];
	uint geometryGroups[3];
	uint captureGroups[3];
	uint draw[4];
};

enum GeoTopology : uint {
	GeoTopologyPointList = 0,
	GeoTopologyLineList = 1,
	GeoTopologyLineStrip = 2,
	GeoTopologyTriangleList = 3,
	GeoTopologyTriangleStrip = 4,
	GeoTopologyTriangleFan = 5,
	GeoTopologyLineListAdj = 6,
	GeoTopologyLineStripAdj = 7,
	GeoTopologyTriangleListAdj = 8,
	GeoTopologyTriangleStripAdj = 9,
};

constant uint kGeoRecordsPerCaptureThread = 64;

static inline uint geoPrimitiveCount(uint topology, uint n) {
	switch (topology) {
		case GeoTopologyPointList:			return n;
		case GeoTopologyLineList:			return n / 2;
		case GeoTopologyLineStrip:			return n >= 2 ? n - 1 : 0;
		case GeoTopologyTriangleList:		return n / 3;
		case GeoTopologyTriangleStrip:
		case GeoTopologyTriangleFan:		return n >= 3 ? n - 2 : 0;
		case GeoTopologyLineListAdj:		return n / 4;
		case GeoTopologyLineStripAdj:		return n >= 4 ? n - 3 : 0;
		case GeoTopologyTriangleListAdj:	return n / 6;
		case GeoTopologyTriangleStripAdj:	return n >= 6 ? (n - 4) / 2 : 0;
		default:							return 0;
	}
}

// Returns the vertex at corner c of primitive p, from a total of count primitives.
static inline uint geoCorner(uint topology, uint p, uint c, uint count) {
	switch (topology) {
		case GeoTopologyLineList:			return p * 2 + c;
		case GeoTopologyLineStrip:
		case GeoTopologyLineStripAdj:		return p + c;
		case GeoTopologyTriangleList:		return p * 3 + c;
		case GeoTopologyTriangleStrip:		return p + (((p & 1) && c) ? 3 - c : c);
		case GeoTopologyTriangleFan:		return c == 2 ? 0 : p + c + 1;
		case GeoTopologyLineListAdj:		return p * 4 + c;
		case GeoTopologyTriangleListAdj:	return p * 6 + c;
		case GeoTopologyTriangleStripAdj: {
			// Even corners are the triangle. Odd corners are the vertices adjacent to the edge that follows.
			uint v = p * 2;
			bool isLast = p + 1 == count;
			uint before = p ? v - 2 : 1;			// Adjacent to edge v, v+2
			uint after = v + (isLast ? 5 : 6);		// Adjacent to edge v+2, v+4
			uint across = v + 3;					// Adjacent to edge v+4, v
			if (p & 1) {
				switch (c) {
					case 0:  return v;
					case 1:  return across;
					case 2:  return v + 4;
					case 3:  return after;
					case 4:  return v + 2;
					default: return before;
				}
			} else {
				switch (c) {
					case 0:  return v;
					case 1:  return before;
					case 2:  return v + 2;
					case 3:  return after;
					case 4:  return v + 4;
					default: return across;
				}
			}
		}
		default:							return p;
	}
}

static inline void geoSetGroups(device uint* groups, uint threads, uint groupSize) {
	groups[0] = (threads + groupSize - 1) / groupSize;
	groups[1] = groups[2] = 1;
}

// Returns whether the index at position i restarts the primitive.
static inline bool geoIsRestart(const device uchar* indexes, uint indexSize, uint i) {
	switch (indexSize) {
		case 1:  return indexes[i] == 0xFF;
		case 2:  return ((const device ushort*)indexes)[i] == 0xFFFF;
		default: return ((const device uint*)indexes)[i] == 0xFFFFFFFF;
	}
}

// Runs on a single thread, when the size of a draw can only be determined on the GPU, either
// because it is an indirect draw, or because the index buffer may contain primitive restarts.
kernel void geoSetup(constant GeoDrawInfo& info [[buffer(0)]],
                     const device uint* srcArgs [[buffer(1)]],
                     const device uchar* indexes [[buffer(2)]],
                     device GeoDrawParams& params [[buffer(3)]],
                     device GeoIndirectArgs& args [[buffer(4)]],
                     device uint* corners [[buffer(5)]],
                     const device uint* drawCount [[buffer(6)]],
                     uint tid [[thread_position_in_grid]]) {
	if (tid != 0) { return; }

	uint firstIndex = 0;
	if (info.isIndirect) {
		bool isDrawn = !info.usesCount || info.drawIndex < drawCount[0];
		params.vertexCount = isDrawn ? min(srcArgs[0], info.maxVertexCount) : 0;
		params.instanceCount = params.vertexCount ? min(srcArgs[1], info.maxVertexCount / params.vertexCount) : 0;
		if (info.indexSize) { firstIndex = srcArgs[2]; }
		args.stageInOrigin[0] = info.indexSize ? srcArgs[3] : srcArgs[2];
		args.stageInOrigin[1] = info.indexSize ? srcArgs[4] : srcArgs[3];
		args.stageInOrigin[2] = 0;
		args.stageInSize[0] = params.vertexCount;
		args.stageInSize[1] = params.instanceCount;
		args.stageInSize[2] = 1;
	}

	uint primCount = 0;
	if (info.usesRestart) {
		const device uchar* src = indexes + firstIndex * info.indexSize;
		uint first = 0;
		for (uint i = 0; i <= params.vertexCount; i++) {
			if (i < params.vertexCount && !geoIsRestart(src, info.indexSize, i)) { continue; }
			uint count = geoPrimitiveCount(info.topology, i - first);
			for (uint p = 0; p < count && (primCount + 1) * info.cornerCount <= info.maxCornerCount; p++, primCount++) {
				for (uint c = 0; c < info.cornerCount; c++) {
					corners[primCount * info.cornerCount + c] = first + geoCorner(info.topology, p, c, count);
				}
			}
			first = i + 1;
		}
	} else {
		primCount = geoPrimitiveCount(info.topology, params.vertexCount);
		if (info.isStripped) { primCount = min(primCount, info.maxCornerCount / info.cornerCount); }
	}

	params.primitiveCount = primCount;
	params.invocationCount = min(primCount * params.instanceCount * info.invocations, info.maxInvocationCount);
	params.usesIndices = info.usesRestart || info.isStripped;

	args.vertexGroups[0] = (params.vertexCount + info.vertexThreadgroupSize - 1) / info.vertexThreadgroupSize;
	args.vertexGroups[1] = params.instanceCount;
	args.vertexGroups[2] = 1;
	geoSetGroups(args.indexCopyGroups, params.vertexCount, info.indexThreadgroupSize);
	geoSetGroups(args.cornerGroups, primCount, info.indexThreadgroupSize);
	geoSetGroups(args.geometryGroups, params.invocationCount, info.geometryThreadgroupSize);
	geoSetGroups(args.captureGroups, (params.invocationCount + kGeoRecordsPerCaptureThread - 1) / kGeoRecordsPerCaptureThread, info.captureThreadgroupSize);
	args.draw[0] = params.invocationCount * info.rasterVertexCount;
	args.draw[1] = 1;
	args.draw[2] = 0;
	args.draw[3] = 0;
}

// Copies indexes to where the vertex kernel can find them. The index buffer offset of a kernel cannot be set from
// an indirect argument, and the vertex kernel must not try to fetch the vertex identified by a primitive restart.
kernel void geoCopyIndexes(constant GeoDrawInfo& info [[buffer(0)]],
                           const device uint* srcArgs [[buffer(1)]],
                           const device uchar* indexes [[buffer(2)]],
                           const device GeoDrawParams& params [[buffer(3)]],
                           device uint* dst [[buffer(4)]],
                           uint tid [[thread_position_in_grid]]) {
	if (tid >= params.vertexCount) { return; }
	const device uchar* src = indexes + (info.isIndirect ? srcArgs[2] * info.indexSize : 0);
	if (info.usesRestart && geoIsRestart(src, info.indexSize, tid)) {
		dst[tid] = 0;
	} else {
		switch (info.indexSize) {
			case 1:  dst[tid] = src[tid]; break;
			case 2:  dst[tid] = ((const device ushort*)src)[tid]; break;
			default: dst[tid] = ((const device uint*)src)[tid]; break;
		}
	}
}

// Generates the vertex number of each corner of each primitive, when there are no primitive restarts.
kernel void geoMakeCorners(constant GeoDrawInfo& info [[buffer(0)]],
                           const device GeoDrawParams& params [[buffer(1)]],
                           device uint* corners [[buffer(2)]],
                           uint tid [[thread_position_in_grid]]) {
	if (tid >= params.primitiveCount) { return; }
	uint count = geoPrimitiveCount(info.topology, params.vertexCount);
	for (uint c = 0; c < info.cornerCount; c++) {
		corners[tid * info.cornerCount + c] = geoCorner(info.topology, tid, c, count);
	}
}

struct XfbInfo {
	uint recordWords;
	uint vertexWords;
	uint primitivesWord;
	uint verticesWord;
	uint maxPrimitives;
	uint cornerCount;				// Output vertices per primitive
	uint streamCount;
	uint captureCount;
	uint strides[4];				// In bytes, for each buffer. Zero if the buffer is not captured.
	uint sizes[4];					// In bytes, for each buffer
	uint streams[4];				// The stream captured by each buffer
};

struct XfbCapture {
	uint stream;
	uint buffer;
	uint offset;					// In bytes
	uint word;
	uint format;					// 0: 32-bit, 1: 16-bit float, 2: 16-bit integer, 3: 8-bit integer
};

// Tracks progress across multiple draws
struct XfbState {
	uint offsets[4];				// The current byte offset in each buffer
};

struct XfbPlan {
	uint limits[4];					// The number of primitives written for each stream
	uint needed[4];					// The number of primitives that would be written for each stream if there was space
	uint offsets[4];				// The byte offset in each buffer at which this draw starts
};

static inline void xfbAdd64(device uint* val, uint inc) {
	uint lo = val[0] + inc;
	if (lo < inc) { val[1]++; }
	val[0] = lo;
}

// Counts the primitives in each block of records.
kernel void xfbCount(constant XfbInfo& info [[buffer(0)]],
                     const device GeoDrawParams& params [[buffer(1)]],
                     const device uint* records [[buffer(2)]],
                     device uint* blocks [[buffer(3)]],
                     uint tid [[thread_position_in_grid]]) {
	uint first = tid * kGeoRecordsPerCaptureThread;
	if (first >= params.invocationCount) { return; }
	uint last = min(first + kGeoRecordsPerCaptureThread, params.invocationCount);
	for (uint s = 0; s < info.streamCount; s++) {
		uint count = 0;
		for (uint r = first; r < last; r++) { count += records[r * info.recordWords + s]; }
		blocks[tid * 4 + s] = count;
	}
}

// Runs on a single thread. Replaces the count of each block with the number of primitives that precede it.
kernel void xfbPlan(constant XfbInfo& info [[buffer(0)]],
                    const device GeoDrawParams& params [[buffer(1)]],
                    device uint* blocks [[buffer(2)]],
                    device XfbState& state [[buffer(3)]],
                    device XfbPlan& plan [[buffer(4)]],
                    uint tid [[thread_position_in_grid]]) {
	if (tid != 0) { return; }
	uint blockCount = (params.invocationCount + kGeoRecordsPerCaptureThread - 1) / kGeoRecordsPerCaptureThread;
	for (uint s = 0; s < info.streamCount; s++) {
		uint total = 0;
		for (uint b = 0; b < blockCount; b++) {
			uint count = blocks[b * 4 + s];
			blocks[b * 4 + s] = total;
			total += count;
		}

		// A primitive is only written if there is space for it in every buffer.
		uint limit = total;
		for (uint b = 0; b < 4; b++) {
			if (info.strides[b] == 0 || info.streams[b] != s) { continue; }
			uint offset = state.offsets[b];
			uint space = offset < info.sizes[b] ? info.sizes[b] - offset : 0;
			limit = min(limit, space / (info.strides[b] * info.cornerCount));
		}
		plan.limits[s] = limit;
		for (uint b = 0; b < 4; b++) {
			if (info.strides[b] == 0 || info.streams[b] != s) { continue; }
			plan.offsets[b] = state.offsets[b];
			state.offsets[b] += limit * info.strides[b] * info.cornerCount;
		}
		plan.needed[s] = total;
	}
}

// Writes the primitives in each block of records.
kernel void xfbWrite(constant XfbInfo& info [[buffer(0)]],
                     const device GeoDrawParams& params [[buffer(1)]],
                     const device uint* records [[buffer(2)]],
                     const device uint* blocks [[buffer(3)]],
                     constant XfbCapture* captures [[buffer(4)]],
                     const device XfbPlan& plan [[buffer(5)]],
                     device uchar* dst0 [[buffer(6)]],
                     device uchar* dst1 [[buffer(7)]],
                     device uchar* dst2 [[buffer(8)]],
                     device uchar* dst3 [[buffer(9)]],
                     uint tid [[thread_position_in_grid]]) {
	uint first = tid * kGeoRecordsPerCaptureThread;
	if (first >= params.invocationCount) { return; }
	uint last = min(first + kGeoRecordsPerCaptureThread, params.invocationCount);
	for (uint s = 0; s < info.streamCount; s++) {
		uint primNum = blocks[tid * 4 + s];
		for (uint r = first; r < last; r++) {
			const device uint* record = records + r * info.recordWords;
			uint count = record[s];
			for (uint p = 0; p < count; p++, primNum++) {
				if (primNum >= plan.limits[s]) { break; }
				uint primWord = record[info.primitivesWord + s * info.maxPrimitives + p];
				for (uint c = 0; c < info.cornerCount; c++) {
					// Swap the last two vertices of odd triangles, to keep the winding of the strip consistent.
					uint corner = (info.cornerCount == 3 && (primWord & 1) && c) ? 3 - c : c;
					const device uint* vertexWords = record + info.verticesWord + ((primWord >> 1) + corner) * info.vertexWords;
					for (uint i = 0; i < info.captureCount; i++) {
						constant XfbCapture& cap = captures[i];
						if (cap.stream != s) { continue; }
						device uchar* dst = cap.buffer == 0 ? dst0 : cap.buffer == 1 ? dst1 : cap.buffer == 2 ? dst2 : dst3;
						dst += plan.offsets[cap.buffer] + (primNum * info.cornerCount + c) * info.strides[cap.buffer] + cap.offset;
						uint word = vertexWords[cap.word];
						switch (cap.format) {
							case 1:  *(device ushort*)dst = as_type<ushort>(half(as_type<float>(word))); break;
							case 2:  *(device ushort*)dst = ushort(word); break;
							case 3:  *dst = uchar(word); break;
							default: *(device uint*)dst = word; break;
						}
					}
				}
			}
		}
	}
}

// Converts a transform feedback byte count to the arguments of an indirect draw.
kernel void xfbMakeDrawArgs(const device uint& counter [[buffer(0)]],
                            constant uint4& drawInfo [[buffer(1)]],		// counterOffset, vertexStride, instanceCount, firstInstance
                            device uint* args [[buffer(2)]],
                            uint tid [[thread_position_in_grid]]) {
	if (tid != 0) { return; }
	args[0] = (counter > drawInfo.x && drawInfo.y) ? (counter - drawInfo.x) / drawInfo.y : 0;
	args[1] = drawInfo.z;
	args[2] = 0;
	args[3] = drawInfo.w;
}

// Loads the current byte offset of a transform feedback buffer from, or stores it to, a counter buffer.
// Used instead of a BLIT encoder, to avoid ending the compute encoder.
kernel void xfbCopyOffset(const device uint& src [[buffer(0)]],
                          device uint& dst [[buffer(1)]],
                          constant uint& isZero [[buffer(2)]],
                          uint tid [[thread_position_in_grid]]) {
	if (tid == 0) { dst = isZero ? 0 : src; }
}

// Adds the number of primitives that were written by, and needed by, a draw to the results of a query.
kernel void xfbUpdateQuery(const device XfbPlan& plan [[buffer(0)]],
                           constant uint& stream [[buffer(1)]],
                           device uint* result [[buffer(2)]],
                           uint tid [[thread_position_in_grid]]) {
	if (tid != 0) { return; }
	xfbAdd64(result, plan.limits[stream]);
	xfbAdd64(result + 2, plan.needed[stream]);
}

// Copies the results of transform feedback queries to a buffer.
kernel void xfbCopyQueryResults(const device uint* src [[buffer(0)]],
                                device uchar* dst [[buffer(1)]],
                                constant uint& stride [[buffer(2)]],
                                constant uint& queryCount [[buffer(3)]],
                                constant uint& flags [[buffer(4)]],			// VkQueryResultFlags
                                constant uint* status [[buffer(5)]],		// Zero if a query has not been encoded
                                uint query [[thread_position_in_grid]]) {
	if (query >= queryCount) { return; }
	device uint* out = (device uint*)(dst + query * stride);
	bool is64Bit = flags & 1;
	bool isAvailable = status[query] != 0;
	uint words = is64Bit ? 2 : 1;
	if (isAvailable || (flags & 8)) {
		for (uint i = 0; i < 2; i++) {
			out[i * words] = src[query * 4 + i * 2];
			if (is64Bit) { out[i * words + 1] = src[query * 4 + i * 2 + 1]; }
		}
	}
	if (flags & 4) {
		out[2 * words] = isAvailable;
		if (is64Bit) { out[2 * words + 1] = 0; }
	}
}
)";

#endif	// MVK_USE_EXTENDED_FEATURES
