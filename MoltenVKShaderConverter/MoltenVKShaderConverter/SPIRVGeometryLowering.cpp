/*
 * SPIRVGeometryLowering.cpp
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

#include "MVKCommonEnvironment.h"

#if MVK_USE_EXTENDED_FEATURES

#include "SPIRVGeometryLowering.h"
#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <unordered_map>
#include <unordered_set>

using namespace std;

namespace mvk {

typedef vector<uint32_t> Words;

/** One SPIR-V instruction. The words do not include the opcode word. */
struct Instruction {
	spv::Op op;
	Words words;
};


#pragma mark -
#pragma mark SPIRVModule

/** An editable SPIR-V module. */
class SPIRVModule {

public:
	Words header;
	vector<Instruction> capabilities;
	vector<Instruction> extensions;
	vector<Instruction> imports;
	vector<Instruction> memoryModel;
	vector<Instruction> entryPoints;
	vector<Instruction> executionModes;
	vector<Instruction> debug;
	vector<Instruction> annotations;
	vector<Instruction> globals;
	vector<Instruction> functions;

	bool parse(const Words& spirv) {
		if (spirv.size() < 5 || spirv[0] != spv::MagicNumber) { return false; }
		header.assign(spirv.begin(), spirv.begin() + 5);
		bool inFunctions = false;
		for (size_t i = 5; i < spirv.size(); ) {
			uint32_t len = spirv[i] >> spv::WordCountShift;
			if (len == 0 || i + len > spirv.size()) { return false; }
			Instruction inst = { spv::Op(spirv[i] & spv::OpCodeMask), Words(spirv.begin() + i + 1, spirv.begin() + i + len) };
			i += len;
			if (inst.op == spv::OpFunction) { inFunctions = true; }
			(inFunctions ? functions : sectionFor(inst.op)).push_back(std::move(inst));
		}
		indexGlobals();
		return true;
	}

	Words serialize() const {
		Words out = header;
		for (auto* sect : { &capabilities, &extensions, &imports, &memoryModel, &entryPoints,
							&executionModes, &debug, &annotations, &globals, &functions }) {
			for (auto& inst : *sect) {
				out.push_back(uint32_t((inst.words.size() + 1) << spv::WordCountShift) | inst.op);
				out.insert(out.end(), inst.words.begin(), inst.words.end());
			}
		}
		return out;
	}

	/** Sets this to an empty module. */
	void init() {
		header = { spv::MagicNumber, 0x00010300, 0, 1, 0 };
		memoryModel.push_back({ spv::OpMemoryModel, { spv::AddressingModelLogical, spv::MemoryModelGLSL450 } });
		addCapability(spv::CapabilityShader);
	}

	/** Must be called after changing the order of the globals. */
	void indexGlobals() {
		_globalIndexes.clear();
		for (size_t i = 0; i < globals.size(); i++) {
			auto& g = globals[i];
			switch (g.op) {
				case spv::OpTypeForwardPointer:
				case spv::OpLine:
				case spv::OpNoLine:
					break;
				case spv::OpConstant:
				case spv::OpSpecConstant:
				case spv::OpConstantNull:
				case spv::OpConstantComposite:
				case spv::OpConstantTrue:
				case spv::OpConstantFalse:
				case spv::OpSpecConstantTrue:
				case spv::OpSpecConstantFalse:
				case spv::OpSpecConstantComposite:
				case spv::OpSpecConstantOp:
				case spv::OpVariable:
				case spv::OpUndef:
				case spv::OpExtInst:
					_globalIndexes[g.words[1]] = i;
					if (g.op == spv::OpConstant && g.words.size() == 3) { _constants[make_pair(g.words[0], g.words[2])] = g.words[1]; }
					break;
				default:
					if ( !g.words.empty() ) { _globalIndexes[g.words[0]] = i; }
					break;
			}
		}
	}
	uint32_t version() const { return header[1]; }
	uint32_t newID() { return header[3]++; }

	const Instruction* getGlobal(uint32_t id) const {
		auto it = _globalIndexes.find(id);
		return it == _globalIndexes.end() ? nullptr : &globals[it->second];
	}

	void addCapability(spv::Capability cap) {
		for (auto& c : capabilities) { if (c.words[0] == uint32_t(cap)) { return; } }
		capabilities.push_back({ spv::OpCapability, { uint32_t(cap) } });
	}

	void addExtension(const char* name) {
		Words nameWords = stringWords(name);
		for (auto& e : extensions) { if (e.words == nameWords) { return; } }
		extensions.push_back({ spv::OpExtension, nameWords });
	}

	void decorate(uint32_t id, spv::Decoration decoration, const Words& args = {}) {
		Words w = { id, uint32_t(decoration) };
		w.insert(w.end(), args.begin(), args.end());
		annotations.push_back({ spv::OpDecorate, w });
	}

	/** Adds a global instruction that has a result ID, but no result type. */
	uint32_t addType(spv::Op op, const Words& args = {}) {
		// Reuse an identical non-aggregate type, as required by SPIR-V.
		if (op != spv::OpTypeStruct && op != spv::OpTypeRuntimeArray && op != spv::OpTypeArray) {
			for (auto& g : globals) {
				if (g.op == op && equal(g.words.begin() + 1, g.words.end(), args.begin(), args.end())) { return g.words[0]; }
			}
		}
		uint32_t id = newID();
		Words w = { id };
		w.insert(w.end(), args.begin(), args.end());
		addGlobal(id, { op, w });
		return id;
	}

	uint32_t addConstant(uint32_t type, uint32_t val) {
		auto key = make_pair(type, val);
		auto it = _constants.find(key);
		if (it != _constants.end()) { return it->second; }
		uint32_t id = newID();
		addGlobal(id, { spv::OpConstant, { type, id, val } });
		_constants[key] = id;
		return id;
	}

	uint32_t addConstantNull(uint32_t type) {
		uint32_t id = newID();
		addGlobal(id, { spv::OpConstantNull, { type, id } });
		return id;
	}

	uint32_t addConstantComposite(uint32_t type, const Words& elements) {
		uint32_t id = newID();
		Words w = { type, id };
		w.insert(w.end(), elements.begin(), elements.end());
		addGlobal(id, { spv::OpConstantComposite, w });
		return id;
	}

	uint32_t addPointerType(spv::StorageClass storage, uint32_t type) {
		return addType(spv::OpTypePointer, { uint32_t(storage), type });
	}

	uint32_t addVariable(spv::StorageClass storage, uint32_t type) {
		uint32_t ptrType = addPointerType(storage, type);
		uint32_t id = newID();
		addGlobal(id, { spv::OpVariable, { ptrType, id, uint32_t(storage) } });
		return id;
	}

	uint32_t voidType() { return addType(spv::OpTypeVoid); }
	uint32_t boolType() { return addType(spv::OpTypeBool); }
	uint32_t uintType(uint32_t width = 32) { return addType(spv::OpTypeInt, { width, 0 }); }
	uint32_t intType(uint32_t width = 32) { return addType(spv::OpTypeInt, { width, 1 }); }
	uint32_t uintConst(uint32_t val) { return addConstant(uintType(), val); }

	uint32_t floatType(uint32_t width = 32) {
		// A floating point type can have an optional encoding operand.
		return addType(spv::OpTypeFloat, { width });
	}

	uint32_t scalarType(SPIRVInterfaceType type, uint32_t width) {
		switch (type) {
			case kSPIRVInterfaceTypeFloat:	return floatType(width);
			case kSPIRVInterfaceTypeInt:	return intType(width);
			case kSPIRVInterfaceTypeUInt:	return uintType(width);
			default:						break;
		}
		return 0;
	}

	uint32_t vectorType(uint32_t scalar, uint32_t size) {
		return size > 1 ? addType(spv::OpTypeVector, { scalar, size }) : scalar;
	}

	static Words stringWords(const string& str) {
		Words w(str.size() / 4 + 1, 0);
		memcpy(w.data(), str.data(), str.size());
		return w;
	}

	static string wordsToString(const Words& words, size_t start, size_t* pEnd = nullptr) {
		string str;
		for (size_t i = start; i < words.size(); i++) {
			for (uint32_t b = 0; b < 4; b++) {
				char c = char(words[i] >> (b * 8));
				if ( !c ) {
					if (pEnd) { *pEnd = i + 1; }
					return str;
				}
				str += c;
			}
		}
		if (pEnd) { *pEnd = words.size(); }
		return str;
	}

protected:
	vector<Instruction>& sectionFor(spv::Op op) {
		switch (op) {
			case spv::OpCapability:				return capabilities;
			case spv::OpExtension:				return extensions;
			case spv::OpExtInstImport:			return imports;
			case spv::OpMemoryModel:			return memoryModel;
			case spv::OpEntryPoint:				return entryPoints;
			case spv::OpExecutionMode:
			case spv::OpExecutionModeId:		return executionModes;
			case spv::OpString:
			case spv::OpSourceExtension:
			case spv::OpSource:
			case spv::OpSourceContinued:
			case spv::OpName:
			case spv::OpMemberName:
			case spv::OpModuleProcessed:		return debug;
			case spv::OpDecorate:
			case spv::OpMemberDecorate:
			case spv::OpDecorationGroup:
			case spv::OpGroupDecorate:
			case spv::OpGroupMemberDecorate:
			case spv::OpDecorateId:
			case spv::OpDecorateString:
			case spv::OpMemberDecorateString:	return annotations;
			default:							return globals;
		}
	}

	void addGlobal(uint32_t id, Instruction&& inst) {
		_globalIndexes[id] = globals.size();
		globals.push_back(std::move(inst));
	}

