#include "../../src/iridium/air.cpp"
#include <llvm-c/BitWriter.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

void append(std::vector<uint8_t>& out, const void* data, size_t size) {
	auto bytes = static_cast<const uint8_t*>(data);
	out.insert(out.end(), bytes, bytes + size);
}

template<typename T>
void appendInteger(std::vector<uint8_t>& out, T value) {
	append(out, &value, sizeof(value));
}

void appendTag(std::vector<uint8_t>& out, const char* name, const std::vector<uint8_t>& payload) {
	append(out, name, 4);
	appendInteger<uint16_t>(out, static_cast<uint16_t>(payload.size()));
	append(out, payload.data(), payload.size());
}

std::vector<uint8_t> makeLibrary(const std::vector<uint8_t>& bitcode, const char* kernelName) {
	std::vector<uint8_t> list;
	appendInteger<uint32_t>(list, 1);
	std::vector<uint8_t> group, payload;
	payload.assign(kernelName, kernelName + std::strlen(kernelName) + 1);
	appendTag(group, "NAME", payload);
	appendTag(group, "TYPE", { 2 });
	payload.clear();
	appendInteger<uint64_t>(payload, bitcode.size());
	appendTag(group, "MDSZ", payload);
	appendTag(group, "OFFT", std::vector<uint8_t>(24, 0));
	append(group, "ENDT", 4);
	appendInteger<uint32_t>(list, static_cast<uint32_t>(group.size() + 4));
	append(list, group.data(), group.size());

	constexpr uint64_t headerSize = 88;
	uint64_t bitcodeOffset = headerSize + list.size();
	std::vector<uint8_t> library;
	append(library, "MTLB", 4);
	appendInteger<uint16_t>(library, 0x8001);
	appendInteger<uint16_t>(library, 1);
	appendInteger<uint16_t>(library, 2);
	appendInteger<uint8_t>(library, 0);
	appendInteger<uint8_t>(library, 0x81);
	appendInteger<uint16_t>(library, 10);
	appendInteger<uint16_t>(library, 15);
	for (uint64_t field: { bitcodeOffset + bitcode.size(), headerSize, uint64_t(list.size()), bitcodeOffset, uint64_t(0), bitcodeOffset, uint64_t(0), bitcodeOffset, uint64_t(bitcode.size()) }) {
		appendInteger<uint64_t>(library, field);
	}
	append(library, list.data(), list.size());
	append(library, bitcode.data(), bitcode.size());
	return library;
}

size_t countSpirvOpcode(const void* data, size_t size, uint16_t targetOpcode) {
	if (!data || size < 20 || (size % 4) != 0) {
		return 0;
	}
	const size_t wordCount = size / 4;
	std::vector<uint32_t> words(wordCount);
	std::memcpy(words.data(), data, size);
	size_t hits = 0;
	for (size_t at = 5; at < wordCount;) {
		uint32_t count = words[at] >> 16;
		uint16_t opcode = static_cast<uint16_t>(words[at] & 0xffff);
		if (count == 0 || at + count > wordCount) {
			break;
		}
		if (opcode == targetOpcode) {
			++hits;
		}
		at += count;
	}
	return hits;
}

bool validateSpirv(const char* spirvValPath, const void* data, size_t size, const char* tag) {
	std::string path = "/tmp/indium-air-memcpy-" + std::string(tag) + "-" + std::to_string(static_cast<long>(getpid())) + ".spv";
	FILE* f = std::fopen(path.c_str(), "wb");
	if (!f || std::fwrite(data, 1, size, f) != size || std::fclose(f) != 0) {
		std::remove(path.c_str());
		return false;
	}
	pid_t pid = fork();
	if (pid == 0) {
		execlp(spirvValPath, spirvValPath, "--target-env", "vulkan1.3", path.c_str(), nullptr);
		_exit(127);
	}
	int status = 0;
	bool ok = pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
	std::remove(path.c_str());
	return ok;
}

struct ModuleBuilder {
	LLVMContextRef c;
	LLVMModuleRef m;
	LLVMBuilderRef b;
	LLVMTypeRef i1, i8, i16, i32, i64, f32, v4f32, v2i32, ptrGlobal, ptrLocal, voidType, pairStruct, pairArray;
	LLVMValueRef kernel = nullptr;

