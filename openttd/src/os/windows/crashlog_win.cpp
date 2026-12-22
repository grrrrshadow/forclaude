/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file crashlog_win.cpp Implementation of a crashlogger for Windows. */

#include "../../stdafx.h"
#include "../../crashlog.h"
#include "win32.h"
#include "../../core/math_func.hpp"
#include "../../string_func.h"
#include "../../fileio_func.h"
#include "../../strings_func.h"
#include "../../gamelog.h"
#include "../../saveload/saveload.h"
#include "../../video/video_driver.hpp"
#include "../../library_loader.h"

#include <windows.h>
#include <mmsystem.h>
#include <signal.h>
#include <psapi.h>

#if defined(_MSC_VER)
#	include <dbghelp.h>
#else
#	include <setjmp.h>
#endif

#ifdef WITH_UNOFFICIAL_BREAKPAD
#	include <client/windows/handler/exception_handler.h>
#endif

#include "../../safeguards.h"

/** Exception code used for custom abort. */
static constexpr DWORD CUSTOM_ABORT_EXCEPTION = 0xE1212012;

/** The exception code MSVC raises for every C++ throw. */
static constexpr DWORD MSVC_CPP_EXCEPTION = 0xE06D7363;

/**
 * The C++ exception last seen in flight, decoded at first chance -- its type
 * and, for a std::exception, its message. See RememberCppException().
 */
static std::string _last_cpp_exception;

#if defined(_MSC_VER) && defined(_M_AMD64)
/* MSVC's C++ exception record on x64: ExceptionInformation[1] is the thrown
 * object, [2] the ThrowInfo, [3] the module base every RVA below is off. */
struct MsvcPMD { int32_t mdisp, pdisp, vdisp; };
struct MsvcCatchableType { uint32_t properties; int32_t type; MsvcPMD this_displacement; int32_t size_or_offset; int32_t copy_function; };
struct MsvcCatchableTypeArray { int32_t count; int32_t types[1]; };
struct MsvcThrowInfo { uint32_t attributes; int32_t unwind; int32_t forward_compat; int32_t catchable_types; };
struct MsvcTypeDescriptor { const void *vftable; void *spare; char name[1]; };

/**
 * Copy a C string into a fixed buffer. No library call, so it may run
 * inside the __try below, and none of the banned string functions either.
 */
static void CopyCString(char *dst, size_t len, const char *src)
{
	size_t i = 0;
	for (; i + 1 < len && src[i] != '\0'; i++) dst[i] = src[i];
	dst[i] = '\0';
}

static bool CStringEquals(const char *a, const char *b)
{
	for (; *a != '\0' && *a == *b; a++, b++) {}
	return *a == *b;
}

/**
 * Read the thrown object's type name and, if it is a std::exception, its
 * what() text. Every pointer here comes out of a record we did not write,
 * so the reads are guarded; a function with __try may hold nothing that
 * needs unwinding, hence the plain buffers.
 * @return whether anything was decoded
 */
static bool DecodeCppException(const EXCEPTION_RECORD *er, char *type_out, size_t type_len, char *what_out, size_t what_len)
{
	type_out[0] = '\0';
	what_out[0] = '\0';
	if (er->NumberParameters < 4 || er->ExceptionInformation[0] != 0x19930520) return false;
	const char *base = reinterpret_cast<const char *>(er->ExceptionInformation[3]);
	const char *object = reinterpret_cast<const char *>(er->ExceptionInformation[1]);
	const MsvcThrowInfo *ti = reinterpret_cast<const MsvcThrowInfo *>(er->ExceptionInformation[2]);
	if (base == nullptr || object == nullptr || ti == nullptr) return false;

	__try {
		const MsvcCatchableTypeArray *arr = reinterpret_cast<const MsvcCatchableTypeArray *>(base + ti->catchable_types);
		for (int32_t i = 0; i < arr->count && i < 16; i++) {
			const MsvcCatchableType *ct = reinterpret_cast<const MsvcCatchableType *>(base + arr->types[i]);
			const MsvcTypeDescriptor *td = reinterpret_cast<const MsvcTypeDescriptor *>(base + ct->type);
			if (i == 0) CopyCString(type_out, type_len, td->name);
			if (CStringEquals(td->name, ".?AVexception@std@@")) {
				/* std::exception: a vtable pointer, then { const char *what; bool free; }. */
				const char *what = *reinterpret_cast<const char *const *>(object + ct->this_displacement.mdisp + sizeof(void *));
				if (what != nullptr) CopyCString(what_out, what_len, what);
			}
		}
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		CopyCString(what_out, what_len, "(exception record could not be read)");
	}
	return true;
}

/**
 * Called at first chance for every C++ throw, before anything unwinds:
 * remember what was thrown, so that if nobody catches it the report can
 * name it. "Unknown exception code" was all the report said for a whole
 * family of crashes -- an uncaught std::exception is code 0xE06D7363, and
 * the code alone says nothing about which one or from where.
 */
static void RememberCppException(const EXCEPTION_RECORD *er)
{
	char type[256];
	char what[512];
	if (!DecodeCppException(er, type, sizeof(type), what, sizeof(what))) return;
	_last_cpp_exception = type;
	if (what[0] != '\0') {
		_last_cpp_exception += ": ";
		_last_cpp_exception += what;
	}
}
#endif /* _MSC_VER && _M_AMD64 */

/**
 * Where an address of code is: the module it is in and how far into it, as
 * "openttd.exe +1A2B3C". The offset is what the build's symbols are looked up
 * by -- the artifact symbols-windows-x64-runNNN of the build that crashed --
 * so a report says where even when nothing on the computer could name it.
 * @param address the address of code
 * @return the module and the offset into it
 */