	unordered_map<uint32_t, size_t> _globalIndexes;
	map<pair<uint32_t, uint32_t>, uint32_t> _constants;
};


#pragma mark -
#pragma mark SPIRVFunctionBuilder

/** Appends a function to a module. The function is added to the module when this is destroyed. */
class SPIRVFunctionBuilder {

public:
	SPIRVModule& m;
	uint32_t functionID;

	SPIRVFunctionBuilder(SPIRVModule& module) : m(module) {
		functionID = m.newID();
		uint32_t voidType = m.voidType();
		uint32_t funcType = m.addType(spv::OpTypeFunction, { voidType });
		_code.push_back({ spv::OpFunction, { voidType, functionID, spv::FunctionControlMaskNone, funcType } });
		_code.push_back({ spv::OpLabel, { m.newID() } });
	}

	~SPIRVFunctionBuilder() {
		_code.push_back({ spv::OpReturn, {} });
		_code.push_back({ spv::OpFunctionEnd, {} });
		m.functions.insert(m.functions.end(), _code.begin(), _code.end());
	}

	void stmt(spv::Op op, const Words& args) { _code.push_back({ op, args }); }

	uint32_t expr(spv::Op op, uint32_t type, const Words& args) {
		uint32_t id = m.newID();
		Words w = { type, id };
		w.insert(w.end(), args.begin(), args.end());
		_code.push_back({ op, w });
		return id;
	}

	uint32_t uexpr(spv::Op op, uint32_t a, uint32_t b) { return expr(op, m.uintType(), { a, b }); }
	uint32_t add(uint32_t a, uint32_t b) { return uexpr(spv::OpIAdd, a, b); }
	uint32_t addImm(uint32_t a, uint32_t imm) { return imm ? add(a, m.uintConst(imm)) : a; }
	uint32_t mul(uint32_t a, uint32_t b) { return uexpr(spv::OpIMul, a, b); }
	uint32_t mulImm(uint32_t a, uint32_t imm) { return imm == 1 ? a : mul(a, m.uintConst(imm)); }
	uint32_t div(uint32_t a, uint32_t b) { return uexpr(spv::OpUDiv, a, b); }
	uint32_t mod(uint32_t a, uint32_t b) { return uexpr(spv::OpUMod, a, b); }
	uint32_t cmp(spv::Op op, uint32_t a, uint32_t b) { return expr(op, m.boolType(), { a, b }); }
	uint32_t select(uint32_t cond, uint32_t a, uint32_t b) { return expr(spv::OpSelect, m.uintType(), { cond, a, b }); }

	uint32_t load(uint32_t type, uint32_t ptr) { return expr(spv::OpLoad, type, { ptr }); }
	uint32_t loadUInt(uint32_t ptr) { return load(m.uintType(), ptr); }
	void store(uint32_t ptr, uint32_t val) { stmt(spv::OpStore, { ptr, val }); }
	void call(uint32_t funcID) { expr(spv::OpFunctionCall, m.voidType(), { funcID }); }

	uint32_t accessChain(spv::StorageClass storage, uint32_t type, uint32_t base, const Words& indexes) {
		Words w = { base };
		w.insert(w.end(), indexes.begin(), indexes.end());
		return expr(spv::OpAccessChain, m.addPointerType(storage, type), w);
	}

	void beginIf(uint32_t cond) {
		uint32_t thenLabel = m.newID();
		uint32_t mergeLabel = m.newID();
		stmt(spv::OpSelectionMerge, { mergeLabel, spv::SelectionControlMaskNone });
		stmt(spv::OpBranchConditional, { cond, thenLabel, mergeLabel });
		stmt(spv::OpLabel, { thenLabel });
		_mergeLabels.push_back(mergeLabel);
	}

	void endIf() {
		uint32_t mergeLabel = _mergeLabels.back();
		_mergeLabels.pop_back();
		stmt(spv::OpBranch, { mergeLabel });
		stmt(spv::OpLabel, { mergeLabel });
	}

protected:
	vector<Instruction> _code;
	Words _mergeLabels;
};


#pragma mark -
#pragma mark Lowering

/** The storage buffers that the shaders use to exchange data. Each is an array of 32-bit words. */
class WordBuffers {

public:
	uint32_t add(SPIRVModule& m, SPIRVGeometryBinding binding, bool isReadOnly) {
		if ( !_structType ) {
			if (m.version() < 0x00010300) { m.addExtension("SPV_KHR_storage_buffer_storage_class"); }
			uint32_t arrayType = m.addType(spv::OpTypeRuntimeArray, { m.uintType() });
			m.decorate(arrayType, spv::DecorationArrayStride, { 4 });
			_structType = m.addType(spv::OpTypeStruct, { arrayType });
			m.decorate(_structType, spv::DecorationBlock);
			m.annotations.push_back({ spv::OpMemberDecorate, { _structType, 0, spv::DecorationOffset, 0 } });
		}
		uint32_t var = m.addVariable(spv::StorageClassStorageBuffer, _structType);
		m.decorate(var, spv::DecorationDescriptorSet, { kSPIRVGeometryDescSet });
		m.decorate(var, spv::DecorationBinding, { uint32_t(binding) });
		if (isReadOnly) { m.decorate(var, spv::DecorationNonWritable); }
		ids.push_back(var);
		return var;
	}

	static uint32_t pointer(SPIRVFunctionBuilder& f, uint32_t buffer, uint32_t word) {
		return f.accessChain(spv::StorageClassStorageBuffer, f.m.uintType(), buffer, { f.m.uintConst(0), word });
	}
	static uint32_t load(SPIRVFunctionBuilder& f, uint32_t buffer, uint32_t word) { return f.loadUInt(pointer(f, buffer, word)); }
	static void store(SPIRVFunctionBuilder& f, uint32_t buffer, uint32_t word, uint32_t val) { f.store(pointer(f, buffer, word), val); }

	static uint32_t loadParam(SPIRVFunctionBuilder& f, uint32_t buffer, size_t byteOffset) {
		return load(f, buffer, f.m.uintConst(uint32_t(byteOffset / sizeof(uint32_t))));
	}

	Words ids;

protected:
	uint32_t _structType = 0;
};
#define MVK_LOAD_PARAM(f, buffer, member)	WordBuffers::loadParam(f, buffer, offsetof(SPIRVGeometryDrawParams, member))

/** Returns the decoration value for a variable, type, or, if member is not negative, a type member. */
static const uint32_t* getDecoration(const SPIRVModule& m, uint32_t id, int32_t member, spv::Decoration decoration) {
	static const uint32_t kNoValue = 0;
	for (auto& a : m.annotations) {
		if (member < 0 && a.op == spv::OpDecorate && a.words[0] == id && a.words[1] == uint32_t(decoration)) {
			return a.words.size() > 2 ? &a.words[2] : &kNoValue;
		}
		if (member >= 0 && a.op == spv::OpMemberDecorate && a.words[0] == id &&
			a.words[1] == uint32_t(member) && a.words[2] == uint32_t(decoration)) {
			return a.words.size() > 3 ? &a.words[3] : &kNoValue;
		}
	}
	return nullptr;
}

/** Takes apart the variables of a shader interface. */
class InterfaceFlattener {

public:
	InterfaceFlattener(const SPIRVModule& module) : m(module) {}

	/** If arrayed, the outermost array dimension of the variable is ignored. */
	bool addVariable(uint32_t varID, bool isArrayed, vector<SPIRVInterfaceLeaf>& leaves, uint32_t* xfbStrides, string& errorLog) {
		const Instruction* var = m.getGlobal(varID);
		uint32_t typeID = m.getGlobal(var->words[0])->words[2];
		if (isArrayed) {
			const Instruction* arr = m.getGlobal(typeID);
			if (arr->op != spv::OpTypeArray) { return true; }		// Not a per-vertex variable.
			typeID = arr->words[1];
		}

		_leaves = &leaves;
		_xfbStrides = xfbStrides;
		_errorLog = &errorLog;

		State s;
		s.leaf.variable = varID;
		if ( !applyDecorations(s, varID, -1) ) { return false; }
		const Instruction* type = m.getGlobal(typeID);
		if (type->op == spv::OpTypeStruct) {
			// The XFB buffer can also be declared on the block.
			if ( !applyDecorations(s, typeID, -1) ) { return false; }
			for (uint32_t i = 1; i < type->words.size(); i++) {
				State ms = s;
				ms.leaf.path.push_back(i - 1);
				if ( !applyDecorations(ms, typeID, i - 1) ) { return false; }
				if ( !flatten(ms, type->words[i]) ) { return false; }
				s.leaf.location = ms.leaf.location;
			}
			return true;
		}
		return flatten(s, typeID);
	}

protected:
	struct State {
		SPIRVInterfaceLeaf leaf;
		uint32_t xfbStride = 0;
		bool hasXfbOffset = false;
	};

	bool fail(const char* msg) {
		*_errorLog += msg;
		return false;
	}

	bool applyDecorations(State& s, uint32_t id, int32_t member) {
		auto& leaf = s.leaf;
		if (auto* d = getDecoration(m, id, member, spv::DecorationBuiltIn)) { leaf.builtIn = spv::BuiltIn(*d); }
		if (auto* d = getDecoration(m, id, member, spv::DecorationLocation)) { leaf.location = *d; }
		if (auto* d = getDecoration(m, id, member, spv::DecorationComponent)) { leaf.component = *d; }
		if (auto* d = getDecoration(m, id, member, spv::DecorationStream)) { leaf.stream = *d; }
		if (getDecoration(m, id, member, spv::DecorationFlat)) { leaf.isFlat = true; }
		if (auto* d = getDecoration(m, id, member, spv::DecorationXfbBuffer)) { leaf.xfbBuffer = *d; }
		if (auto* d = getDecoration(m, id, member, spv::DecorationXfbStride)) { s.xfbStride = *d; }
		if (auto* d = getDecoration(m, id, member, spv::DecorationOffset)) { leaf.xfbOffset = *d; s.hasXfbOffset = true; }
		if (leaf.xfbBuffer >= 4) { return fail("Transform feedback buffer index is out of range."); }
		return true;
	}