	ModuleBuilder() {
		c = LLVMContextCreate();
		m = LLVMModuleCreateWithNameInContext("air-memcpy", c);
		b = LLVMCreateBuilderInContext(c);
		LLVMSetDataLayout(m, "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32");
		LLVMSetTarget(m, "air64-apple-macosx10.15.0");
		i1 = LLVMInt1TypeInContext(c);
		i8 = LLVMInt8TypeInContext(c);
		i16 = LLVMInt16TypeInContext(c);
		i32 = LLVMInt32TypeInContext(c);
		i64 = LLVMInt64TypeInContext(c);
		f32 = LLVMFloatTypeInContext(c);
		v4f32 = LLVMVectorType(f32, 4);
		v2i32 = LLVMVectorType(i32, 2);
		ptrGlobal = LLVMPointerType(i8, 1);
		ptrLocal = LLVMPointerType(i8, 0);
		voidType = LLVMVoidTypeInContext(c);
		LLVMTypeRef fields[] = { v4f32, v2i32 };
		pairStruct = LLVMStructTypeInContext(c, fields, 2, 0);
		pairArray = LLVMArrayType(pairStruct, 2);
	}

	~ModuleBuilder() {
		LLVMDisposeBuilder(b);
		LLVMDisposeModule(m);
		LLVMContextDispose(c);
	}

	LLVMMetadataRef str(const char* s) { return LLVMMDStringInContext2(c, s, std::strlen(s)); }
	LLVMMetadataRef number(int v) { return LLVMValueAsMetadata(LLVMConstInt(i32, v, 0)); }
	LLVMMetadataRef node(std::vector<LLVMMetadataRef> ops) { return LLVMMDNodeInContext2(c, ops.data(), ops.size()); }

	LLVMValueRef beginKernel(unsigned numBuffers = 1) {
		std::vector<LLVMTypeRef> params(numBuffers, ptrGlobal);
		kernel = LLVMAddFunction(m, "kernelMain", LLVMFunctionType(voidType, params.data(), numBuffers, 0));
		LLVMPositionBuilderAtEnd(b, LLVMAppendBasicBlockInContext(c, kernel, "entry"));
		return kernel;
	}

	LLVMValueRef dynamicSlot(LLVMTypeRef arrType) {
		auto alloca = LLVMBuildAlloca(b, arrType, "arr");
		auto dyn = LLVMBuildLoad2(b, i32, LLVMGetParam(kernel, 0), "dyn");
		LLVMValueRef idx[] = { LLVMConstInt(i32, 0, 0), dyn };
		return LLVMBuildGEP2(b, arrType, alloca, idx, 2, "slot");
	}

	LLVMValueRef declareMemcpy(const char* name, unsigned dstAS, unsigned srcAS) {
		LLVMTypeRef params[] = { LLVMPointerType(i8, dstAS), LLVMPointerType(i8, srcAS), i64, i1 };
		return LLVMAddFunction(m, name, LLVMFunctionType(voidType, params, 4, 0));
	}

	void emitMemcpyCall(LLVMValueRef fn, LLVMValueRef dst, LLVMValueRef src, uint64_t bytes) {
		LLVMValueRef args[] = { dst, src, LLVMConstInt(i64, bytes, 0), LLVMConstInt(i1, 0, 0) };
		LLVMBuildCall2(b, LLVMGlobalGetValueType(fn), fn, args, 4, "");
	}