static std::string DescribeCodeAddress(uintptr_t address)
{
	HMODULE module = nullptr;
	if (address == 0 || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(address), &module) || module == nullptr) {
		return fmt::format("??? {:X}", address);
	}
	wchar_t path[MAX_PATH] = {};
	DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
	std::string name = length == 0 ? std::string("???") : FS2OTTD(std::wstring_view(path, length));
	size_t slash = name.find_last_of("\\/");
	if (slash != std::string::npos) name.erase(0, slash + 1);
	return fmt::format("{} +{:X}", name, address - reinterpret_cast<uintptr_t>(module));
}

/** How deep the walk by the unwind tables goes, in case the stack is corrupt. */
static const uint MAX_UNWOUND_FRAMES = 64;

/**
 * The stack walked by the unwind tables every 64-bit module carries
 * (RtlLookupFunctionEntry, RtlVirtualUnwind), each frame as the module and the
 * offset into it (DescribeCodeAddress()). For when dbghelp gives nothing: on
 * the phone under Wine its StackWalk64 gave not one frame, for a failed
 * assertion and an access violation alike (crash logs of 2 November), so a
 * report told what happened but never where. Reading a corrupt stack may
 * fault; the caller runs this inside TryExecute().
 * @param start the context of the crash
 * @param survey the list the frames are added to
 */
/**
 * The stack an address lies on: the reservation it is in, from its low end to its high end (VirtualQuery()). Not this
 * thread's stack (NtCurrentTeb()): a stack overflow is handled on a thread of its own (StackOverflowHandler()) -- the
 * crash log of #324 (3 November, 10:30) had then only the first frame, the walk stopping at once as the
 * crashed stack was not the one it looked in.
 * @param sp an address on the stack
 * @param[out] low,high its bounds
 * @return whether there is such a stack
 */
static bool StackBoundsOf(DWORD64 sp, DWORD64 &low, DWORD64 &high)
{
	MEMORY_BASIC_INFORMATION mbi;
	if (VirtualQuery(reinterpret_cast<LPCVOID>(sp), &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT) return false;
	low = reinterpret_cast<DWORD64>(mbi.AllocationBase);
	high = reinterpret_cast<DWORD64>(mbi.BaseAddress) + mbi.RegionSize;
	/* The regions above it of the same reservation, committed: the rest of the stack up to its base. */
	for (int i = 0; i < 64; i++) {
		if (VirtualQuery(reinterpret_cast<LPCVOID>(high), &mbi, sizeof(mbi)) == 0 || reinterpret_cast<DWORD64>(mbi.AllocationBase) != low || mbi.State != MEM_COMMIT) break;
		high = reinterpret_cast<DWORD64>(mbi.BaseAddress) + mbi.RegionSize;
	}
	return high > sp;
}

static void SurveyStackByUnwindTables(const CONTEXT &start, nlohmann::json &survey)
{
#if defined(_M_AMD64) || defined(__x86_64__)
	/* The stack the crash happened on (StackBoundsOf()): of the thread that crashed, whichever thread handles it. */
	DWORD64 stack_low = 0, stack_high = 0;
	if (!StackBoundsOf(start.Rsp, stack_low, stack_high)) {
		survey.push_back(DescribeCodeAddress(static_cast<uintptr_t>(start.Rip)));
		return;
	}

	CONTEXT ctx = start;
	for (uint num = 0; num < MAX_UNWOUND_FRAMES && ctx.Rip != 0; num++) {
		survey.push_back(DescribeCodeAddress(static_cast<uintptr_t>(ctx.Rip)));
		/* Never read outside the stack: the frames found so far stay in the report. */
		if (ctx.Rsp < stack_low || ctx.Rsp + 8 > stack_high) break;

		DWORD64 rsp = ctx.Rsp;
		DWORD64 image_base = 0;
		PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(ctx.Rip, &image_base, nullptr);
		if (function == nullptr) {
			/* A leaf function, with no frame of its own: the return address is on the top of the stack. */
			ctx.Rip = *reinterpret_cast<const DWORD64 *>(ctx.Rsp);
			ctx.Rsp += 8;
		} else {
			PVOID handler_data = nullptr;
			DWORD64 establisher_frame = 0;
			RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, ctx.Rip, function, &ctx, &handler_data, &establisher_frame, nullptr);
		}
		/* Each caller's frame lies above its callee's; a stack that says otherwise cannot be walked further. */
		if (ctx.Rsp <= rsp) break;
	}
#else
	(void)start;
	(void)survey;
#endif
}

/** How many return addresses the scan of the stack lists from its top (SurveyStackByScan()), and how many of the most frequent. */
static const uint MAX_SCANNED_FRAMES = 48;
static const uint MAX_FREQUENT_FRAMES = 12;

/**
 * Whether the bytes before an address of the game's code are a call: then the address is a return address (on the
 * stack, a frame of the walk), not just a number that happens to point into the code.
 * @param code_low,code_high the game's code
 * @param at the address
 */
static bool AfterCall(uintptr_t code_low, uintptr_t code_high, uintptr_t at)
{
	if (at < code_low + 7 || at >= code_high) return false;
	const uint8_t *b = reinterpret_cast<const uint8_t *>(at);
	if (b[-5] == 0xE8) return true; // call rel32
	/* call r/m64: FF /2, with its operand 1 to 6 bytes after the ModRM byte. */
	for (int len = 2; len <= 7; len++) {
		if (b[-len] == 0xFF && ((b[-len + 1] >> 3) & 7) == 2) return true;
	}
	return false;
}