	bool flatten(State& s, uint32_t typeID) {
		const Instruction* type = m.getGlobal(typeID);
		auto& leaf = s.leaf;
		switch (type->op) {
			case spv::OpTypeStruct:
				for (uint32_t i = 1; i < type->words.size(); i++) {
					if ( !flattenElement(s, type->words[i], i - 1) ) { return false; }
				}
				return true;

			case spv::OpTypeArray: {
				uint32_t len = getConstant(type->words[2]);
				for (uint32_t i = 0; i < len; i++) {
					leaf.arrayIndex = i;
					if ( !flattenElement(s, type->words[1], i) ) { return false; }
				}
				return true;
			}

			case spv::OpTypeMatrix:
				for (uint32_t i = 0; i < type->words[2]; i++) {
					if ( !flattenElement(s, type->words[1], i) ) { return false; }
				}
				return true;

			case spv::OpTypeVector:
				leaf.vecSize = type->words[2];
				return addLeaf(s, m.getGlobal(type->words[1]));

			default:
				leaf.vecSize = 1;
				return addLeaf(s, type);
		}
	}

	bool flattenElement(State& s, uint32_t typeID, uint32_t index) {
		s.leaf.path.push_back(index);
		bool isOK = flatten(s, typeID);
		s.leaf.path.pop_back();
		return isOK;
	}

	bool addLeaf(State& s, const Instruction* scalarType) {
		auto& leaf = s.leaf;
		switch (scalarType->op) {
			case spv::OpTypeFloat:
				leaf.type = kSPIRVInterfaceTypeFloat;
				break;
			case spv::OpTypeInt:
				leaf.type = scalarType->words[2] ? kSPIRVInterfaceTypeInt : kSPIRVInterfaceTypeUInt;
				break;
			default:
				return fail("Unsupported type in shader interface.");
		}
		leaf.width = scalarType->words[1];
		if (leaf.width == 64 && leaf.type == kSPIRVInterfaceTypeFloat) { return fail("Metal does not support 64-bit floating point interface variables."); }

		// Blocks such as gl_PerVertex contain members that Metal has no equivalent for. Don't waste space on them.
		leaf.isCaptured = s.hasXfbOffset && _xfbStrides;
		if ( !(leaf.builtIn == spv::BuiltInCullDistance && !leaf.isCaptured) ) { _leaves->push_back(leaf); }
		if (leaf.isCaptured) {
			_xfbStrides[leaf.xfbBuffer] = s.xfbStride;
			leaf.xfbOffset += leaf.vecSize * leaf.width / 8;
		}
		if ( !leaf.isBuiltIn() ) { leaf.location += (leaf.width == 64 && leaf.vecSize > 2) ? 2 : 1; }
		return true;
	}

	uint32_t getConstant(uint32_t id) { return m.getGlobal(id)->words[2]; }

	const SPIRVModule& m;
	vector<SPIRVInterfaceLeaf>* _leaves = nullptr;
	uint32_t* _xfbStrides = nullptr;
	string* _errorLog = nullptr;
};

static void assignWords(SPIRVVertexLayout& layout) {
	layout.vertexWords = 0;
	for (auto& leaf : layout.leaves) {
		leaf.word = layout.vertexWords;
		layout.vertexWords += leaf.wordCount();
	}
}

/** Generates the code to move one interface variable to and from the words of a buffer. */
class LeafAccess {

public:
	static uint32_t type(SPIRVModule& m, const SPIRVInterfaceLeaf& leaf) {
		return m.vectorType(m.scalarType(leaf.type, leaf.width), leaf.vecSize);
	}

	/** Returns a pointer to the leaf within its variable. */
	static uint32_t pointer(SPIRVFunctionBuilder& f, spv::StorageClass storage, const SPIRVInterfaceLeaf& leaf, int32_t vertexIndex = -1) {
		Words indexes;
		if (vertexIndex >= 0) { indexes.push_back(f.m.uintConst(vertexIndex)); }
		for (uint32_t i : leaf.path) { indexes.push_back(f.m.uintConst(i)); }
		return indexes.empty() ? leaf.variable : f.accessChain(storage, type(f.m, leaf), leaf.variable, indexes);
	}

	static void storeToBuffer(SPIRVFunctionBuilder& f, const SPIRVInterfaceLeaf& leaf, uint32_t val, uint32_t buffer, uint32_t baseWord) {
		SPIRVModule& m = f.m;
		uint32_t scalarType = m.scalarType(leaf.type, leaf.width);
		for (uint32_t c = 0; c < leaf.vecSize; c++) {
			uint32_t comp = leaf.vecSize > 1 ? f.expr(spv::OpCompositeExtract, scalarType, { val, c }) : val;
			uint32_t word = f.addImm(baseWord, leaf.word + c * leaf.wordsPerComponent());
			if (leaf.width == 64) {
				uint32_t pair = f.expr(spv::OpBitcast, m.vectorType(m.uintType(), 2), { comp });
				WordBuffers::store(f, buffer, word, f.expr(spv::OpCompositeExtract, m.uintType(), { pair, 0 }));
				WordBuffers::store(f, buffer, f.addImm(word, 1), f.expr(spv::OpCompositeExtract, m.uintType(), { pair, 1 }));
				continue;
			}
			if (leaf.width < 32) {
				switch (leaf.type) {
					case kSPIRVInterfaceTypeFloat:	comp = f.expr(spv::OpFConvert, m.floatType(), { comp }); break;
					case kSPIRVInterfaceTypeInt:	comp = f.expr(spv::OpSConvert, m.intType(), { comp }); break;
					case kSPIRVInterfaceTypeUInt:	comp = f.expr(spv::OpUConvert, m.uintType(), { comp }); break;
				}
			}
			if (leaf.type != kSPIRVInterfaceTypeUInt) { comp = f.expr(spv::OpBitcast, m.uintType(), { comp }); }
			WordBuffers::store(f, buffer, word, comp);
		}
	}

	/** Loads a component from the buffer, or zero if the component has no word. */
	static uint32_t loadComponent(SPIRVFunctionBuilder& f, const SPIRVInterfaceLeaf& leaf, uint32_t buffer, uint32_t baseWord, int32_t wordOffset) {
		SPIRVModule& m = f.m;
		uint32_t scalarType = m.scalarType(leaf.type, leaf.width);
		if (wordOffset < 0) { return m.addConstantNull(scalarType); }

		uint32_t word = f.addImm(baseWord, wordOffset);
		uint32_t val = WordBuffers::load(f, buffer, word);
		if (leaf.width == 64) {
			uint32_t hi = WordBuffers::load(f, buffer, f.addImm(word, 1));
			uint32_t pair = f.expr(spv::OpCompositeConstruct, m.vectorType(m.uintType(), 2), { val, hi });
			return f.expr(spv::OpBitcast, scalarType, { pair });
		}
		if (leaf.type == kSPIRVInterfaceTypeFloat) { val = f.expr(spv::OpBitcast, m.floatType(), { val }); }
		if (leaf.type == kSPIRVInterfaceTypeInt) { val = f.expr(spv::OpBitcast, m.intType(), { val }); }
		if (leaf.width < 32) {
			switch (leaf.type) {
				case kSPIRVInterfaceTypeFloat:	return f.expr(spv::OpFConvert, scalarType, { val });
				case kSPIRVInterfaceTypeInt:	return f.expr(spv::OpSConvert, scalarType, { val });
				case kSPIRVInterfaceTypeUInt:	return f.expr(spv::OpUConvert, scalarType, { val });
			}
		}
		return val;
	}

	static uint32_t compose(SPIRVFunctionBuilder& f, const SPIRVInterfaceLeaf& leaf, const Words& comps) {
		return leaf.vecSize > 1 ? f.expr(spv::OpCompositeConstruct, type(f.m, leaf), comps) : comps[0];
	}

	static uint32_t loadFromBuffer(SPIRVFunctionBuilder& f, const SPIRVInterfaceLeaf& leaf, uint32_t buffer, uint32_t baseWord) {
		Words comps;
		for (uint32_t c = 0; c < leaf.vecSize; c++) {
			comps.push_back(loadComponent(f, leaf, buffer, baseWord, leaf.word + c * leaf.wordsPerComponent()));
		}
		return compose(f, leaf, comps);
	}
};

/** Finds the word of a vertex record that matches a component of an input variable. Returns -1 if there is none. */
static int32_t findVertexWord(const SPIRVVertexLayout& layout, const SPIRVInterfaceLeaf& input, uint32_t comp) {
	for (auto& out : layout.leaves) {
		if (out.builtIn != input.builtIn) { continue; }
		if (out.isBuiltIn()) {
			if (out.arrayIndex == input.arrayIndex && comp < out.vecSize) { return out.word + comp; }
		} else {
			// 64-bit components occupy two component slots, and can spill into the next location.
			uint32_t wpc = out.wordsPerComponent();
			uint32_t inSlot = input.location * 4 + input.component + comp * input.wordsPerComponent();
			uint32_t outSlot = out.location * 4 + out.component;
			if (inSlot >= outSlot && inSlot < outSlot + out.vecSize * wpc) { return out.word + inSlot - outSlot; }
		}
	}
	return -1;
}

/** Common support for converting a shader by wrapping its entry point. */
class ShaderLowering {

public:
	SPIRVModule m;
	Instruction* entryPoint = nullptr;
	uint32_t originalFunctionID = 0;
	string errorLog;