	std::vector<uint8_t> finishKernelContainer(unsigned numBuffers = 1) {
		LLVMBuildRetVoid(b);
		std::vector<LLVMMetadataRef> args;
		for (unsigned i = 0; i < numBuffers; ++i) {
			std::string argName = "buf" + std::to_string(i);
			args.push_back(node({
				number(i), str("air.buffer"), str("air.location_index"), number(i), number(1),
				str("air.read_write"), str("air.address_space"), number(1),
				str("air.arg_type_size"), number(4), str("air.arg_type_align_size"), number(4),
				str("air.arg_type_name"), str("uint"), str("air.arg_name"), str(argName.c_str())
			}));
		}
		auto root = node({ LLVMValueAsMetadata(kernel), node({}), node(args) });
		LLVMAddNamedMetadataOperand(m, "air.kernel", LLVMMetadataAsValue(c, root));
		auto bc = LLVMWriteBitcodeToMemoryBuffer(m);
		auto start = reinterpret_cast<const uint8_t*>(LLVMGetBufferStart(bc));
		std::vector<uint8_t> bitcode(start, start + LLVMGetBufferSize(bc));
		LLVMDisposeMemoryBuffer(bc);
		return makeLibrary(bitcode, "kernelMain");
	}
};

struct TestCase {
	const char* name;
	std::function<std::vector<uint8_t>()> makeContainer;
	bool expectSuccess;
	const char* expectedError;
	size_t minConvertUToPtrCount;
};

} // namespace

