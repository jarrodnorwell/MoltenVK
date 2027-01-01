/*
 * SPIRVGeometryLowering.h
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

#ifndef __SPIRVGeometryLowering_h_
#define __SPIRVGeometryLowering_h_ 1

#include <spirv.hpp>
#include <cstdint>
#include <string>
#include <vector>

// Metal has neither geometry shaders nor transform feedback. Both are emulated by rewriting SPIR-V, before
// it is converted to MSL, so that the pre-rasterization stages exchange data through storage buffers:
//
//  - Vertex shader:    Runs as a compute kernel, once per vertex of each instance, and writes one vertex record.
//  - Geometry shader:  Runs as a compute kernel, once per invocation of each input primitive. It gathers its input
//                      from the vertex records, and writes one geometry record, containing everything it emitted.
//  - Raster vertex:    A generated vertex shader, that unpacks the emitted primitives from the geometry records.
//
// Everything in the records is stored in 32-bit words. A vertex is the concatenation of the words of each
// of its interface variables. A geometry record is laid out as:
//
//     [primitive count of each stream] [primitives of each stream] [vertices]
//
// where each primitive is a single word, containing the index of its first vertex, shifted left by one bit,
// plus a low bit that is set if the primitive is an odd-numbered member of a triangle strip.

namespace mvk {

	/** The descriptor set holding the buffers below. This is not a descriptor set that is visible to the app. */
	static constexpr uint32_t kSPIRVGeometryDescSet = 0x4D564B;

	/** The bindings within kSPIRVGeometryDescSet. */
	typedef enum : uint32_t {
		kSPIRVGeometryBindingParams   = 0,	/**< A SPIRVGeometryDrawParams structure. */
		kSPIRVGeometryBindingVertices = 1,	/**< The vertex records. */
		kSPIRVGeometryBindingOutput   = 2,	/**< The geometry records. */
		kSPIRVGeometryBindingIndices  = 3,	/**< The vertex number of each corner of each input primitive. */
		kSPIRVGeometryBindingCount
	} SPIRVGeometryBinding;

	/** Describes a draw to the vertex and geometry kernels. Consumed by shaders, so do not change the order. */
	struct SPIRVGeometryDrawParams {
		uint32_t vertexCount;			/**< The number of vertices in each instance. */
		uint32_t instanceCount;			/**< The number of instances. */
		uint32_t primitiveCount;		/**< The number of input primitives in each instance. */
		uint32_t invocationCount;		/**< The total number of geometry shader invocations in the draw. */
		uint32_t usesIndices;			/**< If zero, primitives are consecutive, and the indices buffer is ignored. */
		uint32_t vertexThreadgroupSize;	/**< The number of vertices in each vertex threadgroup. Each contains only one instance. */
	};

	/** The type of one scalar or vector within a shader interface. */
	typedef enum : uint8_t {
		kSPIRVInterfaceTypeFloat,
		kSPIRVInterfaceTypeInt,
		kSPIRVInterfaceTypeUInt,
		kSPIRVInterfaceTypeAny,		/**< Only used to describe color attachments. */
	} SPIRVInterfaceType;

	/** One scalar or vector within a shader interface, after any blocks, arrays and matrices are taken apart. */
	struct SPIRVInterfaceLeaf {
		spv::BuiltIn builtIn = spv::BuiltInMax;
		uint32_t arrayIndex = 0;			/**< The element within a builtin array, such as ClipDistance. */
		uint32_t location = 0;
		uint32_t component = 0;
		SPIRVInterfaceType type = kSPIRVInterfaceTypeFloat;
		uint32_t width = 32;				/**< The width of each component, in bits. */
		uint32_t vecSize = 1;
		uint32_t stream = 0;
		uint32_t word = 0;					/**< The first word within the vertex. */
		bool isFlat = false;
		bool isCaptured = false;			/**< Whether this is written to a transform feedback buffer. */
		uint32_t xfbBuffer = 0;
		uint32_t xfbOffset = 0;				/**< The byte offset within the captured vertex. */

		std::vector<uint32_t> path;			/**< Internal use. Literal indexes to this leaf within the variable. */
		uint32_t variable = 0;				/**< Internal use. */

		bool isBuiltIn() const { return builtIn != spv::BuiltInMax; }
		uint32_t wordsPerComponent() const { return width > 32 ? 2 : 1; }
		uint32_t wordCount() const { return vecSize * wordsPerComponent(); }
	};

	/** Describes a vertex record. */
	struct SPIRVVertexLayout {
		std::vector<SPIRVInterfaceLeaf> leaves;
		uint32_t vertexWords = 0;
		uint32_t xfbStrides[4] = {};		/**< In bytes. Zero if the buffer is not captured. */

		bool isCaptured() const { return xfbStrides[0] | xfbStrides[1] | xfbStrides[2] | xfbStrides[3]; }
	};

	/** Describes a geometry shader, and the records that it writes. */
	struct SPIRVGeometryLayout : public SPIRVVertexLayout {
		uint32_t inputVertexCount = 0;		/**< The number of vertices in each input primitive. */
		uint32_t outputVertexCount = 0;		/**< The number of vertices in each output primitive. */
		uint32_t maxVertices = 0;			/**< The number of vertices that can be emitted by an invocation. */
		uint32_t maxPrimitives = 0;			/**< The number of primitives that can be emitted by an invocation. */
		uint32_t invocations = 1;
		uint32_t streamCount = 1;

		uint32_t primitivesWord() const { return streamCount; }
		uint32_t verticesWord() const { return primitivesWord() + streamCount * maxPrimitives; }
		uint32_t recordWords() const { return verticesWord() + maxVertices * vertexWords; }
		bool writes(spv::BuiltIn builtIn) const {
			for (auto& l : leaves) { if (l.builtIn == builtIn && l.stream == 0) { return true; } }
			return false;
		}
	};

	/** Populates the layout from the outputs of the vertex shader. */
	bool getVertexLayout(const std::vector<uint32_t>& spirv, const std::string& entryPoint,
						 SPIRVVertexLayout& layout, std::string& errorLog);

	/** Converts a vertex shader so that its outputs are written to a vertex record. */
	bool lowerVertexShader(const std::vector<uint32_t>& spirv, const std::string& entryPoint,
						   const SPIRVVertexLayout& layout,
						   std::vector<uint32_t>& outSPIRV, std::string& errorLog);

	/** Converts a geometry shader to a compute shader, and populates the layout of the records it writes. */
	bool lowerGeometryShader(const std::vector<uint32_t>& spirv, const std::string& entryPoint,
							 const SPIRVVertexLayout& vertexLayout, SPIRVGeometryLayout& layout,
							 std::vector<uint32_t>& outSPIRV, std::string& errorLog);

	/**
	 * Generates a compute shader named "main" that passes each input primitive through to a geometry record.
	 * This allows transform feedback to capture a vertex shader when there is no geometry shader.
	 */
	void makePassThroughGeometryShader(const SPIRVVertexLayout& vertexLayout, uint32_t verticesPerPrimitive,
									   SPIRVGeometryLayout& layout, std::vector<uint32_t>& outSPIRV);

	/**
	 * Generates a vertex shader named "main" that unpacks the geometry records of stream zero. It must be drawn
	 * non-indexed, as lists, with (invocations * maxPrimitives * outputVertexCount) vertices. Primitives that
	 * were not emitted are moved outside the clip volume.
	 *
	 * Metal vertex functions cannot output a primitive ID. If primitiveIDLocation is not negative, the primitive
	 * ID is output to that location instead.
	 */
	void makeRasterVertexShader(const SPIRVGeometryLayout& layout, int32_t primitiveIDLocation,
								std::vector<uint32_t>& outSPIRV);

	/**
	 * If the fragment shader reads the primitive ID, converts it to read it from a flat input variable instead.
	 * Returns the location of that variable, or -1 if the shader does not read the primitive ID.
	 */
	int32_t lowerFragmentPrimitiveID(const std::vector<uint32_t>& spirv, const std::string& entryPoint,
									 const SPIRVGeometryLayout& layout, std::vector<uint32_t>& outSPIRV);

	/**
	 * SPIR-V allows the texel offsets of image instructions to be unsigned, but Metal requires them to be signed.
	 * Replaces any unsigned texel offsets with equivalent signed values.
	 */
	void makeTexelOffsetsSigned(std::vector<uint32_t>& spirv);

	/**
	 * Metal does not allow a fragment shader to output a different type of number than the color attachment holds.
	 * Vulkan leaves the values that are written undefined, but still allows the draw. Changes any output whose type
	 * doesn't match, so that the bits of its value are reinterpreted as the type of the color attachment.
	 *
	 * The attachmentTypes array is indexed by location. Returns whether anything was changed.
	 */
	bool matchFragmentOutputTypes(const std::vector<uint32_t>& spirv, const std::string& entryPoint,
								  const std::vector<SPIRVInterfaceType>& attachmentTypes,
								  std::vector<uint32_t>& outSPIRV);

}
#endif