	bool parse(const Words& spirv, spv::ExecutionModel model, const string& entryPointName) {
		if ( !m.parse(spirv) ) {
			errorLog = "Invalid SPIR-V.";
			return false;
		}
		for (auto& a : m.annotations) {
			if (a.op == spv::OpDecorationGroup) {
				errorLog = "SPIR-V decoration groups are not supported in this shader stage.";
				return false;
			}
		}
		Instruction entry = {};
		for (auto& ep : m.entryPoints) {
			if (ep.words[0] == uint32_t(model) && SPIRVModule::wordsToString(ep.words, 2) == entryPointName) { entry = ep; }
		}
		if (entry.words.empty()) {
			errorLog = "Entry point not found: " + entryPointName;
			return false;
		}

		// Other entry points could use the variables that are about to be modified.
		m.entryPoints = { entry };
		entryPoint = &m.entryPoints[0];
		originalFunctionID = entry.words[1];
		auto& modes = m.executionModes;
		modes.erase(remove_if(modes.begin(), modes.end(), [this](auto& em) { return em.words[0] != originalFunctionID; }), modes.end());

		size_t ifaceStart;
		SPIRVModule::wordsToString(entry.words, 2, &ifaceStart);
		_interface.assign(entry.words.begin() + ifaceStart, entry.words.end());
		_entryName = entryPointName;
		return true;
	}

	/** Returns the variables in the interface of the entry point, in a stable order. */
	Words getInterfaceVariables(spv::StorageClass storage) {
		Words vars;
		for (uint32_t id : _interface) {
			const Instruction* var = m.getGlobal(id);
			if (var && var->op == spv::OpVariable && var->words[2] == uint32_t(storage)) { vars.push_back(id); }
		}
		return vars;
	}

	/**
	 * Removes builtins that the shader declares, but never uses. Compilers can declare the full gl_PerVertex
	 * block, and if an unused clip distance was rasterized, its undefined value would clip the primitive.
	 */
	void removeUnusedBuiltIns(vector<SPIRVInterfaceLeaf>& leaves) {
		unordered_map<uint32_t, unordered_set<uint32_t>> usedMembers;
		unordered_set<uint32_t> usedVariables;
		for (auto& inst : m.functions) {
			bool isChain = inst.op == spv::OpAccessChain || inst.op == spv::OpInBoundsAccessChain;
			if (isChain && inst.words.size() > 3) {
				const Instruction* index = m.getGlobal(inst.words[3]);
				if (index && index->op == spv::OpConstant) {
					usedMembers[inst.words[2]].insert(index->words[2]);
					continue;
				}
			}
			usedVariables.insert(inst.words.begin(), inst.words.end());
		}
		leaves.erase(remove_if(leaves.begin(), leaves.end(), [&](auto& l) {
			if ( !l.isBuiltIn() || l.isCaptured || usedVariables.count(l.variable) ) { return false; }
			auto it = usedMembers.find(l.variable);
			if (it == usedMembers.end()) { return true; }

			// Only consider the block member. Elements of an array can be initialized in ways that are harder to detect.
			const Instruction* type = m.getGlobal(m.getGlobal(m.getGlobal(l.variable)->words[0])->words[2]);
			return type->op == spv::OpTypeStruct && !it->second.count(l.path[0]);
		}), leaves.end());
	}

	/** Converts everything in the storage class to private variables. */
	void makePrivate(spv::StorageClass storage) {
		unordered_set<uint32_t> ids;
		for (auto& g : m.globals) {
			if (g.op == spv::OpTypePointer && g.words[1] == uint32_t(storage)) { g.words[1] = spv::StorageClassPrivate; }
			if (g.op == spv::OpVariable && g.words[2] == uint32_t(storage)) {
				g.words[2] = spv::StorageClassPrivate;
				ids.insert(g.words[1]);
				_privateVariables.push_back(g.words[1]);

				// Include the interface block types
				uint32_t typeID = m.getGlobal(g.words[0])->words[2];
				const Instruction* type = m.getGlobal(typeID);
				if (type->op == spv::OpTypeArray) {
					typeID = type->words[1];
					type = m.getGlobal(typeID);
				}
				if (type->op == spv::OpTypeStruct && getDecoration(m, typeID, -1, spv::DecorationBlock)) { ids.insert(typeID); }
			}
		}
		auto& ann = m.annotations;
		ann.erase(remove_if(ann.begin(), ann.end(), [&ids](auto& a) {
			if ( !ids.count(a.words[0]) ) { return false; }
			switch (a.op) {
				case spv::OpDecorate:				return isInterfaceDecoration(spv::Decoration(a.words[1]));
				case spv::OpMemberDecorate:			return isInterfaceDecoration(spv::Decoration(a.words[2]));
				case spv::OpDecorateString:
				case spv::OpMemberDecorateString:	return true;
				default:							return false;
			}
		}), ann.end());
	}

	/** Redirects the entry point to another function. */
	void setEntryPoint(spv::ExecutionModel model, uint32_t functionID, const Words& newVariables) {
		entryPoint->words[0] = model;
		entryPoint->words[1] = functionID;
		for (auto& em : m.executionModes) { em.words[0] = functionID; }

		// Before SPIR-V 1.4, the interface only contains input and output variables. Afterwards, it contains all of them.
		bool needsAll = m.version() >= 0x00010400;
		Words iface = _interface;
		iface.insert(iface.end(), newVariables.begin(), newVariables.end());
		if (needsAll) { iface.insert(iface.end(), _privateVariables.begin(), _privateVariables.end()); }

		entryPoint->words.resize(2);
		Words name = SPIRVModule::stringWords(_entryName);
		entryPoint->words.insert(entryPoint->words.end(), name.begin(), name.end());
		unordered_set<uint32_t> added;
		for (uint32_t id : iface) {
			if ( !added.insert(id).second ) { continue; }
			const Instruction* var = m.getGlobal(id);
			bool isInOut = var && var->op == spv::OpVariable && (var->words[2] == spv::StorageClassInput || var->words[2] == spv::StorageClassOutput);
			if (needsAll || isInOut) { entryPoint->words.push_back(id); }
		}
	}

	uint32_t addBuiltInInput(spv::BuiltIn builtIn, uint32_t type) {
		uint32_t var = m.addVariable(spv::StorageClassInput, type);
		m.decorate(var, spv::DecorationBuiltIn, { uint32_t(builtIn) });
		return var;
	}

protected:
	static bool isInterfaceDecoration(spv::Decoration decoration) {
		switch (decoration) {
			case spv::DecorationBlock:
			case spv::DecorationBuiltIn:
			case spv::DecorationNoPerspective:
			case spv::DecorationFlat:
			case spv::DecorationPatch:
			case spv::DecorationCentroid:
			case spv::DecorationSample:
			case spv::DecorationInvariant:
			case spv::DecorationStream:
			case spv::DecorationLocation:
			case spv::DecorationComponent:
			case spv::DecorationIndex:
			case spv::DecorationOffset:
			case spv::DecorationXfbBuffer:
			case spv::DecorationXfbStride:
				return true;
			default:
				return false;
		}
	}

	Words _interface;
	Words _privateVariables;
	string _entryName;
};


#pragma mark Vertex shaders

bool getVertexLayout(const Words& spirv, const string& entryPoint, SPIRVVertexLayout& layout, string& errorLog) {
	layout = {};
	ShaderLowering sl;
	bool isOK = sl.parse(spirv, spv::ExecutionModelVertex, entryPoint);
	if (isOK) {
		InterfaceFlattener flattener(sl.m);
		for (uint32_t var : sl.getInterfaceVariables(spv::StorageClassOutput)) {
			isOK = isOK && flattener.addVariable(var, false, layout.leaves, layout.xfbStrides, sl.errorLog);
		}
		if (isOK) { sl.removeUnusedBuiltIns(layout.leaves); }
	}
	assignWords(layout);
	errorLog += sl.errorLog;
	return isOK;
}

bool lowerVertexShader(const Words& spirv, const string& entryPoint, const SPIRVVertexLayout& layout, Words& outSPIRV, string& errorLog) {
	ShaderLowering sl;
	if ( !sl.parse(spirv, spv::ExecutionModelVertex, entryPoint) ) {
		errorLog += sl.errorLog;
		return false;
	}
	SPIRVModule& m = sl.m;
	sl.makePrivate(spv::StorageClassOutput);
	auto& modes = m.executionModes;
	modes.erase(remove_if(modes.begin(), modes.end(), [](auto& em) { return em.words[1] == spv::ExecutionModeXfb; }), modes.end());

	WordBuffers buffers;
	uint32_t params = buffers.add(m, kSPIRVGeometryBindingParams, true);
	uint32_t vertices = buffers.add(m, kSPIRVGeometryBindingVertices, false);

	// When SPIRV-Cross converts a vertex shader to a kernel, it declares its own GlobalInvocationId,
	// and would clash with one declared here, so derive it from the threadgroup instead.
	uint32_t uvec3 = m.vectorType(m.uintType(), 3);
	uint32_t workgroupID = sl.addBuiltInInput(spv::BuiltInWorkgroupId, uvec3);
	uint32_t localIndex = sl.addBuiltInInput(spv::BuiltInLocalInvocationIndex, m.uintType());
	Words newVars = buffers.ids;
	newVars.push_back(workgroupID);
	newVars.push_back(localIndex);

	uint32_t funcID;
	{
		SPIRVFunctionBuilder f(m);
		funcID = f.functionID;
		uint32_t wgID = f.load(uvec3, workgroupID);
		uint32_t vertex = f.add(f.mul(f.expr(spv::OpCompositeExtract, m.uintType(), { wgID, 0 }), MVK_LOAD_PARAM(f, params, vertexThreadgroupSize)), f.loadUInt(localIndex));
		uint32_t instance = f.expr(spv::OpCompositeExtract, m.uintType(), { wgID, 1 });
		uint32_t vertexCount = MVK_LOAD_PARAM(f, params, vertexCount);
		uint32_t instanceCount = MVK_LOAD_PARAM(f, params, instanceCount);

		// An indirect dispatch can include more threads than there are vertices.
		f.beginIf(f.expr(spv::OpLogicalAnd, m.boolType(), { f.cmp(spv::OpULessThan, vertex, vertexCount),
															f.cmp(spv::OpULessThan, instance, instanceCount) }));
		f.call(sl.originalFunctionID);
		uint32_t base = f.mulImm(f.add(f.mul(instance, vertexCount), vertex), layout.vertexWords);
		for (auto& leaf : layout.leaves) {
			uint32_t val = f.load(LeafAccess::type(m, leaf), LeafAccess::pointer(f, spv::StorageClassPrivate, leaf));
			LeafAccess::storeToBuffer(f, leaf, val, vertices, base);
		}
		f.endIf();
	}
	sl.setEntryPoint(spv::ExecutionModelVertex, funcID, newVars);
	outSPIRV = m.serialize();
	return true;
}