/**
 * The return addresses into the game found on the stack of the crash, read straight from it: for a stack overflow,
 * whose frames the unwind tables do not get through under Wine (the crash logs of #323 and #324: one frame, in ntdll).
 * The first ones from the top of the stack in their order, then the most frequent -- a recursion repeats its own.
 * Each as the module and the offset into it (DescribeCodeAddress()), the offset looked up in the build's symbols.
 * @param start the context of the crash
 * @param survey the list the lines are added to
 */
static void SurveyStackByScan(const CONTEXT &start, nlohmann::json &survey)
{
#if defined(_M_AMD64) || defined(__x86_64__)
	DWORD64 low = 0, high = 0;
	if (!StackBoundsOf(start.Rsp, low, high)) return;
	/* The game's code: the sections of its image that are executable. */
	const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandle(nullptr));
	const IMAGE_DOS_HEADER *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	const IMAGE_NT_HEADERS *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
	uintptr_t code_low = UINTPTR_MAX, code_high = 0;
	const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
	for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, section++) {
		if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
		code_low = std::min<uintptr_t>(code_low, base + section->VirtualAddress);
		code_high = std::max<uintptr_t>(code_high, base + section->VirtualAddress + section->Misc.VirtualSize);
	}
	if (code_high <= code_low) return;

	std::vector<uintptr_t> found;
	std::map<uintptr_t, uint> count;
	for (DWORD64 at = start.Rsp & ~DWORD64{7}; at + 8 <= high; at += 8) {
		const uintptr_t value = static_cast<uintptr_t>(*reinterpret_cast<const DWORD64 *>(at));
		if (!AfterCall(code_low, code_high, value)) continue;
		if (found.size() < MAX_SCANNED_FRAMES) found.push_back(value);
		count[value]++;
	}
	uint total = 0;
	for (const auto &[address, n] : count) total += n;
	survey.push_back(fmt::format("-- stack read: {} KB from the crash up, {} return addresses into the game, the first {}:", (high - start.Rsp) / 1024, total, found.size()));
	for (uintptr_t address : found) survey.push_back(DescribeCodeAddress(address));
	std::vector<std::pair<uint, uintptr_t>> frequent;
	for (const auto &[address, n] : count) frequent.emplace_back(n, address);
	std::sort(frequent.begin(), frequent.end(), std::greater<>());
	if (frequent.size() > MAX_FREQUENT_FRAMES) frequent.resize(MAX_FREQUENT_FRAMES);
	survey.push_back("-- the most frequent:");
	for (const auto &[n, address] : frequent) survey.push_back(fmt::format("{} x{}", DescribeCodeAddress(address), n));
#else
	(void)start;
	(void)survey;
#endif
}

/** A map between exception code and its name. */
static const std::map<DWORD, std::string> exception_code_to_name{
	{EXCEPTION_ACCESS_VIOLATION, "EXCEPTION_ACCESS_VIOLATION"},
	{EXCEPTION_ARRAY_BOUNDS_EXCEEDED, "EXCEPTION_ARRAY_BOUNDS_EXCEEDED"},
	{EXCEPTION_BREAKPOINT, "EXCEPTION_BREAKPOINT"},
	{EXCEPTION_DATATYPE_MISALIGNMENT, "EXCEPTION_DATATYPE_MISALIGNMENT"},
	{EXCEPTION_FLT_DENORMAL_OPERAND, "EXCEPTION_FLT_DENORMAL_OPERAND"},
	{EXCEPTION_FLT_DIVIDE_BY_ZERO, "EXCEPTION_FLT_DIVIDE_BY_ZERO"},
	{EXCEPTION_FLT_INEXACT_RESULT, "EXCEPTION_FLT_INEXACT_RESULT"},
	{EXCEPTION_FLT_INVALID_OPERATION, "EXCEPTION_FLT_INVALID_OPERATION"},
	{EXCEPTION_FLT_OVERFLOW, "EXCEPTION_FLT_OVERFLOW"},
	{EXCEPTION_FLT_STACK_CHECK, "EXCEPTION_FLT_STACK_CHECK"},
	{EXCEPTION_FLT_UNDERFLOW, "EXCEPTION_FLT_UNDERFLOW"},
	{EXCEPTION_GUARD_PAGE, "EXCEPTION_GUARD_PAGE"},
	{EXCEPTION_ILLEGAL_INSTRUCTION, "EXCEPTION_ILLEGAL_INSTRUCTION"},
	{EXCEPTION_IN_PAGE_ERROR, "EXCEPTION_IN_PAGE_ERROR"},
	{EXCEPTION_INT_DIVIDE_BY_ZERO, "EXCEPTION_INT_DIVIDE_BY_ZERO"},
	{EXCEPTION_INT_OVERFLOW, "EXCEPTION_INT_OVERFLOW"},
	{EXCEPTION_INVALID_DISPOSITION, "EXCEPTION_INVALID_DISPOSITION"},
	{EXCEPTION_INVALID_HANDLE, "EXCEPTION_INVALID_HANDLE"},
	{EXCEPTION_NONCONTINUABLE_EXCEPTION, "EXCEPTION_NONCONTINUABLE_EXCEPTION"},
	{EXCEPTION_PRIV_INSTRUCTION, "EXCEPTION_PRIV_INSTRUCTION"},
	{EXCEPTION_SINGLE_STEP, "EXCEPTION_SINGLE_STEP"},
	{EXCEPTION_STACK_OVERFLOW, "EXCEPTION_STACK_OVERFLOW"},
	{STATUS_UNWIND_CONSOLIDATE, "STATUS_UNWIND_CONSOLIDATE"},
};