int main(int argc, char** argv) {
	if (!Iridium::DynamicLLVM::init()) {
		return 2;
	}
	const char* spirvValPath = argc > 1 ? argv[1] : "spirv-val";

	std::vector<TestCase> cases = {
		{
			"psb-to-psb-32bytes",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(2);
				auto fn = mb.declareMemcpy("llvm.memcpy.p1.p1.i64", 1, 1);
				mb.emitMemcpyCall(fn, LLVMGetParam(k, 0), LLVMGetParam(k, 1), 32);
				return mb.finishKernelContainer(2);
			},
			true, nullptr, 14
		},
		{
			"psb-to-function-24bytes",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				auto slot = mb.dynamicSlot(mb.pairArray);
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, slot, LLVMGetParam(k, 0), 24);
				LLVMValueRef idxField[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 0, 0) };
				auto vec = LLVMBuildLoad2(mb.b, mb.v4f32, LLVMBuildGEP2(mb.b, mb.pairStruct, slot, idxField, 2, ""), "vec");
				LLVMBuildStore(mb.b, vec, LLVMGetParam(k, 0));
				return mb.finishKernelContainer(1);
			},
			true, nullptr, 1
		},
		{
			"function-to-psb-24bytes",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				auto slot = mb.dynamicSlot(mb.pairArray);
				LLVMValueRef idxVec[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 0, 0) };
				LLVMValueRef idxInt[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 1, 0) };
				LLVMBuildStore(mb.b, LLVMConstNull(mb.v4f32), LLVMBuildGEP2(mb.b, mb.pairStruct, slot, idxVec, 2, ""));
				LLVMBuildStore(mb.b, LLVMConstNull(mb.v2i32), LLVMBuildGEP2(mb.b, mb.pairStruct, slot, idxInt, 2, ""));
				auto fn = mb.declareMemcpy("llvm.memcpy.p1.p0.i64", 1, 0);
				mb.emitMemcpyCall(fn, LLVMGetParam(k, 0), slot, 24);
				return mb.finishKernelContainer(1);
			},
			true, nullptr, 1
		},
		{
			"psb-to-function-array-64bytes",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				auto alloca = LLVMBuildAlloca(mb.b, mb.pairArray, "arr");
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, alloca, LLVMGetParam(k, 0), 32);
				mb.emitMemcpyCall(fn, alloca, LLVMGetParam(k, 0), 64);
				auto dyn = LLVMBuildLoad2(mb.b, mb.i32, LLVMGetParam(k, 0), "dyn");
				LLVMValueRef idx[] = { LLVMConstInt(mb.i32, 0, 0), dyn, LLVMConstInt(mb.i32, 0, 0) };
				auto vec = LLVMBuildLoad2(mb.b, mb.v4f32, LLVMBuildGEP2(mb.b, mb.pairArray, alloca, idx, 3, ""), "vec");
				LLVMBuildStore(mb.b, vec, LLVMGetParam(k, 0));
				return mb.finishKernelContainer(1);
			},
			true, nullptr, 4
		},
		{
			"function-to-function-24bytes-and-32bytes",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				auto srcSlot = mb.dynamicSlot(mb.pairArray);
				auto dstSlot = mb.dynamicSlot(mb.pairArray);
				LLVMValueRef idxVec[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 0, 0) };
				LLVMValueRef idxInt[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 1, 0) };
				LLVMBuildStore(mb.b, LLVMConstNull(mb.v4f32), LLVMBuildGEP2(mb.b, mb.pairStruct, srcSlot, idxVec, 2, ""));
				LLVMBuildStore(mb.b, LLVMConstNull(mb.v2i32), LLVMBuildGEP2(mb.b, mb.pairStruct, srcSlot, idxInt, 2, ""));
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p0.i64", 0, 0);
				mb.emitMemcpyCall(fn, dstSlot, srcSlot, 24);
				mb.emitMemcpyCall(fn, srcSlot, dstSlot, 32);
				auto vec = LLVMBuildLoad2(mb.b, mb.v4f32, LLVMBuildGEP2(mb.b, mb.pairStruct, srcSlot, idxVec, 2, ""), "vec");
				LLVMBuildStore(mb.b, vec, LLVMGetParam(k, 0));
				return mb.finishKernelContainer(1);
			},
			true, nullptr, 0
		},
		{
			"psb-to-psb-unaligned-6bytes-rejected",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(2);
				auto fn = mb.declareMemcpy("llvm.memcpy.p1.p1.i64", 1, 1);
				mb.emitMemcpyCall(fn, LLVMGetParam(k, 0), LLVMGetParam(k, 1), 6);
				return mb.finishKernelContainer(2);
			},
			false, "4-byte multiple", 0
		},
		{
			"psb-to-function-oob-128bytes-rejected",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				auto slot = mb.dynamicSlot(mb.pairArray);
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, slot, LLVMGetParam(k, 0), 128);
				return mb.finishKernelContainer(1);
			},
			false, "Unsupported llvm.memcpy storage class or size", 0
		},
		{
			"psb-to-function-packed-unaligned-i64-rejected",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				LLVMTypeRef packedFields[] = { mb.i32, mb.i64 };
				auto packedArr = LLVMArrayType(LLVMStructTypeInContext(mb.c, packedFields, 2, 1), 2);
				auto slot = mb.dynamicSlot(packedArr);
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, slot, LLVMGetParam(k, 0), 12);
				return mb.finishKernelContainer(1);
			},
			false, "unaligned physical llvm.memcpy leaf", 0
		},
		{
			"psb-to-function-unsupported-i16-leaf-rejected",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				LLVMTypeRef fields[] = { mb.i16, mb.i16 };
				auto shortArr = LLVMArrayType(LLVMStructTypeInContext(mb.c, fields, 2, 0), 2);
				auto slot = mb.dynamicSlot(shortArr);
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, slot, LLVMGetParam(k, 0), 4);
				return mb.finishKernelContainer(1);
			},
			false, "leaf type is unsupported", 0
		},
		{
			"psb-to-function-partial-leaf-20bytes-rejected",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				auto slot = mb.dynamicSlot(mb.pairArray);
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, slot, LLVMGetParam(k, 0), 20);
				return mb.finishKernelContainer(1);
			},
			false, "partial leaf", 0
		},
	};

	unsigned failures = 0;
	for (const auto& tc: cases) {
		auto container = tc.makeContainer();
		std::string err;
		void* spv = nullptr;
		size_t spvSize = 0;
		try {
			Iridium::AIR::Library lib(container.data(), container.size());
			Iridium::SPIRV::Builder builder;
			Iridium::OutputInfo outInfo;
			lib.buildModule(builder, outInfo);
			spv = builder.finalize(spvSize);
		} catch (const std::exception& e) {
			err = e.what();
		}

		bool ok = false;
		if (tc.expectSuccess) {
			const size_t ptrCasts = countSpirvOpcode(spv, spvSize, 120);
			ok = err.empty() && spv && ptrCasts >= tc.minConvertUToPtrCount && validateSpirv(spirvValPath, spv, spvSize, tc.name);
		} else {
			ok = !err.empty() && err.find(tc.expectedError) != std::string::npos;
		}
		std::free(spv);
		std::printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", tc.name, err.empty() ? "" : ": ", err.c_str());
		failures += !ok;
	}

	return failures ? 1 : 0;
}