#pragma mark Geometry shaders

bool lowerGeometryShader(const Words& spirv, const string& entryPoint, const SPIRVVertexLayout& vertexLayout,
						 SPIRVGeometryLayout& layout, Words& outSPIRV, string& errorLog) {
	layout = {};
	ShaderLowering sl;
	if ( !sl.parse(spirv, spv::ExecutionModelGeometry, entryPoint) ) {
		errorLog += sl.errorLog;
		return false;
	}
	SPIRVModule& m = sl.m;

	// Extract the geometry configuration, and replace it with a compute configuration.
	auto& modes = m.executionModes;
	modes.erase(remove_if(modes.begin(), modes.end(), [&layout](auto& em) {
		switch (em.words[1]) {
			case spv::ExecutionModeInputPoints:				layout.inputVertexCount = 1; return true;
			case spv::ExecutionModeInputLines:				layout.inputVertexCount = 2; return true;
			case spv::ExecutionModeInputLinesAdjacency:		layout.inputVertexCount = 4; return true;
			case spv::ExecutionModeTriangles:				layout.inputVertexCount = 3; return true;
			case spv::ExecutionModeInputTrianglesAdjacency:	layout.inputVertexCount = 6; return true;
			case spv::ExecutionModeOutputPoints:			layout.outputVertexCount = 1; return true;
			case spv::ExecutionModeOutputLineStrip:			layout.outputVertexCount = 2; return true;
			case spv::ExecutionModeOutputTriangleStrip:		layout.outputVertexCount = 3; return true;
			case spv::ExecutionModeOutputVertices:			layout.maxVertices = em.words[2]; return true;
			case spv::ExecutionModeInvocations:				layout.invocations = max(em.words[2], 1u); return true;
			case spv::ExecutionModeXfb:						return true;
			default:										return false;
		}
	}), modes.end());
	if ( !layout.inputVertexCount || !layout.outputVertexCount ) {
		errorLog += "Geometry shader does not declare its primitive types.";
		return false;
	}
	layout.maxPrimitives = max(int32_t(layout.maxVertices) - int32_t(layout.outputVertexCount) + 1, 1);
	modes.push_back({ spv::OpExecutionMode, { sl.originalFunctionID, spv::ExecutionModeLocalSize, 1, 1, 1 } });

	auto& caps = m.capabilities;
	caps.erase(remove_if(caps.begin(), caps.end(), [](auto& c) {
		switch (c.words[0]) {
			case spv::CapabilityGeometry:
			case spv::CapabilityGeometryPointSize:
			case spv::CapabilityGeometryStreams:
			case spv::CapabilityTransformFeedback:
			case spv::CapabilityMultiViewport:
				return true;
			default:
				return false;
		}
	}), caps.end());
	m.addCapability(spv::CapabilityShader);

	// Take the interface apart before the decorations are removed.
	InterfaceFlattener flattener(m);
	vector<SPIRVInterfaceLeaf> inputs;
	struct InputBuiltIn { uint32_t variable; uint32_t type; spv::BuiltIn builtIn; uint32_t source; };
	vector<InputBuiltIn> inputBuiltIns;
	for (uint32_t var : sl.getInterfaceVariables(spv::StorageClassInput)) {
		if (auto* builtIn = getDecoration(m, var, -1, spv::DecorationBuiltIn)) {
			uint32_t type = m.getGlobal(m.getGlobal(var)->words[0])->words[2];
			if (m.getGlobal(type)->op != spv::OpTypeArray) {
				inputBuiltIns.push_back({ var, type, spv::BuiltIn(*builtIn), 0 });
				continue;
			}
		}
		if ( !flattener.addVariable(var, true, inputs, nullptr, sl.errorLog) ) {
			errorLog += sl.errorLog;
			return false;
		}
	}
	for (uint32_t var : sl.getInterfaceVariables(spv::StorageClassOutput)) {
		if ( !flattener.addVariable(var, false, layout.leaves, layout.xfbStrides, sl.errorLog) ) {
			errorLog += sl.errorLog;
			return false;
		}
	}
	sl.removeUnusedBuiltIns(layout.leaves);
	assignWords(layout);

	// Determine which streams are used. Multiple streams are only permitted when outputting points.
	unordered_map<uint32_t, uint32_t> streams;		// The stream number by ID of the stream operand
	for (auto& inst : m.functions) {
		if (inst.op == spv::OpEmitStreamVertex || inst.op == spv::OpEndStreamPrimitive) {
			const Instruction* c = m.getGlobal(inst.words[0]);
			uint32_t stream = c->op == spv::OpConstantNull ? 0 : c->words[2];
			if (stream >= 4) {
				errorLog += "Geometry shader stream is out of range.";
				return false;
			}
			streams[inst.words[0]] = stream;
			layout.streamCount = max(layout.streamCount, stream + 1);
		}
	}

	sl.makePrivate(spv::StorageClassInput);
	sl.makePrivate(spv::StorageClassOutput);

	WordBuffers buffers;
	uint32_t params = buffers.add(m, kSPIRVGeometryBindingParams, true);
	uint32_t vertices = buffers.add(m, kSPIRVGeometryBindingVertices, true);
	uint32_t output = buffers.add(m, kSPIRVGeometryBindingOutput, false);
	uint32_t indices = buffers.add(m, kSPIRVGeometryBindingIndices, true);
	Words newVars = buffers.ids;
	auto addPrivate = [&]() {
		uint32_t var = m.addVariable(spv::StorageClassPrivate, m.uintType());
		newVars.push_back(var);
		return var;
	};
	uint32_t recordVar = addPrivate();
	uint32_t vertexCountVar = addPrivate();
	Words stripLengthVars, primCountVars;
	for (uint32_t s = 0; s < layout.streamCount; s++) {
		stripLengthVars.push_back(addPrivate());
		primCountVars.push_back(addPrivate());
	}

	// Generate a function for each stream to emit a vertex, and another to end a primitive.
	Words emitFuncs, endFuncs;
	for (uint32_t s = 0; s < layout.streamCount; s++) {
		SPIRVFunctionBuilder f(m);
		emitFuncs.push_back(f.functionID);
		uint32_t vertex = f.loadUInt(vertexCountVar);
		f.beginIf(f.cmp(spv::OpULessThan, vertex, m.uintConst(layout.maxVertices)));
		uint32_t record = f.loadUInt(recordVar);
		uint32_t base = f.addImm(f.add(record, f.mulImm(vertex, layout.vertexWords)), layout.verticesWord());
		for (auto& leaf : layout.leaves) {
			if (leaf.stream != s) { continue; }
			uint32_t val = f.load(LeafAccess::type(m, leaf), LeafAccess::pointer(f, spv::StorageClassPrivate, leaf));
			LeafAccess::storeToBuffer(f, leaf, val, output, base);
		}
		f.store(vertexCountVar, f.addImm(vertex, 1));
		uint32_t stripLength = f.addImm(f.loadUInt(stripLengthVars[s]), 1);
		f.store(stripLengthVars[s], stripLength);

		// Once the strip is long enough, every vertex completes another primitive.
		uint32_t vpp = layout.outputVertexCount;
		f.beginIf(f.cmp(spv::OpUGreaterThanEqual, stripLength, m.uintConst(vpp)));
		uint32_t primitive = f.uexpr(spv::OpISub, vertex, m.uintConst(vpp - 1));
		primitive = f.uexpr(spv::OpShiftLeftLogical, primitive, m.uintConst(1));
		if (vpp == 3) {
			primitive = f.uexpr(spv::OpBitwiseOr, primitive, f.uexpr(spv::OpBitwiseAnd, f.uexpr(spv::OpISub, stripLength, m.uintConst(vpp)), m.uintConst(1)));
		}
		uint32_t primCount = f.loadUInt(primCountVars[s]);
		WordBuffers::store(f, output, f.addImm(f.add(record, primCount), layout.primitivesWord() + s * layout.maxPrimitives), primitive);
		f.store(primCountVars[s], f.addImm(primCount, 1));
		f.endIf();
		f.endIf();
	}
	for (uint32_t s = 0; s < layout.streamCount; s++) {
		SPIRVFunctionBuilder f(m);
		endFuncs.push_back(f.functionID);
		f.store(stripLengthVars[s], m.uintConst(0));
	}
	uint32_t voidType = m.voidType();
	for (auto& inst : m.functions) {
		switch (inst.op) {
			case spv::OpEmitVertex:			inst = { spv::OpFunctionCall, { voidType, m.newID(), emitFuncs[0] } }; break;
			case spv::OpEndPrimitive:		inst = { spv::OpFunctionCall, { voidType, m.newID(), endFuncs[0] } }; break;
			case spv::OpEmitStreamVertex:	inst = { spv::OpFunctionCall, { voidType, m.newID(), emitFuncs[streams[inst.words[0]]] } }; break;
			case spv::OpEndStreamPrimitive:	inst = { spv::OpFunctionCall, { voidType, m.newID(), endFuncs[streams[inst.words[0]]] } }; break;
			default: break;
		}
	}

	uint32_t uvec3 = m.vectorType(m.uintType(), 3);
	uint32_t gid = sl.addBuiltInInput(spv::BuiltInGlobalInvocationId, uvec3);
	newVars.push_back(gid);

	// Other builtins remain available to compute shaders.
	for (auto& ib : inputBuiltIns) {
		if (ib.builtIn != spv::BuiltInPrimitiveId && ib.builtIn != spv::BuiltInInvocationId) {
			ib.source = sl.addBuiltInInput(ib.builtIn, ib.type);
			newVars.push_back(ib.source);
		}
	}

	uint32_t funcID;
	{
		SPIRVFunctionBuilder f(m);
		funcID = f.functionID;
		uint32_t thread = f.expr(spv::OpCompositeExtract, m.uintType(), { f.load(uvec3, gid), 0 });
		f.beginIf(f.cmp(spv::OpULessThan, thread, MVK_LOAD_PARAM(f, params, invocationCount)));
		uint32_t invocations = m.uintConst(layout.invocations);
		uint32_t invocation = f.mod(thread, invocations);
		uint32_t primIdx = f.div(thread, invocations);
		uint32_t primCount = MVK_LOAD_PARAM(f, params, primitiveCount);
		uint32_t primitive = f.mod(primIdx, primCount);
		uint32_t instance = f.div(primIdx, primCount);

		for (auto& ib : inputBuiltIns) {
			uint32_t val;
			switch (ib.builtIn) {
				case spv::BuiltInPrimitiveId:	val = primitive; break;
				case spv::BuiltInInvocationId:	val = invocation; break;
				default:
					f.store(ib.variable, f.load(ib.type, ib.source));
					continue;
			}
			if (ib.type != m.uintType()) { val = f.expr(spv::OpBitcast, ib.type, { val }); }
			f.store(ib.variable, val);
		}

		// Gather the input vertices
		uint32_t usesIndices = f.cmp(spv::OpINotEqual, MVK_LOAD_PARAM(f, params, usesIndices), m.uintConst(0));
		uint32_t firstVertex = f.mul(instance, MVK_LOAD_PARAM(f, params, vertexCount));
		for (uint32_t v = 0; v < layout.inputVertexCount && !inputs.empty(); v++) {
			uint32_t corner = f.addImm(f.mulImm(primitive, layout.inputVertexCount), v);
			uint32_t vertex = WordBuffers::load(f, indices, f.select(usesIndices, corner, m.uintConst(0)));
			vertex = f.add(firstVertex, f.select(usesIndices, vertex, corner));
			uint32_t base = f.mulImm(vertex, vertexLayout.vertexWords);
			for (auto& leaf : inputs) {
				Words comps;
				bool hasMatch = false;
				for (uint32_t c = 0; c < leaf.vecSize; c++) {
					int32_t word = findVertexWord(vertexLayout, leaf, c);
					hasMatch |= word >= 0;
					comps.push_back(LeafAccess::loadComponent(f, leaf, vertices, base, word));
				}
				// An unmatched input is undefined, but point size is a common omission that has a sensible default.
				if ( !hasMatch && leaf.builtIn == spv::BuiltInPointSize ) { comps[0] = m.addConstant(m.floatType(), 0x3F800000); }
				f.store(LeafAccess::pointer(f, spv::StorageClassPrivate, leaf, v), LeafAccess::compose(f, leaf, comps));
			}
		}

		uint32_t zero = m.uintConst(0);
		uint32_t record = f.mulImm(thread, layout.recordWords());
		f.store(recordVar, record);
		f.store(vertexCountVar, zero);
		for (uint32_t s = 0; s < layout.streamCount; s++) {
			f.store(stripLengthVars[s], zero);
			f.store(primCountVars[s], zero);
		}
		f.call(sl.originalFunctionID);
		for (uint32_t s = 0; s < layout.streamCount; s++) {
			WordBuffers::store(f, output, f.addImm(record, s), f.loadUInt(primCountVars[s]));
		}
		f.endIf();
	}
	sl.setEntryPoint(spv::ExecutionModelGLCompute, funcID, newVars);
	outSPIRV = m.serialize();
	return true;
}