/**
 * Forcefully try to terminate the application.
 *
 * @param exit_code The exit code to return.
 */
[[noreturn]] static void ImmediateExitProcess(uint exit_code)
{
	/* TerminateProcess may fail in some special edge cases; fall back to ExitProcess in this case. */
	TerminateProcess(GetCurrentProcess(), exit_code);
	ExitProcess(exit_code);
}

/**
 * Windows implementation for the crash logger.
 */
/** Wine's EXCEPTION_WINE_STUB: a stub of Wine's was called; its parameters the library's and the function's name. */
static constexpr DWORD WINE_STUB_EXCEPTION = 0x80000100;

class CrashLogWindows : public CrashLog {
	/** Information about the encountered exception */
	EXCEPTION_POINTERS *ep;

	void SurveyCrash(nlohmann::json &survey) const override
	{
		survey["id"] = ep->ExceptionRecord->ExceptionCode;
		if (exception_code_to_name.count(ep->ExceptionRecord->ExceptionCode) > 0) {
			survey["reason"] = exception_code_to_name.at(ep->ExceptionRecord->ExceptionCode);
		} else if (ep->ExceptionRecord->ExceptionCode == MSVC_CPP_EXCEPTION) {
			/* An uncaught C++ exception; say which, if it was seen thrown. */
			survey["reason"] = _last_cpp_exception.empty() ? std::string("Uncaught C++ exception") : fmt::format("Uncaught C++ exception {}", _last_cpp_exception);
		} else if (ep->ExceptionRecord->ExceptionCode == WINE_STUB_EXCEPTION && ep->ExceptionRecord->NumberParameters >= 2) {
			/* Wine's own: a function of Windows that Wine has only as a stub was called. It names the library and the
			 * function (strings of Wine's, alive as long as the process). Seen on the player's Winlator, 22. 12., in
			 * the intro twenty-odd seconds after the start, with nothing of ours on the stack: without the name it
			 * read "Unknown exception code" and nothing more. */
			const char *dll = reinterpret_cast<const char *>(ep->ExceptionRecord->ExceptionInformation[0]);
			const char *func = reinterpret_cast<const char *>(ep->ExceptionRecord->ExceptionInformation[1]);
			const bool by_ordinal = reinterpret_cast<ULONG_PTR>(func) <= 0xFFFF;
			survey["reason"] = fmt::format("Wine: unimplemented function {}.{}", dll != nullptr ? dll : "?",
					func == nullptr ? std::string("?") : by_ordinal ? fmt::format("#{}", reinterpret_cast<ULONG_PTR>(func)) : std::string(func));
		} else {
			survey["reason"] = "Unknown exception code";
		}

		/* Where, and for a bad access what it reached for: the stack may not
		 * be walkable, this always is. */
		survey["address"] = DescribeCodeAddress(reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress));
		if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2) {
			ULONG_PTR kind = ep->ExceptionRecord->ExceptionInformation[0];
			survey["access"] = fmt::format("{} {:X}", kind == 0 ? "read" : (kind == 1 ? "write" : "execute"), ep->ExceptionRecord->ExceptionInformation[1]);
		}
	}

	void SurveyStacktrace(nlohmann::json &survey) const override;
public:

#ifdef WITH_UNOFFICIAL_BREAKPAD
	static bool MinidumpCallback(const wchar_t *dump_dir, const wchar_t *minidump_id, void *context, EXCEPTION_POINTERS *, MDRawAssertionInfo *, bool succeeded)
	{
		CrashLogWindows *crashlog = reinterpret_cast<CrashLogWindows *>(context);

		crashlog->crashdump_filename = crashlog->CreateFileName(".dmp");
		std::rename(fmt::format("{}/{}.dmp", FS2OTTD(dump_dir), FS2OTTD(minidump_id)).c_str(), crashlog->crashdump_filename.c_str());
		return succeeded;
	}

	bool WriteCrashDump() override
	{
		return google_breakpad::ExceptionHandler::WriteMinidump(OTTD2FS(_personal_dir), MinidumpCallback, this);
	}
#endif

#if defined(_MSC_VER)
	bool TryExecute(std::string_view section_name, std::function<bool()> &&func) override
	{
		this->try_execute_active = true;
		bool res;

		__try {
			res = func();
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			fmt::print("Something went wrong when attempting to fill {} section of the crash log.\n", section_name);
			res = false;
		}

		this->try_execute_active = false;
		return res;
	}
#else
	bool TryExecute(std::string_view section_name, std::function<bool()> &&func) override
	{
		this->try_execute_active = true;

		/* Setup a longjump in case a crash happens. */
		if (setjmp(this->internal_fault_jmp_buf) != 0) {
			fmt::print("Something went wrong when attempting to fill {} section of the crash log.\n", section_name);

			this->try_execute_active = false;
			return false;
		}

		bool res = func();
		this->try_execute_active = false;
		return res;
	}
#endif /* _MSC_VER */

	/**
	 * A crash log is always generated when it's generated.
	 * @param ep the data related to the exception.
	 */
	CrashLogWindows(EXCEPTION_POINTERS *ep = nullptr) :
		ep(ep)
	{
	}

#if !defined(_MSC_VER)
	/** Buffer to track the long jump set setup. */
	jmp_buf internal_fault_jmp_buf;