void makePassThroughGeometryShader(const SPIRVVertexLayout& vertexLayout, uint32_t verticesPerPrimitive,
								   SPIRVGeometryLayout& layout, Words& outSPIRV) {
	layout = {};
	(SPIRVVertexLayout&)layout = vertexLayout;
	layout.inputVertexCount = verticesPerPrimitive;
	layout.outputVertexCount = verticesPerPrimitive;
	layout.maxVertices = verticesPerPrimitive;
	layout.maxPrimitives = 1;

	SPIRVModule m;
	m.init();
	WordBuffers buffers;
	uint32_t params = buffers.add(m, kSPIRVGeometryBindingParams, true);
	uint32_t vertices = buffers.add(m, kSPIRVGeometryBindingVertices, true);
	uint32_t output = buffers.add(m, kSPIRVGeometryBindingOutput, false);
	uint32_t indices = buffers.add(m, kSPIRVGeometryBindingIndices, true);
	uint32_t uvec3 = m.vectorType(m.uintType(), 3);
	uint32_t gid = m.addVariable(spv::StorageClassInput, uvec3);
	m.decorate(gid, spv::DecorationBuiltIn, { uint32_t(spv::BuiltInGlobalInvocationId) });

	uint32_t funcID;
	{
		SPIRVFunctionBuilder f(m);
		funcID = f.functionID;
		uint32_t thread = f.expr(spv::OpCompositeExtract, m.uintType(), { f.load(uvec3, gid), 0 });
		f.beginIf(f.cmp(spv::OpULessThan, thread, MVK_LOAD_PARAM(f, params, invocationCount)));
		uint32_t primCount = MVK_LOAD_PARAM(f, params, primitiveCount);
		uint32_t primitive = f.mod(thread, primCount);
		uint32_t instance = f.div(thread, primCount);
		uint32_t usesIndices = f.cmp(spv::OpINotEqual, MVK_LOAD_PARAM(f, params, usesIndices), m.uintConst(0));
		uint32_t firstVertex = f.mul(instance, MVK_LOAD_PARAM(f, params, vertexCount));
		uint32_t record = f.mulImm(thread, layout.recordWords());
		WordBuffers::store(f, output, record, m.uintConst(1));
		WordBuffers::store(f, output, f.addImm(record, layout.primitivesWord()), m.uintConst(0));
		for (uint32_t v = 0; v < verticesPerPrimitive; v++) {
			uint32_t corner = f.addImm(f.mulImm(primitive, verticesPerPrimitive), v);
			uint32_t vertex = WordBuffers::load(f, indices, f.select(usesIndices, corner, m.uintConst(0)));
			vertex = f.add(firstVertex, f.select(usesIndices, vertex, corner));
			uint32_t src = f.mulImm(vertex, layout.vertexWords);
			uint32_t dst = f.addImm(record, layout.verticesWord() + v * layout.vertexWords);
			for (uint32_t w = 0; w < layout.vertexWords; w++) {
				WordBuffers::store(f, output, f.addImm(dst, w), WordBuffers::load(f, vertices, f.addImm(src, w)));
			}
		}
		f.endIf();
	}
	m.entryPoints.push_back({ spv::OpEntryPoint, { spv::ExecutionModelGLCompute, funcID, 0x6E69616D /* main */, 0, gid } });
	m.executionModes.push_back({ spv::OpExecutionMode, { funcID, spv::ExecutionModeLocalSize, 1, 1, 1 } });
	outSPIRV = m.serialize();
}


#pragma mark Rasterization shaders

void makeRasterVertexShader(const SPIRVGeometryLayout& layout, int32_t primitiveIDLocation, Words& outSPIRV) {
	SPIRVModule m;
	m.init();
	WordBuffers buffers;
	uint32_t records = buffers.add(m, kSPIRVGeometryBindingOutput, true);
	uint32_t vertexIndex = m.addVariable(spv::StorageClassInput, m.intType());
	m.decorate(vertexIndex, spv::DecorationBuiltIn, { uint32_t(spv::BuiltInVertexIndex) });
	Words iface = { vertexIndex };

	// Declare an output for each interface variable that can be rasterized.
	vector<SPIRVInterfaceLeaf> leaves;
	uint32_t clipDistanceVar = 0;
	uint32_t positionVar = 0;
	for (auto leaf : layout.leaves) {
		if (leaf.stream != 0) { continue; }
		leaf.path.clear();
		switch (leaf.builtIn) {
			case spv::BuiltInMax:
			case spv::BuiltInPosition:
				break;
			case spv::BuiltInPointSize:
				if (layout.outputVertexCount != 1) { continue; }
				break;
			case spv::BuiltInLayer:
				m.addCapability(spv::CapabilityShaderLayer);
				break;
			case spv::BuiltInViewportIndex:
				m.addCapability(spv::CapabilityShaderViewportIndex);
				break;
			case spv::BuiltInClipDistance:
				if ( !clipDistanceVar ) {
					uint32_t count = uint32_t(count_if(layout.leaves.begin(), layout.leaves.end(), [](auto& l) {
						return l.builtIn == spv::BuiltInClipDistance && l.stream == 0;
					}));
					m.addCapability(spv::CapabilityClipDistance);
					clipDistanceVar = m.addVariable(spv::StorageClassOutput, m.addType(spv::OpTypeArray, { m.floatType(), m.uintConst(count) }));
					m.decorate(clipDistanceVar, spv::DecorationBuiltIn, { uint32_t(spv::BuiltInClipDistance) });
					iface.push_back(clipDistanceVar);
				}
				leaf.variable = clipDistanceVar;
				leaf.path = { leaf.arrayIndex };
				leaves.push_back(leaf);
				continue;
			case spv::BuiltInPrimitiveId:
				if (primitiveIDLocation < 0) { continue; }
				leaf.builtIn = spv::BuiltInMax;
				leaf.location = primitiveIDLocation;
				leaf.component = 0;
				leaf.isFlat = true;
				break;
			default:
				continue;
		}
		if (leaf.width == 16) {
			m.addCapability(spv::CapabilityStorageInputOutput16);
			m.addExtension("SPV_KHR_16bit_storage");
			m.addCapability(leaf.type == kSPIRVInterfaceTypeFloat ? spv::CapabilityFloat16 : spv::CapabilityInt16);
		} else if (leaf.width == 64) {
			m.addCapability(spv::CapabilityInt64);
		}
		leaf.variable = m.addVariable(spv::StorageClassOutput, LeafAccess::type(m, leaf));
		iface.push_back(leaf.variable);
		if (leaf.isBuiltIn()) {
			m.decorate(leaf.variable, spv::DecorationBuiltIn, { uint32_t(leaf.builtIn) });
			if (leaf.builtIn == spv::BuiltInPosition) { positionVar = leaf.variable; }
		} else {
			m.decorate(leaf.variable, spv::DecorationLocation, { leaf.location });
			if (leaf.component) { m.decorate(leaf.variable, spv::DecorationComponent, { leaf.component }); }
			if (leaf.isFlat || leaf.type != kSPIRVInterfaceTypeFloat) { m.decorate(leaf.variable, spv::DecorationFlat); }
		}
		leaves.push_back(leaf);
	}

	// If the geometry shader does not write a position, nothing can be rasterized, but Metal still requires one.
	uint32_t vec4 = m.vectorType(m.floatType(), 4);
	if ( !positionVar ) {
		positionVar = m.addVariable(spv::StorageClassOutput, vec4);
		m.decorate(positionVar, spv::DecorationBuiltIn, { uint32_t(spv::BuiltInPosition) });
		iface.push_back(positionVar);
	}

	uint32_t funcID;
	{
		SPIRVFunctionBuilder f(m);
		funcID = f.functionID;

		// Start by assuming the primitive was not emitted. All vertices are at the same place, outside the
		// clip volume, so that it will be culled, regardless of whether it is a point, line, or triangle.
		uint32_t outside = m.addConstant(m.floatType(), 0xC1800000);	// -16.0
		uint32_t one = m.addConstant(m.floatType(), 0x3F800000);
		f.store(positionVar, f.expr(spv::OpCompositeConstruct, vec4, { outside, outside, outside, one }));
		for (auto& leaf : leaves) {
			if (leaf.builtIn == spv::BuiltInPosition) { continue; }
			uint32_t val = leaf.builtIn == spv::BuiltInPointSize ? one : m.addConstantNull(LeafAccess::type(m, leaf));
			f.store(LeafAccess::pointer(f, spv::StorageClassOutput, leaf), val);
		}

		uint32_t vpp = layout.outputVertexCount;
		uint32_t vertex = f.expr(spv::OpBitcast, m.uintType(), { f.load(m.intType(), vertexIndex) });
		uint32_t corner = f.mod(vertex, m.uintConst(vpp));
		uint32_t primIdx = f.div(vertex, m.uintConst(vpp));
		uint32_t primitive = f.mod(primIdx, m.uintConst(layout.maxPrimitives));
		uint32_t record = f.mulImm(f.div(primIdx, m.uintConst(layout.maxPrimitives)), layout.recordWords());
		f.beginIf(f.cmp(spv::OpULessThan, primitive, WordBuffers::load(f, records, record)));
		uint32_t primWord = WordBuffers::load(f, records, f.addImm(f.add(record, primitive), layout.primitivesWord()));
		if (vpp == 3) {
			// Swap the last two vertices of odd primitives, to keep the winding of the strip consistent.
			uint32_t isOdd = f.cmp(spv::OpINotEqual, f.uexpr(spv::OpBitwiseAnd, primWord, m.uintConst(1)), m.uintConst(0));
			uint32_t isSwapped = f.expr(spv::OpLogicalAnd, m.boolType(), { isOdd, f.cmp(spv::OpINotEqual, corner, m.uintConst(0)) });
			corner = f.select(isSwapped, f.uexpr(spv::OpISub, m.uintConst(3), corner), corner);
		}
		uint32_t vertexNum = f.add(f.uexpr(spv::OpShiftRightLogical, primWord, m.uintConst(1)), corner);
		uint32_t base = f.addImm(f.add(record, f.mulImm(vertexNum, layout.vertexWords)), layout.verticesWord());
		for (auto& leaf : leaves) {
			f.store(LeafAccess::pointer(f, spv::StorageClassOutput, leaf), LeafAccess::loadFromBuffer(f, leaf, records, base));
		}
		f.endIf();
	}
	Words entry = { spv::ExecutionModelVertex, funcID, 0x6E69616D /* main */, 0 };
	entry.insert(entry.end(), iface.begin(), iface.end());
	m.entryPoints.push_back({ spv::OpEntryPoint, entry });
	outSPIRV = m.serialize();
}

int32_t lowerFragmentPrimitiveID(const Words& spirv, const string& entryPoint, const SPIRVGeometryLayout& layout, Words& outSPIRV) {
	ShaderLowering sl;
	if ( !sl.parse(spirv, spv::ExecutionModelFragment, entryPoint) ) { return -1; }
	SPIRVModule& m = sl.m;

	uint32_t primIDVar = 0;
	uint32_t location = 0;
	vector<SPIRVInterfaceLeaf> leaves = layout.leaves;
	InterfaceFlattener flattener(m);
	for (uint32_t var : sl.getInterfaceVariables(spv::StorageClassInput)) {
		auto* builtIn = getDecoration(m, var, -1, spv::DecorationBuiltIn);
		if (builtIn && *builtIn == spv::BuiltInPrimitiveId) {
			primIDVar = var;
		} else if ( !builtIn ) {
			if ( !flattener.addVariable(var, false, leaves, nullptr, sl.errorLog) ) { return -1; }
		}
	}
	if ( !primIDVar ) { return -1; }
	for (auto& leaf : leaves) {
		if ( !leaf.isBuiltIn() ) { location = max(location, leaf.location + (leaf.width == 64 && leaf.vecSize > 2 ? 2 : 1)); }
	}
	for (auto& a : m.annotations) {
		if (a.op == spv::OpDecorate && a.words[0] == primIDVar && a.words[1] == spv::DecorationBuiltIn) {
			a.words = { primIDVar, spv::DecorationLocation, location };
		}
	}
	if ( !getDecoration(m, primIDVar, -1, spv::DecorationFlat) ) { m.decorate(primIDVar, spv::DecorationFlat); }
	outSPIRV = m.serialize();
	return location;
}


#pragma mark -
#pragma mark Fragment outputs

/** An output that must be changed to match its color attachment. */
struct MismatchedOutput {
	uint32_t variable;
	uint32_t valueType;
	uint32_t newValueType;
	uint32_t newVariable;
};

static vector<MismatchedOutput> findMismatchedOutputs(ShaderLowering& sl, const vector<SPIRVInterfaceType>& attachmentTypes) {
	SPIRVModule& m = sl.m;
	vector<MismatchedOutput> outputs;
	for (uint32_t var : sl.getInterfaceVariables(spv::StorageClassOutput)) {
		auto* location = getDecoration(m, var, -1, spv::DecorationLocation);
		if ( !location || *location >= attachmentTypes.size() ) { continue; }
		SPIRVInterfaceType newType = attachmentTypes[*location];

		uint32_t valueType = m.getGlobal(m.getGlobal(var)->words[0])->words[2];
		const Instruction* type = m.getGlobal(valueType);
		uint32_t vecSize = 1;
		if (type->op == spv::OpTypeVector) {
			vecSize = type->words[2];
			type = m.getGlobal(type->words[1]);
		}
		SPIRVInterfaceType oldType;
		switch (type->op) {
			case spv::OpTypeFloat:	oldType = kSPIRVInterfaceTypeFloat; break;
			case spv::OpTypeInt:	oldType = type->words[2] ? kSPIRVInterfaceTypeInt : kSPIRVInterfaceTypeUInt; break;
			default:				continue;
		}
		if (oldType == newType || newType == kSPIRVInterfaceTypeAny) { continue; }

		uint32_t width = type->words[1];
		outputs.push_back({ var, valueType, m.vectorType(m.scalarType(newType, width), vecSize), 0 });
	}
	return outputs;
}