#endif

	/** Whether we are in a TryExecute block. */
	bool try_execute_active = false;

	/** Points to the current crash log. */
	static CrashLogWindows *current;
};

/* static */ CrashLogWindows *CrashLogWindows::current = nullptr;

#if defined(_MSC_VER)
static const uint MAX_SYMBOL_LEN = 512;
static const uint MAX_FRAMES     = 64;

/* virtual */ void CrashLogWindows::SurveyStacktrace(nlohmann::json &survey) const
{
	LibraryLoader dbghelp("dbghelp.dll");
	struct ProcPtrs {
		BOOL (WINAPI * pSymInitialize)(HANDLE, PCSTR, BOOL);
		BOOL (WINAPI * pSymSetOptions)(DWORD);
		BOOL (WINAPI * pSymCleanup)(HANDLE);
		BOOL (WINAPI * pStackWalk64)(DWORD, HANDLE, HANDLE, LPSTACKFRAME64, PVOID, PREAD_PROCESS_MEMORY_ROUTINE64, PFUNCTION_TABLE_ACCESS_ROUTINE64, PGET_MODULE_BASE_ROUTINE64, PTRANSLATE_ADDRESS_ROUTINE64);
		PVOID (WINAPI * pSymFunctionTableAccess64)(HANDLE, DWORD64);
		DWORD64 (WINAPI * pSymGetModuleBase64)(HANDLE, DWORD64);
		BOOL (WINAPI * pSymGetModuleInfo64)(HANDLE, DWORD64, PIMAGEHLP_MODULE64);
		BOOL (WINAPI * pSymGetSymFromAddr64)(HANDLE, DWORD64, PDWORD64, PIMAGEHLP_SYMBOL64);
		BOOL (WINAPI * pSymGetLineFromAddr64)(HANDLE, DWORD64, PDWORD, PIMAGEHLP_LINE64);
	} proc = {
		dbghelp.GetFunction("SymInitialize"),
		dbghelp.GetFunction("SymSetOptions"),
		dbghelp.GetFunction("SymCleanup"),
		dbghelp.GetFunction("StackWalk64"),
		dbghelp.GetFunction("SymFunctionTableAccess64"),
		dbghelp.GetFunction("SymGetModuleBase64"),
		dbghelp.GetFunction("SymGetModuleInfo64"),
		dbghelp.GetFunction("SymGetSymFromAddr64"),
		dbghelp.GetFunction("SymGetLineFromAddr64"),
	};

	survey = nlohmann::json::array();

	/* Try to load the functions from the DLL, if that fails because of a too old dbghelp.dll, just skip it. */
	if (!dbghelp.HasError()) {
		/* Initialize symbol handler. */
		HANDLE hCur = GetCurrentProcess();
		proc.pSymInitialize(hCur, nullptr, TRUE);
		/* Load symbols only when needed, fail silently on errors, demangle symbol names. */
		proc.pSymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_UNDNAME);

		/* Initialize starting stack frame from context record. */
		STACKFRAME64 frame{};
#ifdef _M_AMD64
		frame.AddrPC.Offset = ep->ContextRecord->Rip;
		frame.AddrFrame.Offset = ep->ContextRecord->Rbp;
		frame.AddrStack.Offset = ep->ContextRecord->Rsp;
#elif defined(_M_IX86)
		frame.AddrPC.Offset = ep->ContextRecord->Eip;
		frame.AddrFrame.Offset = ep->ContextRecord->Ebp;
		frame.AddrStack.Offset = ep->ContextRecord->Esp;
#elif defined(_M_ARM64)
		frame.AddrPC.Offset = ep->ContextRecord->Pc;
		frame.AddrFrame.Offset = ep->ContextRecord->Fp;
		frame.AddrStack.Offset = ep->ContextRecord->Sp;
#endif
		frame.AddrPC.Mode = AddrModeFlat;
		frame.AddrFrame.Mode = AddrModeFlat;
		frame.AddrStack.Mode = AddrModeFlat;

		/* Copy context record as StackWalk64 may modify it. */
		CONTEXT ctx = *ep->ContextRecord;

		/* Allocate space for symbol info.
		 * The total initialised size must be sufficient for a null-terminating char at sym_info->Name[sym_info->MaxNameLength],
		 * SymGetSymFromAddr64 is not required to write a null-terminating char.
		 * sizeof(IMAGEHLP_SYMBOL64) includes at least one char of the Name buffer. */
		std::array<char, sizeof(IMAGEHLP_SYMBOL64) + MAX_SYMBOL_LEN> sym_info_raw{};
		IMAGEHLP_SYMBOL64 *sym_info = reinterpret_cast<IMAGEHLP_SYMBOL64*>(sym_info_raw.data());
		sym_info->SizeOfStruct = sizeof(IMAGEHLP_SYMBOL64);
		sym_info->MaxNameLength = MAX_SYMBOL_LEN;

		/* Walk stack at most MAX_FRAMES deep in case the stack is corrupt. */
		for (uint num = 0; num < MAX_FRAMES; num++) {
			if (!proc.pStackWalk64(
#ifdef _M_AMD64
				IMAGE_FILE_MACHINE_AMD64,
#else
				IMAGE_FILE_MACHINE_I386,
#endif
				hCur, GetCurrentThread(), &frame, &ctx, nullptr, proc.pSymFunctionTableAccess64, proc.pSymGetModuleBase64, nullptr)) break;

			if (frame.AddrPC.Offset == frame.AddrReturn.Offset) {
				survey.push_back("<infinite loop>");
				break;
			}

			/* Get module name. */
			std::string_view mod_name = "???";

			IMAGEHLP_MODULE64 module;
			module.SizeOfStruct = sizeof(module);
			if (proc.pSymGetModuleInfo64(hCur, frame.AddrPC.Offset, &module)) {
				mod_name = module.ModuleName;
			}

			/* Print module and instruction pointer. */
			std::string message = fmt::format("{:20s} {:X}", mod_name, frame.AddrPC.Offset);

			/* Get symbol name and line info if possible. */
			DWORD64 offset;
			if (proc.pSymGetSymFromAddr64(hCur, frame.AddrPC.Offset, &offset, sym_info)) {
				format_append(message, " {} + {}", sym_info->Name, offset);

				DWORD line_offs;
				IMAGEHLP_LINE64 line;
				line.SizeOfStruct = sizeof(IMAGEHLP_LINE64);
				if (proc.pSymGetLineFromAddr64(hCur, frame.AddrPC.Offset, &line_offs, &line)) {
					format_append(message, " ({}:{})", line.FileName, line.LineNumber);
				}
			}

			survey.push_back(message);
		}

		proc.pSymCleanup(hCur);
	}

	/* Nothing from dbghelp (under Wine): the unwind tables still know. */
	if (survey.empty()) SurveyStackByUnwindTables(*ep->ContextRecord, survey);
	/* A stack overflow, or a walk that got nowhere: what is on the stack, read straight from it. */
	if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW || survey.size() < 4) SurveyStackByScan(*ep->ContextRecord, survey);
}
#else
/* virtual */ void CrashLogWindows::SurveyStacktrace(nlohmann::json &survey) const
{
	/* No dbghelp walk with this compiler; the unwind tables still know. */
	survey = nlohmann::json::array();
	SurveyStackByUnwindTables(*ep->ContextRecord, survey);
	if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW || survey.size() < 4) SurveyStackByScan(*ep->ContextRecord, survey);
}
#endif /* _MSC_VER */