bool matchFragmentOutputTypes(const Words& spirv, const string& entryPoint,
							  const vector<SPIRVInterfaceType>& attachmentTypes, Words& outSPIRV) {
	// Most shaders match, and this is checked for every pipeline, so look at the declarations before parsing everything.
	{
		size_t end = 5;
		while (end < spirv.size() && (spirv[end] & spv::OpCodeMask) != spv::OpFunction) {
			uint32_t len = spirv[end] >> spv::WordCountShift;
			if (len == 0) { return false; }
			end += len;
		}
		if (end >= spirv.size()) { return false; }
		ShaderLowering decls;
		if ( !decls.parse(Words(spirv.begin(), spirv.begin() + end), spv::ExecutionModelFragment, entryPoint) ) { return false; }
		if (findMismatchedOutputs(decls, attachmentTypes).empty()) { return false; }
	}

	ShaderLowering sl;
	if ( !sl.parse(spirv, spv::ExecutionModelFragment, entryPoint) ) { return false; }
	SPIRVModule& m = sl.m;
	vector<MismatchedOutput> outputs = findMismatchedOutputs(sl, attachmentTypes);

	// The shader now writes to a private variable, and the new output variable takes over the interface decorations.
	unordered_set<uint32_t> privatePointers;
	for (auto& out : outputs) {
		out.newVariable = m.addVariable(spv::StorageClassOutput, out.newValueType);
		uint32_t privateType = m.addPointerType(spv::StorageClassPrivate, out.valueType);
		for (auto& g : m.globals) {
			if (g.op == spv::OpVariable && g.words[1] == out.variable) {
				g.words[0] = privateType;
				g.words[2] = spv::StorageClassPrivate;
			}
		}
		for (auto& a : m.annotations) {
			if (a.op == spv::OpDecorate && a.words[0] == out.variable) {
				switch (a.words[1]) {
					case spv::DecorationLocation:
					case spv::DecorationComponent:
					case spv::DecorationIndex:
						a.words[0] = out.newVariable;
						break;
					default:
						break;
				}
			}
		}
		auto& iface = sl.entryPoint->words;
		size_t ifaceStart;
		SPIRVModule::wordsToString(iface, 2, &ifaceStart);
		replace(iface.begin() + ifaceStart, iface.end(), out.variable, out.newVariable);
		if (m.version() >= 0x00010400) { iface.push_back(out.variable); }
		privatePointers.insert(out.variable);
	}

	// A variable must be declared after its type, but the new types were added after the existing variables.
	vector<Instruction> moved;
	auto& globals = m.globals;
	for (auto it = globals.begin(); it != globals.end(); ) {
		if (it->op == spv::OpVariable && privatePointers.count(it->words[1])) {
			moved.push_back(*it);
			it = globals.erase(it);
		} else {
			it++;
		}
	}
	globals.insert(globals.end(), moved.begin(), moved.end());
	m.indexGlobals();

	vector<Instruction> code;
	code.reserve(m.functions.size());
	bool isEntryPoint = false;
	for (auto& inst : m.functions) {
		if (inst.op == spv::OpFunction) { isEntryPoint = inst.words[1] == sl.originalFunctionID; }

		// Pointers to part of the output now point to private memory.
		bool isPointer = inst.op == spv::OpAccessChain || inst.op == spv::OpInBoundsAccessChain || inst.op == spv::OpCopyObject;
		if (isPointer && privatePointers.count(inst.words[2])) {
			inst.words[0] = m.addPointerType(spv::StorageClassPrivate, m.getGlobal(inst.words[0])->words[2]);
			privatePointers.insert(inst.words[1]);
		}

		if (isEntryPoint && inst.op == spv::OpReturn) {
			for (auto& out : outputs) {
				uint32_t value = m.newID();
				uint32_t newValue = m.newID();
				code.push_back({ spv::OpLoad, { out.valueType, value, out.variable } });
				code.push_back({ spv::OpBitcast, { out.newValueType, newValue, value } });
				code.push_back({ spv::OpStore, { out.newVariable, newValue } });
			}
		}
		code.push_back(std::move(inst));
	}
	m.functions = std::move(code);
	outSPIRV = m.serialize();
	return true;
}


#pragma mark -
#pragma mark Texel offsets

/** Returns the index of the optional image operands mask within the words that follow the opcode, or zero if there are none. */
static uint32_t getImageOperandsIndex(uint32_t op) {
	switch (op) {
		case spv::OpImageSampleImplicitLod:
		case spv::OpImageSampleExplicitLod:
		case spv::OpImageSampleProjImplicitLod:
		case spv::OpImageSampleProjExplicitLod:
		case spv::OpImageSparseSampleImplicitLod:
		case spv::OpImageSparseSampleExplicitLod:
			return 4;
		case spv::OpImageSampleDrefImplicitLod:
		case spv::OpImageSampleDrefExplicitLod:
		case spv::OpImageSampleProjDrefImplicitLod:
		case spv::OpImageSampleProjDrefExplicitLod:
		case spv::OpImageGather:
		case spv::OpImageDrefGather:
		case spv::OpImageSparseSampleDrefImplicitLod:
		case spv::OpImageSparseSampleDrefExplicitLod:
		case spv::OpImageSparseGather:
		case spv::OpImageSparseDrefGather:
			return 5;
		default:
			return 0;
	}
}

static constexpr uint32_t kTexelOffsetOperands = (uint32_t(spv::ImageOperandsConstOffsetMask) |
												  uint32_t(spv::ImageOperandsOffsetMask) |
												  uint32_t(spv::ImageOperandsConstOffsetsMask));

/** Returns the signed equivalent of a type made of unsigned integers, or zero if the type is anything else. */
static uint32_t getSignedType(SPIRVModule& m, uint32_t type) {
	auto* g = m.getGlobal(type);
	if ( !g ) { return 0; }
	Instruction inst = *g;		// Copy, because adding types can move the original
	if (inst.op == spv::OpTypeInt) { return inst.words[2] ? 0 : m.intType(inst.words[1]); }
	if (inst.op != spv::OpTypeVector && inst.op != spv::OpTypeArray) { return 0; }
	uint32_t elemType = getSignedType(m, inst.words[1]);
	return elemType ? m.addType(inst.op, { elemType, inst.words[2] }) : 0;
}

/** Returns the signed equivalent of an unsigned constant, or zero if it is not an unsigned constant with a known value. */
static uint32_t getSignedConstant(SPIRVModule& m, uint32_t id) {
	auto* g = m.getGlobal(id);
	if ( !g || (g->op != spv::OpConstant && g->op != spv::OpConstantNull && g->op != spv::OpConstantComposite) ) { return 0; }
	Instruction inst = *g;
	uint32_t type = getSignedType(m, inst.words[0]);
	if ( !type ) { return 0; }
	if (inst.op == spv::OpConstantNull) { return m.addConstantNull(type); }
	if (inst.op == spv::OpConstant) { return inst.words.size() == 3 ? m.addConstant(type, inst.words[2]) : 0; }
	Words elems;
	for (size_t i = 2; i < inst.words.size(); i++) {
		uint32_t elem = getSignedConstant(m, inst.words[i]);
		if ( !elem ) { return 0; }
		elems.push_back(elem);
	}
	return m.addConstantComposite(type, elems);
}

void makeTexelOffsetsSigned(vector<uint32_t>& spirv) {
	// Few shaders use texel offsets, so check for them before parsing the module.
	bool hasOffsets = false;
	for (size_t i = 5; i < spirv.size() && !hasOffsets; ) {
		uint32_t len = spirv[i] >> spv::WordCountShift;
		if (len == 0) { return; }
		uint32_t opsIdx = getImageOperandsIndex(spirv[i] & spv::OpCodeMask);
		if (opsIdx && opsIdx + 1 < len && i + len <= spirv.size()) { hasOffsets = spirv[i + 1 + opsIdx] & kTexelOffsetOperands; }
		i += len;
	}
	if ( !hasOffsets ) { return; }

	SPIRVModule m;
	if ( !m.parse(spirv) ) { return; }

	bool wasChanged = false;
	unordered_map<uint32_t, uint32_t> resultTypes;
	vector<Instruction> code;
	code.reserve(m.functions.size());
	for (auto& inst : m.functions) {
		uint32_t opsIdx = getImageOperandsIndex(inst.op);
		if (opsIdx && opsIdx < inst.words.size() && (inst.words[opsIdx] & kTexelOffsetOperands)) {
			// The operands follow the mask in the order of their mask bits. Those before the offset are Bias, Lod and Grad.
			uint32_t mask = inst.words[opsIdx];
			uint32_t offIdx = opsIdx + 1;
			if (mask & spv::ImageOperandsBiasMask) { offIdx += 1; }
			if (mask & spv::ImageOperandsLodMask) { offIdx += 1; }
			if (mask & spv::ImageOperandsGradMask) { offIdx += 2; }
			if (offIdx < inst.words.size()) {
				uint32_t offset = inst.words[offIdx];
				uint32_t signedOffset = getSignedConstant(m, offset);
				if ( !signedOffset && !(mask & spv::ImageOperandsConstOffsetsMask) ) {
					auto* g = m.getGlobal(offset);
					auto it = resultTypes.find(offset);
					uint32_t type = g ? g->words[0] : (it != resultTypes.end() ? it->second : 0);
					uint32_t signedType = getSignedType(m, type);
					if (signedType) {
						signedOffset = m.newID();
						code.push_back({ spv::OpBitcast, { signedType, signedOffset, offset } });
					}
				}
				if (signedOffset) {
					inst.words[offIdx] = signedOffset;
					wasChanged = true;
				}
			}
		}
		// Only instructions with a result start with a type.
		if (inst.words.size() >= 2) {
			auto* type = m.getGlobal(inst.words[0]);
			if (type && (type->op == spv::OpTypeInt || type->op == spv::OpTypeVector)) { resultTypes[inst.words[1]] = inst.words[0]; }
		}
		code.push_back(std::move(inst));
	}
	if (wasChanged) {
		m.functions = std::move(code);
		spirv = m.serialize();
	}
}

}

#endif	// MVK_USE_EXTENDED_FEATURES