extern bool CloseConsoleLogIfActive();
static void ShowCrashlogWindow();

/**
 * Stack pointer for use when 'starting' the crash handler.
 * Not static as gcc's inline assembly needs it that way.
 */
thread_local void *_safe_esp = nullptr;

/**
 * What is left of a thread's stack when it overflows (CrashLog::InitThread()), for the exception to be delivered
 * and StackOverflowHandler() to hand the crash to a thread of its own. Wine's own is two pages, too little for the
 * exception's context and a handler both: the player's #323 (2. 11., Wine 10.10) had Wine kill the game with
 * "virtual_setup_exception stack overflow" and no crash log.
 */
static constexpr ULONG STACK_GUARANTEE = 64 * 1024;
/** The stack of the thread the crash log of a stack overflow is written on (StackOverflowHandler()). */
static constexpr SIZE_T CRASH_THREAD_STACK = 4 * 1024 * 1024;
/** How long the crashed thread waits for the crash log of its stack overflow (StackOverflowHandler()), in ms. */
static constexpr DWORD CRASH_THREAD_WAIT = 120 * 1000;

/**
 * Write the crash log, then show the crash log window on the crashed thread's safe stack.
 * @param ep the exception
 * @param active the window active on the crashed thread: its event loop is disabled
 * @param safe_esp the crashed thread's safe stack (_safe_esp), nullptr without one
 * @return what of the exception, for the handler to return
 */
static LONG HandleCrash(EXCEPTION_POINTERS *ep, HWND active, void *safe_esp)
{
	/* Restore system timer resolution. */
	timeEndPeriod(1);

	/* Disable our event loop. */
	SetWindowLongPtr(active, GWLP_WNDPROC, (LONG_PTR)&DefWindowProc);

	if (CrashLogWindows::current != nullptr) {
		CrashLog::AfterCrashLogCleanup();
		ImmediateExitProcess(2);
	}

	if (_gamelog.TestEmergency()) {
		static const wchar_t _emergency_crash[] =
			L"A serious fault condition occurred in the game. The game will shut down.\n"
			L"As you loaded an emergency savegame no crash information will be generated.\n";
		MessageBox(nullptr, _emergency_crash, L"Fatal Application Failure", MB_ICONERROR);
		ImmediateExitProcess(3);
	}

	/* Vanilla writes no crash report at all in this case: a savegame loaded
	 * with a NewGRF missing, or with another version of it standing in, is
	 * held to explain any crash by itself, so there is nothing worth
	 * collecting. For this build that is exactly backwards. The whole point of
	 * a legacy import is loading somebody else's savegame with whatever
	 * NewGRFs are to hand, so the case vanilla writes off is the case that
	 * needs a report the most -- and the player is left staring at a message
	 * box with no file anywhere, which is what happened. So the report is
	 * written like any other, and the NewGRF situation goes into it as a note
	 * rather than instead of it. */
	if (SaveloadCrashWithMissingNewGRFs()) {
		CrashLog::SetNote("A NewGRF the savegame asked for was missing, or another version of it was "
				"loaded in its place. That can be the whole explanation on its own -- OpenTTD cannot "
				"tell whether a replacement NewGRF is newer or older than the one the savegame was "
				"made with. Read the rest of this report with that in mind.");
	}

	CrashLogWindows *log = new CrashLogWindows(ep);
	CrashLogWindows::current = log;
	log->MakeCrashLog();

	/* Close any possible log files */
	CloseConsoleLogIfActive();

	if ((VideoDriver::GetInstance() == nullptr || VideoDriver::GetInstance()->HasGUI()) && safe_esp != nullptr) {
#ifdef _M_AMD64
		ep->ContextRecord->Rip = (DWORD64)ShowCrashlogWindow;
		ep->ContextRecord->Rsp = (DWORD64)safe_esp;
#elif defined(_M_IX86)
		ep->ContextRecord->Eip = (DWORD)ShowCrashlogWindow;
		ep->ContextRecord->Esp = (DWORD)safe_esp;
#elif defined(_M_ARM64)
		ep->ContextRecord->Pc = (DWORD64)ShowCrashlogWindow;
		ep->ContextRecord->Sp = (DWORD64)safe_esp;
#endif
		return EXCEPTION_CONTINUE_EXECUTION;
	}

	CrashLog::AfterCrashLogCleanup();
	return EXCEPTION_EXECUTE_HANDLER;
}

static LONG WINAPI ExceptionHandler(EXCEPTION_POINTERS *ep)
{
	return HandleCrash(ep, GetActiveWindow(), _safe_esp);
}

/** A crash of a thread whose stack ran out, handed to a thread of its own (StackOverflowHandler()). */
struct CrashOfOverflow {
	EXCEPTION_POINTERS *ep; ///< the exception, of the crashed thread
	HWND active; ///< the window active on the crashed thread
	void *safe_esp; ///< the crashed thread's safe stack
	LONG result; ///< what of the exception, for the crashed thread's handler to return
};

static DWORD WINAPI HandleCrashOfOverflow(LPVOID arg)
{
	CrashOfOverflow *crash = static_cast<CrashOfOverflow *>(arg);
	crash->result = HandleCrash(crash->ep, crash->active, crash->safe_esp);
	return 0;
}

/**
 * A stack overflow: the crashed thread has but the guarantee left (STACK_GUARANTEE), too little for the crash log
 * (dbghelp, the survey, the files), which is written on a thread with a stack of its own while this one waits. The
 * crash log window is then shown on the crashed thread's safe stack, as with any crash. The other thread waits for
 * no lock the crashed one holds but a file the crashed one was writing in (the overflow of #323 was in the C
 * runtime's writing): it is not waited for past CRASH_THREAD_WAIT, the game ended rather than hung.
 * @param ep the exception
 * @return what of the exception
 */
static LONG StackOverflowHandler(EXCEPTION_POINTERS *ep)
{
	CrashOfOverflow crash{ep, GetActiveWindow(), _safe_esp, EXCEPTION_CONTINUE_SEARCH};
	HANDLE thread = CreateThread(nullptr, CRASH_THREAD_STACK, &HandleCrashOfOverflow, &crash, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
	if (thread == nullptr) return HandleCrash(ep, crash.active, crash.safe_esp);
	if (WaitForSingleObject(thread, CRASH_THREAD_WAIT) != WAIT_OBJECT_0) ImmediateExitProcess(4);
	CloseHandle(thread);
	return crash.result;
}

static LONG WINAPI VectoredExceptionHandler(EXCEPTION_POINTERS *ep)
{
	if (CrashLogWindows::current != nullptr && CrashLogWindows::current->try_execute_active) {
#if defined(_MSC_VER)
		return EXCEPTION_CONTINUE_SEARCH;
#else
		longjmp(CrashLogWindows::current->internal_fault_jmp_buf, 1);
#endif
	}

	if (ep->ExceptionRecord->ExceptionCode == 0xC0000374 /* heap corruption */) {
		return ExceptionHandler(ep);
	}
	if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW) {
		return StackOverflowHandler(ep);
	}
	if (ep->ExceptionRecord->ExceptionCode == CUSTOM_ABORT_EXCEPTION) {
		return ExceptionHandler(ep);
	}
#if defined(_MSC_VER) && defined(_M_AMD64)
	/* A C++ throw passes through here first, with its stack still standing;
	 * it is not ours to handle, but it is the one moment it can be read. */
	if (ep->ExceptionRecord->ExceptionCode == MSVC_CPP_EXCEPTION) RememberCppException(ep->ExceptionRecord);
#endif

	return EXCEPTION_CONTINUE_SEARCH;
}

static void CDECL CustomAbort(int)
{
	RaiseException(CUSTOM_ABORT_EXCEPTION, 0, 0, nullptr);
}

/* static */ void CrashLog::InitialiseCrashLog()
{
	CrashLog::InitThread();

	/* SIGABRT is not an unhandled exception, so we need to intercept it. */
	signal(SIGABRT, CustomAbort);
#if defined(_MSC_VER)
	/* Don't show abort message as we will get the crashlog window anyway. */
	_set_abort_behavior(0, _WRITE_ABORT_MSG);
#endif
	SetUnhandledExceptionFilter(ExceptionHandler);
	AddVectoredExceptionHandler(1, VectoredExceptionHandler);
}

/* static */ void CrashLog::InitThread()
{
	/* Room for the exception of a stack overflow to be handled in (STACK_GUARANTEE). */
	ULONG guarantee = STACK_GUARANTEE;
	SetThreadStackGuarantee(&guarantee);

#if defined(_M_AMD64) || defined(_M_ARM64)
	CONTEXT ctx;
	RtlCaptureContext(&ctx);

	/* The stack pointer for AMD64 must always be 16-byte aligned inside a
	 * function. As we are simulating a function call with the safe ESP value,
	 * we need to subtract 8 for the imaginary return address otherwise stack
	 * alignment would be wrong in the called function. */
#	if defined(_M_ARM64)
	_safe_esp = (void *)(ctx.Sp - 8);
#	else
	_safe_esp = (void *)(ctx.Rsp - 8);
#	endif
#else
	void *safe_esp;
#	if defined(_MSC_VER)
	_asm {
		mov safe_esp, esp
	}
#	else
	asm("movl %%esp, %0" : "=rm" (safe_esp));
#	endif
	_safe_esp = safe_esp;
#endif
}

/* The crash log GUI */

static bool _expanded;

static const wchar_t _crash_desc[] =
	L"A serious fault condition occurred in the game. The game will shut down.\n"
	L"Please send crash.json.log, crash.dmp, and crash.sav to the developers.\n"
	L"This will greatly help debugging.\n\n"
	L"https://github.com/OpenTTD/OpenTTD/issues\n\n"
	L"%s\n%s\n%s\n%s\n";

static const wchar_t * const _expand_texts[] = {L"S&how report >>", L"&Hide report <<" };

static void SetWndSize(HWND wnd, int mode)
{
	RECT r, r2;

	GetWindowRect(wnd, &r);
	SetDlgItemText(wnd, 15, _expand_texts[mode == 1]);

	if (mode >= 0) {
		GetWindowRect(GetDlgItem(wnd, 11), &r2);
		int offs = r2.bottom - r2.top + 10;
		if (mode == 0) offs = -offs;
		SetWindowPos(wnd, HWND_TOPMOST, 0, 0,
			r.right - r.left, r.bottom - r.top + offs, SWP_NOMOVE | SWP_NOZORDER);
	} else {
		SetWindowPos(wnd, HWND_TOPMOST,
			(GetSystemMetrics(SM_CXSCREEN) - (r.right - r.left)) / 2,
			(GetSystemMetrics(SM_CYSCREEN) - (r.bottom - r.top)) / 2,
			0, 0, SWP_NOSIZE);
	}
}

static INT_PTR CALLBACK CrashDialogFunc(HWND wnd, UINT msg, WPARAM wParam, LPARAM)
{
	switch (msg) {
		case WM_INITDIALOG: {
			std::string crashlog = CrashLogWindows::current->survey.dump(4);
			size_t crashlog_length = crashlog.size() + 1;
			/* Reserve extra space for LF to CRLF conversion. */
			crashlog_length += std::ranges::count(crashlog, '\n');

			const size_t filename_count = 4;
			const size_t filename_buf_length = MAX_PATH + 1;
			const size_t crash_desc_buf_length = lengthof(_crash_desc) + filename_buf_length * filename_count + 1;

			/* We need to put the crash-log in a separate buffer because the default
			 * buffer in MB_TO_WIDE is not large enough (512 chars).
			 * Use VirtualAlloc to allocate pages for the buffer to avoid overflowing the stack.
			 * Avoid the heap in case the crash is because the heap became corrupted. */
			const size_t total_length = crash_desc_buf_length * sizeof(wchar_t) +
										crashlog_length * sizeof(wchar_t) +
										filename_buf_length * sizeof(wchar_t) * filename_count +
										crashlog_length;
			void *raw_buffer = VirtualAlloc(nullptr, total_length, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);

			wchar_t *crash_desc_buf = reinterpret_cast<wchar_t *>(raw_buffer);
			wchar_t *crashlog_buf = crash_desc_buf + crash_desc_buf_length;
			wchar_t *filename_buf = crashlog_buf + crashlog_length;
			char *crashlog_dos_nl = reinterpret_cast<char *>(filename_buf + filename_buf_length * filename_count);

			/* Convert unix -> dos newlines because the edit box only supports that properly. */
			{
				char *p = crashlog_dos_nl;
				for (char c : crashlog) {
					if (c == '\n') *(p++) = '\r';
					*(p++) = c;
				}
				*p = '\0';
			}

			_snwprintf(
				crash_desc_buf,
				crash_desc_buf_length,
				_crash_desc,
				convert_to_fs(CrashLogWindows::current->crashlog_filename,   {filename_buf + filename_buf_length * 0, filename_buf_length}),
				convert_to_fs(CrashLogWindows::current->crashdump_filename,  {filename_buf + filename_buf_length * 1, filename_buf_length}),
				convert_to_fs(CrashLogWindows::current->savegame_filename,   {filename_buf + filename_buf_length * 2, filename_buf_length}),
				convert_to_fs(CrashLogWindows::current->screenshot_filename, {filename_buf + filename_buf_length * 3, filename_buf_length})
			);

			SetDlgItemText(wnd, 10, crash_desc_buf);
			SetDlgItemText(wnd, 11, convert_to_fs(crashlog_dos_nl, {crashlog_buf, crashlog_length}));
			SendDlgItemMessage(wnd, 11, WM_SETFONT, (WPARAM)GetStockObject(ANSI_FIXED_FONT), FALSE);
			SetWndSize(wnd, -1);
		} return TRUE;
		case WM_COMMAND:
			switch (wParam) {
				case 12: // Close
					CrashLog::AfterCrashLogCleanup();
					ImmediateExitProcess(2);
				case 15: // Expand window to show crash-message
					_expanded = !_expanded;
					SetWndSize(wnd, _expanded);
					break;
			}
			return TRUE;
		case WM_CLOSE:
			CrashLog::AfterCrashLogCleanup();
			ImmediateExitProcess(2);
	}

	return FALSE;
}

static void ShowCrashlogWindow()
{
	ShowCursor(TRUE);
	ShowWindow(GetActiveWindow(), FALSE);
	DialogBox(GetModuleHandle(nullptr), MAKEINTRESOURCE(100), nullptr, CrashDialogFunc);
}
